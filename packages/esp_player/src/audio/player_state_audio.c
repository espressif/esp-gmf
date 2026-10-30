/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_extractor.h"

#include "player_state_path_ops.h"

#include "player_pipeline.h"
#include "player_audio_render.h"

static const char *TAG = "ESP_PLAYER_STATE";

static void st_stop_path(esp_player_stream_t *stream)
{
    /**
     * Stop flow (back-to-front for immediate output stop and unblock of upstream writers):
     * 1. Disable extractor track selection (non-blocking flag) so no new frames enter frame_queue.
     * 2. Stop render first: immediately silences output and aborts data_bus so decoder is not blocked on write.
     * 3. Stop decoder and drain frame_queue.
     */
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    int8_t aud_idx = player_audio_track_idx(stream);
    if (aud_idx >= 0) {
        player_extractor_enable_stream(player_extractor_el(stream), ESP_EXTRACTOR_STREAM_TYPE_AUDIO, (uint16_t)aud_idx, false);
    }
    if (stream->sync_handle != NULL && stream->video_side && stream->video_side->track_info.video_info.fps > 0) {
        player_sync_set_video_fps(stream->sync_handle, stream->video_side->track_info.video_info.fps);
        player_sync_enable_video_fps_sync(stream->sync_handle, true);
    }
    /* Unblock audio render if it is parked in sync_handle_audio_pause() during PAUSED seek timeout. */
    player_set_events(stream, _CTRL_PLAYER_SYNC_AUDIO_RESUMED);
    esp_gmf_db_handle_t aud_db = player_audio_db(stream);
    if (stream->audio_side && stream->audio_side->render && player_pipe_is_active(stream, PLAYER_PIPE_AUDIO_RENDER)) {
        ret |= player_stop_render(stream, PLAYER_PIPE_AUDIO_RENDER, aud_db, stream->audio_side->render);
    }
    if (stream->audio_side && stream->audio_side->decoder && player_pipe_is_active(stream, PLAYER_PIPE_AUDIO_DEC)) {
        ret |= player_stop_decoder(stream, stream->audio_side->frame_queue,
                                   &stream->audio_side->read_node,
                                   PLAYER_PIPE_AUDIO_DEC,
                                   stream->audio_side->decoder, aud_db);
    } else if (stream->audio_side) {
        player_drop_single_queue(stream, stream->audio_side->frame_queue,
                                 &stream->audio_side->read_node);
    }
    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_DEC, PLAYER_PIPE_STATE_NONE);
    player_pipe_bump_gen(stream, PLAYER_PIPE_AUDIO_DEC);
    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_NONE);
    player_pipe_bump_gen(stream, PLAYER_PIPE_AUDIO_RENDER);
    (void)ret;
}

static void st_init_params_format(esp_player_stream_t *stream)
{
    if ((stream->av_mask & ESP_PLAYER_MASK_AUDIO) == 0 || stream->audio_side == NULL) {
        return;
    }
    if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR) {
        return;
    }
    esp_player_format_t url_fmt = player_current_format(stream);
    /* player_apply_raw_pcm_query() may have already filled sr/ch/bits and PCM dec format;
     * do not replace the decoder format with the RAW container FourCC. */
    if (url_fmt == (esp_player_format_t)ESP_EXTRACTOR_TYPE_RAW
        && stream->audio_side->track_info.audio_info.sample_rate != 0) {
        stream->audio_side->track_info.track_type = ESP_PLAYER_TRACK_TYPE_AUDIO;
        return;
    }
    if (stream->dec_cfg.dec_type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
        stream->audio_side->track_info.audio_info.format = url_fmt;
    } else {
        stream->audio_side->track_info.audio_info.format = stream->dec_cfg.dec_type;
    }
    stream->audio_side->track_info.track_type = ESP_PLAYER_TRACK_TYPE_AUDIO;
}

static void st_seek_handles(esp_player_stream_t *stream, esp_gmf_task_handle_t *dec_tsk,
                            esp_gmf_data_queue_t **q, player_frame_node_t ***read_node)
{
    *dec_tsk = stream->audio_side ? player_pipeline_task(stream->audio_side->decoder) : NULL;
    *q = stream->audio_side ? stream->audio_side->frame_queue : NULL;
    *read_node = stream->audio_side ? &stream->audio_side->read_node : NULL;
}

static void st_seek_pause_decoder(esp_player_stream_t *stream, esp_gmf_db_handle_t aud_db,
                                  esp_gmf_task_handle_t aud_dec_tsk, esp_gmf_data_queue_t *aud_q,
                                  player_frame_node_t **read_node,
                                  esp_gmf_event_state_t *state, esp_gmf_err_t *ret)
{
    if (aud_dec_tsk) {
        *ret = ESP_GMF_ERR_FAIL;
        *state = ESP_GMF_EVENT_STATE_INITIALIZED;
        esp_gmf_task_get_state(aud_dec_tsk, state);
        player_pause_decoder_task(stream, aud_dec_tsk, aud_db, aud_q, read_node,
                                  state, PLAYER_PIPE_AUDIO_DEC, ret);
    }
}

static void st_seek_stop_decoder_if_running(esp_player_stream_t *stream, esp_gmf_data_queue_t *aud_q,
                                            player_frame_node_t **read_node,
                                            esp_gmf_db_handle_t aud_db, esp_gmf_err_t *ret)
{
    if (player_pipe_is_active(stream, PLAYER_PIPE_AUDIO_DEC) && stream->audio_side) {
        *ret |= player_stop_decoder(stream, aud_q, read_node,
                                    PLAYER_PIPE_AUDIO_DEC,
                                    stream->audio_side->decoder, aud_db);
    }
}

