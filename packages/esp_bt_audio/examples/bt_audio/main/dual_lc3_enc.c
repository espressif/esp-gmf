/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_audio_enc.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_gmf_cache.h"
#include "esp_gmf_element.h"
#include "esp_gmf_io.h"
#include "esp_gmf_io_bt.h"
#include "esp_lc3_enc.h"

#include "dual_lc3_enc.h"

#define DUAL_LC3_ENC_CHANNEL_NUM     2
#define DUAL_LC3_ENC_INIT_DATA_SIZE  4096
#define DUAL_LC3_ENC_INIT_SDU_SIZE   512
#define DUAL_LC3_ENC_OUT_WAIT_MS     5000
#define DUAL_LC3_ENC_IDLE_WAIT_MS    10

/**
 * @brief  Dual LC3 encoder element context
 */
typedef struct {
    esp_gmf_element_t       parent;                                    /*!< Base GMF element */
    SemaphoreHandle_t       lock;                                      /*!< Element state lock */
    esp_gmf_io_handle_t     io[DUAL_LC3_ENC_CHANNEL_NUM];              /*!< Bluetooth output IO handles */
    esp_gmf_port_handle_t   port[DUAL_LC3_ENC_CHANNEL_NUM];            /*!< LC3 output ports */
    esp_lc3_enc_config_t    cfg[DUAL_LC3_ENC_CHANNEL_NUM];             /*!< Per-channel LC3 configurations */
    bool                    cfg_valid[DUAL_LC3_ENC_CHANNEL_NUM];       /*!< Per-channel configuration states */
    bool                    channel_active[DUAL_LC3_ENC_CHANNEL_NUM];  /*!< Per-channel output states */
    esp_audio_enc_handle_t  enc[DUAL_LC3_ENC_CHANNEL_NUM];             /*!< LC3 encoder handles */
    esp_gmf_cache_t        *cache;                                     /*!< Stereo PCM input cache */
    esp_gmf_payload_t      *origin_in_load;                            /*!< Input payload held by the cache */
    uint8_t                *channel_pcm[DUAL_LC3_ENC_CHANNEL_NUM];     /*!< Per-channel PCM buffers */
    uint8_t                 encoded[DUAL_LC3_ENC_CHANNEL_NUM]
                    [DUAL_LC3_ENC_INIT_SDU_SIZE];  /*!< Per-channel encoded buffers */
    uint32_t  mono_input_size;                     /*!< Mono encoder input frame size */
    uint32_t  output_size;                         /*!< Maximum encoded frame size */
    bool      stereo;                              /*!< Whether both channels are configured */
    bool      reconfig_pending;                    /*!< Whether reconfiguration is pending */
} dual_lc3_enc_t;

static const char *TAG = "DUAL_LC3_ENC";

static void dual_lc3_enc_close_codecs_locked(dual_lc3_enc_t *ctx)
{
    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        if (ctx->enc[i]) {
            esp_audio_enc_close(ctx->enc[i]);
            ctx->enc[i] = NULL;
        }
    }
    if (ctx->origin_in_load && ESP_GMF_ELEMENT_GET(ctx)->in) {
        esp_gmf_port_release_in(ESP_GMF_ELEMENT_GET(ctx)->in, ctx->origin_in_load, 0);
        ctx->origin_in_load = NULL;
    }
    if (ctx->cache) {
        esp_gmf_cache_delete(ctx->cache);
        ctx->cache = NULL;
    }
}

