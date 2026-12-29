/**
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "esp_capture.h"
#include "esp_capture_sink.h"
#include "esp_capture_defaults.h"
#include "esp_capture_advance.h"
#include "capture_gmf_mngr.h"
#include "esp_gmf_alc.h"
#include "esp_gmf_video_enc.h"
#include "esp_audio_enc_default.h"
#include "esp_video_enc_default.h"
#include "esp_timer.h"
#include "ts_muxer.h"
#include "mp4_muxer.h"
#include "freertos/FreeRTOS.h"
#include "esp_heap_trace.h"
#include "esp_heap_caps.h"
#include "esp_capture_version.h"
#include "settings.h"
#if defined(TEST_WITH_VIDEO)
#include "esp_video_dec_default.h"
#include "esp_video_codec_utils.h"
#endif  /* defined(TEST_WITH_VIDEO) */
#include "capture_builder.h"
#include "capture_fake_aud_src.h"
#include "capture_fake_vid_src.h"
#include "esp_capture_text_overlay.h"
#include "esp_capture_overlay_if.h"
#include "esp_log.h"

#define TAG  "CAPTURE_TEST"

#define BREAK_ON_FAIL(ret)  if (ret != 0) {                          \
    ESP_LOGE(TAG, "Fail on %s:%d ret:%d", __func__, __LINE__, ret);  \
    break;                                                           \
}

#define BREAK_ON_FALSE(ret, ok)  if ((ok) == false) {    \
    ESP_LOGE(TAG, "Fail on %s:%d", __func__, __LINE__);  \
    ret = -1;                                            \
    break;                                               \
}

#define RET_ON_FAIL(ret)  if (ret != 0) {                            \
    ESP_LOGE(TAG, "Fail on %s:%d ret:%d", __func__, __LINE__, ret);  \
    return ret;                                                      \
}

#define ELEMS(arr)                       sizeof(arr) / sizeof(arr[0])
#define PTS_TOLERANCE                    400
#define PTS_IN_TOLERANCE(pts, duration)  ((pts < duration + PTS_TOLERANCE) && (pts + duration > PTS_TOLERANCE))
#define TEST_RESULT_VERIFY_AUDIO         (1 << 0)
#define TEST_RESULT_VERIFY_VIDEO         (1 << 1)
#define TEST_RESULT_VERIFY_MUXER         (1 << 2)

static bool skip_storage_test = false;

void capture_set_skip_storage_test(bool skip_storage)
{
    skip_storage_test = skip_storage;
}

static esp_capture_err_t demo_custom_pipe_event_hdlr(esp_capture_event_t event, void *ctx)
{
    esp_capture_sink_handle_t sink = (esp_capture_sink_handle_t)ctx;
    if (event == ESP_CAPTURE_EVENT_AUDIO_PIPELINE_BUILT) {
        // Now we can do some setting before pipeline run
        esp_gmf_element_handle_t alc_hd = NULL;
        esp_capture_sink_get_element_by_tag(sink, ESP_CAPTURE_STREAM_TYPE_AUDIO, "aud_alc", &alc_hd);
        if (alc_hd) {
            int8_t old_gain = 0;
            esp_gmf_alc_get_gain(alc_hd, 0, &old_gain);
            esp_gmf_alc_set_gain(alc_hd, 0, old_gain + 5);
            ESP_LOGI(TAG, "Set ALC gain from %d to %d", old_gain, old_gain + 5);
        }
    }
    return ESP_CAPTURE_ERR_OK;
}

int auto_customized_audio_capture_test(int timeout, bool dual)
{
    esp_capture_handle_t capture = NULL;
    esp_capture_audio_src_if_t *audio_src = NULL;
    int ret = 0;
    do {
        // Create audio source
        audio_src = create_audio_source(false);
        if (audio_src == NULL) {
            ESP_LOGE(TAG, "Failed to create audio source");
            break;
        }
        // Open capture
        esp_capture_cfg_t capture_cfg = {
            .audio_src = audio_src,
        };
        ret = esp_capture_open(&capture_cfg, &capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to open capture");
            break;
        }
        // Add ALC element into capture POOL
        // Once element register success, capture take over the control of alc
        esp_ae_alc_cfg_t alc_cfg = DEFAULT_ESP_GMF_ALC_CONFIG();
        esp_gmf_element_handle_t alc_hd = NULL;
        esp_gmf_alc_init(&alc_cfg, &alc_hd);
        ret = esp_capture_register_element(capture, ESP_CAPTURE_STREAM_TYPE_AUDIO, alc_hd);
        if (ret != ESP_CAPTURE_ERR_OK) {
            esp_gmf_obj_delete(alc_hd);
        }
        // Do sink configuration for capture AAC
        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 16000,
                .channel = 2,
                .bits_per_sample = 16,
            },
        };
        esp_capture_sink_handle_t sink = NULL;
        ret = esp_capture_sink_setup(capture, 0, &sink_cfg, &sink);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to do sink setup");
            break;
        }
        esp_capture_set_event_cb(capture, demo_custom_pipe_event_hdlr, sink);
        const char *aud_elements[] = {"aud_ch_cvt", "aud_rate_cvt", "aud_alc", "aud_enc"};
        ret = esp_capture_sink_build_pipeline(sink, ESP_CAPTURE_STREAM_TYPE_AUDIO, aud_elements, ELEMS(aud_elements));
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to do manually build pipeline");
            break;
        }
        esp_capture_sink_enable(sink, ESP_CAPTURE_RUN_MODE_ALWAYS);
        // Start capture
        ret = esp_capture_start(capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to start capture");
            break;
        }
        // Try to acquire audio frame for one second
        uint32_t start_time = esp_timer_get_time() / 1000;
        uint32_t cur_time = start_time;
        esp_capture_stream_frame_t frame = {
            .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
        };
        int frame_count = 0;
        uint32_t latest_pts = 0;
        while (cur_time < start_time + timeout) {
            // Acquire audio frame in sync mode
            ret = esp_capture_sink_acquire_frame(sink, &frame, false);
            if (ret != ESP_CAPTURE_ERR_OK) {
                ESP_LOGE(TAG, "Failed to acquire frame");
                break;
            }
            esp_capture_sink_release_frame(sink, &frame);
            cur_time = esp_timer_get_time() / 1000;
            latest_pts = frame.pts;
            frame_count++;
        }
        ESP_LOGI(TAG, "Frame count: %d", frame_count);
        // Check for PTS and frames
        if (frame_count == 0 || latest_pts == 0) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    if (capture) {
        esp_capture_stop(capture);
        esp_capture_close(capture);
    }
    if (audio_src) {
        free(audio_src);
    }
    return ret;
}

int demo_capture_one_shot(int timeout, bool dual_path)
{
    esp_capture_handle_t capture = NULL;
    int ret = 0;
    esp_capture_video_src_if_t *video_src = create_video_source();
    esp_capture_audio_src_if_t *audio_src = NULL;
    do {
        audio_src = create_audio_source(false);
        if (audio_src == NULL) {
            ESP_LOGE(TAG, "Failed to create audio source");
            break;
        }
        if (video_src == NULL) {
            ESP_LOGE(TAG, "Failed to create video source");
            break;
        }
#ifndef CONFIG_IDF_TARGET_ESP32P4
        // For camera support output MJPEG need add decoder to output YUV420
        // Here force to output RGB565
        esp_capture_video_info_t fixed_caps = {
            .format_id = ESP_CAPTURE_FMT_ID_RGB565,
            .width = VIDEO_WIDTH,
            .height = VIDEO_HEIGHT,
            .fps = VIDEO_FPS,
        };
        video_src->set_fixed_caps(video_src, &fixed_caps);
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
        // Open capture
        esp_capture_cfg_t capture_cfg = {
            .audio_src = audio_src,
            .video_src = video_src,
        };
        ret = esp_capture_open(&capture_cfg, &capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to open capture");
            break;
        }
        // Do sink configuration for capture MJPEG
        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 16000,
                .channel = 2,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = ESP_CAPTURE_FMT_ID_MJPEG,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        esp_capture_sink_handle_t sink[2] = {NULL};
        ret = esp_capture_sink_setup(capture, 0, &sink_cfg, &sink[0]);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to do sink setup");
            break;
        }
        esp_capture_sink_enable(sink[0], ESP_CAPTURE_RUN_MODE_ONESHOT);

        if (dual_path) {
            esp_capture_sink_cfg_t sink_cfg = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
                .video_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_H264,
                    .width = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
                    .fps = VIDEO_FPS,
                },
            };
            ret = esp_capture_sink_setup(capture, 1, &sink_cfg, &sink[1]);
            if (ret != ESP_CAPTURE_ERR_OK) {
                ESP_LOGE(TAG, "Failed to do sink setup");
                break;
            }
            esp_capture_sink_enable(sink[1], ESP_CAPTURE_RUN_MODE_ALWAYS);
        }

        // Start capture
        ret = esp_capture_start(capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to start capture");
            break;
        }
        // Try to acquire video frame for one second
        int audio_frame_count[2] = {0};
        int audio_frame_size[2] = {0};
        int video_frame_count[2] = {0};
        int video_frame_size[2] = {0};

        uint32_t start_time = esp_timer_get_time() / 1000;
        uint32_t cur_time = start_time;
        uint32_t trigger_time = start_time;
        esp_capture_stream_frame_t frame = {0};
        while (cur_time < start_time + timeout) {
            if (cur_time > trigger_time + 200) {
                // Trigger for one shot again every 200ms
                esp_capture_sink_enable(sink[0], ESP_CAPTURE_RUN_MODE_ONESHOT);
                trigger_time = cur_time;
            }
            for (int i = 0; i < (dual_path ? 2 : 1); i++) {
                frame.stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO;
                while (esp_capture_sink_acquire_frame(sink[i], &frame, true) == ESP_CAPTURE_ERR_OK) {
                    esp_capture_sink_release_frame(sink[i], &frame);
                    audio_frame_count[i]++;
                    audio_frame_size[i] += frame.size;
                }
                frame.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO;
                while (esp_capture_sink_acquire_frame(sink[i], &frame, true) == ESP_CAPTURE_ERR_OK) {
                    esp_capture_sink_release_frame(sink[i], &frame);
                    video_frame_count[i]++;
                    video_frame_size[i] += frame.size;
                }
            }
            vTaskDelay(10 / portTICK_PERIOD_MS);
            cur_time = esp_timer_get_time() / 1000;
        }
        for (int i = 0; i < (dual_path ? 2 : 1); i++) {
            if (audio_frame_count[i]) {
                ESP_LOGI(TAG, "Audio Path %d frame_count:%d frame_size:%d", i, audio_frame_count[i], audio_frame_size[i]);
            }
            if (video_frame_count[i]) {
                ESP_LOGI(TAG, "Video Path %d frame_count:%d frame_size:%d", i, video_frame_count[i], video_frame_size[i]);
            }
        }
        for (int i = 0; i < (dual_path ? 2 : 1); i++) {
            if (audio_frame_count[i] == 0 || video_frame_count[i] == 0) {
                ESP_LOGE(TAG, "Failed to verify frame and PTS");
                ret = -1;
            }
        }
    } while (0);
    if (capture) {
        esp_capture_stop(capture);
        esp_capture_close(capture);
    }
    if (audio_src) {
        free(audio_src);
    }
    if (video_src) {
        free(video_src);
    }
    return ret;
}

#define FILE_SLICE_STORAGE_PATTERN  "/sdcard/J_%d.mp4"

static int file_start_slice = 0;
static int file_end_slice = 0;

static int check_file_size(int slice_idx)
{
    char file_path[64] = {0};
    snprintf(file_path, sizeof(file_path), FILE_SLICE_STORAGE_PATTERN, slice_idx);
    FILE *fp = fopen(file_path, "r");
    if (fp == NULL) {
        return 0;
    }
    fseek(fp, 0, SEEK_END);
    int file_size = ftell(fp);
    fclose(fp);
    ESP_LOGI(TAG, "Storage to %s size %d", file_path, file_size);
    return file_size;
}

static int storage_slice_hdlr(char *file_path, int len, int slice_idx)
{
    snprintf(file_path, len, FILE_SLICE_STORAGE_PATTERN, slice_idx + file_start_slice);
    file_end_slice = slice_idx + file_start_slice;
    ESP_LOGI(TAG, "Start to write to file %s", file_path);
    return 0;
}

