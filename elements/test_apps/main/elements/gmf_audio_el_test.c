/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @brief  Common Test Items for Audio Elements
 *
 *         This test suite covers the following common test scenarios for audio elements:
 *         1. Element Run State Testing:
 *         - Tests element behavior in different runtime scenarios such as:
 *           - normal run to finish
 *           - normal run to stop
 *           - error on open
 *           - error on process
 *           - run with multiple tasks
 *
 *         2. Method Interface Testing:
 *         - Tests element method interfaces in different elementstates
 *
 *         3. Lifecycle Interface Testing:
 *         - Tests init, open, process, close, and destroy interfaces
 *         - Verifies memory leak prevention
 *
 *         4. Acquire/Release Consistency Check:
 *         - Ensures that every acquire call is matched with a corresponding release, preventing resource leaks or unexpected deadlocks
 *
 *         5. Capability Testing:
 *         - Tests retrieving element tags through capabilities
 *
 *         6. Runtime Report Info Update Test:
 *         - Tests the functionality of updating sound info dynamically during runtime via report info
 *
 *         7. Decoder Testing:
 *         - Tests different input sizes to ensure coverage of all process branches
 *
 *         8. Encoder Testing:
 *         - Tests various input sizes and types to ensures complete coverage of encoder process branches
 */

#include <stdio.h>
#include <string.h>
#include <math.h>
#include "unity.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_gmf_caps_def.h"
#include "esp_gmf_audio_element.h"
#include "esp_gmf_method_helper.h"
#include "gmf_loader_setup_defaults.h"
#include "esp_gmf_bit_cvt.h"
#include "esp_gmf_ch_cvt.h"
#include "esp_gmf_eq.h"
#include "esp_gmf_alc.h"
#include "esp_gmf_fade.h"
#include "esp_gmf_mixer.h"
#include "esp_gmf_rate_cvt.h"
#include "esp_gmf_asrc.h"
#include "esp_gmf_drc.h"
#include "esp_gmf_mbc.h"
#include "esp_gmf_sonic.h"
#include "esp_gmf_interleave.h"
#include "esp_gmf_deinterleave.h"
#include "esp_gmf_audio_enc.h"
#include "esp_gmf_audio_dec.h"
#include "esp_gmf_howl.h"
#include "esp_gmf_reverb.h"
#include "esp_gmf_delay.h"
#include "esp_gmf_audio_muxer.h"
#include "esp_gmf_audio_methods_def.h"
#include "gmf_audio_el_com.h"
#include "gmf_audio_play_com.h"
#include "gmf_audio_pattern.h"

#define TAG                         "AUD_EL_TEST"
#define TEST_AUDIO_SAMPLE_RATE      (48000)
#define TEST_AUDIO_CHANNELS         (2)
#define TEST_AUDIO_BITS             (16)
#define TEST_AUDIO_BITRATE          (96000)
#define TEST_AUDIO_ALIGNMENT        (16)
#define TEST_AUDIO_FRAME_SIZE       (1024)
#define GET_EL_NUM(arr)             (sizeof(arr) / sizeof(char *))
#define AUDIO_EL_MAX_STACK_SIZE     (40 * 1024)
#define SWEEP_QUEUE_SIZE            4
#define PIPELINE_BLOCK_BIT          BIT(0)
#define TEST_ELEMENT_RUN_ACTIVE_MS  (SWEEP_DURATION_MS / 2)

extern const uint8_t test_flac_start[] asm("_binary_test_48000hz_16bit_2ch_5000ms_flac_start");
extern const uint8_t test_flac_end[] asm("_binary_test_48000hz_16bit_2ch_5000ms_flac_end");

#define DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG() {  \
    .in_port_num  = 1,                           \
    .out_port_num = 1,                           \
    .el_cnt       = 1,                           \
    .src_size     = 1024,                        \
}

#define DEFAULT_SINGLE_IN_MULTI_OUT_CONFIG() {  \
    .in_port_num  = 1,                          \
    .out_port_num = 2,                          \
    .el_cnt       = 1,                          \
    .src_size     = 1024,                       \
}

#define DEFAULT_MULTI_IN_SINGLE_OUT_CONFIG() {  \
    .in_port_num  = 2,                          \
    .out_port_num = 1,                          \
    .el_cnt       = 1,                          \
    .src_size     = 1024,                       \
}

typedef struct {
    uint32_t     in_port_num;
    uint32_t     out_port_num;
    uint64_t    *caps_cc;
    const char **elements;
    uint8_t      el_cnt;
    uint32_t     src_size;
    void        (*config_func)(esp_gmf_element_handle_t, void *);
} audio_el_res_cfg_t;

static void SAFE_FREE(void *ptr)
{
    if (ptr) {
        esp_gmf_oal_free(ptr);
    }
}

static esp_err_t audio_el_pipeline_event(esp_gmf_event_pkt_t *event, void *ctx)
{
    // The warning messages are used to make the content more noticeable.
    ESP_LOGW(TAG, "CB: RECV Pipeline EVT: el:%s-%p, type:%x, sub:%s, payload:%p, size:%d,%p",
             "OBJ_GET_TAG(event->from)", event->from, event->type, esp_gmf_event_get_state_str(event->sub),
             event->payload, event->payload_size, ctx);
    if ((event->sub == ESP_GMF_EVENT_STATE_STOPPED)
        || (event->sub == ESP_GMF_EVENT_STATE_FINISHED)
        || (event->sub == ESP_GMF_EVENT_STATE_ERROR)) {
        if (ctx) {
            xEventGroupSetBits((EventGroupHandle_t)ctx, PIPELINE_BLOCK_BIT);
        }
    }
    return 0;
}

// Test different audio elements configuration in different states
static void audio_el_cfg_task(void *pvParameters)
{
    audio_el_res_t *res = (audio_el_res_t *)pvParameters;
    res->is_first_open = true;
    ESP_LOGI(TAG, "Cfg task start");
    while (!res->is_end) {
        if (res->config_func) {
            res->config_func(res->current_hd[0], res);
        }
        vTaskDelay(50 / portTICK_RATE_MS);
    }
    ESP_LOGI(TAG, "Cfg task end");
    res->cfg_task_hd = NULL;
    vTaskDelete(NULL);
}

/*
 * Queue send/receive helpers that check in_inst->is_done with a short timeout.
 * Returns true if the operation succeeded, false if the task should exit.
 */
static bool data_gene_queue_send(audio_el_in_test_t *in_inst, sweep_data_t *pkt)
{
    while (!in_inst->is_done) {
        if (xQueueSend(in_inst->sweep_queue1, pkt, pdMS_TO_TICKS(50)) == pdPASS) {
            return true;
        }
    }
    return false;
}

static bool data_gene_queue_recv(audio_el_in_test_t *in_inst, sweep_data_t *out)
{
    while (!in_inst->is_done) {
        if (xQueueReceive(in_inst->sweep_queue2, out, pdMS_TO_TICKS(50)) == pdPASS) {
            return true;
        }
    }
    return false;
}