static esp_err_t dual_lc3_enc_open_encoder_locked(dual_lc3_enc_t *ctx, size_t channel)
{
    if (ctx->enc[channel]) {
        esp_audio_enc_close(ctx->enc[channel]);
        ctx->enc[channel] = NULL;
    }

    esp_audio_enc_config_t audio_cfg = {
        .type = ESP_AUDIO_TYPE_LC3,
        .cfg = &ctx->cfg[channel],
        .cfg_sz = sizeof(ctx->cfg[channel]),
    };
    esp_audio_err_t ret = esp_audio_enc_open(&audio_cfg, &ctx->enc[channel]);
    if (ret != ESP_OK || ctx->enc[channel] == NULL) {
        ctx->enc[channel] = NULL;
        ESP_LOGE(TAG, "Open LC3 encoder %u failed: %d", (unsigned)channel, ret);
        return ESP_FAIL;
    }

    int in_size = 0;
    int out_size = 0;
    ret = esp_audio_enc_get_frame_size(ctx->enc[channel], &in_size, &out_size);
    if (ret != ESP_OK || in_size <= 0 || out_size <= 0 ||
        (uint32_t)out_size > DUAL_LC3_ENC_INIT_SDU_SIZE) {
        ESP_LOGE(TAG, "LC3 encoder %u frame size %d/%d invalid",
                 (unsigned)channel, in_size, out_size);
        esp_audio_enc_close(ctx->enc[channel]);
        ctx->enc[channel] = NULL;
        return ESP_FAIL;
    }
    if (ctx->mono_input_size == 0) {
        ctx->mono_input_size = (uint32_t)in_size;
    } else if (ctx->mono_input_size != (uint32_t)in_size) {
        ESP_LOGE(TAG, "LC3 encoder %u frame size %d/%d does not match the other channel",
                 (unsigned)channel, in_size, out_size);
        esp_audio_enc_close(ctx->enc[channel]);
        ctx->enc[channel] = NULL;
        return ESP_ERR_INVALID_STATE;
    }
    /* A live cache may not grow output_size. */
    if (ctx->cache && (uint32_t)out_size > ctx->output_size) {
        ESP_LOGE(TAG, "LC3 encoder %u output %d exceeds %lu",
                 (unsigned)channel, out_size, (unsigned long)ctx->output_size);
        esp_audio_enc_close(ctx->enc[channel]);
        ctx->enc[channel] = NULL;
        return ESP_ERR_INVALID_STATE;
    }
    if ((uint32_t)out_size > ctx->output_size) {
        ctx->output_size = (uint32_t)out_size;
    }
    return ESP_OK;
}

static esp_err_t dual_lc3_enc_apply_locked(dual_lc3_enc_t *ctx, bool *idle)
{
    size_t configured_num = 0;

    ESP_RETURN_ON_FALSE(idle, ESP_ERR_INVALID_ARG, TAG, "No idle result");
    *idle = false;

    /* Stereo extract or mono downmix follows the configured streams, not channel_active. */
    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        if (ctx->cfg_valid[i]) {
            configured_num++;
        }
    }
    if (configured_num == 0) {
        dual_lc3_enc_close_codecs_locked(ctx);
        ctx->stereo = false;
        ctx->mono_input_size = 0;
        ctx->output_size = 0;
        ctx->reconfig_pending = false;
        *idle = true;
        return ESP_OK;
    }

    if (configured_num == DUAL_LC3_ENC_CHANNEL_NUM &&
        (ctx->cfg[0].sample_rate != ctx->cfg[1].sample_rate ||
         ctx->cfg[0].frame_dms != ctx->cfg[1].frame_dms)) {
        return ESP_ERR_INVALID_STATE;
    }

    dual_lc3_enc_close_codecs_locked(ctx);
    ctx->stereo = (configured_num == DUAL_LC3_ENC_CHANNEL_NUM);
    ctx->mono_input_size = 0;
    ctx->output_size = 0;

    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        if (!ctx->cfg_valid[i]) {
            continue;
        }
        esp_err_t err = dual_lc3_enc_open_encoder_locked(ctx, i);
        ESP_RETURN_ON_FALSE(err == ESP_OK, err, TAG, "Open LC3 encoder %u failed", (unsigned)i);
    }

    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        uint8_t *channel = heap_caps_realloc_prefer(ctx->channel_pcm[i], ctx->mono_input_size, 2,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
        ESP_RETURN_ON_FALSE(channel, ESP_ERR_NO_MEM, TAG, "Allocate channel PCM failed");
        ctx->channel_pcm[i] = channel;
    }

    uint32_t stereo_input_size = ctx->mono_input_size * DUAL_LC3_ENC_CHANNEL_NUM;
    ESP_RETURN_ON_FALSE(esp_gmf_cache_new(stereo_input_size, &ctx->cache) == ESP_GMF_ERR_OK,
                        ESP_ERR_NO_MEM, TAG, "Allocate stereo PCM cache failed");

    ESP_GMF_ELEMENT_GET(ctx)->in_attr.data_size = (int)stereo_input_size;
    ESP_GMF_ELEMENT_GET(ctx)->out_attr.data_size = (int)ctx->output_size;
    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        if (ctx->port[i]) {
            ctx->port[i]->data_length = (int)ctx->output_size;
        }
    }
    ctx->reconfig_pending = false;
    return ESP_OK;
}