int demo_capture_to_storage(int timeout, bool dual_path)
{
    if (skip_storage_test) {
        ESP_LOGW(TAG, "Skip %s test", __func__);
        return 0;
    }
    esp_capture_handle_t capture = NULL;
    int ret = 0;
    esp_capture_video_src_if_t *video_src = NULL;
    esp_capture_audio_src_if_t *audio_src = NULL;
    file_start_slice = 0;
    do {
        audio_src = create_audio_source(false);
        if (audio_src == NULL) {
            ESP_LOGE(TAG, "Failed to create audio source");
            break;
        }
        video_src = create_video_source();
        if (video_src == NULL) {
            ESP_LOGE(TAG, "Failed to create video source");
            break;
        }
        // Open capture
        esp_capture_cfg_t capture_cfg = {
            .sync_mode = ESP_CAPTURE_SYNC_MODE_AUDIO,
            .audio_src = audio_src,
            .video_src = video_src,
        };
        ret = esp_capture_open(&capture_cfg, &capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to open capture");
            break;
        }
        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 16000,
                .channel = 2,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = ESP_CAPTURE_FMT_ID_H264,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        esp_capture_sink_handle_t sink[2] = {NULL};
        ret = esp_capture_sink_setup(capture, 0, &sink_cfg, &sink[0]);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to do sink setup");
            break;
        }
        // Save record content into MP4 container, all data consumed by muxer only
        mp4_muxer_config_t mp4_cfg = {
            .base_config = {
                .muxer_type = ESP_MUXER_TYPE_MP4,
                .url_pattern = storage_slice_hdlr,
                .slice_duration = 60000,
            },
        };
        esp_capture_muxer_cfg_t muxer_cfg = {
            .base_config = &mp4_cfg.base_config,
            .cfg_size = sizeof(mp4_cfg),
        };
        ret = esp_capture_sink_add_muxer(sink[0], &muxer_cfg);
        BREAK_ON_FAIL(ret);
        esp_capture_sink_enable_muxer(sink[0], true);
        // Not allow get audio video stream data
        esp_capture_sink_disable_stream(sink[0], ESP_CAPTURE_STREAM_TYPE_AUDIO);
        esp_capture_sink_disable_stream(sink[0], ESP_CAPTURE_STREAM_TYPE_VIDEO);
        esp_capture_sink_enable(sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        // Start capture
        ret = esp_capture_start(capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to start capture");
            break;
        }
        // Here just wait for record over the duration, no need to acquire frame
        uint32_t start_time = esp_timer_get_time() / 1000;
        uint32_t cur_time = start_time;
        while (cur_time < start_time + timeout) {
            vTaskDelay(50 / portTICK_PERIOD_MS);
            cur_time = esp_timer_get_time() / 1000;
        }
    } while (0);
    if (capture) {
        esp_capture_stop(capture);
        if (check_file_size(file_end_slice) == 0) {
            ESP_LOGE(TAG, "Muxer not storage into file at all");
            ret = -1;
        }
        esp_capture_close(capture);
    }
    if (audio_src) {
        free(audio_src);
    }
    if (video_src) {
        free(video_src);
    }
    return ret;
}

int demo_video_capture_with_overlay(int timeout, bool dual)
{
    esp_capture_handle_t capture = NULL;
    int ret = 0;
    esp_capture_video_src_if_t *video_src = create_video_source();
    esp_capture_overlay_if_t *text_overlay = NULL;
    do {
        if (video_src == NULL) {
            ESP_LOGE(TAG, "Failed to create video source");
            break;
        }
        // Open capture
        esp_capture_cfg_t capture_cfg = {
            .video_src = video_src,
        };
        ret = esp_capture_open(&capture_cfg, &capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to open capture");
            break;
        }
#ifndef CONFIG_IDF_TARGET_ESP32P4
        esp_capture_video_info_t fixed_caps = {
            .format_id = ESP_CAPTURE_FMT_ID_RGB565,
            .width = VIDEO_WIDTH,
            .height = VIDEO_HEIGHT,
            .fps = VIDEO_FPS,
        };
        video_src->set_fixed_caps(video_src, &fixed_caps);
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
        // Do sink configuration for capture MJPEG
        esp_capture_sink_cfg_t sink_cfg = {
            .video_info = {
                .format_id = ESP_CAPTURE_FMT_ID_MJPEG,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        esp_capture_sink_handle_t sink = NULL;
        ret = esp_capture_sink_setup(capture, 0, &sink_cfg, &sink);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to do sink setup");
            break;
        }
        esp_capture_sink_enable(sink, ESP_CAPTURE_RUN_MODE_ALWAYS);

        // Create overlay
        uint32_t video_pts = 0;
        esp_capture_rgn_t text_rgn = {
            .x = 100,
            .y = 100,
            .width = 100,
            .height = 40,
        };
        text_overlay = esp_capture_new_text_overlay(&text_rgn);
        if (text_overlay == NULL) {
            ESP_LOGE(TAG, "Failed to create text overlay");
            break;
        }
        text_overlay->open(text_overlay);
        // Fill background
        text_rgn.x = 0;
        text_rgn.y = 0;
        esp_capture_text_overlay_draw_start(text_overlay);
        esp_capture_text_overlay_clear(text_overlay, &text_rgn, COLOR_RGB565_CYAN);
        // Default only support font size 12
        esp_capture_text_overlay_draw_info_t font_info = {
            .color = COLOR_RGB565_RED,
            .font_size = 12,
            .x = 0,
            .y = 0,
        };
        esp_capture_text_overlay_draw_text_fmt(text_overlay, &font_info, "PTS: %d\nText Overlay", (int)video_pts);
        esp_capture_text_overlay_draw_finished(text_overlay);

        // Add overlay to sink
        ret = esp_capture_sink_add_overlay(sink, text_overlay);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to add overlay");
            break;
        }
        esp_capture_sink_enable_overlay(sink, true);

        // Start capture
        ret = esp_capture_start(capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to start capture");
            break;
        }
        // Try to acquire video frame for one second
        uint32_t start_time = esp_timer_get_time() / 1000;
        uint32_t cur_time = start_time;
        esp_capture_stream_frame_t frame = {
            .stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO,
        };
        int frame_count = 0;
        uint32_t last_pts = video_pts;
        uint8_t alpha = 0;
        while (cur_time < start_time + timeout) {
            // Acquire video frame in sync mode
            ret = esp_capture_sink_acquire_frame(sink, &frame, false);
            if (ret != ESP_CAPTURE_ERR_OK) {
                ESP_LOGE(TAG, "Failed to acquire frame");
                break;
            }
            esp_capture_sink_release_frame(sink, &frame);
            cur_time = esp_timer_get_time() / 1000;
            video_pts = frame.pts;
            // Redraw text overlay every 200ms
            if (video_pts > last_pts + 200) {
                text_rgn.width = 100;
                text_rgn.height = 30;
                esp_capture_text_overlay_draw_start(text_overlay);
                alpha++;
                text_overlay->set_alpha(text_overlay, alpha);
                esp_capture_text_overlay_clear(text_overlay, &text_rgn, COLOR_RGB565_CYAN);
                esp_capture_text_overlay_draw_text_fmt(text_overlay, &font_info, "PTS: %d\n%d Text Overlay", (int)video_pts, alpha);
                esp_capture_text_overlay_draw_finished(text_overlay);
                last_pts = video_pts;
            }
            frame_count++;
        }
        text_overlay->close(text_overlay);
        if (frame_count == 0 || last_pts == 0) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
        ESP_LOGI(TAG, "Frame count: %d", frame_count);
    } while (0);
    if (capture) {
        esp_capture_stop(capture);
        esp_capture_close(capture);
    }
    if (video_src) {
        free(video_src);
    }
    if (text_overlay) {
        free(text_overlay);
    }
    return ret;
}

#if defined(TEST_WITH_VIDEO) && (VIDEO_WIDTH > 0)

#define RGB565_DIST_TOL  8

static int rgb565_color_dist(uint16_t a, uint16_t b)
{
    int ar = (a >> 11) & 0x1f;
    int ag = (a >> 5) & 0x3f;
    int ab = a & 0x1f;
    int br = (b >> 11) & 0x1f;
    int bg = (b >> 5) & 0x3f;
    int bb = b & 0x1f;
    return abs(ar - br) + abs(ag - bg) + abs(ab - bb);
}

static uint16_t rgb565_at(const uint8_t *buf, int width, int x, int y)
{
    const uint16_t *px = (const uint16_t *)buf;
    return px[y * width + x];
}

static esp_capture_overlay_if_t *create_solid_overlay(esp_capture_rgn_t *rgn, uint16_t fill_color,
                                                      bool use_trans_color, const uint8_t trans_rgb[3], uint8_t alpha)
{
    esp_capture_overlay_if_t *overlay = esp_capture_new_text_overlay(rgn);
    if (overlay == NULL) {
        return NULL;
    }
    if (overlay->open(overlay) != ESP_CAPTURE_ERR_OK) {
        free(overlay);
        return NULL;
    }
    if (use_trans_color) {
        overlay->set_trans_color(overlay, trans_rgb);
    } else {
        overlay->set_alpha(overlay, alpha);
    }
    esp_capture_rgn_t local = {
        .x = 0,
        .y = 0,
        .width = rgn->width,
        .height = rgn->height,
    };
    esp_capture_text_overlay_draw_start(overlay);
    esp_capture_text_overlay_clear(overlay, &local, fill_color);
    esp_capture_text_overlay_draw_finished(overlay);
    return overlay;
}

static bool verify_multi_overlay_rgb565_frame(const uint8_t *buf, int width, int height,
                                              const esp_capture_rgn_t *alpha_rgn,
                                              const esp_capture_rgn_t *trans_rgn)
{
    int alpha_cx = alpha_rgn->x + alpha_rgn->width / 2;
    int alpha_cy = alpha_rgn->y + alpha_rgn->height / 2;
    int trans_cx = trans_rgn->x + trans_rgn->width / 2;
    int trans_cy = trans_rgn->y + trans_rgn->height / 2;

    uint16_t tl = rgb565_at(buf, width, width / 4, height / 4);
    uint16_t br = rgb565_at(buf, width, width * 3 / 4, height * 3 / 4);
    uint16_t alpha_px = rgb565_at(buf, width, alpha_cx, alpha_cy);
    uint16_t trans_center = rgb565_at(buf, width, trans_cx, trans_cy);
    uint16_t trans_border = rgb565_at(buf, width, trans_rgn->x + 4, trans_rgn->y + 4);

    if (rgb565_color_dist(tl, COLOR_RGB565_BLUE) > RGB565_DIST_TOL) {
        ESP_LOGE(TAG, "TL quadrant not blue (got 0x%04x)", tl);
        return false;
    }
    if (rgb565_color_dist(br, COLOR_RGB565_YELLOW) > RGB565_DIST_TOL) {
        ESP_LOGE(TAG, "BR quadrant not yellow (got 0x%04x)", br);
        return false;
    }
    if (rgb565_color_dist(alpha_px, COLOR_RGB565_GREEN) <= RGB565_DIST_TOL ||
        rgb565_color_dist(alpha_px, COLOR_RGB565_MAGENTA) <= RGB565_DIST_TOL) {
        ESP_LOGE(TAG, "Alpha region not blended (got 0x%04x)", alpha_px);
        return false;
    }
    if (rgb565_color_dist(trans_center, COLOR_RGB565_RED) > RGB565_DIST_TOL) {
        ESP_LOGE(TAG, "Trans-color center not showing BG red (got 0x%04x)", trans_center);
        return false;
    }
    if (rgb565_color_dist(trans_border, COLOR_RGB565_WHITE) > RGB565_DIST_TOL) {
        ESP_LOGE(TAG, "Trans-color border not white (got 0x%04x)", trans_border);
        return false;
    }
    return true;
}

