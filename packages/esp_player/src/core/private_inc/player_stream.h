/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdatomic.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_extractor_id3_parser.h"
#include "sdkconfig.h"

#include "esp_gmf_io.h"
#include "esp_gmf_pool.h"
#include "esp_gmf_pipeline.h"
#include "esp_gmf_task.h"
#include "esp_gmf_event.h"
#include "esp_gmf_data_queue.h"
#include "esp_gmf_new_databus.h"
#if CONFIG_ESP_PLAYER_ENABLE_AUDIO
#include "esp_gmf_audio_dec.h"
#endif  /* CONFIG_ESP_PLAYER_ENABLE_AUDIO */

#include "esp_player_types.h"
#include "esp_player.h"
#include "esp_player_advance.h"
#include "player_sync.h"
#include "player_helper.h"
#include "player_extractor.h"
#include "player_data_bus.h"
#include "player_state.h"
#include "player_defaults_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

#define ESP_PLAYER_TAG  "ESP_PLAYER"

#define ESP_PLAYER_CMD_QUEUE_SIZE     (20)
#define ESP_PLAYER_AUDIO_SPEED        (1.0)
#define ESP_PLAYER_VIDEO_SPEED        (1.0)
#define ESP_PLAYER_READ_WAIT_TIME_MS  (10 * 1000)

#define ESP_PLAYER_VIDEO_QUEUE_SIZE  (128)
#define ESP_PLAYER_AUDIO_QUEUE_SIZE  (128)

#define ESP_PLAYER_VIDEO_BLOCK_NUM   (4)
#define ESP_PLAYER_AUDIO_RB_TIME_MS  (400)

#define LOCK_TIMEOUT_MS  5000
#define TASK_TIMEOUT_MS  60000

#define EXTRACTOR_TAG      "extractor"
#define AUDIO_DECODER_TAG  "aud_dec"
#define VIDEO_DECODER_TAG  "vid_dec"
#define AUDIO_RENDER_TAG   "aud_render"
#define VIDEO_RENDER_TAG   "vid_render"

#define PLAYER_STREAM_LOCK(stream)  do {                                        \
    if ((stream)->lock == NULL) {                                               \
        ESP_LOGE(ESP_PLAYER_TAG, "Lock is NULL, player may be deinitialized");  \
        return ESP_PLAYER_ERR_INVALID_ARG;                                      \
    }                                                                           \
    xSemaphoreTake((stream)->lock, portMAX_DELAY);                              \
} while (0)

#define PLAYER_STREAM_UNLOCK(stream)  xSemaphoreGive((stream)->lock)

/**
 * @brief  Pipeline slot identifiers managed by esp_player
 */
typedef enum {
    PLAYER_PIPE_EXTRACTOR    = 0,  /*!< Container extractor pipeline */
    PLAYER_PIPE_AUDIO_DEC    = 1,  /*!< Audio decoder pipeline */
    PLAYER_PIPE_AUDIO_RENDER = 2,  /*!< Audio renderer pipeline */
    PLAYER_PIPE_VIDEO_DEC    = 3,  /*!< Video decoder pipeline */
    PLAYER_PIPE_VIDEO_RENDER = 4,  /*!< Video renderer pipeline */
    PLAYER_PIPE_MAX          = 5,  /*!< Total number of pipeline slots */
} player_pipe_id_t;

/**
 * @brief  Lifecycle state of each pipeline slot (owned and mutated by player_cmd task)
 */
typedef enum {
    PLAYER_PIPE_STATE_NONE     = 0,  /*!< Not participating in current session */
    PLAYER_PIPE_STATE_PENDING  = 1,  /*!< Expected in current session, waiting for upstream info to start */
    PLAYER_PIPE_STATE_STARTING = 2,  /*!< esp_gmf_pipeline_run() called, waiting for STATE_RUNNING */
    PLAYER_PIPE_STATE_RUNNING  = 3,  /*!< Pipeline is actively running */
    PLAYER_PIPE_STATE_PAUSED   = 4,  /*!< Pipeline is paused (e.g. during seek) */
    PLAYER_PIPE_STATE_FINISHED = 5,  /*!< Pipeline finished naturally (EOS) */
    PLAYER_PIPE_STATE_STOPPED  = 6,  /*!< Pipeline was explicitly stopped */
    PLAYER_PIPE_STATE_ERROR    = 7,  /*!< Pipeline encountered a runtime error */
} player_pipe_state_t;