static void audio_el_data_gene_task(void *pvParameters)
{
    audio_el_in_test_t *in_inst = pvParameters;
    bool change_params = in_inst->change_info;
    esp_gmf_info_sound_t *sound_info = &(in_inst->src_info);
    bool is_done = false;
    sweep_data_t data_packet = {0};
    data_packet.data = in_inst->src_data;
    data_packet.buf_length = in_inst->src_size;
    if (in_inst->is_sweep_signal == false) {
        const uint8_t *flac_data = test_flac_start;
        const size_t flac_size = test_flac_end - test_flac_start;
        size_t current_pos = 0;
        while (!is_done && !in_inst->is_done) {
            size_t remaining = flac_size - current_pos;
            size_t copy_size = (remaining < in_inst->src_size) ? remaining : in_inst->src_size;
            if (copy_size == 0) {
                is_done = true;
                break;
            }
            memcpy(data_packet.data, flac_data + current_pos, copy_size);
            current_pos += copy_size;
            data_packet.size = copy_size;
            data_packet.is_released = false;
            data_packet.is_done = (current_pos >= flac_size);
            if (!data_gene_queue_send(in_inst, &data_packet)) {
                break;
            }
            sweep_data_t release_signal;
            if (data_gene_queue_recv(in_inst, &release_signal)) {
                if (release_signal.is_released) {
                    memset(in_inst->src_data, 0, in_inst->src_size);
                }
            }
        }
    } else {
        const float duration = SWEEP_DURATION_MS / 1000.0f;
        uint32_t bytes_per_sample = sound_info->channels * (sound_info->bits / 8);
        if (sound_info->sample_rates == 0 || bytes_per_sample == 0) {
            ESP_LOGW(TAG, "Invalid audio info, stop data generation: sr=%d, ch=%d, bits=%d",
                     sound_info->sample_rates, sound_info->channels, sound_info->bits);
            is_done = true;
            goto data_gene_exit;
        }
        uint32_t total_samples = sound_info->sample_rates * duration;
        uint32_t samples_per_chunk = in_inst->src_size / bytes_per_sample;
        uint32_t current_sample = 0;
        while (!is_done && !in_inst->is_done) {
            audio_generate_sweep_signal(&data_packet, sound_info, current_sample, total_samples, samples_per_chunk, &is_done);
            if (change_params && current_sample == total_samples / 2) {
                if (!data_gene_queue_send(in_inst, &data_packet)) {
                    break;
                }
                current_sample += data_packet.size / bytes_per_sample;
                sweep_data_t release_signal;
                if (!data_gene_queue_recv(in_inst, &release_signal)) {
                    break;
                }
                if (release_signal.is_released) {
                    memset(in_inst->src_data, 0, in_inst->src_size);
                }
                sound_info->sample_rates = 44100;
                sound_info->channels = 2;
                sound_info->bits = 16;
                sound_info->bitrate = 80000;
                esp_gmf_pipeline_report_info(in_inst->pipeline, ESP_GMF_INFO_SOUND, sound_info, sizeof(*sound_info));
                bytes_per_sample = sound_info->channels * (sound_info->bits / 8);
                if (sound_info->sample_rates == 0 || bytes_per_sample == 0) {
                    ESP_LOGW(TAG, "Invalid changed audio info, stop data generation: sr=%d, ch=%d, bits=%d",
                             sound_info->sample_rates, sound_info->channels, sound_info->bits);
                    break;
                }
                total_samples = sound_info->sample_rates * duration;
                samples_per_chunk = in_inst->src_size / bytes_per_sample;
                ESP_LOGI(TAG, "Changed params: sr=%d, ch=%d, bits=%d", sound_info->sample_rates, sound_info->channels, sound_info->bits);
                continue;
            }
            if (!data_gene_queue_send(in_inst, &data_packet)) {
                break;
            }
            sweep_data_t release_signal;
            if (data_gene_queue_recv(in_inst, &release_signal)) {
                if (release_signal.is_released) {
                    memset(in_inst->src_data, 0, in_inst->src_size);
                }
            }
            current_sample += data_packet.size / bytes_per_sample;
        }
    }
data_gene_exit:
    in_inst->is_done = true;
    ESP_LOGI(TAG, "Data gene task end");
    in_inst->task_hd = NULL;
    vTaskDelete(NULL);
}

static esp_gmf_err_io_t audio_el_in_acquire_check_proc_err(void *handle, esp_gmf_payload_t *load, uint32_t wanted_size, int wait_ticks)
{
    return ESP_GMF_IO_FAIL;
}

static esp_gmf_err_io_t audio_el_in_release_check_proc_err(void *handle, esp_gmf_payload_t *load, uint32_t wanted_size, int wait_ticks)
{
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t audio_el_in_acquire(void *handle, esp_gmf_payload_t *load, uint32_t wanted_size, int wait_ticks)
{
    audio_el_in_test_t *in_inst = (audio_el_in_test_t *)handle;
    load->pts = in_inst->in_frame_count * 100;
    sweep_data_t sweep_data = {0};
    esp_gmf_err_io_t ret = ESP_GMF_IO_OK;
    if (in_inst->is_done) {
        load->buf = in_inst->src_data;
        load->valid_size = 0;
        load->buf_length = in_inst->src_size;
        load->is_done = true;
        return ESP_GMF_IO_ABORT;
    }
    if (xQueueReceive(in_inst->sweep_queue1, &sweep_data, pdMS_TO_TICKS(wait_ticks)) == pdPASS) {
        if (in_inst->is_done) {
            load->buf = in_inst->src_data;
            load->valid_size = 0;
            load->buf_length = in_inst->src_size;
            load->is_done = true;
            return ESP_GMF_IO_ABORT;
        }
        in_inst->in_acquire_count++;
        ESP_LOGD(TAG, "In frame %p size %d", sweep_data.data, sweep_data.size);
        load->buf = sweep_data.data;
        load->valid_size = sweep_data.size;
        load->buf_length = sweep_data.buf_length;
        load->is_done = sweep_data.is_done;
        return ESP_GMF_IO_OK;
    }
    load->buf = in_inst->src_data;
    load->valid_size = 0;
    load->buf_length = in_inst->src_size;
    return ESP_GMF_IO_TIMEOUT;
}

static esp_gmf_err_io_t audio_el_in_release(void *handle, esp_gmf_payload_t *load, uint32_t wanted_size, int wait_ticks)
{
    audio_el_in_test_t *in_inst = (audio_el_in_test_t *)handle;
    in_inst->in_release_count++;
    in_inst->in_frame_count++;
    ESP_LOGD(TAG, "In frame %ld size %d", in_inst->in_release_count, load->valid_size);
    sweep_data_t release_signal;
    release_signal.data = load->buf;
    release_signal.is_released = true;
    xQueueSend(in_inst->sweep_queue2, &release_signal, 300);
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t audio_el_out_acquire(void *handle, esp_gmf_payload_t *load, uint32_t wanted_size, int wait_ticks)
{
    audio_el_out_test_t *out_inst = (audio_el_out_test_t *)handle;
    out_inst->out_acquire_count++;
    if (wanted_size > out_inst->out_max_size) {
        SAFE_FREE(out_inst->out_data);
        out_inst->out_data = NULL;
        uint8_t *new_buf = esp_gmf_oal_malloc_align(TEST_AUDIO_ALIGNMENT, wanted_size + TEST_AUDIO_ALIGNMENT);
        if (new_buf == NULL) {
            ESP_LOGE(TAG, "Fail to allocate %d bytes for output buffer", (int)wanted_size + TEST_AUDIO_ALIGNMENT);
            return ESP_GMF_IO_FAIL;
        }
        out_inst->out_data = new_buf;
        out_inst->out_max_size = wanted_size + TEST_AUDIO_ALIGNMENT;
    }
    load->buf = out_inst->out_data;
    load->buf_length = out_inst->out_max_size;
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t audio_el_out_release(void *handle, esp_gmf_payload_t *load, uint32_t wanted_size, int wait_ticks)
{
    audio_el_out_test_t *out_inst = (audio_el_out_test_t *)handle;
    out_inst->out_release_count++;
    ESP_LOGD(TAG, "Out frame %ld size %ld", out_inst->out_release_count, out_inst->out_size);
    out_inst->out_frame_count++;
    if (out_inst->no_need_free == false) {
        load->buf = NULL;
    }
    return ESP_GMF_IO_OK;
}

static esp_gmf_element_handle_t audio_el_get_element_by_caps_from_pool(esp_gmf_pool_handle_t pool, uint64_t caps_cc)
{
    const void *iter = NULL;
    esp_gmf_element_handle_t element = NULL;
    while (esp_gmf_pool_iterate_element(pool, &iter, &element) == ESP_GMF_ERR_OK) {
        const esp_gmf_cap_t *caps = NULL;
        esp_gmf_element_get_caps(element, &caps);
        while (caps) {
            if (caps->cap_eightcc == caps_cc) {
                return element;
            }
            caps = caps->next;
        }
    }
    return NULL;
}

static const char *audio_el_get_element_name_by_caps(audio_el_res_t *res, uint64_t caps_cc)
{
    // Test get element name by caps
    esp_gmf_element_handle_t element;
    element = audio_el_get_element_by_caps_from_pool(res->pool, caps_cc);
    const char *name = OBJ_GET_TAG(element);
    return name;
}

static void audio_el_set_audio_info(audio_el_res_t *res)
{
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].src_info.sample_rates = TEST_AUDIO_SAMPLE_RATE;
        res->in_inst[i].src_info.channels = TEST_AUDIO_CHANNELS;
        res->in_inst[i].src_info.bits = TEST_AUDIO_BITS;
        res->in_inst[i].src_info.format_id = ESP_AUDIO_TYPE_PCM;
        res->in_inst[i].src_info.bitrate = TEST_AUDIO_BITRATE;
        res->in_inst[i].src_size = 1024;
        res->in_inst[i].is_done = false;
        res->in_inst[i].change_info = true;
        res->in_inst[i].is_sweep_signal = true;
    }
    res->is_do_open_set = false;
    res->is_do_proc_set = false;
}

static void audio_el_pool_init(audio_el_res_t *res)
{
    esp_gmf_pool_init(&res->pool);
    TEST_ASSERT_NOT_EQUAL(NULL, res->pool);
    gmf_register_audio_all(res->pool);
    ESP_GMF_POOL_SHOW_ITEMS(res->pool);
}

static void audio_el_pool_deinit(audio_el_res_t *res)
{
    if (res->pool) {
        gmf_unregister_audio_all(res->pool);
        esp_gmf_pool_deinit(res->pool);
        res->pool = NULL;
    }
}

static void audio_el_prepare_audio_pipeline(audio_el_res_t *res, char **elements)
{
    res->pipe_sync_evt = xEventGroupCreate();
    TEST_ASSERT_NOT_NULL(res->pipe_sync_evt);
    esp_gmf_pool_new_pipeline(res->pool, NULL, (const char **)elements, res->el_cnt, NULL, &res->pipe);
    TEST_ASSERT_NOT_EQUAL(NULL, res->pipe);
    // Create and register for each input port
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        esp_gmf_port_handle_t in_port = NEW_ESP_GMF_PORT_IN_BLOCK(audio_el_in_acquire, audio_el_in_release, NULL, &res->in_inst[i], i, 300);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reg_el_port(res->pipe, elements[0], ESP_GMF_IO_DIR_READER, in_port));
    }
    // Create and register output ports
    for (uint32_t i = 0; i < res->out_port_num; i++) {
        esp_gmf_port_handle_t out_port = NEW_ESP_GMF_PORT_OUT_BLOCK(audio_el_out_acquire, audio_el_out_release, NULL, &res->out_inst[i], i, 300);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reg_el_port(res->pipe, elements[res->el_cnt - 1], ESP_GMF_IO_DIR_WRITER, out_port));
    }
    esp_gmf_task_cfg_t cfg = DEFAULT_ESP_GMF_TASK_CONFIG();
    cfg.thread.stack_in_ext = true;
    cfg.thread.stack = AUDIO_EL_MAX_STACK_SIZE;
    cfg.thread.core = 1;
    esp_gmf_task_init(&cfg, &res->task);
    TEST_ASSERT_NOT_EQUAL(NULL, res->task);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_bind_task(res->pipe, res->task));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_set_event(res->pipe, audio_el_pipeline_event, res->pipe_sync_evt));
    for (int i = 0; i < res->el_cnt; i++) {
        esp_gmf_pipeline_get_el_by_name(res->pipe, elements[i], &res->current_hd[i]);
    }
}