int demo_video_capture_multi_overlay_regions(int timeout, bool dual)
{
    (void)dual;
    esp_capture_handle_t capture = NULL;
    esp_capture_video_src_if_t *video_src = NULL;
    esp_capture_overlay_if_t *alpha_overlay = NULL;
    esp_capture_overlay_if_t *trans_overlay = NULL;
    int ret = 0;
    bool old_source = capture_use_fake_source(true);
    do {
        video_src = create_video_source();
        if (video_src == NULL) {
            ESP_LOGE(TAG, "Failed to create fake video source");
            ret = -1;
            break;
        }
        esp_capture_fake_vid_pattern_t vid_pattern = {
            .type = ESP_CAPTURE_FAKE_VID_PATTERN_RGB565_QUAD,
            .rgb565_quad = {
                .tl = COLOR_RGB565_BLUE,
                .tr = COLOR_RGB565_GREEN,
                .bl = COLOR_RGB565_RED,
                .br = COLOR_RGB565_YELLOW,
            },
        };
        ret = esp_capture_fake_vid_src_set_pattern(video_src, &vid_pattern);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to set fake video pattern");
            break;
        }
        esp_capture_cfg_t capture_cfg = {
            .video_src = video_src,
        };
        ret = esp_capture_open(&capture_cfg, &capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to open capture");
            break;
        }
        esp_capture_video_info_t fixed_caps = {
            .format_id = ESP_CAPTURE_FMT_ID_RGB565,
            .width = VIDEO_WIDTH,
            .height = VIDEO_HEIGHT,
            .fps = VIDEO_FPS,
        };
        ret = video_src->set_fixed_caps(video_src, &fixed_caps);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to set fixed caps");
            break;
        }
        esp_capture_sink_cfg_t sink_cfg = {
            .video_info = fixed_caps,
        };
        esp_capture_sink_handle_t sink = NULL;
        ret = esp_capture_sink_setup(capture, 0, &sink_cfg, &sink);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to setup RGB565 sink");
            break;
        }
        esp_capture_sink_enable(sink, ESP_CAPTURE_RUN_MODE_ALWAYS);

        const int ow = VIDEO_WIDTH / 4;
        const int oh = VIDEO_HEIGHT / 6;
        esp_capture_rgn_t alpha_rgn = {
            .x = VIDEO_WIDTH / 2 + VIDEO_WIDTH / 8,
            .y = VIDEO_HEIGHT / 12,
            .width = ow,
            .height = oh,
        };
        esp_capture_rgn_t trans_rgn = {
            .x = VIDEO_WIDTH / 8,
            .y = VIDEO_HEIGHT / 2 + VIDEO_HEIGHT / 12,
            .width = ow,
            .height = oh,
        };

        /* GMF alpha: 0=transparent, 255=opaque; use partial blend (~22% fg). */
        alpha_overlay = create_solid_overlay(&alpha_rgn, COLOR_RGB565_MAGENTA, false, NULL, 55);
        if (alpha_overlay == NULL) {
            ESP_LOGE(TAG, "Failed to create alpha overlay");
            ret = -1;
            break;
        }
        const uint8_t trans_key[] = {0, 255, 0};
        trans_overlay = create_solid_overlay(&trans_rgn, COLOR_RGB565_GREEN, true, trans_key, 255);
        if (trans_overlay == NULL) {
            ESP_LOGE(TAG, "Failed to create trans-color overlay");
            ret = -1;
            break;
        }
        esp_capture_rgn_t border = {
            .x = 0,
            .y = 0,
            .width = trans_rgn.width,
            .height = 8,
        };
        esp_capture_text_overlay_draw_start(trans_overlay);
        esp_capture_text_overlay_clear(trans_overlay, &border, COLOR_RGB565_WHITE);
        border.y = trans_rgn.height - 8;
        esp_capture_text_overlay_clear(trans_overlay, &border, COLOR_RGB565_WHITE);
        border = (esp_capture_rgn_t) {.x = 0, .y = 0, .width = 8, .height = trans_rgn.height};
        esp_capture_text_overlay_clear(trans_overlay, &border, COLOR_RGB565_WHITE);
        border.x = trans_rgn.width - 8;
        esp_capture_text_overlay_clear(trans_overlay, &border, COLOR_RGB565_WHITE);
        esp_capture_text_overlay_draw_finished(trans_overlay);

        ESP_CAPTURE_APPEND_OVERLAY(alpha_overlay, trans_overlay);
        ret = esp_capture_sink_add_overlay(sink, alpha_overlay);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to add overlay chain");
            break;
        }
        esp_capture_sink_enable_overlay(sink, true);

        ret = esp_capture_start(capture);
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to start capture");
            break;
        }

        const uint32_t expect_size = VIDEO_WIDTH * VIDEO_HEIGHT * 2;
        uint32_t start_ms = esp_timer_get_time() / 1000;
        uint32_t cur_ms = start_ms;
        esp_capture_stream_frame_t frame = {
            .stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO,
        };
        int frame_count = 0;
        bool verified = false;
        while (cur_ms < start_ms + timeout) {
            ret = esp_capture_sink_acquire_frame(sink, &frame, false);
            if (ret != ESP_CAPTURE_ERR_OK) {
                ESP_LOGE(TAG, "Failed to acquire frame");
                break;
            }
            frame_count++;
            if (frame.size >= expect_size && frame_count >= 3) {
                if (verify_multi_overlay_rgb565_frame(frame.data, VIDEO_WIDTH, VIDEO_HEIGHT, &alpha_rgn, &trans_rgn)) {
                    verified = true;
                    ESP_LOGI(TAG, "Multi-overlay frame verified at PTS %" PRIu32, frame.pts);
                    esp_capture_sink_release_frame(sink, &frame);
                    break;
                }
            }
            esp_capture_sink_release_frame(sink, &frame);
            cur_ms = esp_timer_get_time() / 1000;
        }
        if (alpha_overlay) {
            alpha_overlay->close(alpha_overlay);
        }
        if (trans_overlay) {
            trans_overlay->close(trans_overlay);
        }
        if (!verified || frame_count == 0) {
            ESP_LOGE(TAG, "Multi-overlay verify failed (frames %d)", frame_count);
            ret = -1;
        }
    } while (0);

    if (capture) {
        esp_capture_stop(capture);
        esp_capture_close(capture);
    }
    if (video_src) {
        free(video_src);
    }
    if (alpha_overlay) {
        free(alpha_overlay);
    }
    if (trans_overlay) {
        free(trans_overlay);
    }
    capture_use_fake_source(old_source);
    return ret;
}

#endif  /* defined(TEST_WITH_VIDEO) && (VIDEO_WIDTH > 0) */

static bool verify_test_result(capture_sys_t *capture_sys, bool dual, int flag, int duration)
{
    for (int i = 0; i < (dual ? 2 : 1); i++) {
        if (flag & TEST_RESULT_VERIFY_AUDIO) {
            if (capture_sys->run_result.audio_frame_size[i] == 0 ||
                capture_sys->run_result.audio_frame_count[i] == 0 ||
                capture_sys->run_result.audio_pts[i] == 0) {
                return false;
            }
        }
        if (flag & TEST_RESULT_VERIFY_VIDEO) {
            if (capture_sys->run_result.video_frame_count[i] == 0 ||
                capture_sys->run_result.video_frame_size[i] == 0 ||
                capture_sys->run_result.video_pts[i] == 0) {
                return false;
            }
        }
        if (flag & TEST_RESULT_VERIFY_MUXER) {
            if (capture_sys->run_result.muxer_frame_count[i] == 0 ||
                capture_sys->run_result.muxer_frame_size[i] == 0 ||
                capture_sys->run_result.muxer_pts[i] == 0) {
                return false;
            }
        }
        if ((flag & TEST_RESULT_VERIFY_AUDIO) && (flag & TEST_RESULT_VERIFY_VIDEO)) {
            if (capture_sys->run_result.pts_error[i]) {
                return false;
            }
        }
    }

    return true;
}

static bool verify_test_result_for_path(capture_sys_t *capture_sys, int i, int flag, bool has_data)
{
    if (flag & TEST_RESULT_VERIFY_AUDIO) {
        if (capture_sys->run_result.audio_frame_size[i] == 0 ||
            capture_sys->run_result.audio_frame_count[i] == 0 ||
            capture_sys->run_result.audio_pts[i] == 0) {
            // Want data but not received
            if (has_data) {
                ESP_LOGE(TAG, "Sink %d audio not received", i);
                return false;
            }
        } else if (has_data == false) {
            // Received data but unwanted
            ESP_LOGE(TAG, "Why sink %d audio received", i);
            return false;
        }
    }
    if (flag & TEST_RESULT_VERIFY_VIDEO) {
        if (capture_sys->run_result.video_frame_count[i] == 0 ||
            capture_sys->run_result.video_frame_size[i] == 0 ||
            capture_sys->run_result.video_pts[i] == 0) {
            if (has_data) {
                ESP_LOGE(TAG, "Sink %d video not received", i);
                return false;
            }
        } else if (has_data == false) {
            // Received data but unwanted
            ESP_LOGE(TAG, "Why sink %d video received", i);
            return false;
        }
    }
    if (flag & TEST_RESULT_VERIFY_MUXER) {
        if (capture_sys->run_result.muxer_frame_count[i] == 0 ||
            capture_sys->run_result.muxer_frame_size[i] == 0 ||
            capture_sys->run_result.muxer_pts[i] == 0) {
            if (has_data) {
                ESP_LOGE(TAG, "Sink %d muxer not received", i);
                return false;
            }
        } else if (has_data == false) {
            // Received data but unwanted
            ESP_LOGE(TAG, "Why sink %d muxer received", i);
            return false;
        }
    }
    return true;
}

int auto_audio_only_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_audio_only_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int auto_audio_only_bypass_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_audio_only_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_PCM,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_PCM,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int manual_audio_only_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_audio_only_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        const char *aud_elements[] = {"aud_ch_cvt", "aud_rate_cvt", "aud_enc"};
        ret = esp_capture_sink_build_pipeline(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_AUDIO,
                                              aud_elements, ELEMS(aud_elements));
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
            // We know that only need add channel convert, sample rate convert and encoder for second path
            const char *aud_elements_1[] = {"aud_ch_cvt", "aud_rate_cvt", "aud_enc"};
            ret = esp_capture_sink_build_pipeline(capture_sys.capture_sink[1], ESP_CAPTURE_STREAM_TYPE_AUDIO,
                                                  aud_elements_1, ELEMS(aud_elements_1));
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int advance_audio_only_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_advance_audio_only_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int auto_video_only_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_video_only_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (dual && capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
        esp_capture_sink_cfg_t sink_cfg = {
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
                    .width = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_VIDEO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int manual_video_only_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_video_only_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (dual && capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
        esp_capture_sink_cfg_t sink_cfg = {
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
#if CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31
        // We know that only need encoder so we only add video encoder into it
        const char *vid_elements[] = {"vid_fps_cvt", "vid_ppa", "vid_enc"};
#else
        const char *vid_elements[] = {"vid_fps_cvt", "vid_color_cvt", "vid_enc"};
#endif  /* CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31 */
        ret = esp_capture_sink_build_pipeline(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_VIDEO,
                                              vid_elements, ELEMS(vid_elements));
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
                    .width = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            // TODO need test remove venc also works?
#if CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31
            const char *vid_elements_1[] = {"vid_fps_cvt", "vid_ppa", "vid_enc"};
#else
            const char *vid_elements_1[] = {"vid_fps_cvt", "vid_scale", "vid_color_cvt", "vid_enc"};
#endif  /* CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31 */
            ret = esp_capture_sink_build_pipeline(capture_sys.capture_sink[1], ESP_CAPTURE_STREAM_TYPE_VIDEO,
                                                  vid_elements_1, ELEMS(vid_elements_1));
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_VIDEO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int advance_video_only_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_advance_video_only_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

        esp_capture_sink_cfg_t sink_cfg = {
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
                    .width = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_VIDEO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

static esp_capture_err_t capture_event_hdlr(esp_capture_event_t event, void *ctx)
{
    capture_sys_t *capture_sys = (capture_sys_t *)ctx;
    switch (event) {
        default:
            break;
        case ESP_CAPTURE_EVENT_VIDEO_PIPELINE_BUILT: {
            // Do extra setting for video pipeline here
            if (VIDEO_SINK_FMT_0 == ESP_CAPTURE_FMT_ID_H264) {
                // Setting for GOP and QOP use video encoder element
                esp_gmf_element_handle_t venc_hd = NULL;
                esp_capture_sink_get_element_by_tag(capture_sys->capture_sink[0], ESP_CAPTURE_STREAM_TYPE_VIDEO, "vid_enc", &venc_hd);
                if (venc_hd) {
                    esp_gmf_video_enc_set_bitrate(venc_hd, 2000000);
                    esp_gmf_video_enc_set_gop(venc_hd, 30);
                    esp_gmf_video_enc_set_qp(venc_hd, 10, 20);
                }
            }
            break;
        }
    }
    return ESP_CAPTURE_ERR_OK;
}

int auto_av_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (dual && capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_set_event_cb(capture_sys.capture, capture_event_hdlr, &capture_sys);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        // Do some pre-setting here
        uint32_t audio_bitrate = 48000 * 2 * 16 >> 4;
        ret = esp_capture_sink_set_bitrate(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_AUDIO, audio_bitrate);
        BREAK_ON_FAIL(ret);
        uint32_t video_bitrate = VIDEO_WIDTH * VIDEO_HEIGHT * VIDEO_FPS >> 1;
        ret = esp_capture_sink_set_bitrate(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_VIDEO, video_bitrate);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
                    .width = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
            break;
        }
        ESP_LOGW(TAG, "Rerun start and stop flow");
        // Restart
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int auto_av_path_dynamic_enable_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (dual && capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
                    .width = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        if (dual) {
            // Enable 0 and disable 1
            if (capture_sys.capture_sink[0]) {
                ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
                BREAK_ON_FAIL(ret);
            }
        }
        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);
        read_with_timeout(&capture_sys, dual, timeout);
        if (dual) {
            // Sink 0 have data sink not has
            ESP_LOGI(TAG, "Verify expect sink0 enabled sink1 disabled");
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 0, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, true));
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 1, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, false));
            esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_DISABLE);
            esp_capture_sink_enable(capture_sys.capture_sink[1], ESP_CAPTURE_RUN_MODE_ALWAYS);
        } else {
            // Sink 0 not enable yet
            ESP_LOGI(TAG, "Verify expect sink0 disabled");
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 0, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, false));
            esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        }

        read_with_timeout(&capture_sys, dual, timeout);
        if (dual) {
            // Sink 0 have data sink not has
            ESP_LOGI(TAG, "Verify expect sink0 disabled sink1 enabled");
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 0, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, false));
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 1, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, true));
            esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
            esp_capture_sink_enable(capture_sys.capture_sink[1], ESP_CAPTURE_RUN_MODE_DISABLE);
        } else {
            // Sink 0 not enable yet
            ESP_LOGI(TAG, "Verify expect sink0 enabled");
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 0, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, true));
            esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_DISABLE);
        }
        read_with_timeout(&capture_sys, dual, timeout);
        if (dual) {
            // Sink 0 have data sink not has
            ESP_LOGI(TAG, "Verify expect sink0 enable sink1 disable");
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 0, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, true));
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 1, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, false));
        } else {
            // Sink 0 not enable yet
            ESP_LOGI(TAG, "Verify expect sink0 disabled");
            BREAK_ON_FALSE(ret, verify_test_result_for_path(&capture_sys, 0, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, false));
        }
        esp_capture_stop(capture_sys.capture);
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

typedef struct {
    int   audio_count;
    int   video_count;
    int   first_audio_pts;
    int   last_audio_pts;
    int   first_video_pts;
    int   last_video_pts;
    bool  audio_pts_backward;
    bool  video_pts_backward;
} sync_phase_result_t;

