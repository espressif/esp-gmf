/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <inttypes.h>
#include <stdlib.h>

#include "player_state.h"
#include "player_state_path_ops.h"
#include "player_pipeline.h"
#include "player_ports.h"
#include "player_url.h"
#include "player_defaults_cfg.h"

_Static_assert(PLAYER_PIPE_EXTRACTOR == 0
                   && PLAYER_PIPE_AUDIO_DEC == (ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER - ESP_PLAYER_ERROR_SOURCE_EXTRACTOR)
                   && PLAYER_PIPE_AUDIO_RENDER == (ESP_PLAYER_ERROR_SOURCE_AUDIO_RENDER - ESP_PLAYER_ERROR_SOURCE_EXTRACTOR)
                   && PLAYER_PIPE_VIDEO_DEC == (ESP_PLAYER_ERROR_SOURCE_VIDEO_DECODER - ESP_PLAYER_ERROR_SOURCE_EXTRACTOR)
                   && PLAYER_PIPE_VIDEO_RENDER == (ESP_PLAYER_ERROR_SOURCE_VIDEO_RENDER - ESP_PLAYER_ERROR_SOURCE_EXTRACTOR),
               "error source to pipe id mapping must stay source - EXTRACTOR");
#define SET_EVENTS_BY_STATE_IN_ERROR(stream, old_state)  do {                                    \
    uint32_t _events = _CTRL_RUN_TO_END | _CTRL_DECODER_AUDIO_FRAME_DONE                         \
                       | _CTRL_DECODER_VIDEO_FRAME_DONE;                                         \
    (stream)->run_failed = true;                                                                 \
    if (player_seek_in_progress(stream)) {                                                       \
        /* Unblock a pending esp_player_seek() caller if the seek was aborted by this error. */  \
        _events |= _CTRL_PLAYER_SEEKING;                                                         \
    }                                                                                            \
    switch (old_state) {                                                                         \
        case ESP_PLAYER_STATE_PREPARING:                                                         \
            _events |= _CTRL_PLAYER_RUN;                                                         \
            break;                                                                               \
        case ESP_PLAYER_STATE_PAUSED:                                                            \
            _events |= _CTRL_PLAYER_PAUSED;                                                      \
            break;                                                                               \
        case ESP_PLAYER_STATE_STOPPED:                                                           \
            _events |= _CTRL_PLAYER_STOPPED;                                                     \
            break;                                                                               \
        default:                                                                                 \
            break;                                                                               \
    }                                                                                            \
    player_set_events((stream), _events);                                                        \
} while (0)

typedef struct {
    esp_player_state_t     from;
    esp_player_cmd_type_t  cmd;
    esp_player_state_t     to;
} state_edge_t;

typedef void (*state_enter_fn_t)(esp_player_stream_t *stream, esp_player_state_t old_state);

typedef enum {
    PLAYER_SEEK_WAIT_OK      = 0,
    PLAYER_SEEK_WAIT_TIMEOUT = 1,
    PLAYER_SEEK_WAIT_CANCEL  = 2,
    PLAYER_SEEK_WAIT_FAIL    = 3,
} player_seek_wait_result_t;

static const char *TAG = "ESP_PLAYER_STATE";

static const player_st_path_ops_t *s_aud_ops;
static const player_st_path_ops_t *s_vid_ops;

static const char *const k_state_names[] = {
    [ESP_PLAYER_STATE_IDLE]      = "IDLE",
    [ESP_PLAYER_STATE_PREPARING] = "PREPARING",
    [ESP_PLAYER_STATE_PLAYING]   = "PLAYING",
    [ESP_PLAYER_STATE_PAUSED]    = "PAUSED",
    [ESP_PLAYER_STATE_STOPPED]   = "STOPPED",
    [ESP_PLAYER_STATE_FINISHED]  = "FINISHED",
    [ESP_PLAYER_STATE_ERROR]     = "ERROR",
};

_Static_assert(sizeof(k_state_names) / sizeof(k_state_names[0]) == (ESP_PLAYER_STATE_ERROR + 1),
               "k_state_names must cover all esp_player_state_t values");

static const char *const k_cmd_names[] = {
    [ESP_PLAYER_CMD_PREPARE]           = "PREPARE",
    [ESP_PLAYER_CMD_PAUSE]             = "PAUSE",
    [ESP_PLAYER_CMD_RESUME]            = "RESUME",
    [ESP_PLAYER_CMD_SEEK]              = "SEEK",
    [ESP_PLAYER_CMD_STOP]              = "STOP",
    [ESP_PLAYER_CMD_QUIT]              = "QUIT",
    [ESP_PLAYER_CMD_ERROR]             = "ERROR",
    [ESP_PLAYER_CMD_REPORT_AUDIO_INFO] = "REPORT_AUDIO_INFO",
    [ESP_PLAYER_CMD_REPORT_VIDEO_INFO] = "REPORT_VIDEO_INFO",
    [ESP_PLAYER_CMD_REPORT_TRACK_INFO] = "REPORT_TRACK_INFO",
    [ESP_PLAYER_CMD_PIPE_STATE]        = "PIPE_STATE",
};

_Static_assert(sizeof(k_cmd_names) / sizeof(k_cmd_names[0]) == ESP_PLAYER_CMD_MAX,
               "k_cmd_names must cover all esp_player_cmd_type_t values");

static const state_edge_t k_edges[] = {
    {ESP_PLAYER_STATE_IDLE, ESP_PLAYER_CMD_PREPARE, ESP_PLAYER_STATE_PREPARING},
    {ESP_PLAYER_STATE_IDLE, ESP_PLAYER_CMD_ERROR, ESP_PLAYER_STATE_ERROR},
    {ESP_PLAYER_STATE_PREPARING, ESP_PLAYER_CMD_STOP, ESP_PLAYER_STATE_STOPPED},
    {ESP_PLAYER_STATE_PREPARING, ESP_PLAYER_CMD_ERROR, ESP_PLAYER_STATE_ERROR},
    {ESP_PLAYER_STATE_PLAYING, ESP_PLAYER_CMD_PAUSE, ESP_PLAYER_STATE_PAUSED},
    {ESP_PLAYER_STATE_PLAYING, ESP_PLAYER_CMD_STOP, ESP_PLAYER_STATE_STOPPED},
    {ESP_PLAYER_STATE_PLAYING, ESP_PLAYER_CMD_ERROR, ESP_PLAYER_STATE_ERROR},
    {ESP_PLAYER_STATE_PAUSED, ESP_PLAYER_CMD_RESUME, ESP_PLAYER_STATE_PLAYING},
    {ESP_PLAYER_STATE_PAUSED, ESP_PLAYER_CMD_STOP, ESP_PLAYER_STATE_STOPPED},
    {ESP_PLAYER_STATE_PAUSED, ESP_PLAYER_CMD_ERROR, ESP_PLAYER_STATE_ERROR},
    {ESP_PLAYER_STATE_STOPPED, ESP_PLAYER_CMD_PREPARE, ESP_PLAYER_STATE_PREPARING},
    {ESP_PLAYER_STATE_STOPPED, ESP_PLAYER_CMD_ERROR, ESP_PLAYER_STATE_ERROR},
    {ESP_PLAYER_STATE_FINISHED, ESP_PLAYER_CMD_PREPARE, ESP_PLAYER_STATE_PREPARING},
    {ESP_PLAYER_STATE_FINISHED, ESP_PLAYER_CMD_STOP, ESP_PLAYER_STATE_STOPPED},
    {ESP_PLAYER_STATE_ERROR, ESP_PLAYER_CMD_PREPARE, ESP_PLAYER_STATE_PREPARING},
    {ESP_PLAYER_STATE_ERROR, ESP_PLAYER_CMD_STOP, ESP_PLAYER_STATE_STOPPED},
    {ESP_PLAYER_STATE_ERROR, ESP_PLAYER_CMD_ERROR, ESP_PLAYER_STATE_ERROR},
};

static esp_player_err_t player_transition_to_state(esp_player_stream_t *stream, esp_player_state_t new_state);

static void enter_preparing(esp_player_stream_t *stream, esp_player_state_t old_state);
static void enter_playing(esp_player_stream_t *stream, esp_player_state_t old_state);
static void enter_paused(esp_player_stream_t *stream, esp_player_state_t old_state);
static void enter_stopped(esp_player_stream_t *stream, esp_player_state_t old_state);
static void enter_finished(esp_player_stream_t *stream, esp_player_state_t old_state);
static void enter_error(esp_player_stream_t *stream, esp_player_state_t old_state);