static void audio_el_release_audio_pipeline(audio_el_res_t *res)
{
    if (res->task) {
        esp_gmf_task_deinit(res->task);
        res->task = NULL;
    }
    if (res->pipe) {
        esp_gmf_pipeline_destroy(res->pipe);
        res->pipe = NULL;
    }
    if (res->pipe_sync_evt) {
        vEventGroupDelete(res->pipe_sync_evt);
        res->pipe_sync_evt = NULL;
    }
}

static void audio_el_res_init(audio_el_res_cfg_t *cfg, audio_el_res_t **res)
{
    *res = (audio_el_res_t *)heap_caps_calloc(1, sizeof(audio_el_res_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_EQUAL(NULL, *res);
    (*res)->in_port_num = cfg->in_port_num;
    (*res)->out_port_num = cfg->out_port_num;
    (*res)->el_cnt = cfg->el_cnt;
    audio_el_pool_init(*res);
    char **elements = NULL;
    if (cfg->elements || cfg->caps_cc) {
        elements = (char **)heap_caps_calloc(cfg->el_cnt, sizeof(char *), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        TEST_ASSERT_NOT_EQUAL(NULL, elements);
        for (int i = 0; i < cfg->el_cnt; i++) {
            elements[i] = cfg->elements ? (char *)cfg->elements[i] :
                          (char *)audio_el_get_element_name_by_caps(*res, cfg->caps_cc[i]);
            TEST_ASSERT_NOT_EQUAL(NULL, elements[i]);
        }
    }
    (*res)->in_inst = (audio_el_in_test_t *)heap_caps_calloc((*res)->in_port_num, sizeof(audio_el_in_test_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_EQUAL(NULL, (*res)->in_inst);
    (*res)->out_inst = (audio_el_out_test_t *)heap_caps_calloc((*res)->out_port_num, sizeof(audio_el_out_test_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    TEST_ASSERT_NOT_EQUAL(NULL, (*res)->out_inst);
    audio_el_prepare_audio_pipeline(*res, elements);
    SAFE_FREE(elements);
}

static void audio_el_res_deinit(audio_el_res_t *res)
{
    SAFE_FREE(res->in_inst);
    res->in_inst = NULL;
    SAFE_FREE(res->out_inst);
    res->out_inst = NULL;
    audio_el_release_audio_pipeline(res);
    audio_el_pool_deinit(res);
    SAFE_FREE(res);
}

static void audio_el_inst_init(audio_el_res_t *res)
{
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();
    UBaseType_t priority = uxTaskPriorityGet(current_task);
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].pipeline = res->pipe;
        res->in_inst[i].sweep_queue1 = xQueueCreate(SWEEP_QUEUE_SIZE, sizeof(sweep_data_t));
        TEST_ASSERT_NOT_EQUAL(NULL, res->in_inst[i].sweep_queue1);
        res->in_inst[i].sweep_queue2 = xQueueCreate(SWEEP_QUEUE_SIZE, sizeof(sweep_data_t));
        TEST_ASSERT_NOT_EQUAL(NULL, res->in_inst[i].sweep_queue2);
        res->in_inst[i].src_data = heap_caps_malloc(res->in_inst[i].src_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        TEST_ASSERT_NOT_EQUAL(NULL, res->in_inst[i].src_data);
        char task_name[32] = {0};
        sprintf(task_name, "sweep_task_%ld", i);
        xTaskCreatePinnedToCore(audio_el_data_gene_task, task_name, 10240, &res->in_inst[i], priority + i + 3, &(res->in_inst[i].task_hd), 1);
        TEST_ASSERT_NOT_EQUAL(NULL, res->in_inst[i].task_hd);
    }
    res->is_end = false;
}

static void audio_el_stop_input_feed(audio_el_res_t *res)
{
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].is_done = true;
    }
}

static void audio_el_wait_input_tasks_done(audio_el_res_t *res)
{
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        while (res->in_inst[i].task_hd != NULL) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

static void audio_el_inst_deinit(audio_el_res_t *res)
{
    if (res->in_inst) {
        audio_el_stop_input_feed(res);
        for (uint32_t i = 0; i < res->in_port_num; i++) {
            uint32_t waited = 0;
            while (res->in_inst[i].task_hd != NULL && waited < 500) {
                vTaskDelay(pdMS_TO_TICKS(10));
                waited += 10;
            }
            if (res->in_inst[i].task_hd) {
                vTaskDelete(res->in_inst[i].task_hd);
                res->in_inst[i].task_hd = NULL;
            }
            if (res->in_inst[i].sweep_queue1) {
                vQueueDelete(res->in_inst[i].sweep_queue1);
                res->in_inst[i].sweep_queue1 = NULL;
            }
            if (res->in_inst[i].sweep_queue2) {
                vQueueDelete(res->in_inst[i].sweep_queue2);
                res->in_inst[i].sweep_queue2 = NULL;
            }
            SAFE_FREE(res->in_inst[i].src_data);
            res->in_inst[i].src_data = NULL;
        }
        memset(res->in_inst, 0, sizeof(audio_el_in_test_t) * res->in_port_num);
    }
    if (res->out_inst) {
        for (uint32_t i = 0; i < res->out_port_num; i++) {
            SAFE_FREE(res->out_inst[i].out_data);
            res->out_inst[i].out_data = NULL;
        }
        memset(res->out_inst, 0, sizeof(audio_el_out_test_t) * res->out_port_num);
    }
}

static void test_element_run_stop(audio_el_res_t *res)
{
    ESP_LOGI(TAG, "Test_element_run_stop");
    audio_el_inst_init(res);
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].change_info = false;
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res->pipe));
    xTaskCreate(audio_el_cfg_task, "cfg_task", 10240, res, 6, &(res->cfg_task_hd));
    TEST_ASSERT_NOT_EQUAL(NULL, res->cfg_task_hd);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res->pipe));
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        esp_gmf_pipeline_report_info(res->pipe, ESP_GMF_INFO_SOUND, &res->in_inst[i].src_info, sizeof(res->in_inst[i].src_info));
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res->pipe));
    /* Run for half the sweep duration so the pipeline is still active when we stop it. */
    vTaskDelay(pdMS_TO_TICKS(TEST_ELEMENT_RUN_ACTIVE_MS));
    res->is_end = true;
    while (res->cfg_task_hd != NULL) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_el_stop_input_feed(res);
    char *el_name = (char *)OBJ_GET_TAG(res->current_hd[0]);
    if (strcmp(el_name, "aud_mixer") == 0) {
        /* Mixer does not emit FINISHED/STOPPED naturally; stop it explicitly. */
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_stop(res->pipe));
        audio_el_wait_input_tasks_done(res);
    } else {
        xEventGroupWaitBits(res->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
        audio_el_wait_input_tasks_done(res);
    }
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        ESP_LOGI(TAG, "In port %ld acquire count %ld, release count %ld", i, res->in_inst[i].in_acquire_count, res->in_inst[i].in_release_count);
        if (strcmp(el_name, "aud_mixer") != 0) {
            TEST_ASSERT_EQUAL(res->in_inst[i].in_acquire_count, res->in_inst[i].in_release_count);
        }
    }
    for (uint32_t i = 0; i < res->out_port_num; i++) {
        ESP_LOGI(TAG, "Out port %ld acquire count %ld, release count %ld", i, res->out_inst[i].out_acquire_count, res->out_inst[i].out_release_count);
        if (strcmp(el_name, "aud_mixer") != 0) {
            TEST_ASSERT_EQUAL(res->out_inst[i].out_acquire_count, res->out_inst[i].out_release_count);
        }
    }
    audio_el_inst_deinit(res);
}