static void read_av_sync_phase(capture_sys_t *capture_sys, int timeout,
                               int prev_aud_pts, int prev_vid_pts,
                               sync_phase_result_t *res)
{
    memset(res, 0, sizeof(*res));
    res->first_audio_pts = -1;
    res->last_audio_pts = prev_aud_pts;
    res->first_video_pts = -1;
    res->last_video_pts = prev_vid_pts;

    uint32_t start_time = esp_timer_get_time() / 1000;
    uint32_t cur_time = start_time;
    while (cur_time < start_time + timeout) {
        esp_capture_stream_frame_t frame = {
            .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
        };
        while (esp_capture_sink_acquire_frame(capture_sys->capture_sink[0], &frame, true) == ESP_CAPTURE_ERR_OK) {
            res->audio_count++;
            if (res->first_audio_pts < 0) {
                res->first_audio_pts = (int)frame.pts;
                ESP_LOGI(TAG, "[sync] First audio frame pts:%d (prev:%d)", (int)frame.pts, prev_aud_pts);
            }
            if (res->last_audio_pts >= 0 && (int)frame.pts < res->last_audio_pts) {
                ESP_LOGE(TAG, "[sync] Audio PTS went backward: %d < %d", (int)frame.pts, res->last_audio_pts);
                res->audio_pts_backward = true;
            }
            res->last_audio_pts = (int)frame.pts;
            esp_capture_sink_release_frame(capture_sys->capture_sink[0], &frame);
        }
        frame.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO;
        while (esp_capture_sink_acquire_frame(capture_sys->capture_sink[1], &frame, true) == ESP_CAPTURE_ERR_OK) {
            res->video_count++;
            if (res->first_video_pts < 0) {
                res->first_video_pts = (int)frame.pts;
                ESP_LOGI(TAG, "[sync] First video frame pts:%d (prev:%d)", (int)frame.pts, prev_vid_pts);
            }
            if (res->last_video_pts >= 0 && (int)frame.pts < res->last_video_pts) {
                ESP_LOGE(TAG, "[sync] Video PTS went backward: %d < %d", (int)frame.pts, res->last_video_pts);
                res->video_pts_backward = true;
            }
            res->last_video_pts = (int)frame.pts;
            esp_capture_sink_release_frame(capture_sys->capture_sink[1], &frame);
        }
        vTaskDelay(10 / portTICK_PERIOD_MS);
        cur_time = esp_timer_get_time() / 1000;
    }
    ESP_LOGW(TAG, "[sync] Audio count:%d pts:[%d..%d] Video count:%d pts:[%d..%d]",
             res->audio_count, res->first_audio_pts, res->last_audio_pts,
             res->video_count, res->first_video_pts, res->last_video_pts);
}

int auto_av_sync_dynamic_enable_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    sync_phase_result_t p1, p2, p3, p4, p5;
    int ret = 0;
    (void)dual;
    do {
        // build_av_capture_sys uses ESP_CAPTURE_SYNC_MODE_AUDIO
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

        // Sink 0: audio only
        esp_capture_sink_cfg_t aud_sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &aud_sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);

        // Sink 1: video only (use droppable format so video_frames rebasing is exercised)
        esp_capture_sink_cfg_t vid_sink_cfg = {
            .video_info = {
                .format_id = VIDEO_SINK_FMT_1,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 1, &vid_sink_cfg, &capture_sys.capture_sink[1]);
        BREAK_ON_FAIL(ret);

        // Start with both sinks enabled
        ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_sink_enable(capture_sys.capture_sink[1], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);

        // Phase 1: both audio and video running
        ESP_LOGI(TAG, "Phase 1: both audio and video enabled");
        read_av_sync_phase(&capture_sys, timeout, -1, -1, &p1);
        BREAK_ON_FALSE(ret, p1.audio_count > 0 && p1.video_count > 0);
        BREAK_ON_FALSE(ret, !p1.audio_pts_backward && !p1.video_pts_backward);
        BREAK_ON_FALSE(ret, abs(p1.last_audio_pts - p1.last_video_pts) <= PTS_TOLERANCE);

        // Phase 2: disable audio sink; sync must keep advancing for video
        ESP_LOGI(TAG, "Phase 2: disable audio sink, keep video running");
        ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_DISABLE);
        BREAK_ON_FAIL(ret);
        read_av_sync_phase(&capture_sys, timeout, -1, p1.last_video_pts, &p2);
        BREAK_ON_FALSE(ret, p2.audio_count == 0 && p2.video_count > 0);
        BREAK_ON_FALSE(ret, !p2.video_pts_backward);
        BREAK_ON_FALSE(ret, p2.last_video_pts > p1.last_video_pts + timeout / 2);

        // Phase 3: re-enable audio sink; audio must follow video without pulling sync back
        ESP_LOGI(TAG, "Phase 3: re-enable audio sink while video keeps running");
        ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);
        read_av_sync_phase(&capture_sys, timeout, p1.last_audio_pts, p2.last_video_pts, &p3);
        BREAK_ON_FALSE(ret, p3.audio_count > 0 && p3.video_count > 0);
        BREAK_ON_FALSE(ret, !p3.audio_pts_backward && !p3.video_pts_backward);
        BREAK_ON_FALSE(ret, p3.first_audio_pts + PTS_TOLERANCE >= p2.last_video_pts);
        BREAK_ON_FALSE(ret, abs(p3.last_audio_pts - p3.last_video_pts) <= PTS_TOLERANCE);

        // Phase 4: disable video sink; audio keeps running and advancing PTS
        ESP_LOGI(TAG, "Phase 4: disable video sink, keep audio running");
        ret = esp_capture_sink_enable(capture_sys.capture_sink[1], ESP_CAPTURE_RUN_MODE_DISABLE);
        BREAK_ON_FAIL(ret);
        read_av_sync_phase(&capture_sys, timeout, p3.last_audio_pts, -1, &p4);
        BREAK_ON_FALSE(ret, p4.video_count == 0 && p4.audio_count > 0);
        BREAK_ON_FALSE(ret, !p4.audio_pts_backward);
        BREAK_ON_FALSE(ret, p4.last_audio_pts > p3.last_audio_pts + timeout / 2);

        // Phase 5: re-enable video sink; video must follow audio smoothly
        ESP_LOGI(TAG, "Phase 5: re-enable video sink while audio keeps running");
        ret = esp_capture_sink_enable(capture_sys.capture_sink[1], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);
        read_av_sync_phase(&capture_sys, timeout, p4.last_audio_pts, p3.last_video_pts, &p5);
        BREAK_ON_FALSE(ret, p5.audio_count > 0 && p5.video_count > 0);
        BREAK_ON_FALSE(ret, !p5.audio_pts_backward && !p5.video_pts_backward);
        BREAK_ON_FALSE(ret, p5.first_video_pts + PTS_TOLERANCE >= p4.last_audio_pts);
        BREAK_ON_FALSE(ret, abs(p5.last_audio_pts - p5.last_video_pts) <= PTS_TOLERANCE);

        esp_capture_stop(capture_sys.capture);
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int rapid_start_stop_race_test(int iterations)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    const int delays_ms[] = {0, 1, 2, 5, 10, 20, 40, 60, 80, 100, 120};
    do {
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_G711U,
                .sample_rate = 16000,
                .channel = 1,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);

        for (int i = 0; i < iterations; i++) {
            int delay_ms = delays_ms[i % (ELEMS(delays_ms))];
            ESP_LOGI(TAG, "rapid_start_stop iter %d/%d delay %d ms", i + 1, iterations, delay_ms);
            ret = esp_capture_start(capture_sys.capture);
            BREAK_ON_FAIL(ret);
            if (delay_ms > 0) {
                vTaskDelay(pdMS_TO_TICKS(delay_ms));
            }
            ret = esp_capture_stop(capture_sys.capture);
            BREAK_ON_FAIL(ret);
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

typedef struct {
    esp_capture_sink_handle_t sink;
    volatile bool             stop;
    volatile int              rx_frames;
    volatile int              canary_ticks;
    SemaphoreHandle_t         done_sem;
} multi_consumer_ctx_t;

static void cpu0_canary_task(void *arg)
{
    multi_consumer_ctx_t *ctx = (multi_consumer_ctx_t *)arg;
    while (!ctx->stop) {
        ctx->canary_ticks++;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    xSemaphoreGive(ctx->done_sem);
    vTaskDelete(NULL);
}

static void msg_q_consumer_task(void *arg)
{
    multi_consumer_ctx_t *ctx = (multi_consumer_ctx_t *)arg;
    while (!ctx->stop) {
        esp_capture_stream_frame_t frame = {
            .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
        };
        esp_capture_err_t ret = esp_capture_sink_acquire_frame(ctx->sink, &frame, false);
        if (ret == ESP_CAPTURE_ERR_OK) {
            ctx->rx_frames++;
            esp_capture_sink_release_frame(ctx->sink, &frame);
        } else if (ctx->stop) {
            break;
        }
    }
    xSemaphoreGive(ctx->done_sem);
    vTaskDelete(NULL);
}

int msg_q_multi_consumer_test(int timeout_ms)
{
    capture_sys_t capture_sys = {0};
    multi_consumer_ctx_t ctx = {0};
    int ret = 0;
    do {
        capture_sys.aud_src = create_audio_source(false);
        BREAK_ON_FALSE(ret, capture_sys.aud_src != NULL);
        esp_capture_cfg_t capture_cfg = {
            .audio_src = capture_sys.aud_src,
        };
        esp_capture_open(&capture_cfg, &capture_sys.capture);
        BREAK_ON_FALSE(ret, capture_sys.capture != NULL);
        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_G711U,
                .sample_rate = 16000,
                .channel = 1,
                .bits_per_sample = 16,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);

        ctx.sink = capture_sys.capture_sink[0];
        ctx.done_sem = xSemaphoreCreateCounting(3, 0);
        BREAK_ON_FALSE(ret, ctx.done_sem != NULL);

        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);

        ESP_LOGI(TAG, "Spawning canary (prio 1) and 2 blocking consumers (prio 20) on core 0");
        BaseType_t ok0 = xTaskCreatePinnedToCore(cpu0_canary_task, "mc_canary", 2048, &ctx, 1, NULL, 0);
        BaseType_t ok1 = xTaskCreatePinnedToCore(msg_q_consumer_task, "mc_aud_0", 4096, &ctx, 20, NULL, 0);
        BaseType_t ok2 = xTaskCreatePinnedToCore(msg_q_consumer_task, "mc_aud_1", 4096, &ctx, 20, NULL, 0);
        BREAK_ON_FALSE(ret, ok0 == pdPASS && ok1 == pdPASS && ok2 == pdPASS);

        vTaskDelay(pdMS_TO_TICKS(timeout_ms));
        ctx.stop = true;
        esp_capture_stop(capture_sys.capture);
        for (int i = 0; i < 3; i++) {
            xSemaphoreTake(ctx.done_sem, pdMS_TO_TICKS(2000));
        }
        ESP_LOGI(TAG, "msg_q_multi_consumer_test rx_frames:%d canary_ticks:%d", (int)ctx.rx_frames, (int)ctx.canary_ticks);
        BREAK_ON_FALSE(ret, ctx.rx_frames > 0);
        BREAK_ON_FALSE(ret, ctx.canary_ticks > timeout_ms / 25);
    } while (0);
    if (ctx.done_sem) {
        vSemaphoreDelete(ctx.done_sem);
    }
    destroy_capture_sys(&capture_sys);
    return ret;
}