/**
 * @brief  Player frame mode structure
 */
typedef enum {
    ESP_PLAYER_DEC_FRAME_MODE_EXTRACTOR,  /*!< Extractor mode */
    ESP_PLAYER_DEC_FRAME_MODE_FILL,       /*!< External frames: deep copy (data-queue-backed) */
    ESP_PLAYER_DEC_FRAME_MODE_BLOCK,      /*!< External frames: zero-copy */
    ESP_PLAYER_DEC_FRAME_MODE_UNKNOWN,    /*!< Unknown mode */
} esp_player_dec_frame_mode_t;

typedef struct player_frame_node player_frame_node_t;

/**
 * @brief  Per-track "side" (audio or video) — holds everything that only
 *         matters when that track type is selected via `av_mask`.
 *
 *         The two sides are allocated on demand in `esp_player_set_av_mask()`
 *         (see `player_side_reconcile()`) and freed either when the mask drops
 *         the bit or at `esp_player_deinit()`. An audio-only player therefore
 *         never pays for video fields (and vice versa).
 */
typedef struct {
    esp_gmf_pipeline_handle_t  decoder;      /*!< Audio decoder pipeline handle */
    esp_gmf_pipeline_handle_t  render;       /*!< Audio renderer pipeline handle */
    esp_gmf_data_queue_t      *frame_queue;  /*!< Queue carrying compressed audio frame nodes */
    player_frame_node_t       *read_node;    /*!< Frame node currently acquired by decoder */
    esp_player_track_info_t    track_info;   /*!< Cached audio track metadata */
    player_data_bus_t         *data_bus;     /*!< Player data bus with meta sidecar (decoder↔render) */
} player_audio_side_t;

typedef struct {
    esp_gmf_pipeline_handle_t  decoder;         /*!< Video decoder pipeline handle */
    esp_gmf_pipeline_handle_t  render;          /*!< Video renderer pipeline handle */
    esp_gmf_data_queue_t      *frame_queue;     /*!< Queue carrying compressed video frame nodes */
    player_frame_node_t       *read_node;       /*!< Frame node currently acquired by decoder */
    esp_player_track_info_t    track_info;      /*!< Cached video track metadata */
    uint32_t                   decoded_format;  /*!< Pixel format the decoder outputs, needed by the renderer */
    player_data_bus_t         *data_bus;        /*!< Player data bus with meta sidecar (decoder↔render) */
} player_video_side_t;

typedef enum {
    ESP_PLAYER_BUFFER_GATE_NONE          = 0,  /*!< No buffering gate */
    ESP_PLAYER_BUFFER_GATE_PRE_BUFFERING = 1,  /*!< Startup pre-buffering gate */
    ESP_PLAYER_BUFFER_GATE_RE_BUFFERING  = 2,  /*!< Runtime re-buffering gate */
} esp_player_buffer_gate_t;

/**
 * @brief  Buffered PTS span of one track: what the ports pushed vs what the decoder took
 */
typedef struct {
    bool      valid;      /*!< Span has a zero point (the first frame was queued). */
    uint64_t  write_pts;  /*!< PTS (ms) of the newest frame pushed to the queue. */
    uint64_t  read_pts;   /*!< PTS (ms) of the newest frame taken by the decoder. */
} player_buffer_span_t;