static void start_decoder_by_mode(esp_player_stream_t *stream, uint8_t av_mask);
static void start_playback(esp_player_stream_t *stream);
static void paused_playback(esp_player_stream_t *stream);
static void finished_playback(esp_player_stream_t *stream);
static void pause_playback(esp_player_stream_t *stream);
static void stop_playback(esp_player_stream_t *stream);
static void prepare_pipelines_for_seek(esp_player_stream_t *stream);
static player_seek_wait_result_t seek_playback(esp_player_stream_t *stream, esp_player_state_t old_state);
static void handle_playback_finished(esp_player_stream_t *stream);
static void handle_error_state(esp_player_stream_t *stream, esp_player_state_t old_state);

static bool player_all_pipes_started(const esp_player_stream_t *stream)
{
    bool has_render = player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_RENDER)
                      || player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_RENDER);
    if (!has_render) {
        return false;
    }
    for (int i = 0; i < PLAYER_PIPE_MAX; ++i) {
        player_pipe_state_t st = stream->pipe_state[i];
        if (st == PLAYER_PIPE_STATE_NONE) {
            continue;
        }
        if (st != PLAYER_PIPE_STATE_RUNNING && st != PLAYER_PIPE_STATE_FINISHED) {
            return false;
        }
    }
    return true;
}

static bool player_all_pipes_finished(const esp_player_stream_t *stream)
{
    bool any_expected = false;
    for (int i = 0; i < PLAYER_PIPE_MAX; ++i) {
        player_pipe_state_t st = stream->pipe_state[i];
        if (st == PLAYER_PIPE_STATE_NONE) {
            continue;
        }
        any_expected = true;
        if (st != PLAYER_PIPE_STATE_FINISHED) {
            return false;
        }
    }
    return any_expected;
}

static bool player_any_pipe_expected(const esp_player_stream_t *stream)
{
    for (int i = 0; i < PLAYER_PIPE_MAX; ++i) {
        if (stream->pipe_state[i] != PLAYER_PIPE_STATE_NONE) {
            return true;
        }
    }
    return false;
}

static inline bool player_has_pending_decoder(const esp_player_stream_t *stream)
{
    return (player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_DEC) == PLAYER_PIPE_STATE_PENDING)
           || (player_pipe_get_state(stream, PLAYER_PIPE_VIDEO_DEC) == PLAYER_PIPE_STATE_PENDING);
}

const char *get_state_name(esp_player_state_t state);
const char *get_cmd_name(esp_player_cmd_type_t cmd_type);

static void player_send_error_event(esp_player_stream_t *stream, esp_player_error_source_t source)
{
    static const esp_player_error_source_t k_error_sources[] = {
        ESP_PLAYER_ERROR_SOURCE_NONE,
        ESP_PLAYER_ERROR_SOURCE_EXTRACTOR,
        ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER,
        ESP_PLAYER_ERROR_SOURCE_AUDIO_RENDER,
        ESP_PLAYER_ERROR_SOURCE_VIDEO_DECODER,
        ESP_PLAYER_ERROR_SOURCE_VIDEO_RENDER,
        ESP_PLAYER_ERROR_SOURCE_SEEK_TIMEOUT,
    };
    size_t src_idx = (size_t)source;
    if (src_idx >= sizeof(k_error_sources) / sizeof(k_error_sources[0])) {
        src_idx = 0;
    }
    esp_player_event_msg_t event_msg = {
        .event_type = ESP_PLAYER_EVENT_ERROR,
        .data = (void *)&k_error_sources[src_idx],
        .data_len = sizeof(k_error_sources[src_idx]),
    };
    player_send_event(stream, &event_msg);
}

static void player_seek_finish(esp_player_stream_t *stream, player_seek_wait_result_t result)
{
    bool real_error = false;
    bool cancelled = false;

    /* Outer API lock keeps stop enqueue-then-CANCEL ordered against this decision. */
    xSemaphoreTake(stream->lock, portMAX_DELAY);
    portENTER_CRITICAL(&stream->seek.lock);
    player_seek_set_in_progress(stream, false);
    real_error = stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE;
    portEXIT_CRITICAL(&stream->seek.lock);
    cancelled = (xEventGroupGetBits(stream->sync_evt) & _CTRL_PLAYER_SEEK_CANCEL) != 0;
    xSemaphoreGive(stream->lock);

    if (real_error || result == PLAYER_SEEK_WAIT_FAIL) {
        player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
        return;
    }
    if (cancelled || result == PLAYER_SEEK_WAIT_CANCEL) {
        return;
    }
    if (result == PLAYER_SEEK_WAIT_TIMEOUT) {
        player_send_error_event(stream, ESP_PLAYER_ERROR_SOURCE_SEEK_TIMEOUT);
        return;
    }
    esp_player_event_msg_t event_msg = {.event_type = ESP_PLAYER_EVENT_SEEK_DONE, .data = NULL, .data_len = 0};
    player_send_event(stream, &event_msg);
}

static bool handle_cmd_quit(esp_player_stream_t *stream)
{
    ESP_LOGI(TAG, "Quitting player from %s state", get_state_name(stream->main_state));
    if (stream->main_state == ESP_PLAYER_STATE_PREPARING
        || stream->main_state == ESP_PLAYER_STATE_PLAYING
        || stream->main_state == ESP_PLAYER_STATE_PAUSED) {
        stop_playback(stream);
    }
    return true;
}

static bool handle_cmd_stop(esp_player_stream_t *stream)
{
    xSemaphoreTake(stream->lock, portMAX_DELAY);
    player_clear_events(stream, _CTRL_PLAYER_SEEK_CANCEL);
    xSemaphoreGive(stream->lock);
    switch (stream->main_state) {
        case ESP_PLAYER_STATE_IDLE:
        case ESP_PLAYER_STATE_STOPPED:
            player_set_events(stream, _CTRL_PLAYER_STOPPED | _CTRL_RUN_TO_END);
            return true;
        default:
            return false;
    }
}

static bool handle_cmd_pause(esp_player_stream_t *stream)
{
    if (stream->main_state == ESP_PLAYER_STATE_PLAYING) {
        return false;
    }
    player_set_events(stream, _CTRL_PLAYER_PAUSED);
    return true;
}

static bool handle_cmd_resume(esp_player_stream_t *stream)
{
    if (stream->main_state == ESP_PLAYER_STATE_PAUSED) {
        return false;
    }
    // The run already ended before this command was handled, so there is nothing to
    // resume; release the esp_player_resume() caller instead of dropping the command.
    player_set_events(stream, _CTRL_PLAYER_RESUMED);
    return true;
}

