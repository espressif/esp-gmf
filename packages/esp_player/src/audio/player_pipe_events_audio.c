/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <inttypes.h>

#include "esp_gmf_info.h"

#include "player_pipe_events.h"
#include "player_events.h"
#include "player_extractor.h"
#include "player_state.h"

#define AUDIO_INFO_TO_PLAYER_INFO(player_info, gmf_info)  do {             \
    (player_info)->audio_info.sample_rate     = (gmf_info)->sample_rates;  \
    (player_info)->audio_info.channels        = (gmf_info)->channels;      \
    (player_info)->audio_info.bits_per_sample = (gmf_info)->bits;          \
    if ((gmf_info)->bitrate) {                                             \
        (player_info)->audio_info.bitrate = (gmf_info)->bitrate;           \
    }                                                                      \
} while (0)

static const char *TAG = "ESP_PLAYER_PIPE_EVT";

esp_gmf_err_t _audio_decoder_pipe_event_handler(esp_gmf_event_pkt_t *event, void *ctx)
{
    esp_player_stream_t *stream = (esp_player_stream_t *)ctx;
    if (event->type == ESP_GMF_EVT_TYPE_CHANGE_STATE) {
        switch (event->sub) {
            case ESP_GMF_EVENT_STATE_RUNNING:
                if (stream->extractor == NULL) {
                    player_set_events(stream, _CTRL_PLAYER_RUN);
                }
                player_send_pipe_state_cmd(stream, PLAYER_PIPE_AUDIO_DEC, ESP_GMF_EVENT_STATE_RUNNING);
                break;
            case ESP_GMF_EVENT_STATE_STOPPED:
                ESP_LOGD(TAG, "Audio decoder stopped");
                if (player_seek_in_progress(stream)) {
                    ESP_LOGD(TAG, "Audio decoder stopped seeking");
                    player_set_events(stream, _CTRL_PLAYER_DECODER_AUDIO_SEEK_DONE);
                }
                player_send_pipe_state_cmd(stream, PLAYER_PIPE_AUDIO_DEC, ESP_GMF_EVENT_STATE_STOPPED);
                break;
            case ESP_GMF_EVENT_STATE_FINISHED: {
                ESP_LOGD(TAG, "Audio decoder finished");
                esp_gmf_db_handle_t aud_db = player_audio_db(stream);
                if (aud_db) {
                    esp_gmf_db_done_write(aud_db);
                }
                if (player_seek_in_progress(stream)) {
                    ESP_LOGD(TAG, "Audio decoder finished seeking");
                    player_set_events(stream, _CTRL_PLAYER_DECODER_AUDIO_SEEK_DONE);
                }
                player_send_pipe_state_cmd(stream, PLAYER_PIPE_AUDIO_DEC, ESP_GMF_EVENT_STATE_FINISHED);
                break;
            }
            case ESP_GMF_EVENT_STATE_ERROR: {
                ESP_LOGE(TAG, "Audio decoder error");
                int8_t aud_idx = player_audio_track_idx(stream);
                if (aud_idx >= 0) {
                    player_extractor_enable_stream(player_extractor_el(stream), ESP_EXTRACTOR_STREAM_TYPE_AUDIO, aud_idx, false);
                }
                player_report_error(stream, ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER, "runtime STATE_ERROR");
                break;
            }
            default:
                break;
        }
    }
    if (event->type == ESP_GMF_EVT_TYPE_REPORT_INFO) {
        if (event->sub == ESP_GMF_INFO_SOUND) {
            esp_gmf_info_sound_t *sound_info = (esp_gmf_info_sound_t *)event->payload;
            stream->audio_side->track_info.track_type = ESP_PLAYER_TRACK_TYPE_AUDIO;
            AUDIO_INFO_TO_PLAYER_INFO(&stream->audio_side->track_info, sound_info);
            ESP_LOGD(TAG, "sample_rate %d- %" PRIu32, sound_info->sample_rates, stream->audio_side->track_info.audio_info.sample_rate);
            ESP_LOGD(TAG, "channels %d- %d", sound_info->channels, (int)stream->audio_side->track_info.audio_info.channels);
            ESP_LOGD(TAG, "bits_per_sample %d- %u", sound_info->bits, stream->audio_side->track_info.audio_info.bits_per_sample);
            esp_player_cmd_msg_t cmd = {
                .cmd_type = ESP_PLAYER_CMD_REPORT_AUDIO_INFO,
                .data = NULL,
                .data_len = 0,
                .pipe_id = (uint8_t)PLAYER_PIPE_AUDIO_DEC,
                .pipe_gen = stream->pipe_gen[PLAYER_PIPE_AUDIO_DEC],
            };
            player_send_cmd(stream, &cmd);
        }
    }

    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t _audio_render_pipe_event_handler(esp_gmf_event_pkt_t *event, void *ctx)
{
    esp_player_stream_t *stream = (esp_player_stream_t *)ctx;

    if (event->type == ESP_GMF_EVT_TYPE_CHANGE_STATE) {
        switch (event->sub) {
            case ESP_GMF_EVENT_STATE_RUNNING:
                player_send_pipe_state_cmd(stream, PLAYER_PIPE_AUDIO_RENDER, ESP_GMF_EVENT_STATE_RUNNING);
                break;
            case ESP_GMF_EVENT_STATE_STOPPED:
                ESP_LOGD(TAG, "Audio render stopped");
                player_send_pipe_state_cmd(stream, PLAYER_PIPE_AUDIO_RENDER, ESP_GMF_EVENT_STATE_STOPPED);
                break;
            case ESP_GMF_EVENT_STATE_FINISHED:
                ESP_LOGD(TAG, "Audio render finished");
                if (stream->sync_handle != NULL && stream->video_side && stream->video_side->track_info.video_info.fps > 0) {
                    player_sync_set_video_fps(stream->sync_handle, stream->video_side->track_info.video_info.fps);
                    player_sync_enable_video_fps_sync(stream->sync_handle, true);
                }
                player_send_pipe_state_cmd(stream, PLAYER_PIPE_AUDIO_RENDER, ESP_GMF_EVENT_STATE_FINISHED);
                break;
            case ESP_GMF_EVENT_STATE_ERROR: {
                ESP_LOGE(TAG, "Audio render error");
                if (stream->sync_handle != NULL && stream->video_side && stream->video_side->track_info.video_info.fps > 0) {
                    player_sync_set_video_fps(stream->sync_handle, stream->video_side->track_info.video_info.fps);
                    player_sync_enable_video_fps_sync(stream->sync_handle, true);
                }
                int8_t aud_idx = player_audio_track_idx(stream);
                if (aud_idx >= 0) {
                    player_extractor_enable_stream(player_extractor_el(stream), ESP_EXTRACTOR_STREAM_TYPE_AUDIO, aud_idx, false);
                }
                player_report_error(stream, ESP_PLAYER_ERROR_SOURCE_AUDIO_RENDER, "runtime STATE_ERROR");
                break;
            }
            default:
                break;
        }
    }
    return ESP_GMF_ERR_OK;
}