static esp_gmf_job_err_t dual_lc3_enc_open(esp_gmf_element_handle_t self, void *para)
{
    dual_lc3_enc_t *ctx = (dual_lc3_enc_t *)self;
    esp_err_t ret = ESP_OK;
    size_t opened = 0;
    for (; opened < DUAL_LC3_ENC_CHANNEL_NUM; opened++) {
        ret = esp_gmf_io_open(ctx->io[opened]);
        if (ret != ESP_GMF_ERR_OK) {
            ESP_LOGE(TAG, "Open Bluetooth writer %u failed", (unsigned)opened);
            break;
        }
    }
    if (ret != ESP_GMF_ERR_OK) {
        for (size_t i = 0; i < opened; i++) {
            esp_gmf_io_close(ctx->io[i]);
        }
        return ESP_GMF_JOB_ERR_FAIL;
    }

    bool idle = false;
    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    ret = dual_lc3_enc_apply_locked(ctx, &idle);
    xSemaphoreGive(ctx->lock);
    if (ret != ESP_OK || idle) {
        for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
            esp_gmf_io_close(ctx->io[i]);
        }
        if (idle) {
            ESP_LOGE(TAG, "Open dual LC3 encoder failed: no LC3 stream configured");
        }
        return ESP_GMF_JOB_ERR_FAIL;
    }
    return ESP_GMF_JOB_ERR_OK;
}

static esp_gmf_job_err_t dual_lc3_enc_close(esp_gmf_element_handle_t self, void *para)
{
    dual_lc3_enc_t *ctx = (dual_lc3_enc_t *)self;
    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        esp_gmf_io_close(ctx->io[i]);
    }
    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    dual_lc3_enc_close_codecs_locked(ctx);
    xSemaphoreGive(ctx->lock);
    return ESP_GMF_JOB_ERR_OK;
}

static esp_gmf_job_err_t dual_lc3_enc_acquire_in(dual_lc3_enc_t *ctx,
                                                 esp_gmf_payload_t **in_load)
{
    bool needed_load = false;
    esp_gmf_cache_ready_for_load(ctx->cache, &needed_load);
    if (needed_load) {
        esp_gmf_port_handle_t port = ESP_GMF_ELEMENT_GET(ctx)->in;
        esp_gmf_err_io_t ret = esp_gmf_port_acquire_in(port, &ctx->origin_in_load,
                                                       ESP_GMF_ELEMENT_GET(ctx)->in_attr.data_size,
                                                       port->wait_ticks);
        if (ret < ESP_GMF_IO_OK) {
            return (ret == ESP_GMF_IO_ABORT) ? ESP_GMF_JOB_ERR_ABORT : ESP_GMF_JOB_ERR_FAIL;
        }
        esp_gmf_cache_load(ctx->cache, ctx->origin_in_load);
    }

    esp_gmf_err_t ret = esp_gmf_cache_acquire(ctx->cache,
                                              ESP_GMF_ELEMENT_GET(ctx)->in_attr.data_size,
                                              in_load);
    if (ret == ESP_GMF_ERR_NOT_ENOUGH) {
        return ESP_GMF_JOB_ERR_CONTINUE;
    }
    return ret == ESP_GMF_ERR_OK ? ESP_GMF_JOB_ERR_OK : ESP_GMF_JOB_ERR_FAIL;
}

static bool dual_lc3_enc_write_out(esp_gmf_port_handle_t port, const uint8_t *data,
                                   uint32_t size, bool done)
{
    esp_gmf_payload_t *load = NULL;
    if (size == 0) {
        return true;
    }
    esp_gmf_err_io_t ret = esp_gmf_port_acquire_out(port, &load, size, port->wait_ticks);
    if (ret < ESP_GMF_IO_OK || load == NULL || load->buf == NULL || load->buf_length < size) {
        ESP_LOGE(TAG, "Acquire LC3 output failed: %d", ret);
        return false;
    }
    memcpy(load->buf, data, size);
    load->valid_size = size;
    load->is_done = done;
    ret = esp_gmf_port_release_out(port, load, port->wait_ticks);
    if (ret < ESP_GMF_IO_OK && ret != ESP_GMF_IO_ABORT) {
        ESP_LOGE(TAG, "Release LC3 output failed: %d", ret);
        return false;
    }
    return true;
}