static bool handle_cmd_seek(esp_player_stream_t *stream, const esp_player_cmd_msg_t *cmd)
{
    esp_player_state_t current_state = stream->main_state;
    if (cmd->data == NULL || cmd->data_len != sizeof(uint64_t)) {
        player_set_events(stream, _CTRL_PLAYER_SEEKING);
        player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_EXTRACTOR, "invalid seek payload");
        player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
        return true;
    }
    uint64_t seek_target = *(uint64_t *)cmd->data;
    free(cmd->data);

    if (current_state != ESP_PLAYER_STATE_PREPARING
        && current_state != ESP_PLAYER_STATE_PLAYING
        && current_state != ESP_PLAYER_STATE_PAUSED) {
        /* Session transitioned to an inactive state before CMD_SEEK was popped.
         * A seek accepted after this one (queued or synchronous) owns a newer generation;
         * apply only the newest accepted seek and never resurrect an older target.
         * Either way the caller that queued this command is still waiting, so advertise
         * SEEKING and emit SEEK_DONE as promised by esp_player_seek(). */
        xSemaphoreTake(stream->lock, portMAX_DELAY);
        if (cmd->seek_gen == stream->seek.bookmark_gen) {
            stream->seek.start_pos_ms = seek_target;
            player_sync_reset(stream->sync_handle);
            player_sync_set_seek_target(stream->sync_handle, seek_target);
        } else {
            ESP_LOGD(TAG, "Ignore superseded seek bookmark: gen=%" PRIu32 ", cur_gen=%" PRIu32,
                     (uint32_t)cmd->seek_gen, (uint32_t)stream->seek.bookmark_gen);
        }
        xSemaphoreGive(stream->lock);
        player_set_events(stream, _CTRL_PLAYER_SEEKING);
        esp_player_event_msg_t event_msg = {.event_type = ESP_PLAYER_EVENT_SEEK_DONE, .data = NULL, .data_len = 0};
        player_send_event(stream, &event_msg);
        return true;
    }

    player_sync_set_seek_target(stream->sync_handle, seek_target);
    xSemaphoreTake(stream->lock, portMAX_DELAY);
    player_clear_events(stream, _CTRL_PLAYER_SEEK_ASYNC_ERROR);
    portENTER_CRITICAL(&stream->seek.lock);
    if (stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE) {
        portEXIT_CRITICAL(&stream->seek.lock);
        xSemaphoreGive(stream->lock);
        player_set_events(stream, _CTRL_PLAYER_SEEKING);
        /* Latched fault is consumed even if CMD_ERROR was lost; stop/reset pipe_gen drops late messages. */
        player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
        return true;
    }
    player_seek_set_in_progress(stream, true);
    portEXIT_CRITICAL(&stream->seek.lock);
    xSemaphoreGive(stream->lock);
    /* Unblock the esp_player_seek() caller (it is waiting on _CTRL_PLAYER_SEEKING). */
    player_set_events(stream, _CTRL_PLAYER_SEEKING);

    bool pre_track_info_seek = (current_state == ESP_PLAYER_STATE_PREPARING)
                               || (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR
                                   && player_has_pending_decoder(stream)
                                   && player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_DEC) != PLAYER_PIPE_STATE_FINISHED
                                   && player_pipe_get_state(stream, PLAYER_PIPE_VIDEO_DEC) != PLAYER_PIPE_STATE_FINISHED);
    if (pre_track_info_seek
        && !player_pipe_is_active(stream, PLAYER_PIPE_AUDIO_DEC)
        && !player_pipe_is_active(stream, PLAYER_PIPE_VIDEO_DEC)) {
        /* Decoders have not started yet (pre-REPORT_TRACK_INFO): pause extractor,
         * drain any early demuxed frames, apply seek_target (or recreate extractor
         * if a short stream already reached EOS), and resume extractor. */
        esp_gmf_err_t ext_ret = ESP_GMF_ERR_OK;
        esp_gmf_event_state_t ext_state = ESP_GMF_EVENT_STATE_INITIALIZED;
        esp_gmf_task_handle_t ext_tsk = player_pipeline_task(stream->extractor);
        if (ext_tsk) {
            esp_gmf_task_get_state(ext_tsk, &ext_state);
        }
        if (player_pipe_is_active(stream, PLAYER_PIPE_EXTRACTOR)) {
            player_pause_extractor_task(stream, &ext_state, &ext_ret);
        }
        player_clear_all_queues(stream);
        esp_gmf_element_handle_t ext_el = player_extractor_el(stream);
        player_pipe_state_t ext_slot = player_pipe_get_state(stream, PLAYER_PIPE_EXTRACTOR);
        if (ext_el != NULL && (ext_slot == PLAYER_PIPE_STATE_FINISHED || ext_slot == PLAYER_PIPE_STATE_STOPPED)) {
            /* The extractor task already returned EOS for this run: the live demuxer cannot be
             * rewound, the EOS wakeups and the pending REPORT_TRACK_INFO belong to the finished
             * instance. Replay it from the seek target, the way seek_playback() does for a
             * finished extractor; the reopen re-probes and reports the tracks again. */
            player_close_input_io(stream);
            stream->seek.start_pos_ms = seek_target;
            player_pipe_bump_gen(stream, PLAYER_PIPE_EXTRACTOR);
            if (player_create_extractor_pipeline(stream) == ESP_PLAYER_ERR_OK) {
                player_pipe_set_state(stream, PLAYER_PIPE_EXTRACTOR, PLAYER_PIPE_STATE_STARTING);
            } else {
                player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_EXTRACTOR, "preparing seek restart failed");
            }
            stream->seek.start_pos_ms = 0;
        } else if (ext_el != NULL) {
            if (player_extractor_seek(ext_el, seek_target) != ESP_GMF_ERR_OK) {
                player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_EXTRACTOR, "preparing seek failed");
            }
        } else {
            player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_EXTRACTOR, "preparing seek missing extractor");
        }
        if (stream->error_source == ESP_PLAYER_ERROR_SOURCE_NONE
            && player_pipe_get_state(stream, PLAYER_PIPE_EXTRACTOR) == PLAYER_PIPE_STATE_PAUSED) {
            esp_gmf_pipeline_resume(stream->extractor);
            player_pipe_set_state(stream, PLAYER_PIPE_EXTRACTOR, PLAYER_PIPE_STATE_RUNNING);
        }
        player_seek_finish(stream, (stream->error_source == ESP_PLAYER_ERROR_SOURCE_NONE)
                                       ? PLAYER_SEEK_WAIT_OK : PLAYER_SEEK_WAIT_FAIL);
        return true;
    }

    player_sync_set_seek_in_progress(stream->sync_handle, true);
    if (stream->sync_handle) {
        player_sync_resume(stream->sync_handle);
    }
    prepare_pipelines_for_seek(stream);
    player_seek_wait_result_t seek_result = seek_playback(stream, current_state);

    player_sync_set_seek_in_progress(stream->sync_handle, false);
    player_seek_finish(stream, seek_result);
    return true;
}

static void player_complete_if_all_finished(esp_player_stream_t *stream)
{
    if (stream->main_state != ESP_PLAYER_STATE_PREPARING && stream->main_state != ESP_PLAYER_STATE_PLAYING) {
        return;
    }
    if (!player_all_pipes_finished(stream)) {
        return;
    }
    bool loop_restart = false;
    if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR) {
        /* esp_player_set_loop() writes loop_count from the API task under stream->lock;
         * take the same lock for the check-and-decrement so a concurrent cancel (0) cannot be
         * overwritten by a decrement of the value read before it. */
        xSemaphoreTake(stream->lock, portMAX_DELAY);
        if (stream->loop_count == ESP_PLAYER_LOOP_INFINITE || stream->loop_count > 0) {
            if (stream->loop_count != ESP_PLAYER_LOOP_INFINITE) {
                stream->loop_count--;
            }
            loop_restart = true;
        }
        xSemaphoreGive(stream->lock);
    }
    if (loop_restart) {
        ESP_LOGI(TAG, "Looping playback (remaining: %" PRId32 ")", stream->loop_count);
        if (stream->main_state == ESP_PLAYER_STATE_PREPARING) {
            player_transition_to_state(stream, ESP_PLAYER_STATE_PLAYING);
            player_set_events(stream, _CTRL_PLAYER_RUN);
        }
        handle_playback_finished(stream);
        stream->is_stop = false;
        start_playback(stream);
        return;
    }
    ESP_LOGI(TAG, "All streams ended, sending finish event");
    uint32_t events = _CTRL_RUN_TO_END;
    if (stream->main_state == ESP_PLAYER_STATE_PREPARING) {
        events |= _CTRL_PLAYER_RUN;
    }
    player_transition_to_state(stream, ESP_PLAYER_STATE_FINISHED);
    player_set_events(stream, events);
}

static bool handle_cmd_pipe_state(esp_player_stream_t *stream, const esp_player_cmd_msg_t *cmd)
{
    if (cmd->pipe_id >= PLAYER_PIPE_MAX) {
        return true;
    }
    player_pipe_id_t pipe_id = (player_pipe_id_t)cmd->pipe_id;
    if (cmd->pipe_gen != stream->pipe_gen[pipe_id]) {
        ESP_LOGD(TAG, "Ignore stale pipe_state cmd: pipe=%u evt=%u gen=%u cur_gen=%u",
                 (unsigned)pipe_id, (unsigned)cmd->pipe_evt_state,
                 (unsigned)cmd->pipe_gen, (unsigned)stream->pipe_gen[pipe_id]);
        return true;
    }
    if (player_pipe_get_state(stream, pipe_id) == PLAYER_PIPE_STATE_NONE) {
        return true;
    }

    esp_gmf_event_state_t evt_state = (esp_gmf_event_state_t)cmd->pipe_evt_state;
    switch (evt_state) {
        case ESP_GMF_EVENT_STATE_RUNNING:
            player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_RUNNING);
            if (stream->main_state == ESP_PLAYER_STATE_PREPARING && player_all_pipes_started(stream)) {
                player_transition_to_state(stream, ESP_PLAYER_STATE_PLAYING);
                player_complete_if_all_finished(stream);
            }
            break;
        case ESP_GMF_EVENT_STATE_PAUSED:
            player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_PAUSED);
            break;
        case ESP_GMF_EVENT_STATE_STOPPED:
            player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_STOPPED);
            break;
        case ESP_GMF_EVENT_STATE_FINISHED:
            player_pipe_set_state(stream, pipe_id, PLAYER_PIPE_STATE_FINISHED);
            if (pipe_id == PLAYER_PIPE_EXTRACTOR) {
                if (player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_DEC) == PLAYER_PIPE_STATE_PENDING) {
                    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_DEC, PLAYER_PIPE_STATE_NONE);
                    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_NONE);
                }
                if (player_pipe_get_state(stream, PLAYER_PIPE_VIDEO_DEC) == PLAYER_PIPE_STATE_PENDING) {
                    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_DEC, PLAYER_PIPE_STATE_NONE);
                    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_NONE);
                }
            } else if (pipe_id == PLAYER_PIPE_AUDIO_DEC) {
                if (player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_RENDER) == PLAYER_PIPE_STATE_PENDING) {
                    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_NONE);
                }
            } else if (pipe_id == PLAYER_PIPE_VIDEO_DEC) {
                if (player_pipe_get_state(stream, PLAYER_PIPE_VIDEO_RENDER) == PLAYER_PIPE_STATE_PENDING) {
                    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_NONE);
                }
            }
            if (stream->main_state == ESP_PLAYER_STATE_PREPARING && player_all_pipes_started(stream)) {
                player_transition_to_state(stream, ESP_PLAYER_STATE_PLAYING);
            }
            player_complete_if_all_finished(stream);
            break;
        default:
            break;
    }
    return true;
}

