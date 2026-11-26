/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stddef.h>

#include "player_stream.h"
#include "player_events.h"
#include "player_ports.h"
#include "player_submit_frame.h"

static void player_release_el_held_frames(esp_player_stream_t *stream, esp_gmf_element_handle_t el,
                                          esp_gmf_data_queue_t *queue, player_frame_node_t **read_node)
{
    if (stream == NULL || el == NULL) {
        return;
    }
    esp_gmf_port_t *in = ESP_GMF_ELEMENT_GET_IN_PORT(el);
    while (in) {
        esp_gmf_payload_t *pld = in->self_payload;
        if (pld && pld->buf) {
            /**
             * Detach the element-held copy first. Ownership lives in the
             * frame-queue read node (FILL/BLOCK/EXTRACTOR), so release it
             * once via player_frame_queue_release below — do not call
             * player_release_extractor_payload on self_payload here, or
             * EXTRACTOR frames would be double-freed.
             */
            pld->buf = NULL;
            pld->valid_size = 0;
            in->ref_count = 0;
        }
        in = in->next;
    }
    if (queue && read_node && *read_node) {
        (void)player_frame_queue_release(stream, queue, read_node);
    }
}

static void player_reset_data_bus_meta_for_db(esp_player_stream_t *stream, esp_gmf_db_handle_t db)
{
    if (stream == NULL || db == NULL) {
        return;
    }
    if (stream->audio_side && stream->audio_side->data_bus &&
        player_data_bus_inner(stream->audio_side->data_bus) == db) {
        player_data_bus_reset_meta(stream->audio_side->data_bus);
    }
    if (stream->video_side && stream->video_side->data_bus &&
        player_data_bus_inner(stream->video_side->data_bus) == db) {
        player_data_bus_reset_meta(stream->video_side->data_bus);
    }
}

static void player_sync_paused_or_ended_pipe_state(esp_player_stream_t *stream,
                                                   player_pipe_id_t pipe_id,
                                                   esp_gmf_event_state_t state)
{
    if (player_pipe_get_state(stream, pipe_id) == PLAYER_PIPE_STATE_PENDING) {
        return;
    }
    if (state == ESP_GMF_EVENT_STATE_PAUSED) {
        player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_PAUSED);
    } else if (state == ESP_GMF_EVENT_STATE_FINISHED) {
        player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_FINISHED);
        player_pipe_bump_gen(stream, pipe_id);
    } else if (state == ESP_GMF_EVENT_STATE_STOPPED) {
        player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_STOPPED);
        player_pipe_bump_gen(stream, pipe_id);
    }
}

void player_sync_pipe_state_from_task(esp_player_stream_t *stream,
                                      esp_gmf_pipeline_handle_t pipe,
                                      player_pipe_id_t pipe_id)
{
    esp_gmf_task_handle_t tsk = player_pipeline_task(pipe);
    esp_gmf_event_state_t state = ESP_GMF_EVENT_STATE_NONE;
    if (tsk && esp_gmf_task_get_state(tsk, &state) == ESP_GMF_ERR_OK) {
        player_sync_paused_or_ended_pipe_state(stream, pipe_id, state);
    }
}

esp_gmf_db_handle_t player_get_db(esp_gmf_pipeline_handle_t pipe, bool use_out_port)
{
    if (pipe == NULL) {
        return NULL;
    }
    esp_gmf_element_handle_t el = ESP_GMF_PIPELINE_GET_FIRST_ELEMENT((esp_gmf_pipeline_t *)pipe);
    if (el == NULL) {
        return NULL;
    }
    esp_gmf_port_t *port = use_out_port ? ESP_GMF_ELEMENT_GET_OUT_PORT(el)
                                        : ESP_GMF_ELEMENT_GET_IN_PORT(el);
    if (!port || !port->ctx) {
        return NULL;
    }
    if (player_data_bus_is_handle(port->ctx)) {
        return player_data_bus_inner((player_data_bus_t *)port->ctx);
    }
    return (esp_gmf_db_handle_t)port->ctx;
}