int non_pcm_fake_aud_pts_test(int timeout_ms)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    const uint32_t start_pts = 500;
    const uint32_t step_ms = 40;
    do {
        // Non-PCM fake source starts at 500ms and advances by 40ms/frame (distinct from calc_audio_pts 10ms)
        capture_sys.aud_src = esp_capture_new_audio_fake_src_non_pcm(ESP_CAPTURE_FMT_ID_G711A, start_pts, step_ms);
        BREAK_ON_FALSE(ret, capture_sys.aud_src != NULL);
        esp_capture_cfg_t capture_cfg = {
            .sync_mode = ESP_CAPTURE_SYNC_MODE_AUDIO,
            .audio_src = capture_sys.aud_src,
        };
        esp_capture_open(&capture_cfg, &capture_sys.capture);
        BREAK_ON_FALSE(ret, capture_sys.capture != NULL);

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_G711A,
                .sample_rate = 8000,
                .channel = 1,
                .bits_per_sample = 8,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);

        int count = 0;
        uint32_t prev_pts = 0;
        uint32_t first_pts = 0;
        uint32_t t0 = esp_timer_get_time() / 1000;
        while ((uint32_t)(esp_timer_get_time() / 1000) < t0 + (uint32_t)timeout_ms) {
            esp_capture_stream_frame_t frame = {
                .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
            };
            while (esp_capture_sink_acquire_frame(capture_sys.capture_sink[0], &frame, true) == ESP_CAPTURE_ERR_OK) {
                uint32_t expected = start_pts + (uint32_t)count * step_ms;
                if (count == 0) {
                    first_pts = frame.pts;
                    ESP_LOGI(TAG, "[non-pcm] first pts:%u (expected:%u)", (unsigned)frame.pts, (unsigned)expected);
                }
                if (frame.pts != expected) {
                    ESP_LOGE(TAG, "[non-pcm] frame %d pts:%u != expected:%u", count, (unsigned)frame.pts, (unsigned)expected);
                    ret = -1;
                }
                if (count > 0 && (frame.pts - prev_pts) != step_ms) {
                    ESP_LOGE(TAG, "[non-pcm] delta %u != %u", (unsigned)(frame.pts - prev_pts), (unsigned)step_ms);
                    ret = -1;
                }
                prev_pts = frame.pts;
                count++;
                esp_capture_sink_release_frame(capture_sys.capture_sink[0], &frame);
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        esp_capture_stop(capture_sys.capture);
        ESP_LOGW(TAG, "[non-pcm] count:%d first:%u last:%u", count, (unsigned)first_pts, (unsigned)prev_pts);
        BREAK_ON_FALSE(ret, count >= 5);
        BREAK_ON_FALSE(ret, ret == 0);
    } while (0);
    destroy_capture_sys(&capture_sys);
    if (ret != 0) {
        return ret;
    }

    // Rebase check: non-PCM source with non-zero start_pts (200ms) whose first frame arrives late (320ms).
    // Fixed: base_pts = cur_pts - 200 so first frame aligns to ~cur_pts (~320ms), not cur_pts + 200 (~520ms).
    const uint32_t lag_start_pts = 200;
    const uint32_t lag_step_ms = 320;
    do {
        capture_sys.aud_src = esp_capture_new_audio_fake_src_non_pcm(ESP_CAPTURE_FMT_ID_G711A, lag_start_pts, lag_step_ms);
        BREAK_ON_FALSE(ret, capture_sys.aud_src != NULL);
        esp_capture_cfg_t capture_cfg = {
            .sync_mode = ESP_CAPTURE_SYNC_MODE_AUDIO,
            .audio_src = capture_sys.aud_src,
        };
        esp_capture_open(&capture_cfg, &capture_sys.capture);
        BREAK_ON_FALSE(ret, capture_sys.capture != NULL);
        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_G711A,
                .sample_rate = 8000,
                .channel = 1,
                .bits_per_sample = 8,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);
        uint32_t t0 = esp_timer_get_time() / 1000;
        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);
        int count = 0;
        uint32_t first_pts = 0, prev_pts = 0;
        while (count < 2 && (uint32_t)(esp_timer_get_time() / 1000) < t0 + 1000) {
            esp_capture_stream_frame_t frame = {
                .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
            };
            while (esp_capture_sink_acquire_frame(capture_sys.capture_sink[0], &frame, true) == ESP_CAPTURE_ERR_OK) {
                uint32_t elapsed = (uint32_t)(esp_timer_get_time() / 1000) - t0;
                if (count == 0) {
                    first_pts = frame.pts;
                    ESP_LOGI(TAG, "[non-pcm lag] first pts:%u elapsed:%u", (unsigned)frame.pts, (unsigned)elapsed);
                    if (frame.pts > elapsed + 80) {
                        ESP_LOGE(TAG, "[non-pcm lag] first pts %u overshot elapsed %u", (unsigned)frame.pts, (unsigned)elapsed);
                        ret = -1;
                    }
                } else if ((frame.pts - prev_pts) != lag_step_ms) {
                    ESP_LOGE(TAG, "[non-pcm lag] delta %u != %u", (unsigned)(frame.pts - prev_pts), (unsigned)lag_step_ms);
                    ret = -1;
                }
                prev_pts = frame.pts;
                count++;
                esp_capture_sink_release_frame(capture_sys.capture_sink[0], &frame);
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        esp_capture_stop(capture_sys.capture);
        ESP_LOGW(TAG, "[non-pcm lag] count:%d first:%u last:%u", count, (unsigned)first_pts, (unsigned)prev_pts);
        BREAK_ON_FALSE(ret, count >= 2);
        BREAK_ON_FALSE(ret, ret == 0);
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

static void drain_sink_cache_streams(capture_sys_t *capture_sys,
                                     int *aud_cnt, int *vid_cnt, int *mux_cnt, uint32_t *mux_bytes,
                                     int *last_aud_pts, int *last_vid_pts, int *last_mux_pts,
                                     int *max_aud_gap, int *max_vid_gap, bool *pts_err)
{
    esp_capture_stream_frame_t frame = {
        .stream_type = ESP_CAPTURE_STREAM_TYPE_AUDIO,
    };
    while (esp_capture_sink_acquire_frame(capture_sys->capture_sink[0], &frame, true) == ESP_CAPTURE_ERR_OK) {
        if (*last_aud_pts >= 0) {
            int gap = (int)frame.pts - *last_aud_pts;
            if (gap < 0) {
                ESP_LOGE(TAG, "[cache] Audio PTS went backward: %d < %d", (int)frame.pts, *last_aud_pts);
                *pts_err = true;
            } else if (gap > *max_aud_gap) {
                *max_aud_gap = gap;
            }
        }
        *last_aud_pts = (int)frame.pts;
        (*aud_cnt)++;
        esp_capture_sink_release_frame(capture_sys->capture_sink[0], &frame);
    }
    frame.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO;
    while (esp_capture_sink_acquire_frame(capture_sys->capture_sink[0], &frame, true) == ESP_CAPTURE_ERR_OK) {
        if (*last_vid_pts >= 0) {
            int gap = (int)frame.pts - *last_vid_pts;
            if (gap < 0) {
                ESP_LOGE(TAG, "[cache] Video PTS went backward: %d < %d", (int)frame.pts, *last_vid_pts);
                *pts_err = true;
            } else if (gap > *max_vid_gap) {
                *max_vid_gap = gap;
            }
        }
        *last_vid_pts = (int)frame.pts;
        (*vid_cnt)++;
        esp_capture_sink_release_frame(capture_sys->capture_sink[0], &frame);
    }
    frame.stream_type = ESP_CAPTURE_STREAM_TYPE_MUXER;
    while (esp_capture_sink_acquire_frame(capture_sys->capture_sink[0], &frame, true) == ESP_CAPTURE_ERR_OK) {
        if (*last_mux_pts >= 0 && (int)frame.pts + PTS_TOLERANCE < *last_mux_pts) {
            ESP_LOGE(TAG, "[cache] Muxer PTS went backward: %d < %d", (int)frame.pts, *last_mux_pts);
            *pts_err = true;
        }
        if ((int)frame.pts > *last_mux_pts) {
            *last_mux_pts = (int)frame.pts;
        }
        (*mux_cnt)++;
        *mux_bytes += frame.size;
        esp_capture_sink_release_frame(capture_sys->capture_sink[0], &frame);
    }
}

int sink_cache_pending_test(int pending_ms, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    (void)dual;
    do {
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);

        ts_muxer_config_t ts_cfg = {
            .base_config = {
                .muxer_type = ESP_MUXER_TYPE_TS,
            },
        };
        esp_capture_muxer_cfg_t muxer_cfg = {
            .base_config = &ts_cfg.base_config,
            .cfg_size = sizeof(ts_cfg),
        };
        ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[0], &muxer_cfg);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cache_cfg_t bad_cache_cfg = {
            .audio_q_num = 1,
        };
        BREAK_ON_FALSE(ret, esp_capture_sink_set_cache(capture_sys.capture_sink[0], &bad_cache_cfg) == ESP_CAPTURE_ERR_INVALID_ARG);
        bad_cache_cfg.audio_q_num = 256;
        BREAK_ON_FALSE(ret, esp_capture_sink_set_cache(capture_sys.capture_sink[0], &bad_cache_cfg) == ESP_CAPTURE_ERR_INVALID_ARG);
        bad_cache_cfg.audio_q_num = 0;
        bad_cache_cfg.video_q_num = 1;
        BREAK_ON_FALSE(ret, esp_capture_sink_set_cache(capture_sys.capture_sink[0], &bad_cache_cfg) == ESP_CAPTURE_ERR_INVALID_ARG);
        bad_cache_cfg.video_q_num = 256;
        BREAK_ON_FALSE(ret, esp_capture_sink_set_cache(capture_sys.capture_sink[0], &bad_cache_cfg) == ESP_CAPTURE_ERR_INVALID_ARG);

        esp_capture_sink_cache_cfg_t cache_cfg = {
            .audio_q_num = 60,
            .audio_cache_size = 64 * 1024,
            .video_q_num = 30,
            .video_cache_size = 1024 * 1024,
            .muxer_cache_size = 1024 * 1024,
        };
        ret = esp_capture_sink_set_cache(capture_sys.capture_sink[0], &cache_cfg);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
        ret = esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        BREAK_ON_FAIL(ret);
        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);

        // Must reject cache reconfiguration after capture start
        esp_capture_err_t late_ret = esp_capture_sink_set_cache(capture_sys.capture_sink[0], &cache_cfg);
        BREAK_ON_FALSE(ret, late_ret == ESP_CAPTURE_ERR_INVALID_STATE);

        int aud_cnt = 0, vid_cnt = 0, mux_cnt = 0;
        uint32_t mux_bytes = 0;
        int last_aud_pts = -1, last_vid_pts = -1, last_mux_pts = -1;
        int max_aud_gap = 0, max_vid_gap = 0;
        bool pts_err = false;

        // Phase 1: warmup for 250ms while draining all three streams
        uint32_t t0 = esp_timer_get_time() / 1000;
        while ((uint32_t)(esp_timer_get_time() / 1000) < t0 + 250) {
            drain_sink_cache_streams(&capture_sys, &aud_cnt, &vid_cnt, &mux_cnt, &mux_bytes,
                                     &last_aud_pts, &last_vid_pts, &last_mux_pts,
                                     &max_aud_gap, &max_vid_gap, &pts_err);
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        int aud_before = aud_cnt, vid_before = vid_cnt, mux_before = mux_cnt;
        uint32_t mux_bytes_before = mux_bytes;
        ESP_LOGI(TAG, "[cache] warmup done: aud=%d (pts=%d) vid=%d (pts=%d) mux=%d (%u B)",
                 aud_before, last_aud_pts, vid_before, last_vid_pts, mux_before, (unsigned)mux_bytes_before);

        // Phase 2: stop consuming audio, video, and muxer for pending_ms (500ms)
        vTaskDelay(pdMS_TO_TICKS(pending_ms));

        // Phase 3: immediate single burst drain right after stall
        drain_sink_cache_streams(&capture_sys, &aud_cnt, &vid_cnt, &mux_cnt, &mux_bytes,
                                 &last_aud_pts, &last_vid_pts, &last_mux_pts,
                                 &max_aud_gap, &max_vid_gap, &pts_err);
        int aud_burst = aud_cnt - aud_before;
        int vid_burst = vid_cnt - vid_before;
        int mux_burst = mux_cnt - mux_before;
        uint32_t mux_burst_bytes = mux_bytes - mux_bytes_before;
        ESP_LOGW(TAG, "[cache] burst after %dms pause: aud=%d vid=%d mux=%d (%u B) max_gap(A=%d,V=%d)",
                 pending_ms, aud_burst, vid_burst, mux_burst, (unsigned)mux_burst_bytes, max_aud_gap, max_vid_gap);

        // Finish draining for 250ms more to catch any delayed discontinuity
        t0 = esp_timer_get_time() / 1000;
        while ((uint32_t)(esp_timer_get_time() / 1000) < t0 + 250) {
            drain_sink_cache_streams(&capture_sys, &aud_cnt, &vid_cnt, &mux_cnt, &mux_bytes,
                                     &last_aud_pts, &last_vid_pts, &last_mux_pts,
                                     &max_aud_gap, &max_vid_gap, &pts_err);
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        esp_capture_stop(capture_sys.capture);

        ESP_LOGW(TAG, "[cache] total: aud=%d (pts=%d, max_gap=%d) vid=%d (pts=%d, max_gap=%d) mux=%d (%u B, pts=%d)",
                 aud_cnt, last_aud_pts, max_aud_gap, vid_cnt, last_vid_pts, max_vid_gap,
                 mux_cnt, (unsigned)mux_bytes, last_mux_pts);
        BREAK_ON_FALSE(ret, !pts_err);
        BREAK_ON_FALSE(ret, aud_burst >= 10);
        BREAK_ON_FALSE(ret, vid_burst >= 5);
        BREAK_ON_FALSE(ret, mux_burst_bytes > 0);
        BREAK_ON_FALSE(ret, max_aud_gap <= 80);
        BREAK_ON_FALSE(ret, max_vid_gap <= 150);

        // Phase 4: reconfigure cache + switch to video-only muxer mask after stop
        // Covers shared muxer_q not being aborted/drained when audio muxer port is disabled
        muxer_cfg.muxer_mask = ESP_CAPTURE_MUXER_MASK_VIDEO;
        ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[0], &muxer_cfg);
        BREAK_ON_FAIL(ret);
        cache_cfg.audio_q_num = 40;
        cache_cfg.video_q_num = 25;
        ret = esp_capture_sink_set_cache(capture_sys.capture_sink[0], &cache_cfg);
        BREAK_ON_FAIL(ret);
        esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);
        aud_cnt = 0;
        vid_cnt = 0;
        mux_cnt = 0;
        mux_bytes = 0;
        last_aud_pts = -1;
        last_vid_pts = -1;
        last_mux_pts = -1;
        max_aud_gap = 0;
        max_vid_gap = 0;
        pts_err = false;
        t0 = esp_timer_get_time() / 1000;
        while ((uint32_t)(esp_timer_get_time() / 1000) < t0 + 1500) {
            drain_sink_cache_streams(&capture_sys, &aud_cnt, &vid_cnt, &mux_cnt, &mux_bytes,
                                     &last_aud_pts, &last_vid_pts, &last_mux_pts,
                                     &max_aud_gap, &max_vid_gap, &pts_err);
            if (aud_cnt > 0 && vid_cnt > 0 && mux_cnt > 0 && mux_bytes > 0) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        esp_capture_stop(capture_sys.capture);
        ESP_LOGW(TAG, "[cache] video-only muxer mask: aud=%d vid=%d mux=%d (%u B)",
                 aud_cnt, vid_cnt, mux_cnt, (unsigned)mux_bytes);
        BREAK_ON_FALSE(ret, !pts_err);
        BREAK_ON_FALSE(ret, aud_cnt > 0 && vid_cnt > 0 && mux_cnt > 0 && mux_bytes > 0);
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int manual_av_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (dual && capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        const char *aud_elements[] = {"aud_ch_cvt", "aud_rate_cvt", "aud_enc"};
        ret = esp_capture_sink_build_pipeline(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_AUDIO,
                                              aud_elements, ELEMS(aud_elements));
        BREAK_ON_FAIL(ret);
#if CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31
        const char *vid_elements[] = {"vid_ppa", "vid_fps_cvt", "vid_enc"};
#else
        const char *vid_elements[] = {"vid_fps_cvt", "vid_color_cvt", "vid_enc"};
#endif  /* CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31 */
        ret = esp_capture_sink_build_pipeline(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_VIDEO,
                                              vid_elements, ELEMS(vid_elements));
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
                    .width = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            const char *aud_elements_1[] = {"aud_ch_cvt", "aud_rate_cvt", "aud_enc"};
            ret = esp_capture_sink_build_pipeline(capture_sys.capture_sink[1], ESP_CAPTURE_STREAM_TYPE_AUDIO,
                                                  aud_elements_1, ELEMS(aud_elements_1));
            BREAK_ON_FAIL(ret);
            // We know that only need encoder so we only add video encoder into it
#if CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31
            const char *vid_elements_1[] = {"vid_ppa", "vid_fps_cvt", "vid_ppa", "vid_enc"};
#else
            const char *vid_elements_1[] = {"vid_fps_cvt", "vid_scale", "vid_color_cvt", "vid_enc"};
#endif  /* CONFIG_IDF_TARGET_ESP32P4 || CONFIG_IDF_TARGET_ESP32S31*/
            ret = esp_capture_sink_build_pipeline(capture_sys.capture_sink[1], ESP_CAPTURE_STREAM_TYPE_VIDEO,
                                                  vid_elements_1, ELEMS(vid_elements_1));
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
            break;
        }
        // Restart again
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int advance_av_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_advance_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
                    .width = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int auto_av_muxer_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
        // Video source force to output RGB565 for currently not support convert from YUV422 to RGB565 use esp_camera
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (dual && capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 16000,
                .channel = 1,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        // Currently only callback to user not store into file so not set url pattern
        ts_muxer_config_t ts_cfg = {
            .base_config = {
                .muxer_type = ESP_MUXER_TYPE_TS,
            },
        };
        esp_capture_muxer_cfg_t muxer_cfg = {
            .base_config = &ts_cfg.base_config,
            .cfg_size = sizeof(ts_cfg),
        };
        ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[0], &muxer_cfg);
        BREAK_ON_FAIL(ret);
        esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_AAC,
                    .sample_rate = 32000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
#ifdef CONFIG_IDF_TARGET_ESP32P4
                    .width = VIDEO_WIDTH / 2,
                    .height = VIDEO_HEIGHT / 2,
#else
                    .width  = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
            ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[1], &muxer_cfg);
            BREAK_ON_FAIL(ret);
            esp_capture_sink_enable_muxer(capture_sys.capture_sink[1], true);
        }
        esp_capture_enable_perf_monitor(true);
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        esp_capture_enable_perf_monitor(false);
        // Check for out
        if (!verify_test_result(&capture_sys, dual,
                                TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO | TEST_RESULT_VERIFY_MUXER,
                                timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int advance_av_muxer_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        // Build up capture system
        ret = build_advance_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);
#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 16000,
                .channel = 1,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        // Currently only callback to user not store into file so not set url pattern
        ts_muxer_config_t ts_cfg = {
            .base_config = {
                .muxer_type = ESP_MUXER_TYPE_TS,
            },
        };
        esp_capture_muxer_cfg_t muxer_cfg = {
            .base_config = &ts_cfg.base_config,
            .cfg_size = sizeof(ts_cfg),
        };
        ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[0], &muxer_cfg);
        BREAK_ON_FAIL(ret);
        esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_AAC,
                    .sample_rate = 32000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
                .video_info = {
                    .format_id = VIDEO_SINK_FMT_1,
#ifdef CONFIG_IDF_TARGET_ESP32P4
                    .width = VIDEO_WIDTH / 2,
                    .height = VIDEO_HEIGHT / 2,
#else
                    .width  = VIDEO_WIDTH,
                    .height = VIDEO_HEIGHT,
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
                    .fps = VIDEO_FPS / 2,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
            ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[1], &muxer_cfg);
            BREAK_ON_FAIL(ret);
            esp_capture_sink_enable_muxer(capture_sys.capture_sink[1], true);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual,
                                TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO | TEST_RESULT_VERIFY_MUXER,
                                timeout)) {
            ESP_LOGE(TAG, "Failed to verify frame and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int dynamic_enable_muxer_after_start(int timeout, bool dual_path)
{
    if (skip_storage_test) {
        ESP_LOGW(TAG, "Skip %s test", __func__);
        return 0;
    }
    capture_sys_t capture_sys = {0};
    int ret = 0;
    file_start_slice = 0;
    file_end_slice = -1;
    do {
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 16000,
                .channel = 1,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cfg_t sink_cfg_1 = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 32000,
                .channel = 1,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_1,
#ifdef CONFIG_IDF_TARGET_ESP32P4
                .width = VIDEO_WIDTH / 2,
                .height = VIDEO_HEIGHT / 2,
#else
                .width  = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
                .fps = VIDEO_FPS / 2,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
        BREAK_ON_FAIL(ret);

        // Save record content into MP4 container, all data consumed by muxer only
        ts_muxer_config_t ts_cfg = {
            .base_config = {
                .muxer_type = ESP_MUXER_TYPE_TS,
                .url_pattern = storage_slice_hdlr,
                .slice_duration = 60000,
            },
        };
        esp_capture_muxer_cfg_t muxer_cfg = {
            .base_config = &ts_cfg.base_config,
            .cfg_size = sizeof(ts_cfg),
            .muxer_mask = ESP_CAPTURE_MUXER_MASK_VIDEO,  // Only mux for video
        };
        ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[0], &muxer_cfg);
        BREAK_ON_FAIL(ret);
        esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
        esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        esp_capture_sink_enable(capture_sys.capture_sink[1], ESP_CAPTURE_RUN_MODE_ALWAYS);
        // Start capture
        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);
        for (int i = 0; i < 3; i++) {
            // Read when muxer enabled
            read_with_timeout(&capture_sys, true, timeout);
            esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], false);
            if (!verify_test_result(&capture_sys, true,
                                    TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO,
                                    timeout)) {
                ESP_LOGE(TAG, "Audio or video not received when mux on loop %d", i);
                ret = -1;
                break;
            }
            if (file_end_slice == -1 || check_file_size(file_end_slice) == 0) {
                ESP_LOGE(TAG, "File not generated on loop %d", i);
                ret = -1;
                break;
            }
            file_end_slice = -1;
            read_with_timeout(&capture_sys, true, timeout);
            if (!verify_test_result(&capture_sys, true,
                                    TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO,
                                    timeout)) {
                ESP_LOGE(TAG, "Audio or video not received after mux stop on loop %d", i);
                ret = -1;
            }
            if (file_end_slice != -1) {
                ESP_LOGE(TAG, "File generated not expected on loop %d", i);
                ret = -1;
                break;
            }
            file_end_slice = -1;
            esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
        }
        BREAK_ON_FAIL(ret);

    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