typedef struct {
    esp_player_buffer_gate_t  gate_state;              /*!< Buffer gate sub-state (PRE_BUFFERING/RE_BUFFERING/NONE). */
    TickType_t                low_since;               /*!< Effective-buffer low-watermark enter tick (0 = inactive). */
    player_buffer_span_t      audio;                   /*!< Audio buffered PTS span; the gate measure. */
    player_buffer_span_t      video;                   /*!< Video buffered PTS span; the gate measure. */
    bool                      pool_limited;            /*!< Latch: demux pool cannot reach the re-buffering threshold. */
    bool                      extractor_push_blocked;  /*!< One-shot: extractor could not enqueue while gated. */
    bool                      source_eos;              /*!< Latch: demuxer queued EOS, no refill can arrive. */
} player_buffer_ctrl_t;

typedef struct {
    bool                           enable;         /*!< ID3 tag parsing requested; default false */
    bool                           finalize_done;  /*!< Extractor probe passed the ID3 region for this session */
    esp_extractor_id3_parser_hd_t  parser;         /*!< Player-owned ID3 parser handle; doubles as the tag cache */
} player_id3_ctx_t;

typedef enum {
    ESP_PLAYER_INPUT_CLOSED = 0,   /*!< Input IO not opened yet (reopen allowed) */
    ESP_PLAYER_INPUT_OPENED,       /*!< Input IO opened successfully */
    ESP_PLAYER_INPUT_OPEN_FAILED,  /*!< Input IO open latched as failed; stops reopen retries within one prepare */
} esp_player_input_state_t;

/**
 * @brief  Per-handle seek bookmark, wait budget, mode, and in-flight flags
 */
typedef struct {
    uint64_t                start_pos_ms;    /*!< Next-run start position; cleared at bring-up */
    uint32_t                bookmark_gen;    /*!< Newest accepted seek generation */
    uint32_t                timeout_ms;      /*!< Decoder seek-done wait budget in milliseconds */
    esp_player_seek_mode_t  mode;            /*!< Requested seek accuracy; default ACCURATE */
    bool                    fast_effective;  /*!< Atomic: FAST ctrl applied on current MP4 video */
    bool                    in_progress;     /*!< Atomic: seek in flight */
    portMUX_TYPE            lock;            /*!< Sync seek start/finish with worker error ownership */
} player_seek_ctx_t;