esp_gmf_element_handle_t player_extractor_el(esp_player_stream_t *stream)
{
    esp_gmf_element_handle_t el = NULL;
    if (stream == NULL || stream->extractor == NULL) {
        return NULL;
    }
    if (ESP_GMF_PIPELINE_GET_FIRST_ELEMENT((esp_gmf_pipeline_t *)stream->extractor) == NULL) {
        return NULL;
    }
    if (esp_gmf_pipeline_get_el_by_name(stream->extractor, EXTRACTOR_TAG, &el) != ESP_GMF_ERR_OK) {
        return NULL;
    }
    return el;
}

esp_player_format_t player_current_format(esp_player_stream_t *stream)
{
    esp_player_format_t fmt = ESP_PLAYER_FORMAT_NONE;
    if (stream->input_handle == NULL) {
        return fmt;
    }
    char *uri = NULL;
    if (esp_gmf_io_get_uri(stream->input_handle, &uri) != ESP_GMF_ERR_OK || uri == NULL) {
        return fmt;
    }
    player_get_favor_type(uri, &fmt);
    return fmt;
}

esp_gmf_task_handle_t player_pipeline_task(esp_gmf_pipeline_handle_t pipe)
{
    return pipe ? ((esp_gmf_pipeline_t *)pipe)->thread : NULL;
}

void player_send_null_queue(esp_gmf_data_queue_t *queue)
{
    if (queue == NULL) {
        return;
    }
    player_frame_queue_send_wakeup(queue, true, 1000);
}

void player_drop_single_queue(esp_player_stream_t *stream, esp_gmf_data_queue_t *queue,
                              player_frame_node_t **read_node)
{
    player_frame_queue_drain(stream, queue, read_node);
}

void player_drop_all_queues(esp_player_stream_t *stream)
{
    if (stream->audio_side) {
        player_drop_single_queue(stream, stream->audio_side->frame_queue,
                                 &stream->audio_side->read_node);
    }
    if (stream->video_side) {
        player_drop_single_queue(stream, stream->video_side->frame_queue,
                                 &stream->video_side->read_node);
    }
    player_ports_buffer_reset_tracking(stream);
}

void player_release_held_decoder_frames(esp_player_stream_t *stream)
{
    if (stream == NULL) {
        return;
    }
    if (stream->audio_side && stream->audio_side->decoder) {
        esp_gmf_element_handle_t aud_dec_el = NULL;
        if (esp_gmf_pipeline_get_el_by_name(stream->audio_side->decoder, AUDIO_DECODER_TAG, &aud_dec_el) == ESP_GMF_ERR_OK) {
            player_release_el_held_frames(stream, aud_dec_el,
                                          stream->audio_side->frame_queue,
                                          &stream->audio_side->read_node);
        }
    }
    if (stream->video_side && stream->video_side->decoder) {
        esp_gmf_element_handle_t vid_dec_el = NULL;
        if (esp_gmf_pipeline_get_el_by_name(stream->video_side->decoder, VIDEO_DECODER_TAG, &vid_dec_el) == ESP_GMF_ERR_OK) {
            player_release_el_held_frames(stream, vid_dec_el,
                                          stream->video_side->frame_queue,
                                          &stream->video_side->read_node);
        }
    }
}

void player_set_task_timeout(esp_gmf_task_handle_t task, uint32_t timeout_ms)
{
    if (task) {
        esp_gmf_task_set_timeout(task, timeout_ms);
    }
}

void player_reset_audio_db(esp_player_stream_t *stream)
{
    if (stream == NULL || stream->audio_side == NULL) {
        return;
    }
    if (stream->audio_side->data_bus) {
        player_data_bus_reset(stream->audio_side->data_bus);
        return;
    }
    esp_gmf_db_handle_t db = player_audio_db(stream);
    if (db) {
        esp_gmf_db_reset(db);
    }
}

