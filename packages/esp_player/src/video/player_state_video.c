/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdbool.h>
#include <stdint.h>

#include "player_state_path_ops.h"

#include "player_pipeline.h"
#include "player_video_render.h"

static const char *TAG = "ESP_PLAYER_STATE";

static void st_stop_path(esp_player_stream_t *stream)
{
    /**
     * Stop flow (back-to-front for immediate output stop and unblock of upstream writers):
     * 1. Disable extractor track selection (non-blocking flag) so no new frames enter frame_queue.
     * 2. Stop render first: immediately stops display output and aborts data_bus so decoder is not blocked on write.
     * 3. Stop decoder and drain frame_queue.
     */
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    int8_t vid_idx = player_video_track_idx(stream);
    if (vid_idx >= 0) {
        player_extractor_enable_stream(player_extractor_el(stream), ESP_EXTRACTOR_STREAM_TYPE_VIDEO, (uint16_t)vid_idx, false);
    }
    /* Unblock video render if it is parked in sync_handle_video_pause() during PAUSED seek timeout. */
    player_set_events(stream, _CTRL_PLAYER_SYNC_VIDEO_RESUMED);
    esp_gmf_db_handle_t vid_db = player_video_db(stream);
    if (stream->video_side && stream->video_side->render && player_pipe_is_active(stream, PLAYER_PIPE_VIDEO_RENDER)) {
        ret |= player_stop_render(stream, PLAYER_PIPE_VIDEO_RENDER, vid_db, stream->video_side->render);
    }
    if (stream->video_side && stream->video_side->decoder && player_pipe_is_active(stream, PLAYER_PIPE_VIDEO_DEC)) {
        ret |= player_stop_decoder(stream, stream->video_side->frame_queue,
                                   &stream->video_side->read_node,
                                   PLAYER_PIPE_VIDEO_DEC,
                                   stream->video_side->decoder, vid_db);
    } else if (stream->video_side) {
        player_drop_single_queue(stream, stream->video_side->frame_queue,
                                 &stream->video_side->read_node);
    }
    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_DEC, PLAYER_PIPE_STATE_NONE);
    player_pipe_bump_gen(stream, PLAYER_PIPE_VIDEO_DEC);
    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_NONE);
    player_pipe_bump_gen(stream, PLAYER_PIPE_VIDEO_RENDER);
    (void)ret;
}

static void st_init_params_format(esp_player_stream_t *stream)
{
    if ((stream->av_mask & ESP_PLAYER_MASK_VIDEO) == 0 || stream->video_side == NULL) {
        return;
    }
    if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR) {
        return;
    }
    /* FILL/BLOCK: prefer esp_player_set_track_info(); fall back to URL FourCC if any. */
    if (stream->video_side->track_info.video_info.format == ESP_PLAYER_FORMAT_NONE) {
        esp_player_format_t url_fmt = player_current_format(stream);
        if (url_fmt != ESP_PLAYER_FORMAT_NONE) {
            stream->video_side->track_info.video_info.format = url_fmt;
        }
    }
    if (stream->video_side->track_info.video_info.format == ESP_PLAYER_FORMAT_NONE) {
        ESP_LOGE(TAG, "Video format not set for fill/block; call esp_player_set_track_info()");
        player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_VIDEO_DECODER, "video format missing");
        return;
    }
    stream->video_side->track_info.track_type = ESP_PLAYER_TRACK_TYPE_VIDEO;
}

static void st_seek_handles(esp_player_stream_t *stream, esp_gmf_task_handle_t *dec_tsk,
                            esp_gmf_data_queue_t **q, player_frame_node_t ***read_node)
{
    *dec_tsk = stream->video_side ? player_pipeline_task(stream->video_side->decoder) : NULL;
    *q = stream->video_side ? stream->video_side->frame_queue : NULL;
    *read_node = stream->video_side ? &stream->video_side->read_node : NULL;
}

static void st_seek_pause_decoder(esp_player_stream_t *stream, esp_gmf_db_handle_t vid_db,
                                  esp_gmf_task_handle_t vid_dec_tsk, esp_gmf_data_queue_t *vid_q,
                                  player_frame_node_t **read_node,
                                  esp_gmf_event_state_t *state, esp_gmf_err_t *ret)
{
    if (vid_dec_tsk) {
        *ret = ESP_GMF_ERR_FAIL;
        *state = ESP_GMF_EVENT_STATE_INITIALIZED;
        esp_gmf_task_get_state(vid_dec_tsk, state);
        player_pause_decoder_task(stream, vid_dec_tsk, vid_db, vid_q, read_node,
                                  state, PLAYER_PIPE_VIDEO_DEC, ret);
    }
}