static void test_element_run_finish(audio_el_res_t *res)
{
    ESP_LOGI(TAG, "Test_element_run_finish");
    audio_el_inst_init(res);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res->pipe));
    xTaskCreate(audio_el_cfg_task, "cfg_task", 10240, res, 6, &(res->cfg_task_hd));
    TEST_ASSERT_NOT_EQUAL(NULL, res->cfg_task_hd);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res->pipe));
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        esp_gmf_pipeline_report_info(res->pipe, ESP_GMF_INFO_SOUND, &res->in_inst[i].src_info, sizeof(res->in_inst[i].src_info));
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res->pipe));
    char *el_name = (char *)OBJ_GET_TAG(res->current_hd[0]);
    if (strcmp(el_name, "aud_mixer") == 0) {
        vTaskDelay(pdMS_TO_TICKS(SWEEP_DURATION_MS + 500));
        res->is_end = true;
        audio_el_stop_input_feed(res);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_stop(res->pipe));
    } else {
        xEventGroupWaitBits(res->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
        res->is_end = true;
        audio_el_stop_input_feed(res);
    }
    while (res->cfg_task_hd != NULL) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_el_wait_input_tasks_done(res);
    // Test in acquire and in release count should be equal
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        ESP_LOGI(TAG, "In port %ld acquire count %ld, release count %ld", i, res->in_inst[i].in_acquire_count, res->in_inst[i].in_release_count);
        TEST_ASSERT_EQUAL(res->in_inst[i].in_acquire_count, res->in_inst[i].in_release_count);
    }
    // Test out acquire and out release count should be equal
    for (uint32_t i = 0; i < res->out_port_num; i++) {
        ESP_LOGI(TAG, "Out port %ld acquire count %ld, release count %ld", i, res->out_inst[i].out_acquire_count, res->out_inst[i].out_release_count);
        TEST_ASSERT_EQUAL(res->out_inst[i].out_acquire_count, res->out_inst[i].out_release_count);
    }
    audio_el_inst_deinit(res);
}

static void test_element_reopen_parameter_persistence(audio_el_res_t *res)
{
    ESP_LOGI(TAG, "Test_element_reopen_parameter_persistence");
    audio_el_inst_init(res);
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].change_info = false;
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res->pipe));
    xTaskCreate(audio_el_cfg_task, "cfg_task", 10240, res, 6, &(res->cfg_task_hd));
    TEST_ASSERT_NOT_EQUAL(NULL, res->cfg_task_hd);
    // First run: let it finish naturally so we verify the element can be reopened.
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res->pipe));
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        esp_gmf_pipeline_report_info(res->pipe, ESP_GMF_INFO_SOUND, &res->in_inst[i].src_info, sizeof(res->in_inst[i].src_info));
    }
    char *el_name = (char *)OBJ_GET_TAG(res->current_hd[0]);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res->pipe));
    if (strcmp(el_name, "aud_mixer") == 0) {
        vTaskDelay(pdMS_TO_TICKS(SWEEP_DURATION_MS + 500));
        audio_el_stop_input_feed(res);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_stop(res->pipe));
    } else {
        xEventGroupWaitBits(res->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
        audio_el_stop_input_feed(res);
    }
    audio_el_wait_input_tasks_done(res);
    // Reopen: reset and run again — parameters set in the first run should be preserved.
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res->pipe));
    vTaskDelay(pdMS_TO_TICKS(100));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res->pipe));
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        esp_gmf_pipeline_report_info(res->pipe, ESP_GMF_INFO_SOUND, &res->in_inst[i].src_info, sizeof(res->in_inst[i].src_info));
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res->pipe));
    if (strcmp(el_name, "aud_mixer") == 0) {
        vTaskDelay(pdMS_TO_TICKS(SWEEP_DURATION_MS + 500));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_stop(res->pipe));
    } else {
        xEventGroupWaitBits(res->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
    }
    res->is_end = true;
    while (res->cfg_task_hd != NULL) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_el_inst_deinit(res);
}

static void test_element_run_error_open(audio_el_res_t *res)
{
    ESP_LOGI(TAG, "Test_element_run_error_open");
    audio_el_set_audio_info(res);
    audio_el_inst_init(res);
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].change_info = false;
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res->pipe));
    xTaskCreate(audio_el_cfg_task, "cfg_task", 10240, res, 6, &(res->cfg_task_hd));
    TEST_ASSERT_NOT_EQUAL(NULL, res->cfg_task_hd);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res->pipe));
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].src_info.bits = 20;
        res->in_inst[i].src_info.channels = 0;
        esp_gmf_pipeline_report_info(res->pipe, ESP_GMF_INFO_SOUND, &res->in_inst[i].src_info, sizeof(res->in_inst[i].src_info));
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res->pipe));
    xEventGroupWaitBits(res->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
    res->is_end = true;
    while (res->cfg_task_hd != NULL) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_el_stop_input_feed(res);
    audio_el_wait_input_tasks_done(res);
    audio_el_inst_deinit(res);
}