void player_reset_video_db(esp_player_stream_t *stream)
{
    if (stream == NULL || stream->video_side == NULL) {
        return;
    }
    if (stream->video_side->data_bus) {
        player_data_bus_reset(stream->video_side->data_bus);
        return;
    }
    esp_gmf_db_handle_t db = player_video_db(stream);
    if (db) {
        esp_gmf_db_reset(db);
    }
}

void player_reset_all_db(esp_player_stream_t *stream)
{
    player_reset_audio_db(stream);
    player_reset_video_db(stream);
}

void player_clear_all_queues(esp_player_stream_t *stream)
{
    if (stream->audio_side && stream->audio_side->frame_queue) {
        player_frame_queue_reset(stream, stream->audio_side->frame_queue,
                                 &stream->audio_side->read_node);
    }
    if (stream->video_side && stream->video_side->frame_queue) {
        player_frame_queue_reset(stream, stream->video_side->frame_queue,
                                 &stream->video_side->read_node);
    }
    player_ports_buffer_reset_tracking(stream);
    player_reset_all_db(stream);
}

void player_abort_all_queues(esp_player_stream_t *stream)
{
    player_drop_all_queues(stream);
    if (stream->audio_side && stream->audio_side->frame_queue) {
        player_frame_queue_abort(stream->audio_side->frame_queue);
    }
    if (stream->video_side && stream->video_side->frame_queue) {
        player_frame_queue_abort(stream->video_side->frame_queue);
    }
    player_set_events(stream, _CTRL_DECODER_AUDIO_FRAME_DONE | _CTRL_DECODER_VIDEO_FRAME_DONE);
}