int dynamic_setup_after_start(int timeout, bool dual_path)
{
    if (skip_storage_test) {
        ESP_LOGW(TAG, "Skip %s test", __func__);
        return 0;
    }
    capture_sys_t capture_sys = {0};
    int ret = 0;
    file_start_slice = 0;
    file_end_slice = -1;
    do {
        ret = build_av_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

#ifndef CONFIG_IDF_TARGET_ESP32P4
        if (capture_sys.vid_src) {
            esp_capture_video_info_t fixed_caps = {
                .format_id = ESP_CAPTURE_FMT_ID_RGB565,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            };
            capture_sys.vid_src->set_fixed_caps(capture_sys.vid_src, &fixed_caps);
        }
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 16000,
                .channel = 1,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_0,
                .width = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
                .fps = VIDEO_FPS,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);

        esp_capture_sink_cfg_t sink_cfg_1 = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 32000,
                .channel = 1,
                .bits_per_sample = 16,
            },
            .video_info = {
                .format_id = VIDEO_SINK_FMT_1,
#ifdef CONFIG_IDF_TARGET_ESP32P4
                .width = VIDEO_WIDTH / 2,
                .height = VIDEO_HEIGHT / 2,
#else
                .width  = VIDEO_WIDTH,
                .height = VIDEO_HEIGHT,
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */
                .fps = VIDEO_FPS / 2,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
        BREAK_ON_FAIL(ret);

        // Save record content into MP4 container, all data consumed by muxer only
        mp4_muxer_config_t mp4_cfg = {
            .base_config = {
                .muxer_type = ESP_MUXER_TYPE_MP4,
                .url_pattern = storage_slice_hdlr,
                .slice_duration = 60000,
            },
        };
        esp_capture_muxer_cfg_t muxer_cfg = {
            .base_config = &mp4_cfg.base_config,
            .cfg_size = sizeof(mp4_cfg),
            .muxer_mask = ESP_CAPTURE_MUXER_MASK_VIDEO,  // Only mux for video
        };
        ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[0], &muxer_cfg);
        BREAK_ON_FAIL(ret);
        // Some of video data is dropped during muxer for IDR frame not found yet
        esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
        // Not allow get audio video stream data
        esp_capture_sink_disable_stream(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_AUDIO);
        esp_capture_sink_disable_stream(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_VIDEO);
        esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        esp_capture_sink_enable(capture_sys.capture_sink[1], ESP_CAPTURE_RUN_MODE_ALWAYS);
        // Start capture
        ret = esp_capture_start(capture_sys.capture);
        BREAK_ON_FAIL(ret);
        int loop_count = 3;
        for (int i = 0; i < loop_count; i++) {
            // Read when muxer enabled
            read_with_timeout(&capture_sys, true, timeout);
            ESP_LOGI(TAG, "Sink 0 muxer enable audio video disable, sink1 audio video enabled on loop %d", i);

            // Disable sink and setup again
            esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_DISABLE);
            if (!verify_test_result_for_path(&capture_sys, 0,
                                             TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, false)) {
                ESP_LOGE(TAG, "Audio video received not expected when disabled on loop %d", i);
                ret = -1;
                break;
            }
            if (!verify_test_result_for_path(&capture_sys, 1,
                                             TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, true)) {
                ESP_LOGE(TAG, "Audio video not received before re_setup on loop %d", i);
                ret = -1;
                break;
            }
            if (file_end_slice == -1 || check_file_size(file_end_slice) == 0) {
                ESP_LOGE(TAG, "File not generated on loop %d", i);
                ret = -1;
                break;
            }
            file_end_slice = -1;

            // Reconfiguration and enable again
            esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
            // Disable muxer
            esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], false);
            esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
            read_with_timeout(&capture_sys, true, timeout);

            // Disable sink and setup again
            esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_DISABLE);
            if (!verify_test_result_for_path(&capture_sys, 0,
                                             TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, true)) {
                ESP_LOGE(TAG, "Audio video not received when enable again on loop %d", i);
                ret = -1;
                break;
            }
            if (!verify_test_result_for_path(&capture_sys, 1,
                                             TEST_RESULT_VERIFY_VIDEO | TEST_RESULT_VERIFY_AUDIO, true)) {
                ESP_LOGE(TAG, "Audio video not received after configure sink0 on loop %d", i);
                ret = -1;
                break;
            }
            if (file_end_slice != -1) {
                ESP_LOGE(TAG, "File generated when mux disabled on loop %d", i);
                ret = -1;
                break;
            }
            if (i == loop_count - 1) {
                break;
            }
            // Test for change muxer type and enable sink again
            file_end_slice = -1;
            ts_muxer_config_t ts_cfg = {
                .base_config = {
                    .muxer_type = ESP_MUXER_TYPE_TS,
                    .url_pattern = storage_slice_hdlr,
                },
            };
            esp_capture_muxer_cfg_t ts_muxer_cfg = {
                .base_config = &ts_cfg.base_config,
                .cfg_size = sizeof(ts_cfg),
            };
            ret = esp_capture_sink_add_muxer(capture_sys.capture_sink[0], (i & 1) ? &muxer_cfg : &ts_muxer_cfg);
            BREAK_ON_FAIL(ret);
            esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
            esp_capture_sink_disable_stream(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_AUDIO);
            esp_capture_sink_disable_stream(capture_sys.capture_sink[0], ESP_CAPTURE_STREAM_TYPE_VIDEO);
            esp_capture_sink_enable_muxer(capture_sys.capture_sink[0], true);
            esp_capture_sink_enable(capture_sys.capture_sink[0], ESP_CAPTURE_RUN_MODE_ALWAYS);
        }
        BREAK_ON_FAIL(ret);
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}

#ifdef TEST_WITH_VIDEO

/* Functional decode-path cases: keep modest size so later tests still have heap. */
#define DEC_TEST_W        320
#define DEC_TEST_H        240
#define DEC_TEST_FPS      10
#define DEC_TEST_TIMEOUT  (10000)

/* Full-speed decode perf only (1080p on P4). */
#ifdef CONFIG_IDF_TARGET_ESP32P4
#define PERF_TEST_W    1920
#define PERF_TEST_H    1080
#define PERF_TEST_FPS  30
#else
#define PERF_TEST_W    DEC_TEST_W
#define PERF_TEST_H    DEC_TEST_H
#define PERF_TEST_FPS  DEC_TEST_FPS
#endif  /* CONFIG_IDF_TARGET_ESP32P4 */

