/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"

#include "esp_gmf_err.h"
#include "esp_gmf_io_codec_dev.h"
#include "esp_gmf_obj.h"
#include "esp_gmf_payload.h"
#include "esp_gmf_port.h"
#include "esp_gmf_aec.h"
#include "esp_gmf_element.h"
#include "esp_gmf_pipeline.h"
#include "esp_gmf_pool.h"
#include "esp_gmf_rate_cvt.h"
#include "esp_gmf_bit_cvt.h"
#include "esp_gmf_ch_cvt.h"
#include "esp_gmf_audio_dec.h"
#include "esp_gmf_app_setup_peripheral.h"
#include "esp_gmf_app_cli.h"
#include "esp_board_manager.h"
#include "esp_board_manager_defs.h"
#include "dev_audio_codec.h"
#include "gmf_loader_setup_defaults.h"

#ifdef CONFIG_GMF_AI_AUDIO_AEC_INPUT_SAMPLING_RATE_16K
#define AEC_INPUT_SAMPLE_RATE (16000)
#define OUTPUT_PCM_PATH       ("/sdcard/aec_16k_16bit_1ch.pcm")
#else
#define AEC_INPUT_SAMPLE_RATE (8000)
#define OUTPUT_PCM_PATH       ("/sdcard/aec_8k_16bit_1ch.pcm")
#endif  /* CONFIG_GMF_AI_AUDIO_AEC_INPUT_SAMPLING_RATE_8K */

#define ENCODER_ENABLE  (false)
#if ENCODER_ENABLE && !defined(CONFIG_GMF_AUDIO_CODEC_ENCODER_TYPE_AAC)
#error "ENCODER_ENABLE requires CONFIG_GMF_AUDIO_CODEC_INIT_ENCODER, CONFIG_AUDIO_ENCODER_AAC_SUPPORT and CONFIG_GMF_AUDIO_CODEC_ENCODER_TYPE_AAC"
#endif  /* ENCODER_ENABLE && !defined(CONFIG_GMF_AUDIO_CODEC_ENCODER_TYPE_AAC) */

#define RECORD_DURATION_MS  (20000)
/* Mono 16-bit AEC output for the whole recording window, plus 1 s margin for pipeline start-up */
#define PCM_BUFFER_SIZE     (((RECORD_DURATION_MS / 1000) + 1) * AEC_INPUT_SAMPLE_RATE * sizeof(int16_t))

static const char *TAG = "AEC_EL_2_FILE";

static uint8_t *pcm_buffer = NULL;
const uint32_t buf_size = PCM_BUFFER_SIZE;
static size_t pcm_received = 0;
static size_t pcm_dropped = 0;

static uint8_t count_codec_label_channels(const char *label)
{
    if (label == NULL || label[0] == '\0') {
        return 0;
    }
    uint8_t channels = 1;
    for (const char *p = label; *p != '\0'; p++) {
        if (*p == ',') {
            channels++;
        }
    }
    return channels;
}

static uint8_t get_board_record_channel_count(const dev_audio_codec_config_t *codec_cfg)
{
    uint8_t channels = count_codec_label_channels(codec_cfg->codec_adc_cfg.label);
    if (channels == 0) {
        channels = codec_cfg->adc_data_cfg.pattern_num;
    }
    return channels;
}

static void get_board_audio_info(esp_gmf_app_codec_info_t *codec_info, uint8_t *input_ch_num, uint8_t *input_ch_bits)
{
    dev_audio_codec_config_t *adc_cfg = NULL;
    ESP_ERROR_CHECK(esp_board_manager_get_device_config(ESP_BOARD_DEVICE_NAME_AUDIO_ADC, (void **)&adc_cfg));

    codec_info->play_info.sample_rate = 48000;
    codec_info->record_info.sample_rate = codec_info->play_info.sample_rate;
    uint8_t record_channels = get_board_record_channel_count(adc_cfg);
    if (record_channels) {
        codec_info->record_info.channel = record_channels;
    } else {
        ESP_LOGW(TAG, "Board does not describe the microphone channel count, keep the default %d",
                 codec_info->record_info.channel);
    }

    *input_ch_num = codec_info->record_info.channel;
    *input_ch_bits = codec_info->record_info.bits_per_sample;
}