static esp_gmf_job_err_t dual_lc3_enc_process(esp_gmf_element_handle_t self, void *para)
{
    dual_lc3_enc_t *ctx = (dual_lc3_enc_t *)self;
    esp_gmf_payload_t *in_load = NULL;
    uint32_t encoded_size[DUAL_LC3_ENC_CHANNEL_NUM] = {0};
    bool done = false;
    esp_gmf_job_err_t ret = ESP_GMF_JOB_ERR_OK;

    bool dropped_input = false;
    bool idle = false;
    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    if (!ctx->cache || ctx->reconfig_pending) {
        dropped_input = ctx->origin_in_load != NULL;
        esp_err_t err = dual_lc3_enc_apply_locked(ctx, &idle);
        if (err != ESP_OK) {
            xSemaphoreGive(ctx->lock);
            ESP_LOGE(TAG, "Reconfigure dual LC3 encoder failed: %s", esp_err_to_name(err));
            return ESP_GMF_JOB_ERR_FAIL;
        }
    }
    xSemaphoreGive(ctx->lock);
    if (idle) {
        esp_gmf_port_handle_t in_port = ESP_GMF_ELEMENT_GET(ctx)->in;
        if (!dropped_input && in_port && (in_port->writer == NULL || in_port->payload != NULL)) {
            esp_gmf_err_io_t io_ret = esp_gmf_port_acquire_in(
                in_port, &in_load, ESP_GMF_ELEMENT_GET(ctx)->in_attr.data_size, in_port->wait_ticks);
            if (io_ret < ESP_GMF_IO_OK) {
                if (io_ret != ESP_GMF_IO_ABORT) {
                    ESP_LOGE(TAG, "Acquire dual LC3 input payload failed: %d", io_ret);
                }
                return (io_ret == ESP_GMF_IO_ABORT) ? ESP_GMF_JOB_ERR_ABORT : ESP_GMF_JOB_ERR_FAIL;
            }
            done = in_load->is_done;
            io_ret = esp_gmf_port_release_in(in_port, in_load, in_port->wait_ticks);
            if (io_ret < ESP_GMF_IO_OK && io_ret != ESP_GMF_IO_ABORT) {
                ESP_LOGE(TAG, "Release dual LC3 input payload failed: %d", io_ret);
                return ESP_GMF_JOB_ERR_FAIL;
            }
            if (done) {
                return ESP_GMF_JOB_ERR_DONE;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(DUAL_LC3_ENC_IDLE_WAIT_MS));
        return ESP_GMF_JOB_ERR_CONTINUE;
    }
    if (dropped_input) {
        return ESP_GMF_JOB_ERR_CONTINUE;
    }

    ret = dual_lc3_enc_acquire_in(ctx, &in_load);
    if (ret != ESP_GMF_JOB_ERR_OK) {
        return ret;
    }
    if (in_load->valid_size < ESP_GMF_ELEMENT_GET(ctx)->in_attr.data_size) {
        ret = in_load->is_done ? ESP_GMF_JOB_ERR_DONE : ESP_GMF_JOB_ERR_CONTINUE;
        goto release;
    }
    done = in_load->is_done;

    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    const int16_t *src = (const int16_t *)in_load->buf;
    size_t samples = ctx->mono_input_size / sizeof(int16_t);
    if (ctx->stereo) {
        for (size_t channel = 0; channel < DUAL_LC3_ENC_CHANNEL_NUM; channel++) {
            if (!ctx->channel_active[channel] || ctx->enc[channel] == NULL) {
                continue;
            }
            int16_t *dst = (int16_t *)ctx->channel_pcm[channel];
            for (size_t i = 0; i < samples; i++) {
                dst[i] = src[DUAL_LC3_ENC_CHANNEL_NUM * i + channel];
            }
            esp_audio_enc_in_frame_t in_frame = {
                .buffer = ctx->channel_pcm[channel],
                .len = ctx->mono_input_size,
            };
            esp_audio_enc_out_frame_t out_frame = {
                .buffer = ctx->encoded[channel],
                .len = DUAL_LC3_ENC_INIT_SDU_SIZE,
            };
            esp_audio_err_t err = esp_audio_enc_process(ctx->enc[channel], &in_frame, &out_frame);
            if (err != ESP_OK || out_frame.encoded_bytes == 0) {
                xSemaphoreGive(ctx->lock);
                ESP_LOGE(TAG, "Encode channel %u failed: %d", (unsigned)channel, err);
                ret = ESP_GMF_JOB_ERR_FAIL;
                goto release;
            }
            encoded_size[channel] = out_frame.encoded_bytes;
        }
    } else {
        size_t channel = DUAL_LC3_ENC_CHANNEL_NUM;
        for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
            if (ctx->enc[i]) {
                channel = i;
                break;
            }
        }
        if (channel < DUAL_LC3_ENC_CHANNEL_NUM && ctx->channel_active[channel]) {
            int16_t *mono = (int16_t *)ctx->channel_pcm[0];
            for (size_t i = 0; i < samples; i++) {
                mono[i] = (int16_t)(((int32_t)src[DUAL_LC3_ENC_CHANNEL_NUM * i] +
                                     (int32_t)src[DUAL_LC3_ENC_CHANNEL_NUM * i + 1]) / 2);
            }
            esp_audio_enc_in_frame_t in_frame = {
                .buffer = ctx->channel_pcm[0],
                .len = ctx->mono_input_size,
            };
            esp_audio_enc_out_frame_t out_frame = {
                .buffer = ctx->encoded[channel],
                .len = DUAL_LC3_ENC_INIT_SDU_SIZE,
            };
            esp_audio_err_t err = esp_audio_enc_process(ctx->enc[channel], &in_frame, &out_frame);
            if (err != ESP_OK || out_frame.encoded_bytes == 0) {
                xSemaphoreGive(ctx->lock);
                ESP_LOGE(TAG, "Encode channel %u failed: %d", (unsigned)channel, err);
                ret = ESP_GMF_JOB_ERR_FAIL;
                goto release;
            }
            encoded_size[channel] = out_frame.encoded_bytes;
        }
    }
    xSemaphoreGive(ctx->lock);

    for (size_t channel = 0; channel < DUAL_LC3_ENC_CHANNEL_NUM; channel++) {
        if (encoded_size[channel] == 0) {
            continue;
        }
        if (!dual_lc3_enc_write_out(ctx->port[channel], ctx->encoded[channel],
                                    encoded_size[channel], done)) {
            ret = ESP_GMF_JOB_ERR_FAIL;
        }
    }
    if (ret == ESP_GMF_JOB_ERR_OK && done) {
        ret = ESP_GMF_JOB_ERR_DONE;
    }
release:
    if (in_load) {
        esp_gmf_cache_release(ctx->cache, in_load);
    }
    bool needs_more_input = false;
    esp_gmf_cache_ready_for_load(ctx->cache, &needs_more_input);
    if ((ret == ESP_GMF_JOB_ERR_OK || ret == ESP_GMF_JOB_ERR_DONE) && !needs_more_input) {
        ret = ESP_GMF_JOB_ERR_TRUNCATE;
    }
    if (needs_more_input && ctx->origin_in_load) {
        esp_gmf_err_io_t load_ret = esp_gmf_port_release_in(
            ESP_GMF_ELEMENT_GET(ctx)->in, ctx->origin_in_load,
            ESP_GMF_ELEMENT_GET(ctx)->in->wait_ticks);
        if (load_ret < ESP_GMF_IO_OK && load_ret != ESP_GMF_IO_ABORT) {
            ESP_LOGE(TAG, "Release dual LC3 input payload failed: %d", load_ret);
            ret = ESP_GMF_JOB_ERR_FAIL;
        }
        ctx->origin_in_load = NULL;
    }
    return ret;
}