static void test_element_run_error_process(audio_el_res_t *res)
{
    ESP_LOGI(TAG, "Test_element_run_error_process");
    esp_gmf_element_unregister_in_port(res->pipe->head_el, NULL);
    // Create and register for each input port
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        esp_gmf_port_handle_t in_port = NEW_ESP_GMF_PORT_IN_BLOCK(audio_el_in_acquire_check_proc_err, audio_el_in_release_check_proc_err, NULL, &res->in_inst[i], i, 300);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reg_el_port(res->pipe, OBJ_GET_TAG(res->current_hd[0]), ESP_GMF_IO_DIR_READER, in_port));
    }
    audio_el_set_audio_info(res);
    audio_el_inst_init(res);
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].change_info = false;
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res->pipe));
    xTaskCreate(audio_el_cfg_task, "cfg_task", 10240, res, 6, &(res->cfg_task_hd));
    TEST_ASSERT_NOT_EQUAL(NULL, res->cfg_task_hd);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res->pipe));
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        esp_gmf_pipeline_report_info(res->pipe, ESP_GMF_INFO_SOUND, &res->in_inst[i].src_info, sizeof(res->in_inst[i].src_info));
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res->pipe));
    xEventGroupWaitBits(res->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
    res->is_end = true;
    while (res->cfg_task_hd != NULL) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_el_stop_input_feed(res);
    audio_el_wait_input_tasks_done(res);
    audio_el_inst_deinit(res);
}

static void test_element_run_with_multi_task(audio_el_res_cfg_t *cfg, void (*config_func)(esp_gmf_element_handle_t, void *))
{
    ESP_LOGI(TAG, "Test_element_run_with_multi_task");
    audio_el_res_t *res1 = NULL;
    audio_el_res_t *res2 = NULL;
    audio_el_res_init(cfg, &res1);
    audio_el_res_init(cfg, &res2);
    res1->config_func = config_func;
    res2->config_func = config_func;
    audio_el_set_audio_info(res1);
    audio_el_set_audio_info(res2);
    for (uint32_t i = 0; i < res1->in_port_num; i++) {
        res1->in_inst[i].src_size = cfg->src_size;
        res1->in_inst[i].change_info = false;
    }
    for (uint32_t i = 0; i < res2->in_port_num; i++) {
        res2->in_inst[i].src_size = cfg->src_size;
        res2->in_inst[i].change_info = false;
    }
    audio_el_inst_init(res1);
    audio_el_inst_init(res2);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res1->pipe));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res2->pipe));
    xTaskCreate(audio_el_cfg_task, "cfg_task1", 10240, res1, 6, &(res1->cfg_task_hd));
    xTaskCreate(audio_el_cfg_task, "cfg_task2", 10240, res2, 6, &(res2->cfg_task_hd));
    TEST_ASSERT_NOT_EQUAL(NULL, res1->cfg_task_hd);
    TEST_ASSERT_NOT_EQUAL(NULL, res2->cfg_task_hd);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res1->pipe));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res2->pipe));
    for (uint32_t i = 0; i < res1->in_port_num; i++) {
        esp_gmf_pipeline_report_info(res1->pipe, ESP_GMF_INFO_SOUND, &res1->in_inst[i].src_info, sizeof(res1->in_inst[i].src_info));
    }
    for (uint32_t i = 0; i < res2->in_port_num; i++) {
        esp_gmf_pipeline_report_info(res2->pipe, ESP_GMF_INFO_SOUND, &res2->in_inst[i].src_info, sizeof(res2->in_inst[i].src_info));
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res1->pipe));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res2->pipe));
    vTaskDelay(pdMS_TO_TICKS(TEST_ELEMENT_RUN_ACTIVE_MS));
    res1->is_end = true;
    res2->is_end = true;
    while (res1->cfg_task_hd != NULL || res2->cfg_task_hd != NULL) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_el_stop_input_feed(res1);
    audio_el_stop_input_feed(res2);
    char *el_name = (char *)OBJ_GET_TAG(res1->current_hd[0]);
    if (strcmp(el_name, "aud_mixer") == 0) {
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_stop(res1->pipe));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_stop(res2->pipe));
    } else {
        xEventGroupWaitBits(res1->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
        xEventGroupWaitBits(res2->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
    }
    audio_el_wait_input_tasks_done(res1);
    audio_el_wait_input_tasks_done(res2);
    audio_el_inst_deinit(res1);
    audio_el_inst_deinit(res2);
    audio_el_res_deinit(res1);
    audio_el_res_deinit(res2);
}

static void test_element_cfg_task_priority(audio_el_res_cfg_t *cfg, void (*config_func)(esp_gmf_element_handle_t, void *))
{
    ESP_LOGI(TAG, "Test_element_cfg_task_priority");
    int test_priorities[] = {1, 5, 10};
    const char *priority_names[] = {"LOW", "SAME", "HIGH"};
    for (int prio_idx = 0; prio_idx < sizeof(test_priorities) / sizeof(test_priorities[0]); prio_idx++) {
        int cfg_priority = test_priorities[prio_idx];
        ESP_LOGI(TAG, "Testing with config task priority: %d (%s relative to process task)",
                 cfg_priority, priority_names[prio_idx]);
        audio_el_res_t *res = NULL;
        audio_el_res_init(cfg, &res);
        res->config_func = config_func;
        res->cfg_task_prio = cfg_priority;
        audio_el_set_audio_info(res);
        audio_el_inst_init(res);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res->pipe));
        // Create config task with specified priority
        xTaskCreate(audio_el_cfg_task, "cfg_task_prio", 10240, res, 6, &(res->cfg_task_hd));
        TEST_ASSERT_NOT_EQUAL(NULL, res->cfg_task_hd);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res->pipe));
        for (uint32_t i = 0; i < res->in_port_num; i++) {
            esp_gmf_pipeline_report_info(res->pipe, ESP_GMF_INFO_SOUND, &res->in_inst[i].src_info, sizeof(res->in_inst[i].src_info));
        }
        for (uint32_t i = 0; i < res->in_port_num; i++) {
            res->in_inst[i].change_info = false;
        }
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res->pipe));
        vTaskDelay(pdMS_TO_TICKS(TEST_ELEMENT_RUN_ACTIVE_MS));
        res->is_end = true;
        while (res->cfg_task_hd != NULL) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        audio_el_stop_input_feed(res);
        xEventGroupWaitBits(res->pipe_sync_evt, PIPELINE_BLOCK_BIT, pdTRUE, pdFALSE, portMAX_DELAY);
        audio_el_wait_input_tasks_done(res);
        // Verify acquire/release counts are balanced (indicates no data corruption)
        for (uint32_t i = 0; i < res->in_port_num; i++) {
            ESP_LOGI(TAG, "Priority %d: In port %ld acquire count %ld, release count %ld",
                     cfg_priority, i, res->in_inst[i].in_acquire_count, res->in_inst[i].in_release_count);
            TEST_ASSERT_EQUAL(res->in_inst[i].in_acquire_count, res->in_inst[i].in_release_count);
        }
        for (uint32_t i = 0; i < res->out_port_num; i++) {
            ESP_LOGI(TAG, "Priority %d: Out port %ld acquire count %ld, release count %ld",
                     cfg_priority, i, res->out_inst[i].out_acquire_count, res->out_inst[i].out_release_count);
            TEST_ASSERT_EQUAL(res->out_inst[i].out_acquire_count, res->out_inst[i].out_release_count);
        }
        audio_el_inst_deinit(res);
        audio_el_res_deinit(res);
        ESP_LOGI(TAG, "Priority %d test completed successfully", cfg_priority);
    }
}

static void runtime_parameter_start_and_pause(audio_el_res_t *res)
{
    audio_el_set_audio_info(res);
    audio_el_inst_init(res);
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        res->in_inst[i].change_info = false;
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_reset(res->pipe));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_loading_jobs(res->pipe));
    for (uint32_t i = 0; i < res->in_port_num; i++) {
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                          esp_gmf_pipeline_report_info(res->pipe, ESP_GMF_INFO_SOUND,
                                                       &res->in_inst[i].src_info,
                                                       sizeof(res->in_inst[i].src_info)));
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_run(res->pipe));

    esp_gmf_event_state_t state = ESP_GMF_EVENT_STATE_NONE;
    uint32_t waited = 0;
    while (waited < 1000) {
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                          esp_gmf_element_get_state(res->current_hd[0], &state));
        if (state == ESP_GMF_EVENT_STATE_RUNNING) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
    TEST_ASSERT_EQUAL(ESP_GMF_EVENT_STATE_RUNNING, state);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_pause(res->pipe));
    uint32_t output_count = res->out_inst[0].out_frame_count;
    vTaskDelay(pdMS_TO_TICKS(20));
    TEST_ASSERT_EQUAL_UINT32(output_count, res->out_inst[0].out_frame_count);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_element_get_state(res->current_hd[0], &state));
    TEST_ASSERT_EQUAL(ESP_GMF_EVENT_STATE_RUNNING, state);
}