typedef struct esp_player_stream {
    /* Protect */
    SemaphoreHandle_t   lock;           /*!< API mutex: cmd enqueue & short sections; release before blocking sync wait. */
    SemaphoreHandle_t   lock_resource;  /*!< Pipeline/stop/dec_cfg/buffer-gate; longer holds, usually finite timeout. */
    EventGroupHandle_t  sync_evt;       /*!< Wait/advertise bits for blocking APIs (e.g. run/stop). */
    TaskHandle_t        cmd_task;       /*!< Command task handle */
    QueueHandle_t       cmd_queue;      /*!< Command queue handle */

    /* Properties */
    void                         *audio_render_hd;  /*!< esp_audio_render_stream_handle_t from esp_audio_render_stream_get() */
    void                         *video_render_hd;  /*!< esp_video_render_handle_t from esp_video_render_create() */
    esp_player_custom_elements_t *custom_elements;  /*!< Custom decoders; player-owned copy from set_custom_elements() */
    esp_player_task_config_t     *task_cfg;         /*!< NULL = built-in defaults; see esp_player_set_task_config() */
    esp_player_buffer_config_t   *buffer_cfg;       /*!< NULL = built-in defaults; see esp_player_set_buffer_config() */
    esp_player_event_callback_t   event_cb;         /*!< Event callback (set_event_cb) */
    void                         *event_ctx;        /*!< Callback context */
    QueueHandle_t                 event_queue;      /*!< Async `esp_player_event_msg_t` queue (set_event_queue) */

    /* Private */
    esp_gmf_io_handle_t        input_handle;  /*!< Input IO handle */
    esp_gmf_pool_handle_t      io_pool;       /*!< Input IO pool handle */
    esp_gmf_pipeline_handle_t  extractor;     /*!< Extractor pipeline; av_mask == AV */
#if CONFIG_ESP_PLAYER_ENABLE_AUDIO
    esp_audio_simple_dec_cfg_t  dec_cfg;          /*!< Decoder cfg; dec_cfg.heap player-owned when set */
#endif                                            /* CONFIG_ESP_PLAYER_ENABLE_AUDIO */
    esp_player_dec_frame_mode_t  dec_frame_mode;  /*!< Decoder frame mode */
    char                        *frame_url;       /*!< Active fill/block URL; owned by player */
    player_seek_ctx_t            seek;            /*!< Seek bookmark, budget, mode, and in-flight flags */
    int32_t                      loop_count;      /*!< Remaining repeat count (0, N>0, or -1 infinite) */
    player_audio_side_t         *audio_side;      /*!< Audio track side (lazy alloc) */
    player_video_side_t         *video_side;      /*!< Video track side (lazy alloc) */
    player_sync_handle_t         sync_handle;     /*!< PTS / sync logic (reused across runs) */
    player_buffer_ctrl_t        *buffer_ctrl;     /*!< Optional network rebuffer ctrl */
    player_id3_ctx_t             id3;             /*!< ID3 parsing state and cached tags (MP3 only) */

    /* Private (pipeline slots & flags) */
    uint8_t                   av_mask;                      /*!< Audio/Video mask */
    uint8_t                   submit_eos_mask;              /*!< FILL/BLOCK tracks that accepted EOS in this run */
    player_pipe_state_t       pipe_state[PLAYER_PIPE_MAX];  /*!< Per-pipeline lifecycle state */
    uint16_t                  pipe_gen[PLAYER_PIPE_MAX];    /*!< Per-pipeline instance generation; matched against
                                                                 cmd->pipe_gen to discard stale async events */
    bool                      is_stop;                      /*!< Stop requested (internal) */
    bool                      run_failed;                   /*!< Latched when a run ends in terminal ERROR (for run_to_end) */
    uint32_t                  submit_inflight;              /*!< Active esp_player_submit_frame calls */
    esp_player_input_state_t  input_state;                  /*!< Input IO open state */

    /* Private (FSM) */
    esp_player_state_t                  main_state;    /*!< High-level player state */
    _Atomic  esp_player_error_source_t  error_source;  /*!< Active fault; cleared on prepare or partial-error survival */
} esp_player_stream_t;

/** @brief  Signature of the pipeline factory accepted by `player_create_pipeline_if_expected`. */
typedef esp_player_err_t (*player_pipeline_factory_t)(esp_player_stream_t *stream, bool is_audio);

/**
 * @brief  Return a payload's buffer to whoever produced it.
 *
 *         The right "undo" action depends on how the payload entered the
 *         pipeline, which the caller does not need to know:
 *         - EXTRACTOR mode : returned to the extractor element's free-list
 *         - FILL mode      : internal data-queue block is consumed
 *         - BLOCK mode     : signal decoder-frame-done (user buffer not freed here)
 *
 *         Every drain / drop-frame / stop-abort path routes through this
 *         function so that ownership is honoured regardless of mode.
 *         Implemented in player_ports.c; declared here because the
 *         the frame-queue drain path depends on it.
 */
extern esp_gmf_err_io_t player_release_extractor_payload(esp_player_stream_t *stream, esp_gmf_payload_t *load);

#if CONFIG_ESP_PLAYER_ENABLE_AUDIO
/**
 * @brief  Ensure heap-backed default sub-config for audio dec_cfg.
 *
 * @note  Implemented in src/audio/player_dec_cfg.c. Declared here (instead of player_adec_defaults_cfg.h)
 *        because it depends on the full esp_player_stream_t typedef defined above.
 */
esp_player_err_t player_prepare_dec_cfg(esp_player_stream_t *stream, esp_player_format_t format);

/**
 * @brief  Free the heap-allocated decoder sub-config buffer attached to
 *         `stream->dec_cfg.dec_cfg` (owned by the player for non-simple codecs)
 *         and reset `cfg_size` to 0.
 *
 * @note  Implemented in src/audio/player_dec_cfg.c. Declared here for the same reason as
 *        player_prepare_dec_cfg.
 */