static esp_err_t _pipeline_event(esp_gmf_event_pkt_t *event, void *ctx)
{
    ESP_LOGI(TAG, "CB: RECV Pipeline EVT: el:%s-%p, type:%d, sub:%s, payload:%p, size:%d,%p",
             OBJ_GET_TAG(event->from), event->from, event->type, esp_gmf_event_get_state_str(event->sub),
             event->payload, event->payload_size, ctx);
    return ESP_OK;
}

static esp_gmf_err_io_t pcm_buf_acq_write(void *handle, esp_gmf_payload_t *load, int wanted_size, int block_ticks)
{
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t pcm_buf_release_write(void *handle, esp_gmf_payload_t *load, int block_ticks)
{
    if (load == NULL) {
        return ESP_GMF_IO_FAIL;
    }
    if (load->valid_size) {
        size_t copy_size = buf_size - pcm_received;
        if (copy_size > load->valid_size) {
            copy_size = load->valid_size;
        }
        memcpy(pcm_buffer + pcm_received, load->buf, copy_size);
        pcm_received += copy_size;
        pcm_dropped += load->valid_size - copy_size;
    }
    return ESP_GMF_IO_OK;
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_INFO);

    pcm_buffer = heap_caps_malloc(buf_size, MALLOC_CAP_SPIRAM);
    if (!pcm_buffer) {
        ESP_LOGE(TAG, "Failed to allocate SPIRAM buffer");
        return;
    }
    pcm_received = 0;
    pcm_dropped = 0;

    esp_gmf_app_codec_info_t codec_info = ESP_GMF_APP_CODEC_INFO_DEFAULT();
    uint8_t input_ch_num = 0;
    uint8_t input_ch_bits = 0;
    get_board_audio_info(&codec_info, &input_ch_num, &input_ch_bits);
    esp_gmf_app_setup_codec_dev(&codec_info);

    void *sdcard_handle = NULL;
    esp_gmf_app_setup_sdcard(&sdcard_handle);

    esp_gmf_pool_handle_t pool = NULL;
    esp_gmf_pool_init(&pool);
    gmf_loader_setup_all_defaults(pool);

    ESP_GMF_POOL_SHOW_ITEMS(pool);
    esp_gmf_pipeline_handle_t read_pipe = NULL;

#if ENCODER_ENABLE
    const char *name[] = {"aud_rate_cvt", "ai_aec", "aud_enc"};
#else
    const char *name[] = {"aud_rate_cvt", "ai_aec"};
#endif  /* ENCODER_ENABLE */
    esp_gmf_pool_new_pipeline(pool, "io_codec_dev", name, sizeof(name) / sizeof(char *), NULL, &read_pipe);
    if (read_pipe == NULL) {
        ESP_LOGE(TAG, "There is no pipeline");
        return;
    }
    esp_gmf_io_codec_dev_set_dev(ESP_GMF_PIPELINE_GET_IN_INSTANCE(read_pipe), esp_gmf_app_get_record_handle());

    esp_gmf_port_handle_t out_port = NEW_ESP_GMF_PORT_OUT_BYTE(pcm_buf_acq_write, pcm_buf_release_write, NULL, NULL, 1024, portMAX_DELAY);
    esp_gmf_element_register_out_port(read_pipe->last_el, out_port);
    esp_gmf_obj_handle_t rate_cvt = NULL;
    esp_gmf_pipeline_get_el_by_name(read_pipe, "aud_rate_cvt", &rate_cvt);
    esp_gmf_rate_cvt_set_dest_rate(rate_cvt, AEC_INPUT_SAMPLE_RATE);

    esp_gmf_info_sound_t info = {
        .format_id = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
        .sample_rates = codec_info.record_info.sample_rate,
        .channels = input_ch_num,
        .bits = input_ch_bits,
    };
    esp_gmf_pipeline_report_info(read_pipe, ESP_GMF_INFO_SOUND, &info, sizeof(info));
    esp_gmf_task_cfg_t cfg = DEFAULT_ESP_GMF_TASK_CONFIG();
    cfg.thread.core = 1;
    cfg.thread.stack = 5120;
    esp_gmf_task_handle_t read_task = NULL;
    esp_gmf_task_init(&cfg, &read_task);

    esp_gmf_pipeline_bind_task(read_pipe, read_task);
    esp_gmf_pipeline_loading_jobs(read_pipe);
    esp_gmf_pipeline_set_event(read_pipe, _pipeline_event, NULL);
    esp_gmf_pipeline_run(read_pipe);

    esp_gmf_app_cli_init("Audio >", NULL);

    // New pipeline to play 'test.mp3'
    esp_gmf_pipeline_handle_t play_pipe = NULL;
    const char *play_name[] = {"aud_dec", "aud_rate_cvt", "aud_ch_cvt", "aud_bit_cvt"};
    esp_gmf_pool_new_pipeline(pool, "io_file", play_name, sizeof(play_name) / sizeof(char *), "io_codec_dev", &play_pipe);
    if (play_pipe == NULL) {
        ESP_LOGE(TAG, "There is no play pipeline");
        return;
    }
    esp_gmf_io_codec_dev_set_dev(ESP_GMF_PIPELINE_GET_OUT_INSTANCE(play_pipe), esp_gmf_app_get_playback_handle());

    esp_gmf_obj_handle_t bit_cvt = NULL;
    esp_gmf_pipeline_get_el_by_name(play_pipe, "aud_bit_cvt", &bit_cvt);
    esp_gmf_bit_cvt_set_dest_bits(bit_cvt, codec_info.play_info.bits_per_sample);
    esp_gmf_obj_handle_t ch_cvt = NULL;
    esp_gmf_pipeline_get_el_by_name(play_pipe, "aud_ch_cvt", &ch_cvt);
    esp_gmf_ch_cvt_set_dest_channel(ch_cvt, codec_info.play_info.channel);
    esp_gmf_obj_handle_t dec_el = NULL;
    esp_gmf_pipeline_get_el_by_name(play_pipe, "aud_dec", &dec_el);
    esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &info);

    esp_gmf_pipeline_set_in_uri(play_pipe, "/sdcard/test.mp3");

    esp_gmf_task_handle_t play_task = NULL;
    cfg.thread.core = 0;
    esp_gmf_task_init(&cfg, &play_task);

    esp_gmf_pipeline_bind_task(play_pipe, play_task);
    esp_gmf_pipeline_loading_jobs(play_pipe);
    esp_gmf_pipeline_set_event(play_pipe, _pipeline_event, NULL);
    esp_gmf_pipeline_run(play_pipe);

    vTaskDelay(RECORD_DURATION_MS / portTICK_PERIOD_MS);
    esp_gmf_pipeline_stop(read_pipe);
    esp_gmf_pipeline_stop(play_pipe);

    if (pcm_dropped) {
        ESP_LOGW(TAG, "Record buffer full (%lu bytes), dropped %lu bytes", (unsigned long)buf_size, (unsigned long)pcm_dropped);
    }

#if ENCODER_ENABLE
    FILE *file = fopen("/sdcard/aec.aac", "wb");
#else
    FILE *file = fopen(OUTPUT_PCM_PATH, "wb");
#endif  /* ENCODER_ENABLE */
    if (file) {
        fwrite(pcm_buffer, 1, pcm_received, file);
        fclose(file);
    } else {
        ESP_LOGE(TAG, "Failed to open file for writing");
    }
    heap_caps_free(pcm_buffer);

    esp_gmf_task_deinit(read_task);
    esp_gmf_task_deinit(play_task);
    esp_gmf_pipeline_destroy(read_pipe);
    esp_gmf_pipeline_destroy(play_pipe);
    gmf_loader_teardown_all_defaults(pool);
    esp_gmf_pool_deinit(pool);
    esp_gmf_app_teardown_codec_dev();
    esp_gmf_app_teardown_sdcard(sdcard_handle);
}