static void st_seek_stop_decoder_if_running(esp_player_stream_t *stream, esp_gmf_data_queue_t *vid_q,
                                            player_frame_node_t **read_node,
                                            esp_gmf_db_handle_t vid_db, esp_gmf_err_t *ret)
{
    if (player_pipe_is_active(stream, PLAYER_PIPE_VIDEO_DEC) && stream->video_side) {
        *ret |= player_stop_decoder(stream, vid_q, read_node,
                                    PLAYER_PIPE_VIDEO_DEC,
                                    stream->video_side->decoder, vid_db);
    }
}

static bool st_finished_try_seek(esp_player_stream_t *stream)
{
    if (player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_DEC)) {
        esp_gmf_pipeline_seek(stream->video_side->decoder, 0);
    }
    return false;
}

static void st_start_decoder_mask(esp_player_stream_t *stream)
{
    ESP_LOGD(TAG, "Starting video decoder");
    player_pipe_bump_gen(stream, PLAYER_PIPE_VIDEO_DEC);
    player_pipe_bump_gen(stream, PLAYER_PIPE_VIDEO_RENDER);
    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_PENDING);
    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_DEC, PLAYER_PIPE_STATE_STARTING);
    if (player_create_decoder_pipeline(stream, false) == ESP_PLAYER_ERR_OK) {
        ESP_LOGI(TAG, "Video decoder started, waiting for ready event");
    } else {
        if (stream->error_source == ESP_PLAYER_ERROR_SOURCE_NONE) {
            player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_VIDEO_DECODER, "start video decoder failed");
        }
        player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_DEC, PLAYER_PIPE_STATE_NONE);
        player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_NONE);
    }
}

static void st_seek_flush_render(esp_player_stream_t *stream, esp_gmf_element_handle_t *video_render_el)
{
    if (video_render_el) {
        *video_render_el = NULL;
    }
    if (stream->video_side && stream->video_side->render) {
        if (esp_gmf_pipeline_get_el_by_name(stream->video_side->render, VIDEO_RENDER_TAG, video_render_el) == ESP_GMF_ERR_OK &&
            *video_render_el) {
            player_video_render_flush_enable(*video_render_el, true);
        }
    }
}

static esp_player_err_t st_seek_resume_or_create_decoder(esp_player_stream_t *stream)
{
    if (player_pipe_get_state(stream, PLAYER_PIPE_VIDEO_DEC) == PLAYER_PIPE_STATE_PAUSED
        && stream->video_side && stream->video_side->decoder) {
        if (esp_gmf_pipeline_resume(stream->video_side->decoder) != ESP_GMF_ERR_OK) {
            player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_VIDEO_DECODER, "seek resume video decoder failed");
            return ESP_PLAYER_ERR_FAIL;
        }
        player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_DEC, PLAYER_PIPE_STATE_RUNNING);
        return ESP_PLAYER_ERR_OK;
    }
    return player_create_pipeline_if_expected(stream, player_create_decoder_pipeline, PLAYER_PIPE_VIDEO_DEC, false);
}

static esp_player_err_t st_seek_create_render_if_expected(esp_player_stream_t *stream)
{
    player_sync_pipe_state_from_task(stream,
                                     stream->video_side ? stream->video_side->render : NULL,
                                     PLAYER_PIPE_VIDEO_RENDER);
    if (player_pipe_get_state(stream, PLAYER_PIPE_VIDEO_RENDER) == PLAYER_PIPE_STATE_FINISHED
        || player_pipe_get_state(stream, PLAYER_PIPE_VIDEO_RENDER) == PLAYER_PIPE_STATE_STOPPED) {
        return player_create_pipeline_if_expected(stream, player_create_render_pipeline, PLAYER_PIPE_VIDEO_RENDER, false);
    }
    return ESP_PLAYER_ERR_OK;
}

static bool st_seek_wait_decoder_done(esp_player_stream_t *stream, uint32_t seek_done_bits)
{
    return player_seek_wait_decoder_done(stream, seek_done_bits, _CTRL_PLAYER_DECODER_VIDEO_SEEK_DONE,
                                         ESP_PLAYER_ERROR_SOURCE_VIDEO_DECODER, "wait video seek done failed");
}

static bool st_decoder_expected_running(esp_player_stream_t *stream)
{
    return player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_DEC);
}

static void st_seek_paused_disable_flush(esp_player_stream_t *stream, esp_gmf_element_handle_t video_render_el)
{
    (void)stream;
    if (video_render_el) {
        player_video_render_flush_enable(video_render_el, false);
    }
}

static void st_seek_playing_disable_flush(esp_player_stream_t *stream, esp_gmf_element_handle_t video_render_el)
{
    (void)stream;
    if (video_render_el) {
        player_video_render_flush_enable(video_render_el, false);
    }
}

static uint32_t st_seek_done_bit(esp_player_stream_t *stream)
{
    if (player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_DEC)) {
        return _CTRL_PLAYER_DECODER_VIDEO_SEEK_DONE;
    }
    return 0;
}

const player_st_path_ops_t *player_st_get_video_ops(void)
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