static bool handle_cmd_report_info(esp_player_stream_t *stream, const esp_player_cmd_msg_t *cmd)
{
    if (stream->main_state != ESP_PLAYER_STATE_PREPARING
        && stream->main_state != ESP_PLAYER_STATE_PLAYING
        && stream->main_state != ESP_PLAYER_STATE_PAUSED) {
        return true;  // ignored in other states
    }
    if (cmd->pipe_id < PLAYER_PIPE_MAX && cmd->pipe_gen != stream->pipe_gen[cmd->pipe_id]) {
        ESP_LOGD(TAG, "Ignore stale report_info cmd: type=%s gen=%u cur_gen=%u",
                 get_cmd_name(cmd->cmd_type), (unsigned)cmd->pipe_gen,
                 (unsigned)stream->pipe_gen[cmd->pipe_id]);
        return true;
    }
    esp_player_event_msg_t event_msg = {.event_type = 0, .data = NULL, .data_len = 0};
    switch (cmd->cmd_type) {
        case ESP_PLAYER_CMD_REPORT_AUDIO_INFO:
            ESP_LOGD(TAG, "Audio stream reported info, starting render if pending");
            event_msg.event_type = ESP_PLAYER_EVENT_AUDIO_INFO_PARSED;
            player_send_event(stream, &event_msg);
            if (!player_pipe_is_active(stream, PLAYER_PIPE_AUDIO_RENDER)) {
                player_pipe_bump_gen(stream, PLAYER_PIPE_AUDIO_RENDER);
                player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_STARTING);
                if (player_create_render_pipeline(stream, true) != ESP_PLAYER_ERR_OK) {
                    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_ERROR);
                    ESP_LOGE(TAG, "Failed to start audio renderer");
                    player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
                }
            }
            return true;
        case ESP_PLAYER_CMD_REPORT_VIDEO_INFO:
            ESP_LOGD(TAG, "Video stream reported info, starting render if pending");
            event_msg.event_type = ESP_PLAYER_EVENT_VIDEO_INFO_PARSED;
            player_send_event(stream, &event_msg);
            if (!player_pipe_is_active(stream, PLAYER_PIPE_VIDEO_RENDER)) {
                player_pipe_bump_gen(stream, PLAYER_PIPE_VIDEO_RENDER);
                player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_STARTING);
                if (player_create_render_pipeline(stream, false) != ESP_PLAYER_ERR_OK) {
                    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_ERROR);
                    ESP_LOGE(TAG, "Failed to start video renderer");
                    player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
                }
            }
            return true;
        case ESP_PLAYER_CMD_REPORT_TRACK_INFO: {
            bool need_decoder_start = (stream->main_state == ESP_PLAYER_STATE_PREPARING)
                                      || player_has_pending_decoder(stream);
            if (!need_decoder_start) {
                return true;
            }
            ESP_LOGD(TAG, "AV mode reported track info");
            event_msg.event_type = ESP_PLAYER_EVENT_TRACK_INFO_PARSED;
            player_send_event(stream, &event_msg);
            esp_gmf_element_handle_t extractor_el = NULL;
            esp_gmf_pipeline_get_el_by_name(stream->extractor, EXTRACTOR_TAG, &extractor_el);
            int8_t aud_idx = -1;
            int8_t vid_idx = -1;
            bool has_aud = (player_extractor_track_active(extractor_el, ESP_EXTRACTOR_STREAM_TYPE_AUDIO, &aud_idx) == ESP_GMF_ERR_OK
                            && aud_idx >= 0);
            bool has_vid = (player_extractor_track_active(extractor_el, ESP_EXTRACTOR_STREAM_TYPE_VIDEO, &vid_idx) == ESP_GMF_ERR_OK
                            && vid_idx >= 0);
            /**
             * Reconcile absent tracks before starting decoders so handle_error_state()
             * does not mistake an unprobed PENDING slot for a surviving track.
             */
            if (!has_aud) {
                player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_DEC, PLAYER_PIPE_STATE_NONE);
                player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_NONE);
                if (stream->audio_side) {
                    player_drop_single_queue(stream, stream->audio_side->frame_queue,
                                             &stream->audio_side->read_node);
                }
            }
            if (!has_vid) {
                player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_DEC, PLAYER_PIPE_STATE_NONE);
                player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_NONE);
                if (stream->video_side) {
                    player_drop_single_queue(stream, stream->video_side->frame_queue,
                                             &stream->video_side->read_node);
                }
            }
            if (!has_aud && !has_vid) {
                player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_EXTRACTOR, "no active media track");
                player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
                return true;
            }
            if (has_aud && !player_pipe_is_active(stream, PLAYER_PIPE_AUDIO_DEC)) {
                start_decoder_by_mode(stream, ESP_PLAYER_MASK_AUDIO);
                if (stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE) {
                    player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
                    /* Stop here on full failure; fall through to start video on partial survival. */
                    if (stream->main_state == ESP_PLAYER_STATE_ERROR) {
                        return true;
                    }
                }
            }
            if (has_vid) {
                if (!player_pipe_is_active(stream, PLAYER_PIPE_VIDEO_DEC)) {
                    start_decoder_by_mode(stream, ESP_PLAYER_MASK_VIDEO);
                    if (stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE) {
                        player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
                        return true;
                    }
                }
                if (stream->video_side->track_info.video_info.fps > 0) {
                    player_sync_set_video_fps(stream->sync_handle, stream->video_side->track_info.video_info.fps);
                    player_sync_enable_video_fps_sync(stream->sync_handle, true);
                } else {
                    player_sync_enable_video_fps_sync(stream->sync_handle, false);
                }
            }
            return true;
        }
        default:
            return false;
    }
}

static bool try_handle_complex_cmd(esp_player_stream_t *stream, const esp_player_cmd_msg_t *cmd)
{
    switch (cmd->cmd_type) {
        case ESP_PLAYER_CMD_QUIT:
            return handle_cmd_quit(stream);
        case ESP_PLAYER_CMD_PAUSE:
            return handle_cmd_pause(stream);
        case ESP_PLAYER_CMD_RESUME:
            return handle_cmd_resume(stream);
        case ESP_PLAYER_CMD_STOP:
            return handle_cmd_stop(stream);
        case ESP_PLAYER_CMD_PIPE_STATE:
            return handle_cmd_pipe_state(stream, cmd);
        case ESP_PLAYER_CMD_SEEK:
            return handle_cmd_seek(stream, cmd);
        case ESP_PLAYER_CMD_REPORT_AUDIO_INFO:
        case ESP_PLAYER_CMD_REPORT_VIDEO_INFO:
        case ESP_PLAYER_CMD_REPORT_TRACK_INFO:
            return handle_cmd_report_info(stream, cmd);
        default:
            return false;
    }
}

static void enter_preparing(esp_player_stream_t *stream, esp_player_state_t old_state)
{
    (void)old_state;
    ESP_LOGI(TAG, "Entering PREPARING state");
    stream->is_stop = false;
    stream->error_source = ESP_PLAYER_ERROR_SOURCE_NONE;
    if (stream->input_state == ESP_PLAYER_INPUT_OPEN_FAILED) {
        stream->input_state = ESP_PLAYER_INPUT_CLOSED;
    }
    start_playback(stream);
}

static void enter_playing(esp_player_stream_t *stream, esp_player_state_t old_state)
{
    ESP_LOGI(TAG, "Entering PLAYING state, old_state: %s", get_state_name(old_state));
    esp_player_event_msg_t event_msg = {.event_type = ESP_PLAYER_EVENT_PLAYED, .data = NULL, .data_len = 0};
    switch (old_state) {
        case ESP_PLAYER_STATE_PAUSED:
            paused_playback(stream);
            player_send_event(stream, &event_msg);
            player_set_events(stream, _CTRL_PLAYER_RESUMED);
            player_complete_if_all_finished(stream);
            break;
        case ESP_PLAYER_STATE_STOPPED:
            player_send_event(stream, &event_msg);
            break;
        case ESP_PLAYER_STATE_FINISHED:
            finished_playback(stream);
            player_send_event(stream, &event_msg);
            break;
        case ESP_PLAYER_STATE_PREPARING:
            player_send_event(stream, &event_msg);
            break;
        case ESP_PLAYER_STATE_ERROR:
            player_send_event(stream, &event_msg);
            break;
        default:
            break;
    }
}