typedef struct {
    esp_capture_video_src_if_t *vid_src;
    esp_capture_handle_t        capture;
    esp_capture_sink_handle_t   net_sink;
    esp_capture_sink_handle_t   preview_sink;
} decode_cap_ctx_t;

static uint32_t decodec_get_raw_image_size(esp_capture_format_id_t fmt, int w, int h)
{
    esp_video_codec_resolution_t res = {.width = w, .height = h};
    return esp_video_codec_get_image_size((esp_video_codec_pixel_fmt_t)fmt, &res);
}

static void decode_cap_destroy(decode_cap_ctx_t *m)
{
    if (m->capture) {
        esp_capture_close(m->capture);
        m->capture = NULL;
    }
    m->net_sink = NULL;
    m->preview_sink = NULL;
}

static int decode_cap_open_mjpeg_src_ex(decode_cap_ctx_t *m, const uint8_t *mjpeg, uint32_t mjlen,
                                        int width, int height, int fps)
{
    m->vid_src = esp_capture_new_video_fake_src(2);
    if (m->vid_src == NULL) {
        return -1;
    }
    do {
        esp_capture_video_info_t caps = {
            .format_id = ESP_CAPTURE_FMT_ID_MJPEG,
            .width = width,
            .height = height,
            .fps = fps,
        };
        if (m->vid_src->set_fixed_caps(m->vid_src, &caps) != ESP_CAPTURE_ERR_OK) {
            break;
        }
        if (esp_capture_fake_vid_src_set_fixed_image(m->vid_src, &caps, mjpeg, mjlen) != ESP_CAPTURE_ERR_OK) {
            break;
        }
        return 0;
    } while (0);
    free(m->vid_src);
    m->vid_src = NULL;
    return -1;
}

static int decode_cap_open_mjpeg_src(decode_cap_ctx_t *m, const uint8_t *mjpeg, uint32_t mjlen)
{
    return decode_cap_open_mjpeg_src_ex(m, mjpeg, mjlen, DEC_TEST_W, DEC_TEST_H, DEC_TEST_FPS);
}

static int decode_cap_create_ex(decode_cap_ctx_t *m, esp_capture_sink_cfg_t sink_cfg[2], bool full_speed_decode)
{
    esp_capture_cfg_t capture_cfg = {
        .video_src = m->vid_src,
        .full_speed_decode = full_speed_decode,
    };
    if (esp_capture_open(&capture_cfg, &m->capture) != ESP_CAPTURE_ERR_OK) {
        return -1;
    }
    m->net_sink = NULL;
    if (esp_capture_sink_setup(m->capture, 0, &sink_cfg[0], &m->net_sink) != ESP_CAPTURE_ERR_OK) {
        ESP_LOGE(TAG, "decode: sink0 setup failed");
        return -1;
    }
    m->preview_sink = NULL;
    if (sink_cfg[1].video_info.format_id != ESP_CAPTURE_FMT_ID_NONE) {
        if (esp_capture_sink_setup(m->capture, 1, &sink_cfg[1], &m->preview_sink) != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "decode: sink1 setup failed");
            return -1;
        }
    }
    return 0;
}

static int decode_cap_create(decode_cap_ctx_t *m, esp_capture_sink_cfg_t sink_cfg[2])
{
    return decode_cap_create_ex(m, sink_cfg, false);
}

static int decode_wait_one_frame(esp_capture_sink_handle_t sink, uint32_t expect_raw, const char *tag, int frame_count)
{
    int cur_time = (int)esp_timer_get_time() / 1000;
    int end_time = cur_time + DEC_TEST_TIMEOUT;
    int recv_count = 0;
    esp_capture_stream_frame_t frame = {.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO};
    while (recv_count < frame_count && cur_time < end_time) {
        if (esp_capture_sink_acquire_frame(sink, &frame, true) == ESP_CAPTURE_ERR_OK) {
            esp_capture_sink_release_frame(sink, &frame);
            recv_count++;
            if (expect_raw > 0 && (uint32_t)frame.size != expect_raw) {
                ESP_LOGE(TAG, "%s: bad size %d expect %" PRIu32, tag, frame.size, expect_raw);
                return -1;
            }
            if (expect_raw == 0 && frame.size < 8) {
                ESP_LOGE(TAG, "%s: compressed frame too small %d", tag, frame.size);
                return -1;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        cur_time = (int)esp_timer_get_time() / 1000;
    }
    ESP_LOGI(TAG, "Received %d frames", recv_count);
    return (recv_count > 0) ? 0 : -1;
}

static int decode_wait_dual(decode_cap_ctx_t *m, uint32_t exp0, uint32_t exp1, const char *tag, int frame_count)
{
    int recv_count[2] = {0};
    int cur_time = (int)esp_timer_get_time() / 1000;
    int end_time = cur_time + DEC_TEST_TIMEOUT;
    while (recv_count[0] < frame_count && recv_count[1] < frame_count && cur_time < end_time) {
        esp_capture_stream_frame_t frame = {.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO};
        if (esp_capture_sink_acquire_frame(m->net_sink, &frame, true) == ESP_CAPTURE_ERR_OK) {
            recv_count[0]++;
            esp_capture_sink_release_frame(m->net_sink, &frame);
            if (exp0 > 0 && (uint32_t)frame.size != exp0) {
                ESP_LOGE(TAG, "%s: sink0 size %d", tag, frame.size);
                return -1;
            }
            if (exp0 == 0 && frame.size < 8) {
                ESP_LOGE(TAG, "%s: sink0 too small size %d", tag, frame.size);
                return -1;
            }
        }
        if (esp_capture_sink_acquire_frame(m->preview_sink, &frame, true) == ESP_CAPTURE_ERR_OK) {
            recv_count[1]++;
            esp_capture_sink_release_frame(m->preview_sink, &frame);
            if (exp1 > 0 && (uint32_t)frame.size != exp1) {
                ESP_LOGE(TAG, "%s: sink1 size %d", tag, frame.size);
                return -1;
            }
            if (exp1 == 0 && frame.size < 8) {
                ESP_LOGE(TAG, "%s: sink1 too small", tag);
                return -1;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        cur_time = (int)esp_timer_get_time() / 1000;
    }
    ESP_LOGI(TAG, "Received sink0 %d frames, sink1 %d frames", recv_count[0], recv_count[1]);
    return (recv_count[0] > 0 && recv_count[1] > 0) ? 0 : -1;
}

static int decode_tests_make_ref_mjpeg_ex(uint8_t **out_buf, uint32_t *out_len, int width, int height, int fps)
{
    esp_capture_video_src_if_t *vid = esp_capture_new_video_fake_src(3);
    esp_capture_handle_t capture = NULL;
    if (vid == NULL) {
        return -1;
    }
    int ret = -1;
    do {
        esp_capture_video_info_t caps = {
            .format_id = ESP_CAPTURE_FMT_ID_RGB565,
            .width = width,
            .height = height,
            .fps = fps,
        };
        if (vid->set_fixed_caps(vid, &caps) != ESP_CAPTURE_ERR_OK) {
            break;
        }
        esp_capture_cfg_t cfg = {.video_src = vid};
        if (esp_capture_open(&cfg, &capture) != ESP_CAPTURE_ERR_OK || capture == NULL) {
            break;
        }
        esp_capture_sink_cfg_t sink_cfg = {
            .video_info = {
                .format_id = ESP_CAPTURE_FMT_ID_MJPEG,
                .width = width,
                .height = height,
                .fps = fps,
            },
        };
        esp_capture_sink_handle_t sink = NULL;
        if (esp_capture_sink_setup(capture, 0, &sink_cfg, &sink) != ESP_CAPTURE_ERR_OK) {
            break;
        }
        esp_capture_sink_enable(sink, ESP_CAPTURE_RUN_MODE_ALWAYS);
        if (esp_capture_start(capture) != ESP_CAPTURE_ERR_OK) {
            break;
        }
        esp_capture_stream_frame_t frame = {.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO};
        if (esp_capture_sink_acquire_frame(sink, &frame, false) != ESP_CAPTURE_ERR_OK) {
            break;
        }
        *out_buf = (uint8_t *)malloc((size_t)frame.size);
        if (*out_buf == NULL) {
            esp_capture_sink_release_frame(sink, &frame);
            break;
        }
        memcpy(*out_buf, frame.data, (size_t)frame.size);
        *out_len = (uint32_t)frame.size;
        esp_capture_sink_release_frame(sink, &frame);
        ret = 0;
        ESP_LOGI(TAG, "Generate MJPEG ref size %" PRIu32, *out_len);
    } while (0);
    if (capture) {
        esp_capture_close(capture);
    }
    free(vid);
    return ret;
}

static int decode_tests_make_ref_mjpeg(uint8_t **out_buf, uint32_t *out_len)
{
    return decode_tests_make_ref_mjpeg_ex(out_buf, out_len, DEC_TEST_W, DEC_TEST_H, DEC_TEST_FPS);
}

static int decode_run_one_case(decode_cap_ctx_t *ctx, int case_idx, int frame_count)
{
    esp_capture_sink_cfg_t sink_cfg[2] = {0};
    uint32_t exp0 = 0;
    uint32_t exp1 = 0;
    bool dual = false;
    const char *tag = "decode";

    switch (case_idx) {
        case 0:
            sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_MJPEG;
            sink_cfg[0].video_info.width = DEC_TEST_W;
            sink_cfg[0].video_info.height = DEC_TEST_H;
            sink_cfg[0].video_info.fps = DEC_TEST_FPS;
            exp0 = 0;
            tag = "MJPEG bypass";
            break;
        case 1:
            sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_RGB565;
            sink_cfg[0].video_info.width = DEC_TEST_W;
            sink_cfg[0].video_info.height = DEC_TEST_H;
            sink_cfg[0].video_info.fps = DEC_TEST_FPS;
            exp0 = decodec_get_raw_image_size(ESP_CAPTURE_FMT_ID_RGB565, DEC_TEST_W, DEC_TEST_H);
            tag = "Decode to RGB565";
            break;
        case 2:
            sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_YUV422;
            sink_cfg[0].video_info.width = DEC_TEST_W / 2;
            sink_cfg[0].video_info.height = DEC_TEST_H / 2;
            sink_cfg[0].video_info.fps = DEC_TEST_FPS;
            exp0 = decodec_get_raw_image_size(ESP_CAPTURE_FMT_ID_YUV422, DEC_TEST_W / 2, DEC_TEST_H / 2);
            if (exp0 == 0) {
                exp0 = (uint32_t)(DEC_TEST_W / 2) * (uint32_t)(DEC_TEST_H / 2) * 2U;
            }
            tag = "Decode to YUV422 and scale to half";
            break;
        case 3:
            sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_H264;
            sink_cfg[0].video_info.width = DEC_TEST_W / 2;
            sink_cfg[0].video_info.height = DEC_TEST_H / 2;
            sink_cfg[0].video_info.fps = DEC_TEST_FPS;
            tag = "Decode then encode to H264";
            exp0 = 0;
            break;
        case 4:
            sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_MJPEG;
            sink_cfg[0].video_info.width = DEC_TEST_W;
            sink_cfg[0].video_info.height = DEC_TEST_H;
            sink_cfg[0].video_info.fps = DEC_TEST_FPS;
            sink_cfg[1].video_info.format_id = ESP_CAPTURE_FMT_ID_RGB565;
            sink_cfg[1].video_info.width = DEC_TEST_W / 2;
            sink_cfg[1].video_info.height = DEC_TEST_H / 2;
            sink_cfg[1].video_info.fps = DEC_TEST_FPS;
            exp0 = 0;
            exp1 = decodec_get_raw_image_size(ESP_CAPTURE_FMT_ID_RGB565, DEC_TEST_W / 2, DEC_TEST_H / 2);
            dual = true;
            tag = "Sink0 bypass and sink1 decode to RGB565";
            break;
        case 5:
            sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_H264;
            sink_cfg[0].video_info.width = DEC_TEST_W / 2;
            sink_cfg[0].video_info.height = DEC_TEST_H / 2;
            sink_cfg[0].video_info.fps = DEC_TEST_FPS;
            sink_cfg[1].video_info.format_id = ESP_CAPTURE_FMT_ID_RGB565;
            sink_cfg[1].video_info.width = DEC_TEST_W;
            sink_cfg[1].video_info.height = DEC_TEST_H;
            sink_cfg[1].video_info.fps = DEC_TEST_FPS;
            exp0 = 0;
            exp1 = decodec_get_raw_image_size(ESP_CAPTURE_FMT_ID_RGB565, DEC_TEST_W, DEC_TEST_H);
            dual = true;
            tag = "Sink0 scale to half then encoded to h264 and sink1 decode to RGB565";
            break;
        case 6:
            sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_MJPEG;
            sink_cfg[0].video_info.width = DEC_TEST_W;
            sink_cfg[0].video_info.height = DEC_TEST_H;
            sink_cfg[0].video_info.fps = DEC_TEST_FPS;
            sink_cfg[1].video_info.format_id = ESP_CAPTURE_FMT_ID_RGB565;
            sink_cfg[1].video_info.width = DEC_TEST_W;
            sink_cfg[1].video_info.height = DEC_TEST_H;
            sink_cfg[1].video_info.fps = DEC_TEST_FPS;
            exp0 = 0;
            exp1 = decodec_get_raw_image_size(ESP_CAPTURE_FMT_ID_RGB565, DEC_TEST_W, DEC_TEST_H);
            dual = true;
            tag = "Sink0 bypass and sink1 decode to same-size RGB565";
            break;
        case 7:
            sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_RGB565;
            sink_cfg[0].video_info.width = DEC_TEST_W;
            sink_cfg[0].video_info.height = DEC_TEST_H;
            sink_cfg[0].video_info.fps = DEC_TEST_FPS;
            sink_cfg[1].video_info.format_id = ESP_CAPTURE_FMT_ID_MJPEG;
            sink_cfg[1].video_info.width = DEC_TEST_H;
            sink_cfg[1].video_info.height = DEC_TEST_W;
            sink_cfg[1].video_info.fps = DEC_TEST_FPS;
            exp0 = decodec_get_raw_image_size(ESP_CAPTURE_FMT_ID_RGB565, DEC_TEST_W, DEC_TEST_H);
            exp1 = 0;
            dual = true;
            tag = "Sink0 Decode and bypass and sink1 re-encoded to MJPEG";
            break;
        default:
            return 0;
    }

    int ret = -1;
    ESP_LOGI(TAG, "Running decode case %d: %s", case_idx, tag);
    do {
        if (decode_cap_create(ctx, sink_cfg) != 0) {
            break;
        }
        esp_capture_sink_enable(ctx->net_sink, ESP_CAPTURE_RUN_MODE_ALWAYS);
        if (dual) {
            esp_capture_sink_enable(ctx->preview_sink, ESP_CAPTURE_RUN_MODE_ALWAYS);
        }
        if (esp_capture_start(ctx->capture) != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "decode case %d: start failed", case_idx);
            break;
        }
        if (dual) {
            if (decode_wait_dual(ctx, exp0, exp1, tag, frame_count) != 0) {
                break;
            }
        } else {
            if (decode_wait_one_frame(ctx->net_sink, exp0, tag, frame_count) != 0) {
                break;
            }
        }
        ret = 0;
    } while (0);
    decode_cap_destroy(ctx);
    return ret;
}

int test_capture_with_decode_all(void)
{
    decode_cap_ctx_t ctx = {0};

    uint8_t *mjpeg_ref = NULL;
    uint32_t mjpeg_len = 0;
    if (decode_tests_make_ref_mjpeg(&mjpeg_ref, &mjpeg_len) != 0) {
        ESP_LOGE(TAG, "MJPEG ref generation failed");
        return -1;
    }
    int ret = decode_cap_open_mjpeg_src(&ctx, mjpeg_ref, mjpeg_len);
    if (ret != 0) {
        ESP_LOGE(TAG, "decode all: open src failed");
    } else {
        for (int c = 0; c < 8; c++) {
            ESP_LOGI(TAG, "decode all: case %d", c);
            if (decode_run_one_case(&ctx, c, 20) != 0) {
                ret = -1;
                break;
            }
        }
    }
    free(mjpeg_ref);
    if (ctx.vid_src) {
        free(ctx.vid_src);
    }
    return ret;
}

static int perf_sink_drain(esp_capture_sink_handle_t sink, int duration_ms)
{
    int recv_count = 0;
    int64_t end = esp_timer_get_time() + (int64_t)duration_ms * 1000;
    esp_capture_stream_frame_t frame = {.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO};
    while (esp_timer_get_time() < end) {
        if (esp_capture_sink_acquire_frame(sink, &frame, true) == ESP_CAPTURE_ERR_OK) {
            if (frame.size >= 8) {
                recv_count++;
            }
            esp_capture_sink_release_frame(sink, &frame);
        } else {
            /* Yield only — do not sleep; sleep backpressures the 3-slot sink queue */
            taskYIELD();
        }
    }
    return recv_count;
}

static int measure_decode_reencode_fps(decode_cap_ctx_t *ctx, bool full_speed, int duration_ms, float *out_fps)
{
    esp_capture_sink_cfg_t sink_cfg[2] = {0};
    sink_cfg[0].video_info.format_id = ESP_CAPTURE_FMT_ID_H264;
    sink_cfg[0].video_info.width = PERF_TEST_W;
    sink_cfg[0].video_info.height = PERF_TEST_H;
    sink_cfg[0].video_info.fps = PERF_TEST_FPS;

    int ret = -1;
    int recv_count = 0;
    int64_t t0 = 0;
    int64_t t1 = 0;
    do {
        if (decode_cap_create_ex(ctx, sink_cfg, full_speed) != 0) {
            break;
        }
        esp_capture_sink_enable(ctx->net_sink, ESP_CAPTURE_RUN_MODE_ALWAYS);
        if (esp_capture_start(ctx->capture) != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "full-speed decode start failed");
            break;
        }
        /* Skip first frames (pool/header warmup) */
        {
            int warmup = 5;
            esp_capture_stream_frame_t frame = {.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO};
            while (warmup-- > 0) {
                if (esp_capture_sink_acquire_frame(ctx->net_sink, &frame, false) == ESP_CAPTURE_ERR_OK) {
                    esp_capture_sink_release_frame(ctx->net_sink, &frame);
                }
            }
        }
        t0 = esp_timer_get_time();
        recv_count = perf_sink_drain(ctx->net_sink, duration_ms);
        t1 = esp_timer_get_time();
        ret = (recv_count > 0) ? 0 : -1;
        if (ret != 0) {
            ESP_LOGE(TAG, "Decode->H264 full_speed=%d: no frames in %dms", (int)full_speed, duration_ms);
        }
    } while (0);
    decode_cap_destroy(ctx);
    if (ret == 0 && out_fps) {
        float sec = (float)(t1 - t0) / 1000000.0f;
        *out_fps = (sec > 0.0f) ? ((float)recv_count / sec) : 0.0f;
        ESP_LOGI(TAG, "Decode->H264 full_speed=%d: %d frames in %.2fs => %.2f fps",
                 (int)full_speed, recv_count, sec, *out_fps);
    }
    return ret;
}

static int measure_rgb565_h264_encode_fps(int duration_ms, float *out_fps)
{
    esp_capture_video_src_if_t *vid_src = esp_capture_new_video_fake_src(3);
    esp_capture_handle_t capture = NULL;
    esp_capture_sink_handle_t sink = NULL;
    int ret = -1;
    int recv_count = 0;
    int64_t t0 = 0;
    int64_t t1 = 0;

    if (vid_src == NULL) {
        return -1;
    }
    do {
        esp_capture_video_info_t caps = {
            .format_id = ESP_CAPTURE_FMT_ID_RGB565,
            .width = PERF_TEST_W,
            .height = PERF_TEST_H,
            .fps = PERF_TEST_FPS,
        };
        if (vid_src->set_fixed_caps(vid_src, &caps) != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "RGB565 encode: set_fixed_caps failed");
            break;
        }
        esp_capture_cfg_t capture_cfg = {
            .video_src = vid_src,
        };
        if (esp_capture_open(&capture_cfg, &capture) != ESP_CAPTURE_ERR_OK || capture == NULL) {
            ESP_LOGE(TAG, "RGB565 encode: open failed");
            break;
        }
        esp_capture_sink_cfg_t sink_cfg = {
            .video_info = {
                .format_id = ESP_CAPTURE_FMT_ID_H264,
                .width = PERF_TEST_W,
                .height = PERF_TEST_H,
                .fps = PERF_TEST_FPS,
            },
        };
        if (esp_capture_sink_setup(capture, 0, &sink_cfg, &sink) != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "RGB565 encode: sink setup failed");
            break;
        }
        esp_capture_sink_enable(sink, ESP_CAPTURE_RUN_MODE_ALWAYS);
        if (esp_capture_start(capture) != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "RGB565 encode: start failed (often OOM after 1080p decode_all)");
            break;
        }
        /* Warmup with timeout — avoid blocking forever if no frames */
        {
            int warmup = 5;
            int64_t warm_end = esp_timer_get_time() + 2000000;
            esp_capture_stream_frame_t frame = {.stream_type = ESP_CAPTURE_STREAM_TYPE_VIDEO};
            while (warmup > 0 && esp_timer_get_time() < warm_end) {
                if (esp_capture_sink_acquire_frame(sink, &frame, true) == ESP_CAPTURE_ERR_OK) {
                    esp_capture_sink_release_frame(sink, &frame);
                    warmup--;
                } else {
                    vTaskDelay(pdMS_TO_TICKS(5));
                }
            }
        }
        t0 = esp_timer_get_time();
        recv_count = perf_sink_drain(sink, duration_ms);
        t1 = esp_timer_get_time();
        ret = (recv_count > 0) ? 0 : -1;
        if (ret != 0) {
            ESP_LOGE(TAG, "RGB565 encode: no frames in %dms (recv=%d)", duration_ms, recv_count);
        } else if (out_fps) {
            float sec = (float)(t1 - t0) / 1000000.0f;
            *out_fps = (sec > 0.0f) ? ((float)recv_count / sec) : 0.0f;
            ESP_LOGI(TAG, "RGB565->H264 encode: %dx%d@%dfps src, %d frames in %.2fs => max %.2f fps",
                     PERF_TEST_W, PERF_TEST_H, PERF_TEST_FPS, recv_count, sec, *out_fps);
        }
    } while (0);

    if (capture) {
        esp_capture_close(capture);
    }
    free(vid_src);
    return ret;
}