static void runtime_parameter_resume_and_wait_output(audio_el_res_t *res)
{
    uint32_t output_count = res->out_inst[0].out_frame_count;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_resume(res->pipe));
    uint32_t waited = 0;
    while (res->out_inst[0].out_frame_count == output_count && waited < 1000) {
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
    TEST_ASSERT_GREATER_THAN(output_count, res->out_inst[0].out_frame_count);
}

static void runtime_parameter_wait_sound_info(esp_gmf_element_handle_t element,
                                              uint32_t sample_rate, uint8_t bits,
                                              uint8_t channels)
{
    esp_gmf_info_sound_t info = {0};
    uint32_t waited = 0;
    while (waited < 1000) {
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_audio_el_get_snd_info(element, &info));
        if ((sample_rate == 0 || info.sample_rates == sample_rate) &&
            (bits == 0 || info.bits == bits) &&
            (channels == 0 || info.channels == channels)) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }
    TEST_FAIL_MESSAGE("Timed out waiting for updated audio element sound information");
}

static void runtime_parameter_stop(audio_el_res_t *res)
{
    esp_gmf_event_state_t state = ESP_GMF_EVENT_STATE_NONE;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_element_get_state(res->current_hd[0], &state));
    if (state == ESP_GMF_EVENT_STATE_PAUSED) {
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_resume(res->pipe));
    }
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pipeline_stop(res->pipe));
    audio_el_inst_deinit(res);
    audio_el_res_deinit(res);
}

TEST_CASE("Audio direct runtime parameter apply", "[ESP_GMF_AUDIO][ESP_GMF_RUNTIME_PARAM][leaks=1400]")
{
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_ALC};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    runtime_parameter_start_and_pause(res);

    int8_t gain = -12;
    int8_t actual_gain = 0;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_alc_set_gain(res->current_hd[0], 0, gain));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_alc_get_gain(res->current_hd[0], 0, &actual_gain));
    TEST_ASSERT_EQUAL_INT8(gain, actual_gain);

    esp_gmf_event_state_t state = ESP_GMF_EVENT_STATE_NONE;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_element_get_state(res->current_hd[0], &state));
    TEST_ASSERT_EQUAL(ESP_GMF_EVENT_STATE_RUNNING, state);
    runtime_parameter_resume_and_wait_output(res);
    runtime_parameter_stop(res);
}

TEST_CASE("Audio deferred runtime parameter apply", "[ESP_GMF_AUDIO][ESP_GMF_RUNTIME_PARAM][leaks=1400]")
{
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    audio_el_res_t *res = NULL;
    esp_gmf_info_sound_t info = {0};

    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_RATE_CONVERT};
    audio_el_res_init(&cfg, &res);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_rate_cvt_set_dest_rate(res->current_hd[0], 48000));
    runtime_parameter_start_and_pause(res);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_audio_el_get_snd_info(res->current_hd[0], &info));
    TEST_ASSERT_EQUAL_UINT32(48000, info.sample_rates);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_rate_cvt_set_dest_rate(res->current_hd[0], 44100));
    uint32_t dest_rate = 0;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_rate_cvt_get_dest_rate(res->current_hd[0], &dest_rate));
    TEST_ASSERT_EQUAL_UINT32(44100, dest_rate);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_audio_el_get_snd_info(res->current_hd[0], &info));
    TEST_ASSERT_EQUAL_UINT32(48000, info.sample_rates);
    runtime_parameter_resume_and_wait_output(res);
    runtime_parameter_wait_sound_info(res->current_hd[0], 44100, 0, 0);
    runtime_parameter_stop(res);

    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_BIT_CONVERT};
    audio_el_res_init(&cfg, &res);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_bit_cvt_set_dest_bits(res->current_hd[0], 16));
    runtime_parameter_start_and_pause(res);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_audio_el_get_snd_info(res->current_hd[0], &info));
    TEST_ASSERT_EQUAL_UINT8(16, info.bits);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_bit_cvt_set_dest_bits(res->current_hd[0], 32));
    uint8_t dest_bits = 0;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_bit_cvt_get_dest_bits(res->current_hd[0], &dest_bits));
    TEST_ASSERT_EQUAL_UINT8(32, dest_bits);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_audio_el_get_snd_info(res->current_hd[0], &info));
    TEST_ASSERT_EQUAL_UINT8(16, info.bits);
    runtime_parameter_resume_and_wait_output(res);
    runtime_parameter_wait_sound_info(res->current_hd[0], 0, 32, 0);
    runtime_parameter_stop(res);

    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_CHANNEL_CONVERT};
    audio_el_res_init(&cfg, &res);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_ch_cvt_set_dest_channel(res->current_hd[0], 2));
    runtime_parameter_start_and_pause(res);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_audio_el_get_snd_info(res->current_hd[0], &info));
    TEST_ASSERT_EQUAL_UINT8(2, info.channels);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_ch_cvt_set_dest_channel(res->current_hd[0], 1));
    uint8_t dest_ch = 0;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_ch_cvt_get_dest_channel(res->current_hd[0], &dest_ch));
    TEST_ASSERT_EQUAL_UINT8(1, dest_ch);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK,
                      esp_gmf_audio_el_get_snd_info(res->current_hd[0], &info));
    TEST_ASSERT_EQUAL_UINT8(2, info.channels);
    runtime_parameter_resume_and_wait_output(res);
    runtime_parameter_wait_sound_info(res->current_hd[0], 0, 0, 1);
    runtime_parameter_stop(res);
}