static bool st_finished_try_seek(esp_player_stream_t *stream)
{
    if (player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_DEC)) {
        esp_gmf_pipeline_seek(stream->audio_side->decoder, 0);
        return true;
    }
    return false;
}

static void st_start_decoder_mask(esp_player_stream_t *stream)
{
    ESP_LOGD(TAG, "Starting audio decoder");
    player_pipe_bump_gen(stream, PLAYER_PIPE_AUDIO_DEC);
    player_pipe_bump_gen(stream, PLAYER_PIPE_AUDIO_RENDER);
    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_PENDING);
    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_DEC, PLAYER_PIPE_STATE_STARTING);
    if (player_create_decoder_pipeline(stream, true) == ESP_PLAYER_ERR_OK) {
        ESP_LOGI(TAG, "Audio decoder started, waiting for ready event");
    } else {
        if (stream->error_source == ESP_PLAYER_ERROR_SOURCE_NONE) {
            player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER, "start audio decoder failed");
        }
        player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_DEC, PLAYER_PIPE_STATE_NONE);
        player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_NONE);
    }
}

static void st_seek_flush_render(esp_player_stream_t *stream, esp_gmf_element_handle_t *audio_render_el)
{
    if (audio_render_el) {
        *audio_render_el = NULL;
    }
    if (stream->audio_side && stream->audio_side->render) {
        if (esp_gmf_pipeline_get_el_by_name(stream->audio_side->render, AUDIO_RENDER_TAG, audio_render_el) == ESP_GMF_ERR_OK &&
            *audio_render_el) {
            player_audio_render_flush_enable(*audio_render_el, true);
        }
    }
}

static esp_player_err_t st_seek_resume_or_create_decoder(esp_player_stream_t *stream)
{
    if (player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_DEC) == PLAYER_PIPE_STATE_PAUSED
        && stream->audio_side && stream->audio_side->decoder) {
        if (esp_gmf_pipeline_resume(stream->audio_side->decoder) != ESP_GMF_ERR_OK) {
            player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER, "seek resume audio decoder failed");
            return ESP_PLAYER_ERR_FAIL;
        }
        player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_DEC, PLAYER_PIPE_STATE_RUNNING);
        return ESP_PLAYER_ERR_OK;
    }
    return player_create_pipeline_if_expected(stream, player_create_decoder_pipeline, PLAYER_PIPE_AUDIO_DEC, true);
}

static esp_player_err_t st_seek_create_render_if_expected(esp_player_stream_t *stream)
{
    player_sync_pipe_state_from_task(stream,
                                     stream->audio_side ? stream->audio_side->render : NULL,
                                     PLAYER_PIPE_AUDIO_RENDER);
    if (player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_RENDER) == PLAYER_PIPE_STATE_FINISHED
        || player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_RENDER) == PLAYER_PIPE_STATE_STOPPED) {
        return player_create_pipeline_if_expected(stream, player_create_render_pipeline, PLAYER_PIPE_AUDIO_RENDER, true);
    }
    return ESP_PLAYER_ERR_OK;
}

static bool st_seek_wait_decoder_done(esp_player_stream_t *stream, uint32_t seek_done_bits)
{
    return player_seek_wait_decoder_done(stream, seek_done_bits, _CTRL_PLAYER_DECODER_AUDIO_SEEK_DONE,
                                         ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER, "wait audio seek done failed");
}

static bool st_decoder_expected_running(esp_player_stream_t *stream)
{
    return player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_DEC);
}

static void st_seek_paused_disable_flush(esp_player_stream_t *stream, esp_gmf_element_handle_t audio_render_el)
{
    (void)stream;
    if (audio_render_el) {
        player_audio_render_flush_enable(audio_render_el, false);
    }
}

static void st_seek_playing_disable_flush(esp_player_stream_t *stream, esp_gmf_element_handle_t audio_render_el)
{
    (void)stream;
    if (audio_render_el) {
        player_audio_render_flush_enable(audio_render_el, false);
    }
}

static uint32_t st_seek_done_bit(esp_player_stream_t *stream)
{
    if (player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_DEC)) {
        return _CTRL_PLAYER_DECODER_AUDIO_SEEK_DONE;
    }
    return 0;
}

const player_st_path_ops_t *player_st_get_audio_ops(void)
{
    static const player_st_path_ops_t ops = {
        .stop_path = st_stop_path,
        .init_params_format = st_init_params_format,
        .seek_handles = st_seek_handles,
        .seek_pause_decoder = st_seek_pause_decoder,
        .seek_stop_decoder_if_running = st_seek_stop_decoder_if_running,
        .finished_try_seek = st_finished_try_seek,
        .start_decoder_mask = st_start_decoder_mask,
        .seek_flush_render = st_seek_flush_render,
        .seek_resume_or_create_decoder = st_seek_resume_or_create_decoder,
        .seek_create_render_if_expected = st_seek_create_render_if_expected,
        .seek_done_bit = st_seek_done_bit,
        .seek_wait_decoder_done = st_seek_wait_decoder_done,
        .decoder_expected_running = st_decoder_expected_running,
        .seek_paused_disable_flush = st_seek_paused_disable_flush,
        .seek_playing_disable_flush = st_seek_playing_disable_flush,
    };
    return &ops;
}