static void enter_paused(esp_player_stream_t *stream, esp_player_state_t old_state)
{
    (void)old_state;
    ESP_LOGI(TAG, "Entering PAUSED state");
    pause_playback(stream);
    esp_player_event_msg_t event_msg = {.event_type = ESP_PLAYER_EVENT_PAUSED, .data = NULL, .data_len = 0};
    player_send_event(stream, &event_msg);
    player_set_events(stream, _CTRL_PLAYER_PAUSED);
}

static void enter_stopped(esp_player_stream_t *stream, esp_player_state_t old_state)
{
    ESP_LOGI(TAG, "Entering STOPPED state");
    stop_playback(stream);
    esp_player_event_msg_t event_msg = {.event_type = ESP_PLAYER_EVENT_STOPPED, .data = NULL, .data_len = 0};
    player_send_event(stream, &event_msg);
    uint32_t events = _CTRL_PLAYER_STOPPED | _CTRL_RUN_TO_END;
    if (old_state == ESP_PLAYER_STATE_PREPARING) {
        events |= _CTRL_PLAYER_RUN;
    }
    player_set_events(stream, events);
}

static void enter_finished(esp_player_stream_t *stream, esp_player_state_t old_state)
{
    (void)old_state;
    ESP_LOGI(TAG, "Entering FINISHED state");
    handle_playback_finished(stream);
    esp_player_event_msg_t event_msg = {.event_type = ESP_PLAYER_EVENT_FINISHED, .data = NULL, .data_len = 0};
    player_send_event(stream, &event_msg);
}

static void enter_error(esp_player_stream_t *stream, esp_player_state_t old_state)
{
    ESP_LOGE(TAG, "Entering ERROR state");
    esp_player_error_source_t reported = stream->error_source;
    handle_error_state(stream, old_state);
    player_send_error_event(stream, reported);
}

static void prepare_pipelines_for_seek(esp_player_stream_t *stream)
{
    esp_gmf_err_t ret = ESP_GMF_ERR_FAIL;
    esp_gmf_event_state_t state = ESP_GMF_EVENT_STATE_INITIALIZED;
    esp_gmf_db_handle_t aud_db = player_audio_db(stream);
    esp_gmf_task_handle_t aud_dec_tsk = NULL;
    esp_gmf_data_queue_t *aud_q = NULL;
    player_frame_node_t **aud_read_node = NULL;
    s_aud_ops->seek_handles(stream, &aud_dec_tsk, &aud_q, &aud_read_node);

    esp_gmf_db_handle_t vid_db = player_video_db(stream);
    esp_gmf_task_handle_t vid_dec_tsk = NULL;
    esp_gmf_data_queue_t *vid_q = NULL;
    player_frame_node_t **vid_read_node = NULL;
    s_vid_ops->seek_handles(stream, &vid_dec_tsk, &vid_q, &vid_read_node);

    esp_gmf_task_handle_t ext_tsk = player_pipeline_task(stream->extractor);
    player_sync_pipe_state_from_task(stream, stream->extractor, PLAYER_PIPE_EXTRACTOR);

    if (player_pipe_is_active(stream, PLAYER_PIPE_EXTRACTOR)) {
        s_aud_ops->seek_pause_decoder(stream, aud_db, aud_dec_tsk, aud_q,
                                      aud_read_node, &state, &ret);
        s_vid_ops->seek_pause_decoder(stream, vid_db, vid_dec_tsk, vid_q,
                                      vid_read_node, &state, &ret);
        if (ext_tsk) {
            esp_gmf_task_get_state(ext_tsk, &state);
        }
        player_pause_extractor_task(stream, &state, &ret);
    } else {
        s_aud_ops->seek_stop_decoder_if_running(stream, aud_q, aud_read_node, aud_db, &ret);
        s_vid_ops->seek_stop_decoder_if_running(stream, vid_q, vid_read_node, vid_db, &ret);
    }
}

static esp_player_err_t player_transition_to_state(esp_player_stream_t *stream, esp_player_state_t new_state)
{
    static const state_enter_fn_t k_state_enter[] = {
        [ESP_PLAYER_STATE_IDLE] = NULL,
        [ESP_PLAYER_STATE_PREPARING] = enter_preparing,
        [ESP_PLAYER_STATE_PLAYING] = enter_playing,
        [ESP_PLAYER_STATE_PAUSED] = enter_paused,
        [ESP_PLAYER_STATE_STOPPED] = enter_stopped,
        [ESP_PLAYER_STATE_FINISHED] = enter_finished,
        [ESP_PLAYER_STATE_ERROR] = enter_error,
    };
    esp_player_state_t old_state = stream->main_state;
    ESP_LOGI(TAG, "State transition: %s -> %s", get_state_name(old_state), get_state_name(new_state));

    stream->main_state = new_state;
    if (new_state < (sizeof(k_state_enter) / sizeof(k_state_enter[0])) && k_state_enter[new_state]) {
        k_state_enter[new_state](stream, old_state);
    }
    return ESP_PLAYER_ERR_OK;
}

static void _player_init_params(esp_player_stream_t *stream)
{
    player_pipe_reset_all(stream);
    stream->error_source = ESP_PLAYER_ERROR_SOURCE_NONE;
    s_aud_ops->init_params_format(stream);
    s_vid_ops->init_params_format(stream);
}

static void start_playback(esp_player_stream_t *stream)
{
    if ((stream->av_mask & ESP_PLAYER_MASK_AV) == 0) {
        stream->seek.start_pos_ms = 0;
        ESP_LOGE(TAG, "Invalid av_mask: 0x%x", stream->av_mask);
        player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
        return;
    }
    _player_init_params(stream);
    if (stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE) {
        stream->seek.start_pos_ms = 0;
        ESP_LOGE(TAG, "Init params failed (error_source=%d), transitioning to ERROR",
                 stream->error_source);
        player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
        return;
    }
    bool enable_network_buffering = ESP_PLAYER_DEFAULT_NETWORK_BUFFERING
                                    && _player_is_network_source_uri(stream)
                                    && !(stream->buffer_cfg != NULL && stream->buffer_cfg->disable_network_buffering);
    if (enable_network_buffering) {
        if (stream->buffer_ctrl == NULL) {
            stream->buffer_ctrl = (player_buffer_ctrl_t *)calloc(1, sizeof(player_buffer_ctrl_t));
            if (stream->buffer_ctrl == NULL) {
                ESP_LOGW(TAG, "No mem for buffer_ctrl, buffering gate disabled for this run");
            }
        }
    } else if (stream->buffer_ctrl) {
        free(stream->buffer_ctrl);
        stream->buffer_ctrl = NULL;
    }
    if (stream->buffer_ctrl) {
        stream->buffer_ctrl->gate_state = ESP_PLAYER_BUFFER_GATE_NONE;
        stream->buffer_ctrl->low_since = 0;
        stream->buffer_ctrl->pool_limited = false;
        stream->buffer_ctrl->extractor_push_blocked = false;
        player_ports_buffer_reset_tracking(stream);
    }
    if (enable_network_buffering && stream->buffer_ctrl) {
        stream->buffer_ctrl->gate_state = ESP_PLAYER_BUFFER_GATE_PRE_BUFFERING;
        esp_player_event_msg_t event_msg = {
            .event_type = ESP_PLAYER_EVENT_BUFFERING,
            .data = NULL,
            .data_len = 0,
        };
        player_send_event(stream, &event_msg);
    }
    // Sync handle lives for the entire player lifetime; reset runtime pts/flags before each run.
    player_sync_reset(stream->sync_handle);
    /* seek.start_pos_ms is where playback will begin. The render clock stays 0 until a frame is accepted. */
    uint64_t pending_seek = stream->seek.start_pos_ms;
    player_sync_set_seek_target(stream->sync_handle, pending_seek);
    if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR) {
        player_clear_all_queues(stream);
        start_decoder_by_mode(stream, ESP_PLAYER_MASK_AV);
    } else {
        if (player_prepare_frame_queues(stream) != ESP_PLAYER_ERR_OK) {
            stream->seek.start_pos_ms = 0;
            ESP_LOGE(TAG, "Failed to prepare frame queues, transitioning to ERROR");
            player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
            return;
        }
        start_decoder_by_mode(stream, (uint8_t)stream->av_mask);
    }
    stream->seek.start_pos_ms = 0;
    if (stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE && !player_any_pipe_expected(stream)) {
        ESP_LOGE(TAG, "Pipeline bring-up failed (error_source=%d), transitioning to ERROR",
                 stream->error_source);
        player_transition_to_state(stream, ESP_PLAYER_STATE_ERROR);
    }
}