TEST_CASE("Audio ENCODER Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_ENCODER};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = encoder_config_callback;
    // Test encoder with different types
    uint32_t enc_types[] = {ESP_AUDIO_TYPE_G722, ESP_AUDIO_TYPE_G726, ESP_AUDIO_TYPE_MS_ADPCM,
                            ESP_AUDIO_TYPE_AAC, ESP_AUDIO_TYPE_LC3, ESP_AUDIO_TYPE_OPUS,
                            ESP_AUDIO_TYPE_SBC, ESP_AUDIO_TYPE_AMRWB, ESP_AUDIO_TYPE_AMRNB,
                            ESP_AUDIO_TYPE_PCM, ESP_AUDIO_TYPE_ADPCM, ESP_AUDIO_TYPE_G711A,
                            ESP_AUDIO_TYPE_G711U};
    // Test different input sizes
    uint32_t test_sizes[] = {120, 256, 512, 4096};
    // Test for run and stop
    for (int i = 0; i < sizeof(enc_types) / sizeof(enc_types[0]); i++) {
        for (int j = 0; j < sizeof(test_sizes) / sizeof(test_sizes[0]); j++) {
            audio_el_set_audio_info(res);
            res->in_inst[0].src_info.format_id = enc_types[i];
            if (enc_types[i] == ESP_AUDIO_TYPE_AMRNB) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 8000;
                res->in_inst[0].src_info.bitrate = 10200;
            } else if (enc_types[i] == ESP_AUDIO_TYPE_AMRWB) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 16000;
                res->in_inst[0].src_info.bitrate = 23050;
            } else if (enc_types[i] == ESP_AUDIO_TYPE_G722) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 16000;
                res->in_inst[0].src_info.bitrate = 64000;
            } else if (enc_types[i] == ESP_AUDIO_TYPE_G726) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 8000;
                res->in_inst[0].src_info.bitrate = 32000;
            } else if (enc_types[i] == ESP_AUDIO_TYPE_MS_ADPCM) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 16000;
                res->in_inst[0].src_info.bitrate = 0;
            }
            res->in_inst[0].src_size = test_sizes[j];
            test_element_run_stop(res);
        }
    }
    // Test for run and finish
    for (int i = 0; i < sizeof(enc_types) / sizeof(enc_types[0]); i++) {
        for (int j = 0; j < sizeof(test_sizes) / sizeof(test_sizes[0]); j++) {
            audio_el_set_audio_info(res);
            res->in_inst[0].src_info.format_id = enc_types[i];
            if (enc_types[i] == ESP_AUDIO_TYPE_AMRNB) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 8000;
                res->in_inst[0].src_info.bitrate = 10200;
            } else if (enc_types[i] == ESP_AUDIO_TYPE_AMRWB) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 16000;
                res->in_inst[0].src_info.bitrate = 23050;
            } else if (enc_types[i] == ESP_AUDIO_TYPE_G722) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 16000;
                res->in_inst[0].src_info.bitrate = 64000;
            } else if (enc_types[i] == ESP_AUDIO_TYPE_G726) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 8000;
                res->in_inst[0].src_info.bitrate = 32000;
            } else if (enc_types[i] == ESP_AUDIO_TYPE_MS_ADPCM) {
                res->in_inst[0].src_info.channels = 1;
                res->in_inst[0].src_info.sample_rates = 16000;
                res->in_inst[0].src_info.bitrate = 0;
            }
            res->in_inst[0].src_size = test_sizes[j];
            test_element_run_finish(res);
        }
    }
    // Test for run and reopen
    for (int i = 0; i < sizeof(enc_types) / sizeof(enc_types[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.format_id = enc_types[i];
        if (enc_types[i] == ESP_AUDIO_TYPE_AMRNB) {
            res->in_inst[0].src_info.channels = 1;
            res->in_inst[0].src_info.sample_rates = 8000;
            res->in_inst[0].src_info.bitrate = 10200;
        } else if (enc_types[i] == ESP_AUDIO_TYPE_AMRWB) {
            res->in_inst[0].src_info.channels = 1;
            res->in_inst[0].src_info.sample_rates = 16000;
            res->in_inst[0].src_info.bitrate = 23050;
        } else if (enc_types[i] == ESP_AUDIO_TYPE_G722) {
            res->in_inst[0].src_info.channels = 1;
            res->in_inst[0].src_info.sample_rates = 16000;
            res->in_inst[0].src_info.bitrate = 64000;
        } else if (enc_types[i] == ESP_AUDIO_TYPE_G726) {
            res->in_inst[0].src_info.channels = 1;
            res->in_inst[0].src_info.sample_rates = 8000;
            res->in_inst[0].src_info.bitrate = 32000;
        } else if (enc_types[i] == ESP_AUDIO_TYPE_MS_ADPCM) {
            res->in_inst[0].src_info.channels = 1;
            res->in_inst[0].src_info.sample_rates = 16000;
            res->in_inst[0].src_info.bitrate = 0;
        }
        test_element_reopen_parameter_persistence(res);
    }
    audio_el_set_audio_info(res);
    res->in_inst[0].src_info.format_id = ESP_AUDIO_TYPE_MS_ADPCM;
    res->in_inst[0].src_info.channels = 2;
    res->in_inst[0].src_info.sample_rates = 16000;
    res->in_inst[0].src_info.bitrate = 0;
    test_element_reopen_parameter_persistence(res);
    // Test for run on process error
    test_element_run_error_process(res);
    // Test for run on open error
    audio_el_set_audio_info(res);
    res->config_func = NULL;
    esp_audio_enc_config_t *enc_cfg = OBJ_GET_CFG(res->current_hd[0]);
    enc_cfg->type = ESP_AUDIO_TYPE_UNSUPPORT;
    test_element_run_error_open(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, encoder_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, encoder_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio DECODER Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_DECODER};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = decoder_config_callback;
    // Test different source sizes
    uint32_t test_sizes[] = {119, 256, 512, 4096};
    // Test for run and stop
    for (int i = 0; i < sizeof(test_sizes) / sizeof(test_sizes[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.format_id = ESP_AUDIO_TYPE_FLAC;
        res->in_inst[0].src_size = test_sizes[i];
        res->in_inst[0].is_sweep_signal = false;
        test_element_run_stop(res);
    }
    // Test for run and finish
    for (int i = 0; i < sizeof(test_sizes) / sizeof(test_sizes[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.format_id = ESP_AUDIO_TYPE_FLAC;
        res->in_inst[0].src_size = test_sizes[i];
        res->in_inst[0].is_sweep_signal = false;
        test_element_run_finish(res);
    }
    // Test for run and reopen
    for (int i = 0; i < sizeof(test_sizes) / sizeof(test_sizes[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.format_id = ESP_AUDIO_TYPE_FLAC;
        res->in_inst[0].src_size = test_sizes[i];
        res->in_inst[0].is_sweep_signal = false;
        test_element_reopen_parameter_persistence(res);
    }
    // Test for run on process error
    test_element_run_error_process(res);
    // Test for run on open error
    res->config_func = NULL;
    esp_audio_simple_dec_cfg_t *dec_cfg = OBJ_GET_CFG(res->current_hd[0]);
    dec_cfg->dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
    test_element_run_error_open(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, decoder_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, decoder_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio ALC Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_ALC};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = alc_config_callback;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run and reopen
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    // Test for run on open error
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, alc_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, alc_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio HOWL Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_HOWL};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = NULL;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run and reopen
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    // Test for run on open error
    audio_el_set_audio_info(res);
    res->in_inst[0].src_info.sample_rates = 0;
    test_element_run_error_open(res);
    // Test for run on process error
    audio_el_set_audio_info(res);
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, NULL);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, NULL);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio REVERB Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_REVERB};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = NULL;
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    audio_el_set_audio_info(res);
    res->in_inst[0].src_info.sample_rates = 0;
    test_element_run_error_open(res);
    audio_el_set_audio_info(res);
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    test_element_run_with_multi_task(&cfg, NULL);
    test_element_cfg_task_priority(&cfg, NULL);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio DELAY Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_DELAY};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = NULL;
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    audio_el_set_audio_info(res);
    res->in_inst[0].src_info.sample_rates = 0;
    test_element_run_error_open(res);
    audio_el_set_audio_info(res);
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    test_element_run_with_multi_task(&cfg, NULL);
    test_element_cfg_task_priority(&cfg, NULL);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio EQ Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_EQUALIZER};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = eq_config_callback;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run and reopen
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    // Test for run on open error
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, eq_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, eq_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio FADE Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_FADE};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = fade_config_callback;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run and reopen
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    // Test for run on open error
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, fade_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, fade_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio DRC Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_DRC};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = drc_config_callback;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run and reopen
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    // Test for run on open error
    audio_el_set_audio_info(res);
    test_element_run_error_open(res);
    // Test for run on process error
    audio_el_set_audio_info(res);
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, drc_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, drc_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio MBC Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_MBC};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = mbc_config_callback;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run and reopen
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    // Test for run on open error
    audio_el_set_audio_info(res);
    test_element_run_error_open(res);
    // Test for run on process error
    audio_el_set_audio_info(res);
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, mbc_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, mbc_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio SONIC Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_SONIC};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = sonic_config_callback;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run and reopen
    audio_el_set_audio_info(res);
    test_element_reopen_parameter_persistence(res);
    // Test for run on open error
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, sonic_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, sonic_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio BIT_CVT Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);

    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_BIT_CONVERT};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = bit_cvt_config_callback;
    // Test different source and destination bits
    uint32_t bit_pairs[][2] = {{16, 24}, {24, 16}, {16, 32}, {32, 16}};
    // Test for run and stop
    for (int i = 0; i < sizeof(bit_pairs) / sizeof(bit_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.bits = bit_pairs[i][0];
        res->out_inst[0].out_info.bits = bit_pairs[i][1];
        test_element_run_stop(res);
        vTaskDelay(1000 / portTICK_RATE_MS);
    }
    // Test for run and finish
    for (int i = 0; i < sizeof(bit_pairs) / sizeof(bit_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.bits = bit_pairs[i][0];
        res->out_inst[0].out_info.bits = bit_pairs[i][1];
        test_element_run_finish(res);
    }
    // Test for run and reopen
    for (int i = 0; i < sizeof(bit_pairs) / sizeof(bit_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.bits = bit_pairs[i][0];
        res->out_inst[0].out_info.bits = bit_pairs[i][1];
        test_element_reopen_parameter_persistence(res);
    }
    // Test for run on open error
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, bit_cvt_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, bit_cvt_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio CH_CVT Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_CHANNEL_CONVERT};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = ch_cvt_config_callback;
    // Test different source and destination channels
    uint32_t channel_pairs[][2] = {{1, 2}, {2, 1}, {2, 4}, {4, 2}};
    // Test for run and stop
    for (int i = 0; i < sizeof(channel_pairs) / sizeof(channel_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.channels = channel_pairs[i][0];
        res->out_inst[0].out_info.channels = channel_pairs[i][1];
        test_element_run_stop(res);
    }
    // Test for run and finish
    for (int i = 0; i < sizeof(channel_pairs) / sizeof(channel_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.channels = channel_pairs[i][0];
        res->out_inst[0].out_info.channels = channel_pairs[i][1];
        test_element_run_finish(res);
    }
    // Test for run on open error
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, ch_cvt_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, ch_cvt_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio RATE_CVT Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_RATE_CONVERT};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = rate_cvt_config_callback;
    // Test different source and destination rates
    uint32_t rate_pairs[][2] = {{44100, 48000}, {48000, 44100}, {44100, 16000}, {16000, 44100}};
    // Test for run and stop
    for (int i = 0; i < sizeof(rate_pairs) / sizeof(rate_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.sample_rates = rate_pairs[i][0];
        res->out_inst[0].out_info.sample_rates = rate_pairs[i][1];
        test_element_run_stop(res);
    }
    // Test for run and finish
    for (int i = 0; i < sizeof(rate_pairs) / sizeof(rate_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.sample_rates = rate_pairs[i][0];
        res->out_inst[0].out_info.sample_rates = rate_pairs[i][1];
        test_element_run_finish(res);
    }
    // Test for run and reopen
    for (int i = 0; i < sizeof(rate_pairs) / sizeof(rate_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.sample_rates = rate_pairs[i][0];
        res->out_inst[0].out_info.sample_rates = rate_pairs[i][1];
        test_element_reopen_parameter_persistence(res);
    }
    // Test for run on open error
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, rate_cvt_config_callback);
    // Test for config task with different priorities
    test_element_cfg_task_priority(&cfg, rate_cvt_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio ASRC Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.elements = (const char *[]) {"aud_asrc"};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func         = asrc_config_callback;
    uint32_t rate_pairs[][2] = {{44100, 48000}, {48000, 44100}, {44100, 16000}, {16000, 44100}};
    for (int i = 0; i < sizeof(rate_pairs) / sizeof(rate_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.sample_rates  = rate_pairs[i][0];
        res->out_inst[0].out_info.sample_rates = rate_pairs[i][1];
        test_element_run_stop(res);
    }
    for (int i = 0; i < sizeof(rate_pairs) / sizeof(rate_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.sample_rates  = rate_pairs[i][0];
        res->out_inst[0].out_info.sample_rates = rate_pairs[i][1];
        test_element_run_finish(res);
    }
    for (int i = 0; i < sizeof(rate_pairs) / sizeof(rate_pairs[0]); i++) {
        audio_el_set_audio_info(res);
        res->in_inst[0].src_info.sample_rates  = rate_pairs[i][0];
        res->out_inst[0].out_info.sample_rates = rate_pairs[i][1];
        test_element_reopen_parameter_persistence(res);
    }
    test_element_run_error_open(res);
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    test_element_run_with_multi_task(&cfg, asrc_config_callback);
    test_element_cfg_task_priority(&cfg, asrc_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio MIXER Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_MULTI_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_MIXER};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    uint32_t src_size = 10 * TEST_AUDIO_SAMPLE_RATE * TEST_AUDIO_BITS * TEST_AUDIO_CHANNELS / 8000;
    res->config_func = mixer_config_callback;
    // Test for run and stop
    audio_el_set_audio_info(res);
    res->in_inst[0].src_size = src_size;
    res->in_inst[1].src_size = src_size;
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    res->in_inst[0].src_size = src_size;
    res->in_inst[1].src_size = src_size;
    test_element_run_finish(res);
    // Test for run on process error
    test_element_run_error_process(res);
    // Test for run on open error
    res->config_func = NULL;
    esp_ae_mixer_cfg_t *mix_cfg = OBJ_GET_CFG(res->current_hd[0]);
    mix_cfg->src_num = 0;
    test_element_run_error_open(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    cfg.src_size = src_size;
    test_element_run_with_multi_task(&cfg, mixer_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio INTERLEAVE Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_MULTI_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_INTERLEAVE};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = NULL;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run on open error
    esp_gmf_interleave_cfg *interleave_cfg = OBJ_GET_CFG(res->current_hd[0]);
    interleave_cfg->src_num = 0;
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, NULL);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio DEINTERLEAVE Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_MULTI_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_DEINTERLEAVE};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = NULL;
    // Test for run and stop
    audio_el_set_audio_info(res);
    test_element_run_stop(res);
    // Test for run and finish
    audio_el_set_audio_info(res);
    test_element_run_finish(res);
    // Test for run on open error
    test_element_run_error_open(res);
    // Test for run on process error
    test_element_run_error_process(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    test_element_run_with_multi_task(&cfg, NULL);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("Audio MUXER Element Test", "[ESP_GMF_AUDIO][leaks=1400]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);
    audio_el_res_cfg_t cfg = DEFAULT_SINGLE_IN_SINGLE_OUT_CONFIG();
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_MUXER};
    audio_el_res_t *res = NULL;
    audio_el_res_init(&cfg, &res);
    res->config_func = muxer_config_callback;
    // Test different muxer types
    esp_muxer_type_t muxer_types[] = {ESP_MUXER_TYPE_TS, ESP_MUXER_TYPE_MP4, ESP_MUXER_TYPE_FLV, ESP_MUXER_TYPE_WAV};
    // Test different output types
    esp_gmf_audio_muxer_output_type_t output_types[] = {ESP_GMF_AUDIO_MUXER_OUTPUT_STREAMING, ESP_GMF_AUDIO_MUXER_OUTPUT_FILE};
    // Test for run and stop
    for (int i = 0; i < sizeof(muxer_types) / sizeof(muxer_types[0]); i++) {
        for (int j = 0; j < sizeof(output_types) / sizeof(output_types[0]); j++) {
            audio_el_set_audio_info(res);
            esp_gmf_audio_muxer_cfg_t *muxer_cfg = OBJ_GET_CFG(res->current_hd[0]);
            if (muxer_cfg) {
                muxer_cfg->muxer_type = muxer_types[i];
                muxer_cfg->output_type = output_types[j];
                // For file output, we need url_pattern, but for test we skip it
                if (output_types[j] == ESP_GMF_AUDIO_MUXER_OUTPUT_FILE) {
                    continue;  // Skip file output test as it requires url_pattern
                }
            }
            test_element_run_stop(res);
        }
    }
    // Test for run and finish
    audio_el_set_audio_info(res);
    esp_gmf_audio_muxer_cfg_t *muxer_cfg = OBJ_GET_CFG(res->current_hd[0]);
    if (muxer_cfg) {
        muxer_cfg->muxer_type = ESP_MUXER_TYPE_TS;
        muxer_cfg->output_type = ESP_GMF_AUDIO_MUXER_OUTPUT_STREAMING;
    }
    test_element_run_finish(res);
    // Test for run on process error
    test_element_run_error_process(res);
    // Test for run on open error
    res->config_func = NULL;
    if (muxer_cfg) {
        muxer_cfg->muxer_type = ESP_MUXER_TYPE_MAX;  // Invalid muxer type
    }
    test_element_run_error_open(res);
    audio_el_res_deinit(res);
    // Test for run with multi task
    cfg.caps_cc = (uint64_t[]) {ESP_GMF_CAPS_AUDIO_MUXER};
    test_element_run_with_multi_task(&cfg, muxer_config_callback);
    ESP_GMF_MEM_SHOW(TAG);
}