int test_full_speed_decode_perf(void)
{
    const int duration_ms = 3000;
    float fps_encode = 0.0f;
    if (measure_rgb565_h264_encode_fps(duration_ms, &fps_encode) != 0) {
        ESP_LOGE(TAG, "full-speed encode: RGB565->H264 measure failed");
        return -1;
    }
    ESP_LOGI(TAG, "Full-speed encode max FPS: %.2f (RGB565 %dx%d -> H264)",
             fps_encode, PERF_TEST_W, PERF_TEST_H);

    decode_cap_ctx_t ctx = {0};
    uint8_t *mjpeg_ref = NULL;
    uint32_t mjpeg_len = 0;
    if (decode_tests_make_ref_mjpeg_ex(&mjpeg_ref, &mjpeg_len, PERF_TEST_W, PERF_TEST_H, PERF_TEST_FPS) != 0) {
        ESP_LOGE(TAG, "full-speed decode: MJPEG ref generation failed");
        return -1;
    }
    int ret = decode_cap_open_mjpeg_src_ex(&ctx, mjpeg_ref, mjpeg_len, PERF_TEST_W, PERF_TEST_H, PERF_TEST_FPS);
    if (ret != 0) {
        ESP_LOGE(TAG, "full-speed decode: open src failed");
        free(mjpeg_ref);
        return -1;
    }

    float fps_normal = 0.0f;
    float fps_full = 0.0f;
    if (measure_decode_reencode_fps(&ctx, false, duration_ms, &fps_normal) != 0) {
        ESP_LOGE(TAG, "full-speed decode: normal mode failed");
        ret = -1;
    } else if (measure_decode_reencode_fps(&ctx, true, duration_ms, &fps_full) != 0) {
        ESP_LOGE(TAG, "full-speed decode: full-speed mode failed");
        ret = -1;
    } else {
        float speedup = (fps_normal > 0.0f) ? (fps_full / fps_normal) : 0.0f;
        ESP_LOGI(TAG, "Full-speed decode perf: encode_max=%.2f fps, normal=%.2f fps, full_speed=%.2f fps (x%.2f)",
                 fps_encode, fps_normal, fps_full, speedup);
        ret = 0;
    }

    free(mjpeg_ref);
    if (ctx.vid_src) {
        free(ctx.vid_src);
    }
    return ret;
}

#else  /* !TEST_WITH_VIDEO */

int test_capture_with_decode_all(void)
{
    return 0;
}

int test_full_speed_decode_perf(void)
{
    return 0;
}

#endif  /* TEST_WITH_VIDEO */

int audio_src_sync_read_path_test(int timeout, bool dual)
{
    capture_sys_t capture_sys = {0};
    int ret = 0;
    do {
        ret = build_advance_audio_only_capture_sys(&capture_sys);
        BREAK_ON_FAIL(ret);

        bool sync_read = true;
        ret = capture_sys.aud_path->base.set(&capture_sys.aud_path->base, 0,
                                               ESP_CAPTURE_PATH_SET_TYPE_AUDIO_SRC_SYNC_READ,
                                               &sync_read, sizeof(sync_read));
        if (ret != ESP_CAPTURE_ERR_OK) {
            ESP_LOGE(TAG, "Failed to set audio src sync read");
            ret = -1;
            break;
        }

        esp_capture_sink_cfg_t sink_cfg = {
            .audio_info = {
                .format_id = ESP_CAPTURE_FMT_ID_AAC,
                .sample_rate = 48000,
                .channel = 2,
                .bits_per_sample = 16,
            },
        };
        ret = esp_capture_sink_setup(capture_sys.capture, 0, &sink_cfg, &capture_sys.capture_sink[0]);
        BREAK_ON_FAIL(ret);
        if (dual) {
            esp_capture_sink_cfg_t sink_cfg_1 = {
                .audio_info = {
                    .format_id = ESP_CAPTURE_FMT_ID_G711A,
                    .sample_rate = 8000,
                    .channel = 1,
                    .bits_per_sample = 16,
                },
            };
            ret = esp_capture_sink_setup(capture_sys.capture, 1, &sink_cfg_1, &capture_sys.capture_sink[1]);
            BREAK_ON_FAIL(ret);
        }
        ret = read_all_frames(&capture_sys, dual, timeout);
        BREAK_ON_FAIL(ret);
        if (!verify_test_result(&capture_sys, dual, TEST_RESULT_VERIFY_AUDIO, timeout)) {
            ESP_LOGE(TAG, "Failed to verify sync read audio frames and PTS");
            ret = -1;
        }
    } while (0);
    destroy_capture_sys(&capture_sys);
    return ret;
}