static void paused_playback(esp_player_stream_t *stream)
{
    ESP_LOGI(TAG, "Paused playback");
    if (stream->sync_handle) {
        player_sync_resume(stream->sync_handle);
    }
}

static void finished_playback(esp_player_stream_t *stream)
{
    if (player_pipe_is_expected(stream, PLAYER_PIPE_EXTRACTOR)) {
        esp_gmf_pipeline_seek(stream->extractor, 0);
        return;
    }
    if (s_aud_ops->finished_try_seek(stream)) {
        return;
    }
    (void)s_vid_ops->finished_try_seek(stream);
}

static void pause_playback(esp_player_stream_t *stream)
{
    ESP_LOGI(TAG, "Pause playback");
    if (stream->sync_handle) {
        player_sync_pause(stream->sync_handle);
    }
}

static void stop_playback(esp_player_stream_t *stream)
{
    ESP_LOGD(TAG, "Stopping playback");
    xSemaphoreTake(stream->lock, portMAX_DELAY);
    stream->loop_count = 0;
    xSemaphoreGive(stream->lock);
    xSemaphoreTake(stream->lock_resource, portMAX_DELAY);
    stream->is_stop = true;
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    esp_gmf_db_handle_t aud_db = player_audio_db(stream);
    esp_gmf_db_handle_t vid_db = player_video_db(stream);
    if (stream->audio_side) {
        player_set_task_timeout(player_pipeline_task(stream->audio_side->decoder), 100);
        player_set_task_timeout(player_pipeline_task(stream->audio_side->render), 100);
    }
    if (stream->video_side) {
        player_set_task_timeout(player_pipeline_task(stream->video_side->decoder), 100);
        player_set_task_timeout(player_pipeline_task(stream->video_side->render), 100);
    }
    player_set_task_timeout(player_pipeline_task(stream->extractor), 100);
    if (stream->sync_handle) {
        player_sync_resume(stream->sync_handle);
    }
    /**
     * Stop pipelines back-to-front (render -> decoder -> extractor) so output stops
     * immediately and downstream data_bus/frame_queue readers are aborted before upstream writers.
     */
    do {
        ret = ESP_GMF_ERR_OK;
        if (player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_RENDER) && stream->audio_side && stream->audio_side->render) {
            ret |= player_stop_render(stream, PLAYER_PIPE_AUDIO_RENDER, aud_db, stream->audio_side->render);
        }
        if (player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_RENDER) && stream->video_side && stream->video_side->render) {
            ret |= player_stop_render(stream, PLAYER_PIPE_VIDEO_RENDER, vid_db, stream->video_side->render);
        }
        if (player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_DEC) && stream->audio_side && stream->audio_side->decoder) {
            ret |= player_stop_decoder(stream, stream->audio_side->frame_queue,
                                       &stream->audio_side->read_node,
                                       PLAYER_PIPE_AUDIO_DEC,
                                       stream->audio_side->decoder, aud_db);
        }
        if (player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_DEC) && stream->video_side && stream->video_side->decoder) {
            ret |= player_stop_decoder(stream, stream->video_side->frame_queue,
                                       &stream->video_side->read_node,
                                       PLAYER_PIPE_VIDEO_DEC,
                                       stream->video_side->decoder, vid_db);
        }
        player_release_held_decoder_frames(stream);
        if (player_pipe_is_expected(stream, PLAYER_PIPE_EXTRACTOR)) {
            ret |= player_stop_extractor(stream);
        }
    } while (0);
    (void)ret;

    // Keep sync_handle alive across run/stop cycles; only destroyed in esp_player_deinit.
    player_abort_all_queues(stream);
    player_pipe_reset_all(stream);
    player_close_input_io(stream);
    xSemaphoreGive(stream->lock_resource);
}

static void deinit_audio_path(esp_player_stream_t *stream)
{
    player_destroy_audio_path(stream);
    if (stream->audio_side) {
        memset(&stream->audio_side->track_info, 0, sizeof(esp_player_track_info_t));
        stream->audio_side->track_info.track_type = ESP_PLAYER_TRACK_TYPE_AUDIO;
    }
}

static void deinit_video_path(esp_player_stream_t *stream)
{
    player_destroy_video_path(stream);
    if (stream->video_side) {
        memset(&stream->video_side->track_info, 0, sizeof(esp_player_track_info_t));
        stream->video_side->track_info.track_type = ESP_PLAYER_TRACK_TYPE_VIDEO;
        stream->video_side->decoded_format = ESP_PLAYER_FORMAT_NONE;
    }
}

static void deinit_extractor_path(esp_player_stream_t *stream)
{
    player_destroy_extractor_path(stream);
}

static void handle_playback_finished(esp_player_stream_t *stream)
{
    ESP_LOGI(TAG, "Playback finished");
    xSemaphoreTake(stream->lock_resource, portMAX_DELAY);
    player_abort_all_queues(stream);
    player_reset_all_db(stream);
    player_close_input_io(stream);
    xSemaphoreGive(stream->lock_resource);
}

static void handle_error_state(esp_player_stream_t *stream, esp_player_state_t old_state)
{
    ESP_LOGE(TAG, "Handling error state");
    player_sync_set_seek_target(stream->sync_handle, 0);
    esp_player_error_source_t handled_source = stream->error_source;
    bool is_audio_err = (handled_source == ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER
                         || handled_source == ESP_PLAYER_ERROR_SOURCE_AUDIO_RENDER);
    bool is_video_err = (handled_source == ESP_PLAYER_ERROR_SOURCE_VIDEO_DECODER
                         || handled_source == ESP_PLAYER_ERROR_SOURCE_VIDEO_RENDER);
    bool can_survive = (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR)
                       && ((is_audio_err && player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_RENDER))
                           || (is_video_err && player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_RENDER)));
    if (!can_survive) {
        stop_playback(stream);
        xSemaphoreTake(stream->lock_resource, portMAX_DELAY);
        deinit_audio_path(stream);
        deinit_video_path(stream);
        deinit_extractor_path(stream);
        xSemaphoreGive(stream->lock_resource);
        /* API ACK bits are cleared by the matching API before send and auto-cleared after a successful wait. */
        const uint32_t api_ack_bits = _CTRL_PLAYER_RUN | _CTRL_PLAYER_PAUSED | _CTRL_PLAYER_RESUMED
                                      | _CTRL_PLAYER_STOPPED | _CTRL_PLAYER_SEEKING;
        player_clear_events(stream, _CTRL_ALL_EVENTS & ~api_ack_bits);
        SET_EVENTS_BY_STATE_IN_ERROR(stream, old_state);
        return;
    }
    if (is_audio_err) {
        s_aud_ops->stop_path(stream);
        xSemaphoreTake(stream->lock_resource, portMAX_DELAY);
        deinit_audio_path(stream);
        xSemaphoreGive(stream->lock_resource);
        player_clear_events(stream, _CTRL_PLAYER_SYNC_AUDIO_RESUMED | _CTRL_PLAYER_DECODER_AUDIO_SEEK_DONE);
        if (old_state == ESP_PLAYER_STATE_ERROR) {
            player_set_events(stream, _CTRL_ALL_EVENTS);
        }
    } else if (is_video_err) {
        s_vid_ops->stop_path(stream);
        xSemaphoreTake(stream->lock_resource, portMAX_DELAY);
        deinit_video_path(stream);
        xSemaphoreGive(stream->lock_resource);
        player_clear_events(stream, _CTRL_PLAYER_SYNC_VIDEO_RESUMED | _CTRL_PLAYER_DECODER_VIDEO_SEEK_DONE);
        if (old_state == ESP_PLAYER_STATE_ERROR) {
            player_set_events(stream, _CTRL_ALL_EVENTS);
        }
    }
    /* Clear only the error_source that was just handled; preserve any new error_source
     * raised concurrently by the surviving path during teardown. */
    atomic_compare_exchange_strong(&stream->error_source, &handled_source, ESP_PLAYER_ERROR_SOURCE_NONE);
    bool survivor_render_ready =
        (player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_RENDER) == PLAYER_PIPE_STATE_RUNNING)
        || (player_pipe_get_state(stream, PLAYER_PIPE_VIDEO_RENDER) == PLAYER_PIPE_STATE_RUNNING);
    if (survivor_render_ready && old_state == ESP_PLAYER_STATE_PREPARING) {
        ESP_LOGI(TAG, "Partial error in PREPARING, surviving stream auto-play");
        player_transition_to_state(stream, ESP_PLAYER_STATE_PLAYING);
    } else {
        ESP_LOGI(TAG, "Partial error, keep surviving stream in %s (render_ready=%d)",
                 get_state_name(old_state), survivor_render_ready);
        stream->main_state = old_state;
    }
    player_complete_if_all_finished(stream);
}