void player_free_dec_subcfg_heap(esp_player_stream_t *stream);
#endif  /* CONFIG_ESP_PLAYER_ENABLE_AUDIO */

/**
 * @brief  Retrieve the databus attached to a pipeline through its (single) element port ctx.
 *
 * @note  Implemented in player_stream.c (single copy; was static inline per TU).
 */
esp_gmf_db_handle_t player_get_db(esp_gmf_pipeline_handle_t pipe, bool use_out_port);

/* player_glue_{audio,video}.c when enabled; else player_stubs_{audio,video}.c */
esp_gmf_db_handle_t player_audio_db(esp_player_stream_t *stream);
esp_gmf_db_handle_t player_video_db(esp_player_stream_t *stream);

esp_gmf_element_handle_t player_extractor_el(esp_player_stream_t *stream);

int8_t player_audio_track_idx(esp_player_stream_t *stream);
int8_t player_video_track_idx(esp_player_stream_t *stream);

esp_player_err_t player_get_favor_type(const char *url, esp_player_format_t *format);

esp_player_format_t player_current_format(esp_player_stream_t *stream);

esp_gmf_task_handle_t player_pipeline_task(esp_gmf_pipeline_handle_t pipe);

void player_send_null_queue(esp_gmf_data_queue_t *queue);
void player_drop_single_queue(esp_player_stream_t *stream, esp_gmf_data_queue_t *queue,
                              player_frame_node_t **read_node);
void player_drop_all_queues(esp_player_stream_t *stream);
void player_release_held_decoder_frames(esp_player_stream_t *stream);
void player_set_task_timeout(esp_gmf_task_handle_t task, uint32_t timeout_ms);
void player_reset_audio_db(esp_player_stream_t *stream);
void player_reset_video_db(esp_player_stream_t *stream);
void player_reset_all_db(esp_player_stream_t *stream);
void player_clear_all_queues(esp_player_stream_t *stream);
void player_abort_all_queues(esp_player_stream_t *stream);
void player_send_event(esp_player_stream_t *stream, esp_player_event_msg_t *event_msg);
void player_close_input_io(esp_player_stream_t *stream);
void player_destroy_input_io(esp_player_stream_t *stream);
void player_destroy_audio_path(esp_player_stream_t *stream);
void player_destroy_video_path(esp_player_stream_t *stream);
void player_destroy_extractor_path(esp_player_stream_t *stream);
esp_gmf_err_t player_stop_decoder(esp_player_stream_t *stream, esp_gmf_data_queue_t *queue,
                                  player_frame_node_t **read_node,
                                  player_pipe_id_t pipe_id,
                                  esp_gmf_pipeline_handle_t pipe_hd,
                                  esp_gmf_db_handle_t db);
esp_gmf_err_t player_stop_render(esp_player_stream_t *stream, player_pipe_id_t pipe_id,
                                 esp_gmf_db_handle_t db,
                                 esp_gmf_pipeline_handle_t pipe_hd);
esp_gmf_err_t player_stop_extractor(esp_player_stream_t *stream);
void player_pause_extractor_task(esp_player_stream_t *stream,
                                 esp_gmf_event_state_t *state,
                                 esp_gmf_err_t *ret);
void player_pause_decoder_task(esp_player_stream_t *stream,
                               esp_gmf_task_handle_t decoder_task,
                               esp_gmf_db_handle_t db, esp_gmf_data_queue_t *queue,
                               player_frame_node_t **read_node,
                               esp_gmf_event_state_t *state,
                               player_pipe_id_t pipe_id, esp_gmf_err_t *ret);
void player_sync_pipe_state_from_task(esp_player_stream_t *stream,
                                      esp_gmf_pipeline_handle_t pipe,
                                      player_pipe_id_t pipe_id);
void player_raise_error_source(esp_player_stream_t *stream,
                               esp_player_error_source_t error_source,
                               const char *reason);

esp_player_err_t player_run_pipeline_with_timeout(esp_player_stream_t *stream,
                                                  esp_gmf_task_handle_t task,
                                                  uint32_t timeout_ms,
                                                  esp_gmf_pipeline_handle_t pipeline,
                                                  esp_player_error_source_t error_source);