static esp_gmf_err_t dual_lc3_enc_destroy(esp_gmf_element_handle_t self)
{
    dual_lc3_enc_t *ctx = (dual_lc3_enc_t *)self;
    /* element_deinit frees el->lock when this mutex is installed there. */
    bool lock_on_element = ESP_GMF_ELEMENT_GET(ctx)->lock == ctx->lock;
    SemaphoreHandle_t lock = ctx->lock;

    dual_lc3_enc_close_codecs_locked(ctx);
    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        heap_caps_free(ctx->channel_pcm[i]);
    }
    esp_gmf_element_deinit(self);
    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        if (ctx->io[i]) {
            esp_gmf_obj_delete((esp_gmf_obj_handle_t)ctx->io[i]);
        }
    }
    if (!lock_on_element && lock) {
        vSemaphoreDelete(lock);
    }
    heap_caps_free(ctx);
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t dual_lc3_enc_new(void *cfg, esp_gmf_obj_handle_t *handle)
{
    return dual_lc3_enc_init((esp_gmf_element_handle_t *)handle);
}

esp_gmf_err_t dual_lc3_enc_init(esp_gmf_element_handle_t *handle)
{
    ESP_GMF_NULL_CHECK(TAG, handle, return ESP_GMF_ERR_INVALID_ARG);
    *handle = NULL;

    dual_lc3_enc_t *ctx = heap_caps_calloc_prefer(1, sizeof(*ctx), 2,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_GMF_MEM_VERIFY(TAG, ctx, return ESP_GMF_ERR_MEMORY_LACK, "dual LC3 element", sizeof(*ctx));
    ctx->lock = xSemaphoreCreateMutex();
    if (!ctx->lock) {
        heap_caps_free(ctx);
        return ESP_GMF_ERR_MEMORY_LACK;
    }

    esp_gmf_obj_t *obj = (esp_gmf_obj_t *)ctx;
    obj->new_obj = dual_lc3_enc_new;
    obj->del_obj = dual_lc3_enc_destroy;
    esp_gmf_err_t ret = esp_gmf_obj_set_tag(obj, "dual_lc3_enc");
    if (ret != ESP_GMF_ERR_OK) {
        goto fail;
    }

    ESP_GMF_ELEMENT_GET(ctx)->ops.open = dual_lc3_enc_open;
    ESP_GMF_ELEMENT_GET(ctx)->ops.process = dual_lc3_enc_process;
    ESP_GMF_ELEMENT_GET(ctx)->ops.close = dual_lc3_enc_close;
    esp_gmf_element_cfg_t el_cfg = {0};
    ESP_GMF_ELEMENT_IN_PORT_ATTR_SET(el_cfg.in_attr, ESP_GMF_EL_PORT_CAP_SINGLE, 0, 0,
                                     ESP_GMF_PORT_TYPE_BLOCK | ESP_GMF_PORT_TYPE_BYTE,
                                     DUAL_LC3_ENC_INIT_DATA_SIZE);
    ESP_GMF_ELEMENT_OUT_PORT_ATTR_SET(el_cfg.out_attr, ESP_GMF_EL_PORT_CAP_MULTI, 0, 0,
                                      ESP_GMF_PORT_TYPE_BLOCK | ESP_GMF_PORT_TYPE_BYTE,
                                      DUAL_LC3_ENC_INIT_SDU_SIZE);
    el_cfg.dependency = false;
    ret = esp_gmf_element_init(ctx, &el_cfg);
    if (ret != ESP_GMF_ERR_OK) {
        goto fail;
    }
    ESP_GMF_ELEMENT_GET(ctx)->lock = ctx->lock;

    for (size_t i = 0; i < DUAL_LC3_ENC_CHANNEL_NUM; i++) {
        bt_io_cfg_t io_cfg = {
            .dir = ESP_GMF_IO_DIR_WRITER,
            .stream = NULL,
        };
        ret = esp_gmf_io_bt_init(&io_cfg, &ctx->io[i]);
        if (ret != ESP_GMF_ERR_OK) {
            goto fail;
        }
        esp_gmf_io_bt_set_discard(ctx->io[i], true);
        ctx->port[i] = NEW_ESP_GMF_PORT_OUT_BLOCK(esp_gmf_io_acquire_write,
                                                  esp_gmf_io_release_write,
                                                  NULL, ctx->io[i],
                                                  DUAL_LC3_ENC_INIT_SDU_SIZE,
                                                  pdMS_TO_TICKS(DUAL_LC3_ENC_OUT_WAIT_MS));
        if (!ctx->port[i]) {
            ret = ESP_GMF_ERR_MEMORY_LACK;
            goto fail;
        }
        ret = esp_gmf_element_register_out_port((esp_gmf_element_handle_t)ctx, ctx->port[i]);
        if (ret != ESP_GMF_ERR_OK) {
            esp_gmf_port_deinit(ctx->port[i]);
            ctx->port[i] = NULL;
            goto fail;
        }
    }

    *handle = ctx;
    return ESP_GMF_ERR_OK;

fail:
    esp_gmf_obj_delete(obj);
    return ret;
}

esp_err_t dual_lc3_enc_set_stream(esp_gmf_element_handle_t handle, uint8_t channel,
                                  esp_bt_audio_stream_handle_t stream)
{
    dual_lc3_enc_t *ctx = (dual_lc3_enc_t *)handle;
    ESP_RETURN_ON_FALSE(ctx && channel < DUAL_LC3_ENC_CHANNEL_NUM, ESP_ERR_INVALID_ARG,
                        TAG, "Invalid dual LC3 channel");

    if (!stream) {
        esp_gmf_io_bt_set_discard(ctx->io[channel], true);
        xSemaphoreTake(ctx->lock, portMAX_DELAY);
        ctx->cfg_valid[channel] = false;
        ctx->channel_active[channel] = false;
        if (ctx->enc[channel]) {
            esp_audio_enc_close(ctx->enc[channel]);
            ctx->enc[channel] = NULL;
        }
        if (ctx->enc[channel ^ 1] == NULL) {
            ctx->reconfig_pending = true;
        }
        xSemaphoreGive(ctx->lock);
        return esp_gmf_io_bt_set_stream(ctx->io[channel], NULL);
    }

    esp_err_t ret = esp_gmf_io_bt_set_stream(ctx->io[channel], stream);
    ESP_RETURN_ON_ERROR(ret, TAG, "Bind Bluetooth writer %u failed", channel);

    esp_bt_audio_stream_codec_info_t info = {0};
    ret = esp_bt_audio_stream_get_codec_info(stream, &info);
    if (ret != ESP_OK || info.codec_type != ESP_BT_AUDIO_STREAM_CODEC_LC3 ||
        !info.codec_cfg || info.cfg_size < sizeof(esp_lc3_enc_config_t)) {
        ESP_LOGE(TAG, "Stream %p has no mono LC3 config", stream);
        esp_gmf_io_bt_set_discard(ctx->io[channel], true);
        esp_gmf_io_bt_set_stream(ctx->io[channel], NULL);
        return ESP_ERR_INVALID_STATE;
    }

    esp_lc3_enc_config_t cfg = *(const esp_lc3_enc_config_t *)info.codec_cfg;
    cfg.channel = 1;
    cfg.bits_per_sample = 16;
    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    uint8_t other = channel ^ 1;
    if (ctx->cfg_valid[other] &&
        (ctx->cfg[other].sample_rate != cfg.sample_rate ||
         ctx->cfg[other].frame_dms != cfg.frame_dms)) {
        xSemaphoreGive(ctx->lock);
        ESP_LOGE(TAG, "Left/right LC3 timing configuration differs");
        esp_gmf_io_bt_set_discard(ctx->io[channel], true);
        esp_gmf_io_bt_set_stream(ctx->io[channel], NULL);
        return ESP_ERR_INVALID_STATE;
    }
    ctx->cfg[channel] = cfg;
    ctx->cfg_valid[channel] = true;
    if (ctx->cache) {
        esp_err_t err = dual_lc3_enc_open_encoder_locked(ctx, channel);
        if (err != ESP_OK) {
            ctx->cfg_valid[channel] = false;
            ctx->channel_active[channel] = false;
            xSemaphoreGive(ctx->lock);
            esp_gmf_io_bt_set_discard(ctx->io[channel], true);
            esp_gmf_io_bt_set_stream(ctx->io[channel], NULL);
            return err;
        }
        ctx->stereo = ctx->cfg_valid[0] && ctx->cfg_valid[1];
    } else {
        ctx->reconfig_pending = true;
    }
    xSemaphoreGive(ctx->lock);
    return ESP_OK;
}

esp_err_t dual_lc3_enc_set_channel_active(esp_gmf_element_handle_t handle, uint8_t channel,
                                          bool active)
{
    dual_lc3_enc_t *ctx = (dual_lc3_enc_t *)handle;
    ESP_RETURN_ON_FALSE(ctx && channel < DUAL_LC3_ENC_CHANNEL_NUM, ESP_ERR_INVALID_ARG,
                        TAG, "Invalid dual LC3 channel");
    if (active) {
        esp_err_t ret = esp_gmf_io_bt_set_discard(ctx->io[channel], false);
        ESP_RETURN_ON_ERROR(ret, TAG, "Enable LC3 output %u failed", channel);
    } else {
        esp_gmf_io_bt_set_discard(ctx->io[channel], true);
    }
    xSemaphoreTake(ctx->lock, portMAX_DELAY);
    ctx->channel_active[channel] = active;
    xSemaphoreGive(ctx->lock);
    return ESP_OK;
}