static player_seek_wait_result_t wait_seek_done(esp_player_stream_t *stream, uint32_t seek_done_bits)
{
    if (stream == NULL || stream->sync_evt == NULL) {
        ESP_LOGE(TAG, "Seek wait failed: stream or sync event is NULL");
        return PLAYER_SEEK_WAIT_FAIL;
    }

    const uint32_t interrupt_bits = _CTRL_PLAYER_SEEK_CANCEL | _CTRL_PLAYER_SEEK_ASYNC_ERROR;
    uint32_t pending = seek_done_bits;
    const uint32_t timeout_ms = stream->seek.timeout_ms;
    const TickType_t budget_ticks = pdMS_TO_TICKS(timeout_ms);
    const TickType_t start_tick = xTaskGetTickCount();

    for (;;) {
        TickType_t elapsed = xTaskGetTickCount() - start_tick;
        TickType_t remain = 0;
        if (pending != 0 && elapsed < budget_ticks) {
            remain = budget_ticks - elapsed;
        }
        EventBits_t bits = xEventGroupWaitBits(stream->sync_evt, pending | interrupt_bits,
                                               pdFALSE, pdFALSE, remain);
        if (bits & _CTRL_PLAYER_SEEK_CANCEL) {
            return PLAYER_SEEK_WAIT_CANCEL;
        }
        if (bits & _CTRL_PLAYER_SEEK_ASYNC_ERROR) {
            player_clear_events(stream, _CTRL_PLAYER_SEEK_ASYNC_ERROR);
        }
        if (stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE) {
            return PLAYER_SEEK_WAIT_FAIL;
        }
        pending &= ~bits;
        if (pending == 0
            || (__atomic_load_n(&stream->seek.fast_effective, __ATOMIC_ACQUIRE)
                && (seek_done_bits & _CTRL_PLAYER_DECODER_AUDIO_SEEK_DONE)
                && (bits & _CTRL_PLAYER_DECODER_AUDIO_SEEK_DONE))) {
            return PLAYER_SEEK_WAIT_OK;
        }
        elapsed = xTaskGetTickCount() - start_tick;
        if (elapsed >= budget_ticks) {
            ESP_LOGW(TAG, "Seek decoder wait timeout: missing=0x%" PRIx32 " budget=%" PRIu32 " ms",
                     pending, timeout_ms);
            return PLAYER_SEEK_WAIT_TIMEOUT;
        }
    }
}

static player_seek_wait_result_t seek_playback(esp_player_stream_t *stream, esp_player_state_t old_state)
{
    ESP_LOGI(TAG, "Seeking playback");
    bool pipe_failed = false;
    player_clear_events(stream, _CTRL_PLAYER_DECODER_AUDIO_SEEK_DONE | _CTRL_PLAYER_DECODER_VIDEO_SEEK_DONE);

    esp_gmf_element_handle_t ext_el_seek = player_extractor_el(stream);
    if (ext_el_seek && player_pipe_get_state(stream, PLAYER_PIPE_EXTRACTOR) == PLAYER_PIPE_STATE_PAUSED) {
        if (player_extractor_seek(ext_el_seek, player_sync_get_seek_target(stream->sync_handle)) != ESP_GMF_ERR_OK) {
            player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_EXTRACTOR, "seek extractor locate failed");
            return PLAYER_SEEK_WAIT_FAIL;
        }
    }
    ESP_LOGD(TAG, "%s:%d old_state=%s", __func__, __LINE__, get_state_name(old_state));
    if (stream->sync_handle) {
        player_sync_reset(stream->sync_handle);
        if (stream->video_side && player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_DEC)
            && stream->video_side->track_info.video_info.fps > 0) {
            player_sync_set_video_fps(stream->sync_handle, stream->video_side->track_info.video_info.fps);
            player_sync_enable_video_fps_sync(stream->sync_handle, true);
        }
        if (old_state == ESP_PLAYER_STATE_PAUSED) {
            player_sync_pause(stream->sync_handle);
        }
    }
    player_clear_all_queues(stream);
    player_release_held_decoder_frames(stream);
    if (stream->audio_side && stream->audio_side->decoder) {
        esp_gmf_element_handle_t aud_dec_el = NULL;
        if (esp_gmf_pipeline_get_el_by_name(stream->audio_side->decoder, AUDIO_DECODER_TAG, &aud_dec_el) == ESP_GMF_ERR_OK
            && aud_dec_el != NULL) {
            esp_gmf_element_process_reset(aud_dec_el, NULL);
        }
    }
    if (stream->video_side && stream->video_side->decoder) {
        esp_gmf_element_handle_t vid_dec_el = NULL;
        if (esp_gmf_pipeline_get_el_by_name(stream->video_side->decoder, VIDEO_DECODER_TAG, &vid_dec_el) == ESP_GMF_ERR_OK
            && vid_dec_el != NULL) {
            esp_gmf_element_process_reset(vid_dec_el, NULL);
        }
    }
    esp_gmf_element_handle_t audio_render_el = NULL;
    esp_gmf_element_handle_t video_render_el = NULL;
    s_aud_ops->seek_flush_render(stream, &audio_render_el);
    s_vid_ops->seek_flush_render(stream, &video_render_el);

    if (player_pipe_get_state(stream, PLAYER_PIPE_EXTRACTOR) == PLAYER_PIPE_STATE_PAUSED) {
        if (esp_gmf_pipeline_resume(stream->extractor) != ESP_GMF_ERR_OK) {
            player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_EXTRACTOR, "seek resume extractor failed");
            pipe_failed = true;
        } else {
            player_pipe_set_state(stream, PLAYER_PIPE_EXTRACTOR, PLAYER_PIPE_STATE_RUNNING);
        }
    } else if (player_pipe_is_expected(stream, PLAYER_PIPE_EXTRACTOR)) {
        player_close_input_io(stream);
        stream->seek.start_pos_ms = player_sync_get_seek_target(stream->sync_handle);
        player_pipe_bump_gen(stream, PLAYER_PIPE_EXTRACTOR);
        if (player_create_extractor_pipeline(stream) == ESP_PLAYER_ERR_OK) {
            player_pipe_set_state(stream, PLAYER_PIPE_EXTRACTOR, PLAYER_PIPE_STATE_STARTING);
        } else {
            pipe_failed = true;
        }
        stream->seek.start_pos_ms = 0;
    }
    if (s_aud_ops->seek_resume_or_create_decoder(stream) != ESP_PLAYER_ERR_OK) {
        pipe_failed = true;
    }
    if (s_vid_ops->seek_resume_or_create_decoder(stream) != ESP_PLAYER_ERR_OK) {
        pipe_failed = true;
    }

    if (s_aud_ops->seek_create_render_if_expected(stream) != ESP_PLAYER_ERR_OK) {
        pipe_failed = true;
    }
    if (s_vid_ops->seek_create_render_if_expected(stream) != ESP_PLAYER_ERR_OK) {
        pipe_failed = true;
    }

    if (stream->sync_handle) {
        player_sync_resume(stream->sync_handle);
    }
    uint32_t seek_done_bits = s_aud_ops->seek_done_bit(stream) | s_vid_ops->seek_done_bit(stream);
    player_seek_wait_result_t wait_result = PLAYER_SEEK_WAIT_OK;
    if (pipe_failed) {
        if (stream->error_source == ESP_PLAYER_ERROR_SOURCE_NONE) {
            player_raise_error_source(stream, ESP_PLAYER_ERROR_SOURCE_EXTRACTOR, "seek pipeline restart failed");
        }
        wait_result = PLAYER_SEEK_WAIT_FAIL;
    } else if (stream->error_source != ESP_PLAYER_ERROR_SOURCE_NONE) {
        wait_result = PLAYER_SEEK_WAIT_FAIL;
    } else {
        wait_result = wait_seek_done(stream, seek_done_bits);
    }
    if (seek_done_bits != 0 || wait_result == PLAYER_SEEK_WAIT_FAIL || wait_result == PLAYER_SEEK_WAIT_CANCEL) {
        if (old_state == ESP_PLAYER_STATE_PAUSED && stream->sync_handle) {
            player_sync_pause(stream->sync_handle);
        }
        s_aud_ops->seek_disable_flush(audio_render_el);
        s_vid_ops->seek_disable_flush(video_render_el);
    } else {
        if (stream->audio_side && stream->audio_side->data_bus) {
            player_data_bus_reset_meta(stream->audio_side->data_bus);
        }
        if (stream->video_side && stream->video_side->data_bus) {
            player_data_bus_reset_meta(stream->video_side->data_bus);
        }
        esp_gmf_db_handle_t aud_db_seek = player_audio_db(stream);
        esp_gmf_db_handle_t vid_db_seek = player_video_db(stream);
        if (aud_db_seek) {
            esp_gmf_db_abort(aud_db_seek);
            esp_gmf_db_done_write(aud_db_seek);
        }
        if (vid_db_seek) {
            esp_gmf_db_abort(vid_db_seek);
            esp_gmf_db_done_write(vid_db_seek);
        }
    }
    return wait_result;
}

