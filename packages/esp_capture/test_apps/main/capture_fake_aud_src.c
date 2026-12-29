/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "freertos/FreeRTOS.h"
#include <stdlib.h>
#include <string.h>
#include "esp_capture_audio_src_if.h"
#include "capture_fake_aud_src.h"

typedef struct {
    esp_capture_audio_src_if_t  base;
    esp_capture_audio_info_t    info;
    esp_capture_format_id_t     codec_id;
    uint32_t                    start_pts;
    uint32_t                    step_ms;
    int                         frame_num;
    uint64_t                    frames;
    bool                        use_fixed_caps;
    bool                        is_non_pcm;
    uint8_t                     start : 1;
    uint8_t                     open  : 1;
    volatile int                abort;
} fake_aud_src_t;

static esp_capture_err_t fake_aud_src_open(esp_capture_audio_src_if_t *h)
{
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    src->frame_num = 0;
    src->open = true;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t fake_aud_src_get_support_codecs(esp_capture_audio_src_if_t *h, const esp_capture_format_id_t **codecs, uint8_t *num)
{
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    static esp_capture_format_id_t pcm_codecs[] = {ESP_CAPTURE_FMT_ID_PCM};
    if (src && src->is_non_pcm) {
        *codecs = &src->codec_id;
        *num = 1;
        return ESP_CAPTURE_ERR_OK;
    }
    *codecs = pcm_codecs;
    *num = 1;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t fake_aud_src_set_fixed_caps(esp_capture_audio_src_if_t *h, const esp_capture_audio_info_t *fixed_caps)
{
    if (h == NULL || fixed_caps == NULL) {
        return ESP_CAPTURE_ERR_INVALID_ARG;
    }
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    if (src->start) {
        return ESP_CAPTURE_ERR_INVALID_STATE;
    }
    src->info = *fixed_caps;
    src->use_fixed_caps = (fixed_caps->format_id == src->codec_id);
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t fake_aud_src_negotiate_caps(esp_capture_audio_src_if_t *h, esp_capture_audio_info_t *in_cap, esp_capture_audio_info_t *out_caps)
{
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    if (src->use_fixed_caps) {
        if (in_cap->format_id != src->info.format_id) {
            return ESP_CAPTURE_ERR_NOT_SUPPORTED;
        }
        memcpy(out_caps, &src->info, sizeof(esp_capture_audio_info_t));
        return ESP_CAPTURE_ERR_OK;
    }
    const esp_capture_format_id_t *codecs = NULL;
    uint8_t num = 0;
    fake_aud_src_get_support_codecs(h, &codecs, &num);
    for (int i = 0; i < num; i++) {
        if (codecs[i] == in_cap->format_id) {
            memcpy(out_caps, in_cap, sizeof(esp_capture_audio_info_t));
            src->info = *in_cap;
            return ESP_CAPTURE_ERR_OK;
        }
    }
    return ESP_CAPTURE_ERR_NOT_SUPPORTED;
}

static esp_capture_err_t fake_aud_src_start(esp_capture_audio_src_if_t *h)
{
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    if (src->info.sample_rate == 0) {
        return ESP_CAPTURE_ERR_INVALID_STATE;
    }
    src->start = true;
    src->frame_num = 0;
    src->frames = 0;
    src->abort = 0;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t fake_aud_src_read_frame(esp_capture_audio_src_if_t *h, esp_capture_stream_frame_t *frame)
{
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    if (src->start == false) {
        return ESP_CAPTURE_ERR_NOT_SUPPORTED;
    }
    if (src->is_non_pcm) {
        memset(frame->data, (uint8_t)(src->frame_num & 0xFF), frame->size);
        uint32_t delay_ms = src->step_ms;
        while (delay_ms > 0 && src->abort == 0) {
            uint32_t min_delay = delay_ms < 5 ? delay_ms : 5;
            vTaskDelay(min_delay / portTICK_PERIOD_MS);
            delay_ms -= min_delay;
        }
        if (src->abort) {
            return ESP_CAPTURE_ERR_NOT_SUPPORTED;
        }
        frame->pts = src->start_pts + src->frame_num * src->step_ms;
        src->frame_num++;
        return ESP_CAPTURE_ERR_OK;
    }
    int samples = frame->size / (src->info.bits_per_sample / 8 * src->info.channel);
    if (src->info.bits_per_sample == 16) {
        // Gen triangle wav for fake audio frame
        int16_t *dst = (int16_t *)frame->data;
        int limit = 65536;
        int half = limit / 2;
        int v = src->frame_num % limit;
        for (int i = 0; i < samples; i++) {
            int16_t wav_value = (int16_t)(v > half ? limit - v : v);
            for (int j = 0; j < src->info.channel; j++) {
                *(dst++) = wav_value;
            }
            v++;
            if (v >= limit) {
                v = 0;
            }
        }
        int sample_duration = samples * 1000 / src->info.sample_rate;
        while (sample_duration > 0 && src->abort == 0) {
            int min_delay = 5;
            if (sample_duration < min_delay) {
                min_delay = sample_duration;
            }
            vTaskDelay(min_delay / portTICK_PERIOD_MS);
            sample_duration -= min_delay;
        }
    }
    if (src->abort) {
        return ESP_CAPTURE_ERR_NOT_SUPPORTED;
    }
    frame->pts = src->frame_num * samples * 1000 / src->info.sample_rate;
    src->frame_num++;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t fake_aud_src_abort(esp_capture_audio_src_if_t *h)
{
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    src->abort = true;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t fake_aud_src_stop(esp_capture_audio_src_if_t *h)
{
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    src->start = false;
    return ESP_CAPTURE_ERR_OK;
}

static esp_capture_err_t fake_aud_src_close(esp_capture_audio_src_if_t *h)
{
    fake_aud_src_t *src = (fake_aud_src_t *)h;
    src->open = false;
    return ESP_CAPTURE_ERR_OK;
}

esp_capture_audio_src_if_t *esp_capture_new_audio_fake_src(void)
{
    fake_aud_src_t *src = (fake_aud_src_t *)calloc(1, sizeof(fake_aud_src_t));
    if (src == NULL) {
        return NULL;
    }
    src->codec_id = ESP_CAPTURE_FMT_ID_PCM;
    src->base.open = fake_aud_src_open;
    src->base.get_support_codecs = fake_aud_src_get_support_codecs;
    src->base.set_fixed_caps = fake_aud_src_set_fixed_caps;
    src->base.negotiate_caps = fake_aud_src_negotiate_caps;
    src->base.start = fake_aud_src_start;
    src->base.read_frame = fake_aud_src_read_frame;
    src->base.abort = fake_aud_src_abort;
    src->base.stop = fake_aud_src_stop;
    src->base.close = fake_aud_src_close;
    return &src->base;
}

esp_capture_audio_src_if_t *esp_capture_new_audio_fake_src_non_pcm(esp_capture_format_id_t codec_id,
                                                                   uint32_t start_pts, uint32_t step_ms)
{
    fake_aud_src_t *src = (fake_aud_src_t *)esp_capture_new_audio_fake_src();
    if (src == NULL) {
        return NULL;
    }
    src->codec_id = codec_id;
    src->start_pts = start_pts;
    src->step_ms = step_ms ? step_ms : 20;
    src->is_non_pcm = true;
    return &src->base;
}