void player_send_event(esp_player_stream_t *stream, esp_player_event_msg_t *event_msg)
{
    if (stream->event_cb) {
        stream->event_cb(event_msg, stream->event_ctx);
    }
    if (stream->event_queue) {
        if (xQueueSend(stream->event_queue, event_msg, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(ESP_PLAYER_TAG, "Event queue full, drop event %d", event_msg ? event_msg->event_type : -1);
        }
    }
}

void player_close_input_io(esp_player_stream_t *stream)
{
    if (stream == NULL) {
        return;
    }
    if (stream->input_handle && stream->input_state != ESP_PLAYER_INPUT_CLOSED) {
        esp_gmf_io_close(stream->input_handle);
        esp_gmf_io_set_pos(stream->input_handle, 0);
    }
    stream->input_state = ESP_PLAYER_INPUT_CLOSED;
}

void player_destroy_input_io(esp_player_stream_t *stream)
{
    if (stream == NULL) {
        return;
    }
    player_close_input_io(stream);
    if (stream->input_handle) {
        esp_gmf_io_deinit(stream->input_handle);
        esp_gmf_obj_delete(stream->input_handle);
        stream->input_handle = NULL;
    }
}

void player_destroy_audio_path(esp_player_stream_t *stream)
{
    if (stream->audio_side == NULL) {
        return;
    }
    esp_gmf_db_handle_t db = player_audio_db(stream);
    esp_gmf_task_handle_t dec_tsk = player_pipeline_task(stream->audio_side->decoder);
    esp_gmf_task_handle_t ren_tsk = player_pipeline_task(stream->audio_side->render);
    if (stream->audio_side->decoder) {
        esp_gmf_pipeline_destroy(stream->audio_side->decoder);
        stream->audio_side->decoder = NULL;
    }
    if (stream->audio_side->render) {
        esp_gmf_pipeline_destroy(stream->audio_side->render);
        stream->audio_side->render = NULL;
    }
    if (dec_tsk) {
        esp_gmf_task_deinit(dec_tsk);
    }
    if (ren_tsk) {
        esp_gmf_task_deinit(ren_tsk);
    }
    if (db) {
        esp_gmf_db_deinit(db);
    }
    if (stream->audio_side && stream->audio_side->data_bus) {
        player_data_bus_destroy(stream->audio_side->data_bus);
        stream->audio_side->data_bus = NULL;
    }
}

void player_destroy_video_path(esp_player_stream_t *stream)
{
    if (stream->video_side == NULL) {
        return;
    }
    esp_gmf_db_handle_t db = player_video_db(stream);
    esp_gmf_task_handle_t dec_tsk = player_pipeline_task(stream->video_side->decoder);
    esp_gmf_task_handle_t ren_tsk = player_pipeline_task(stream->video_side->render);
    if (stream->video_side->decoder) {
        esp_gmf_pipeline_destroy(stream->video_side->decoder);
        stream->video_side->decoder = NULL;
    }
    if (stream->video_side->render) {
        esp_gmf_pipeline_destroy(stream->video_side->render);
        stream->video_side->render = NULL;
    }
    if (dec_tsk) {
        esp_gmf_task_deinit(dec_tsk);
    }
    if (ren_tsk) {
        esp_gmf_task_deinit(ren_tsk);
    }
    if (db) {
        esp_gmf_db_deinit(db);
    }
    if (stream->video_side && stream->video_side->data_bus) {
        player_data_bus_destroy(stream->video_side->data_bus);
        stream->video_side->data_bus = NULL;
    }
}

void player_destroy_extractor_path(esp_player_stream_t *stream)
{
    esp_gmf_task_handle_t ext_tsk = player_pipeline_task(stream->extractor);
    if (ext_tsk) {
        esp_gmf_task_deinit(ext_tsk);
    }
    if (stream->audio_side && stream->audio_side->frame_queue) {
        player_frame_queue_destroy(stream, &stream->audio_side->frame_queue,
                                   &stream->audio_side->read_node);
    }
    if (stream->video_side && stream->video_side->frame_queue) {
        player_frame_queue_destroy(stream, &stream->video_side->frame_queue,
                                   &stream->video_side->read_node);
    }
    if (stream->extractor) {
#if CONFIG_ESP_PLAYER_ENABLE_AUDIO
        if (stream->audio_side) {
            stream->audio_side->track_info.audio_info.spec_info = NULL;
            stream->audio_side->track_info.audio_info.spec_info_len = 0;
        }
#endif  /* CONFIG_ESP_PLAYER_ENABLE_AUDIO */
        esp_gmf_pipeline_destroy(stream->extractor);
        stream->extractor = NULL;
    }
}

esp_gmf_err_t player_stop_decoder(esp_player_stream_t *stream, esp_gmf_data_queue_t *queue,
                                  player_frame_node_t **read_node,
                                  player_pipe_id_t pipe_id,
                                  esp_gmf_pipeline_handle_t pipe_hd,
                                  esp_gmf_db_handle_t db)
{
    if (db) {
        esp_gmf_db_abort(db);
    }
    bool is_ext_mode = (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR);
    player_pipe_state_t slot_st = player_pipe_get_state(stream, pipe_id);
    if (queue) {
        if (is_ext_mode) {
            player_frame_queue_send_wakeup(queue, true, ESP_GMF_DATA_QUEUE_NO_WAIT);
        } else if (slot_st == PLAYER_PIPE_STATE_RUNNING || slot_st == PLAYER_PIPE_STATE_STARTING) {
            player_frame_queue_abort(queue);
        }
    }
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    if (pipe_hd && player_pipe_is_active(stream, pipe_id)) {
        ret = esp_gmf_pipeline_stop(pipe_hd);
    }
    player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_STOPPED);
    player_pipe_bump_gen(stream, pipe_id);
    if (read_node && *read_node) {
        player_frame_queue_release(stream, queue, read_node);
    }
    player_drop_single_queue(stream, queue, read_node);
    if (!is_ext_mode) {
        player_frame_queue_abort(queue);
        uint32_t done_bit = (pipe_id == PLAYER_PIPE_AUDIO_DEC)   ? _CTRL_DECODER_AUDIO_FRAME_DONE
                            : (pipe_id == PLAYER_PIPE_VIDEO_DEC) ? _CTRL_DECODER_VIDEO_FRAME_DONE
                                                                 : 0;
        if (done_bit != 0) {
            player_set_events(stream, done_bit);
        }
    }
    return ret;
}