static void start_decoder_by_mode(esp_player_stream_t *stream, uint8_t av_mask)
{
    switch (av_mask) {
        case ESP_PLAYER_MASK_AUDIO:
            s_aud_ops->start_decoder_mask(stream);
            break;
        case ESP_PLAYER_MASK_VIDEO:
            s_vid_ops->start_decoder_mask(stream);
            break;
        case ESP_PLAYER_MASK_AV:
            if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR) {
                ESP_LOGD(TAG, "Starting extractor");
                if ((stream->av_mask & ESP_PLAYER_MASK_AUDIO) && stream->audio_side) {
                    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_DEC, PLAYER_PIPE_STATE_PENDING);
                    player_pipe_set_state(stream, PLAYER_PIPE_AUDIO_RENDER, PLAYER_PIPE_STATE_PENDING);
                }
                if ((stream->av_mask & ESP_PLAYER_MASK_VIDEO) && stream->video_side) {
                    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_DEC, PLAYER_PIPE_STATE_PENDING);
                    player_pipe_set_state(stream, PLAYER_PIPE_VIDEO_RENDER, PLAYER_PIPE_STATE_PENDING);
                }
                player_pipe_bump_gen(stream, PLAYER_PIPE_EXTRACTOR);
                player_pipe_set_state(stream, PLAYER_PIPE_EXTRACTOR, PLAYER_PIPE_STATE_STARTING);
                if (player_create_extractor_pipeline(stream) == ESP_PLAYER_ERR_OK) {
                    ESP_LOGI(TAG, "Extractor started, waiting for track info event");
                } else {
                    for (int i = 0; i < PLAYER_PIPE_MAX; ++i) {
                        stream->pipe_state[i] = PLAYER_PIPE_STATE_NONE;
                    }
                }
            } else {
                /* FILL/BLOCK: demux is external — start both decoder paths directly. */
                ESP_LOGD(TAG, "Starting dual decoders for fill/block AV");
                s_aud_ops->start_decoder_mask(stream);
                s_vid_ops->start_decoder_mask(stream);
            }
            break;
        default:
            ESP_LOGE(TAG, "Invalid sub state for decoder start");
            break;
    }
}

void player_state_init(void)
{
    s_aud_ops = player_st_get_audio_ops();
    s_vid_ops = player_st_get_video_ops();
}

const char *get_state_name(esp_player_state_t state)
{
    if (state < (sizeof(k_state_names) / sizeof(k_state_names[0])) && k_state_names[state]) {
        return k_state_names[state];
    }
    return "UNKNOWN";
}

const char *get_cmd_name(esp_player_cmd_type_t cmd_type)
{
    if (cmd_type < (sizeof(k_cmd_names) / sizeof(k_cmd_names[0])) && k_cmd_names[cmd_type]) {
        return k_cmd_names[cmd_type];
    }
    return "UNKNOWN";
}

esp_player_err_t handle_state_cmd(esp_player_stream_t *stream, esp_player_cmd_msg_t *cmd)
{
    ESP_LOGI(TAG, "Handling cmd: %s in state: %s", get_cmd_name(cmd->cmd_type), get_state_name(stream->main_state));

    /* 1. State- or runtime-dependent commands are routed to dedicated handlers. */
    if (try_handle_complex_cmd(stream, cmd)) {
        return ESP_PLAYER_ERR_OK;
    }

    /* 2. Fall through to the (from, cmd) -> to lookup table. */
    if (cmd->cmd_type == ESP_PLAYER_CMD_ERROR) {
        esp_player_error_source_t cmd_src = (esp_player_error_source_t)(uintptr_t)cmd->data;
        uint8_t pipe_id = (uint8_t)(cmd_src - ESP_PLAYER_ERROR_SOURCE_EXTRACTOR);
        if (cmd_src < ESP_PLAYER_ERROR_SOURCE_EXTRACTOR
            || cmd_src > ESP_PLAYER_ERROR_SOURCE_VIDEO_RENDER
            || cmd->pipe_id != pipe_id
            || cmd->pipe_gen != stream->pipe_gen[pipe_id]) {
            ESP_LOGW(TAG, "Drop CMD_ERROR: source %d pipe %u gen %u",
                     (int)cmd_src, cmd->pipe_id, cmd->pipe_gen);
            return ESP_PLAYER_ERR_OK;
        }
        stream->error_source = cmd_src;
    }
    for (size_t i = 0; i < sizeof(k_edges) / sizeof(k_edges[0]); i++) {
        const state_edge_t *e = &k_edges[i];
        if (e->from != stream->main_state || e->cmd != cmd->cmd_type) {
            continue;
        }
        if (e->to != stream->main_state) {
            player_transition_to_state(stream, e->to);
        }
        return ESP_PLAYER_ERR_OK;
    }

    /* 3. Unhandled command: log, unblock any waiting caller, and drop. */
    ESP_LOGW(TAG, "Unsupported cmd (%s) in %s state",
             get_cmd_name(cmd->cmd_type), get_state_name(stream->main_state));
    switch (cmd->cmd_type) {
        case ESP_PLAYER_CMD_PREPARE:
            player_set_events(stream, _CTRL_PLAYER_RUN | _CTRL_RUN_TO_END);
            break;
        case ESP_PLAYER_CMD_PAUSE:
            player_set_events(stream, _CTRL_PLAYER_PAUSED);
            break;
        case ESP_PLAYER_CMD_RESUME:
            player_set_events(stream, _CTRL_PLAYER_RESUMED);
            break;
        case ESP_PLAYER_CMD_STOP:
            player_set_events(stream, _CTRL_PLAYER_STOPPED | _CTRL_RUN_TO_END);
            break;
        case ESP_PLAYER_CMD_SEEK:
            free(cmd->data);
            player_set_events(stream, _CTRL_PLAYER_SEEKING);
            break;
        default:
            break;
    }
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_send_cmd(esp_player_stream_t *stream, esp_player_cmd_msg_t *cmd)
{
    if (stream == NULL || cmd == NULL) {
        ESP_LOGE(TAG, "Invalid argument: stream=%p, cmd=%p", stream, cmd);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (stream->cmd_queue == NULL) {
        ESP_LOGE(TAG, "Command queue is NULL, player may be deinitialized");
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (xQueueSend(stream->cmd_queue, cmd, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGE(TAG, "Failed to send command to queue");
        return ESP_PLAYER_ERR_TIMEOUT;
    }
    return ESP_PLAYER_ERR_OK;
}

void player_report_error(esp_player_stream_t *stream, esp_player_error_source_t error_source,
                         const char *reason)
{
    if (error_source < ESP_PLAYER_ERROR_SOURCE_EXTRACTOR
        || error_source > ESP_PLAYER_ERROR_SOURCE_VIDEO_RENDER) {
        ESP_LOGE(TAG, "Report error failed: invalid source %d", (int)error_source);
        return;
    }

    /* Snapshot generation before log/wake so a later teardown cannot stamp a newer gen. */
    uint8_t pipe_id = (uint8_t)(error_source - ESP_PLAYER_ERROR_SOURCE_EXTRACTOR);
    uint16_t pipe_gen = stream->pipe_gen[pipe_id];
    esp_player_error_source_t expected = ESP_PLAYER_ERROR_SOURCE_NONE;
    bool claimed = false;

    portENTER_CRITICAL(&stream->seek.lock);
    bool first = atomic_compare_exchange_strong(&stream->error_source, &expected, error_source);
    claimed = player_seek_in_progress(stream) && (first || expected == error_source);
    portEXIT_CRITICAL(&stream->seek.lock);
    if (first) {
        ESP_LOGE(ESP_PLAYER_TAG, "Error source raised: %d (%s)", error_source, reason ? reason : "");
    }
    if (claimed) {
        player_set_events(stream, _CTRL_PLAYER_SEEK_ASYNC_ERROR);
        return;
    }

    /* Raise before sending: port loops check `stream->error_source` immediately, and
     * `cmd.data` also carries the source value so a concurrent partial-error clear
     * cannot lose a queued error command's source. */
    esp_player_cmd_msg_t cmd = {
        .cmd_type = ESP_PLAYER_CMD_ERROR,
        .data = (void *)(uintptr_t)error_source,
        .pipe_id = pipe_id,
        .pipe_gen = pipe_gen,
    };
    player_send_cmd(stream, &cmd);
}