esp_player_err_t player_create_pipeline_if_expected(esp_player_stream_t *stream,
                                                    player_pipeline_factory_t func,
                                                    player_pipe_id_t pipe_id, bool is_audio);

static inline bool player_seek_in_progress(const esp_player_stream_t *stream)
{
    return stream && __atomic_load_n(&stream->seek.in_progress, __ATOMIC_ACQUIRE);
}

static inline void player_seek_set_in_progress(esp_player_stream_t *stream, bool in_progress)
{
    if (stream) {
        __atomic_store_n(&stream->seek.in_progress, in_progress, __ATOMIC_RELEASE);
    }
}

static inline player_pipe_state_t player_pipe_get_state(const esp_player_stream_t *stream, player_pipe_id_t id)
{
    return (stream && id < PLAYER_PIPE_MAX) ? stream->pipe_state[id] : PLAYER_PIPE_STATE_NONE;
}

static inline void player_pipe_set_state(esp_player_stream_t *stream, player_pipe_id_t id, player_pipe_state_t st)
{
    if (stream && id < PLAYER_PIPE_MAX) {
        stream->pipe_state[id] = st;
    }
}

static inline uint16_t player_pipe_bump_gen(esp_player_stream_t *stream, player_pipe_id_t id)
{
    if (stream && id < PLAYER_PIPE_MAX) {
        return ++stream->pipe_gen[id];
    }
    return 0;
}

/**
 * @brief  Reset all pipeline slots to NONE and bump their generation counters
 *
 * @note  Bumping pipe_gen invalidates any late-arriving async pipeline events
 *        (checked in handle_cmd_pipe_state and handle_cmd_report_info) that were
 *        already queued in cmd_queue by a previous session or stopped pipeline.
 */
static inline void player_pipe_reset_all(esp_player_stream_t *stream)
{
    if (stream == NULL) {
        return;
    }
    for (int i = 0; i < PLAYER_PIPE_MAX; ++i) {
        stream->pipe_state[i] = PLAYER_PIPE_STATE_NONE;
        stream->pipe_gen[i]++;
    }
}

static inline bool player_pipe_is_expected(const esp_player_stream_t *stream, player_pipe_id_t id)
{
    return player_pipe_get_state(stream, id) != PLAYER_PIPE_STATE_NONE;
}

static inline bool player_pipe_is_active(const esp_player_stream_t *stream, player_pipe_id_t id)
{
    player_pipe_state_t st = player_pipe_get_state(stream, id);
    return (st == PLAYER_PIPE_STATE_STARTING
            || st == PLAYER_PIPE_STATE_RUNNING
            || st == PLAYER_PIPE_STATE_PAUSED);
}

static inline void player_send_pipe_state_cmd(esp_player_stream_t *stream, player_pipe_id_t id,
                                              esp_gmf_event_state_t evt_state)
{
    if (stream == NULL || id >= PLAYER_PIPE_MAX) {
        return;
    }
    esp_player_cmd_msg_t cmd = {
        .cmd_type = ESP_PLAYER_CMD_PIPE_STATE,
        .data = NULL,
        .data_len = 0,
        .pipe_id = (uint8_t)id,
        .pipe_evt_state = (uint8_t)evt_state,
        .pipe_gen = stream->pipe_gen[id],
    };
    player_send_cmd(stream, &cmd);
}

/**
 * @brief  Release the player-owned ID3 parser and reset probe state for a new source/session
 *
 * @note  Safe to call when no parser is open. Closing the parser also frees its cached tags.
 */
static inline void player_id3_reset(esp_player_stream_t *stream)
{
    if (stream == NULL) {
        return;
    }
    if (stream->id3.parser != NULL) {
        esp_extractor_id3_parser_close(stream->id3.parser);
        stream->id3.parser = NULL;
    }
    stream->id3.finalize_done = false;
}

#ifdef __cplusplus
}
#endif  /* __cplusplus */