esp_gmf_err_t player_stop_render(esp_player_stream_t *stream, player_pipe_id_t pipe_id,
                                 esp_gmf_db_handle_t db,
                                 esp_gmf_pipeline_handle_t pipe_hd)
{
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    if (pipe_hd && player_pipe_is_active(stream, pipe_id)) {
        if (db) {
            esp_gmf_db_abort(db);
            esp_gmf_db_done_write(db);
        }
        ret = esp_gmf_pipeline_stop(pipe_hd);
    }
    player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_STOPPED);
    player_pipe_bump_gen(stream, pipe_id);
    return ret;
}

esp_gmf_err_t player_stop_extractor(esp_player_stream_t *stream)
{
    if (stream->extractor == NULL) {
        player_pipe_set_state(stream, PLAYER_PIPE_EXTRACTOR, PLAYER_PIPE_STATE_STOPPED);
        player_pipe_bump_gen(stream, PLAYER_PIPE_EXTRACTOR);
        return ESP_GMF_ERR_OK;
    }
    if (!player_pipe_is_active(stream, PLAYER_PIPE_EXTRACTOR)
        && !player_pipe_is_expected(stream, PLAYER_PIPE_EXTRACTOR)) {
        return ESP_GMF_ERR_OK;
    }
    player_drop_all_queues(stream);
    esp_gmf_io_t *io = (esp_gmf_io_t *)stream->input_handle;
    if (io) {
        esp_gmf_io_abort(stream->input_handle);
        if (io->prev_close) {
            io->prev_close(io);
        }
    }
    esp_gmf_err_t ret = esp_gmf_pipeline_stop(stream->extractor);
    player_drop_all_queues(stream);
    player_pipe_set_state(stream, PLAYER_PIPE_EXTRACTOR, PLAYER_PIPE_STATE_STOPPED);
    player_pipe_bump_gen(stream, PLAYER_PIPE_EXTRACTOR);
    return ret;
}

void player_pause_extractor_task(esp_player_stream_t *stream,
                                 esp_gmf_event_state_t *state,
                                 esp_gmf_err_t *ret)
{
    esp_gmf_task_handle_t tsk = player_pipeline_task(stream->extractor);
    uint32_t retry = 0;
    player_drop_all_queues(stream);
    while (tsk && *state != ESP_GMF_EVENT_STATE_PAUSED
           && *state != ESP_GMF_EVENT_STATE_STOPPED
           && *state != ESP_GMF_EVENT_STATE_FINISHED
           && *state != ESP_GMF_EVENT_STATE_ERROR
           && player_pipe_is_active(stream, PLAYER_PIPE_EXTRACTOR)) {
        *ret |= esp_gmf_task_pause(tsk);
        esp_gmf_task_get_state(tsk, state);
        if (++retry > 1000) {
            ESP_LOGW(ESP_PLAYER_TAG, "Pause extractor retry overflow");
            break;
        }
    }
    player_sync_paused_or_ended_pipe_state(stream, PLAYER_PIPE_EXTRACTOR, *state);
}

void player_pause_decoder_task(esp_player_stream_t *stream,
                               esp_gmf_task_handle_t decoder_task,
                               esp_gmf_db_handle_t db, esp_gmf_data_queue_t *queue,
                               player_frame_node_t **read_node,
                               esp_gmf_event_state_t *state,
                               player_pipe_id_t pipe_id, esp_gmf_err_t *ret)
{
    player_set_task_timeout(decoder_task, 100);
    uint32_t retry = 0;
    while (decoder_task && *state != ESP_GMF_EVENT_STATE_PAUSED
           && *state != ESP_GMF_EVENT_STATE_STOPPED
           && *state != ESP_GMF_EVENT_STATE_FINISHED
           && *state != ESP_GMF_EVENT_STATE_ERROR
           && player_pipe_is_active(stream, pipe_id)) {
        if (queue) {
            player_frame_queue_send_wakeup(queue, false, ESP_GMF_DATA_QUEUE_NO_WAIT);
        }
        if (db) {
            player_reset_data_bus_meta_for_db(stream, db);
            esp_gmf_db_abort(db);
        }
        *ret |= esp_gmf_task_pause(decoder_task);
        esp_gmf_task_get_state(decoder_task, state);
        if (++retry > 1000) {
            ESP_LOGW(ESP_PLAYER_TAG, "Pause decoder retry overflow");
            break;
        }
    }
    player_sync_paused_or_ended_pipe_state(stream, pipe_id, *state);
    /* Drain only once the reader is paused: the drain also releases the node it may still hold. */
    player_drop_single_queue(stream, queue, read_node);
    player_set_task_timeout(decoder_task, TASK_TIMEOUT_MS);
}

void player_raise_error_source(esp_player_stream_t *stream,
                               esp_player_error_source_t error_source,
                               const char *reason)
{
    if (stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE && stream->error_source != error_source) {
        ESP_LOGW(ESP_PLAYER_TAG, "Error source overwrite: %d -> %d (%s)",
                 stream->error_source, error_source, reason ? reason : "");
    } else {
        ESP_LOGE(ESP_PLAYER_TAG, "Error source raised: %d (%s)", error_source, reason ? reason : "");
    }
    stream->error_source = error_source;
}

bool player_seek_wait_decoder_done(esp_player_stream_t *stream, uint32_t seek_done_bits,
                                   uint32_t wait_bit, esp_player_error_source_t error_source,
                                   const char *reason)
{
    if ((seek_done_bits & wait_bit) == 0) {
        return false;
    }
    if (player_wait_events(stream, wait_bit, SEEK_DONE_TIMEOUT_MS) != ESP_PLAYER_ERR_OK) {
        if (stream->error_source == ESP_PLAYER_ERROR_SOURCE_NONE) {
            player_raise_error_source(stream, error_source, reason);
        }
        return true;
    }
    return false;
}

esp_player_err_t player_run_pipeline_with_timeout(esp_player_stream_t *stream,
                                                  esp_gmf_task_handle_t task,
                                                  uint32_t timeout_ms,
                                                  esp_gmf_pipeline_handle_t pipeline,
                                                  esp_player_error_source_t error_source)
{
    esp_gmf_task_set_timeout(task, timeout_ms);
    if (esp_gmf_pipeline_loading_jobs(pipeline) != ESP_GMF_ERR_OK) {
        player_raise_error_source(stream, error_source, "pipeline_loading_jobs failed");
        return ESP_PLAYER_ERR_FAIL;
    }
    if (esp_gmf_pipeline_run(pipeline) != ESP_GMF_ERR_OK) {
        player_raise_error_source(stream, error_source, "pipeline_run failed");
        return ESP_PLAYER_ERR_NO_MEM;
    }
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_create_pipeline_if_expected(esp_player_stream_t *stream,
                                                    player_pipeline_factory_t func,
                                                    player_pipe_id_t pipe_id, bool is_audio)
{
    if (player_pipe_is_expected(stream, pipe_id) && !player_pipe_is_active(stream, pipe_id)) {
        player_pipe_bump_gen(stream, pipe_id);
        esp_player_err_t ret = func(stream, is_audio);
        if (ret == ESP_PLAYER_ERR_OK) {
            player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_STARTING);
        }
        return ret;
    }
    return ESP_PLAYER_ERR_OK;
}
