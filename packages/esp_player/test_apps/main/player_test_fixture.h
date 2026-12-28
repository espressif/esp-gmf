/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_audio_render.h"
#include "esp_gmf_job.h"
#include "esp_player.h"
#include "esp_player_advance.h"
#include "render_common.h"
#include "test_data.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

#define PT_MAX_STREAMS          4
#define PT_MAX_PROC_PER_STREAM  5

#define PT_EVT_PLAYED      (1 << 0)
#define PT_EVT_PAUSED      (1 << 1)
#define PT_EVT_STOPPED     (1 << 2)
#define PT_EVT_SEEK_DONE   (1 << 3)
#define PT_EVT_FINISHED    (1 << 4)
#define PT_EVT_ERROR       (1 << 5)
#define PT_EVT_BUFFERING   (1 << 6)
#define PT_EVT_BUFFERED    (1 << 7)
#define PT_EVT_TRACK_INFO  (1 << 8)
#define PT_EVT_AUDIO_INFO  (1 << 9)
#define PT_EVT_VIDEO_INFO  (1 << 10)
#define PT_EVT_ALL         (0x7FF)

#define PT_TIMEOUT_PLAY_MS       10000U
#define PT_TIMEOUT_STOP_MS       8000U
#define PT_TIMEOUT_SEEK_MS       5000U
#define PT_TIMEOUT_FINISH_MS     120000U
#define PT_TIMEOUT_HTTP_PLAY_MS  25000U
#define PT_TIMEOUT_HTTP_SEEK_MS  10000U
#define PT_HTTP_EOS_MARGIN_MS    15000U
#define PT_MIN_SEEK_FILE_BYTES   4096U

#define PT_STALL_SERVER_PORT       8123
#define PT_STALL_SERVER_URL        "http://127.0.0.1:8123/stall.m4a"
#define PT_PCM_SUBMIT_CHUNK_BYTES  (16 * 1024)

/**
 * @brief  Managed player test slot context (auto-cleaned on Unity tearDown)
 */
typedef struct {
    bool                                active;
    uint8_t                             stream_idx;
    uint8_t                             av_mask;
    esp_player_handle_t                 player;
    EventGroupHandle_t                  event_group;
    void                               *audio_stream_handle;
    void                               *video_stream_handle;
    const char                         *current_url;
    volatile int64_t                    run_time_us;
    volatile int64_t                    played_time_us;
    volatile int64_t                    seek_time_us;
    volatile int64_t                    seek_done_time_us;
    volatile uint32_t                   error_count;
    volatile esp_player_error_source_t  last_error_source;
    esp_gmf_job_func                    decoder_reset;
    esp_gmf_job_func                    decoder_process;
} pt_ctx_t;

/**
 * @brief  Declarative micro-instruction step for table-driven tests
 */
typedef enum {
    PT_OP_RUN,                   /*!< esp_player_run() -> wait PLAYED, assert PLAYING & no ERROR */
    PT_OP_RUN_TO_END,            /*!< esp_player_run_to_end() -> wait FINISHED, assert FINISHED */
    PT_OP_WAIT_FINISH,           /*!< Wait for FINISHED_BIT within arg_u32 ms (0 = default) */
    PT_OP_PAUSE,                 /*!< esp_player_pause() -> wait PAUSED, assert PAUSED */
    PT_OP_RESUME,                /*!< esp_player_resume() -> wait PLAYED, assert PLAYING */
    PT_OP_STOP,                  /*!< esp_player_stop() -> wait STOPPED|FINISHED, assert no ERROR */
    PT_OP_SEEK_ABS,              /*!< Seek to arg_u64 ms, wait SEEK_DONE, check play_time near arg_u64 */
    PT_OP_SEEK_PCT,              /*!< Seek to (duration * arg_u32 / 100), wait SEEK_DONE */
    PT_OP_SEEK_BOOKMARK,         /*!< Seek in IDLE/STOPPED/FINISHED to arg_u64, assert get_play_time() == arg_u64 */
    PT_OP_ASSERT_TIME_NEAR,      /*!< Assert get_play_time() in [arg_u64 - arg_u32, arg_u64 + arg_u32] */
    PT_OP_ASSERT_CLOCK_ADVANCE,  /*!< Assert play_time advances >= arg_u32 ms within 3000 ms without rewind */
    PT_OP_SPEED_SWEEP,           /*!< Sweep 0.5x -> 1.0x -> 2.0x -> 1.0x during playback */
    PT_OP_GAIN_SWEEP,            /*!< Sweep ALC gain -10 -> 0 -> +10 -> 0 dB during playback */
    PT_OP_EXPECT_OPEN_ERROR,     /*!< esp_player_run() -> expect ERROR_BIT without PLAYED_BIT */
    PT_OP_EXPECT_PARTIAL_ERROR,  /*!< esp_player_run() -> expect surviving stream reaches PLAYED then FINISHED */
    PT_OP_STOP_DURING_OPEN,      /*!< esp_player_run() on stalling source -> stop() within 1s -> assert fast STOPPED */
} pt_op_t;

typedef struct {
    pt_op_t   op;
    uint64_t  arg_u64;
    uint32_t  arg_u32;
} pt_step_t;

#define PT_STEP_RUN()  {                                  \
    .op = PT_OP_RUN, .arg_u64 = 0, .arg_u32 = UINT32_MAX  \
}
#define PT_STEP_RUN_SLICE(play_ms)  {                    \
    .op = PT_OP_RUN, .arg_u64 = 0, .arg_u32 = (play_ms)  \
}
#define PT_STEP_RUN_TO_END()  {                         \
    .op = PT_OP_RUN_TO_END, .arg_u64 = 0, .arg_u32 = 0  \
}
#define PT_STEP_WAIT_FINISH(timeout_ms)  {                          \
    .op = PT_OP_WAIT_FINISH, .arg_u64 = 0, .arg_u32 = (timeout_ms)  \
}
#define PT_STEP_PAUSE(hold_ms)  {                          \
    .op = PT_OP_PAUSE, .arg_u64 = 0, .arg_u32 = (hold_ms)  \
}
#define PT_STEP_RESUME(play_ms)  {                          \
    .op = PT_OP_RESUME, .arg_u64 = 0, .arg_u32 = (play_ms)  \
}
#define PT_STEP_STOP(post_ms)  {                          \
    .op = PT_OP_STOP, .arg_u64 = 0, .arg_u32 = (post_ms)  \
}
#define PT_STEP_SEEK_ABS(pos_ms, tol_ms)  {                         \
    .op = PT_OP_SEEK_ABS, .arg_u64 = (pos_ms), .arg_u32 = (tol_ms)  \
}
#define PT_STEP_SEEK_PCT(pct)  {                          \
    .op = PT_OP_SEEK_PCT, .arg_u64 = 0, .arg_u32 = (pct)  \
}
#define PT_STEP_SEEK_BOOKMARK(pos_ms)  {                          \
    .op = PT_OP_SEEK_BOOKMARK, .arg_u64 = (pos_ms), .arg_u32 = 0  \
}
#define PT_STEP_ASSERT_TIME_NEAR(ms, tol)  {                         \
    .op = PT_OP_ASSERT_TIME_NEAR, .arg_u64 = (ms), .arg_u32 = (tol)  \
}
#define PT_STEP_ASSERT_CLOCK_ADVANCE(d_ms)  {                          \
    .op = PT_OP_ASSERT_CLOCK_ADVANCE, .arg_u64 = 0, .arg_u32 = (d_ms)  \
}
#define PT_STEP_SPEED_SWEEP()  {                         \
    .op = PT_OP_SPEED_SWEEP, .arg_u64 = 0, .arg_u32 = 0  \
}
#define PT_STEP_GAIN_SWEEP()  {                         \
    .op = PT_OP_GAIN_SWEEP, .arg_u64 = 0, .arg_u32 = 0  \
}
#define PT_STEP_EXPECT_OPEN_ERROR()  {                         \
    .op = PT_OP_EXPECT_OPEN_ERROR, .arg_u64 = 0, .arg_u32 = 0  \
}
#define PT_STEP_EXPECT_PARTIAL_ERROR()  {                         \
    .op = PT_OP_EXPECT_PARTIAL_ERROR, .arg_u64 = 0, .arg_u32 = 0  \
}
#define PT_STEP_STOP_DURING_OPEN()  {                         \
    .op = PT_OP_STOP_DURING_OPEN, .arg_u64 = 0, .arg_u32 = 0  \
}

/* -------- Slot lifecycle & auto-teardown -------- */

pt_ctx_t *pt_fixture_get_slot(uint8_t slot);

esp_player_err_t pt_fixture_create_with_mask(uint8_t slot, uint8_t av_mask,
                                             uint32_t sample_rate, uint8_t bits_per_sample, uint8_t channels);

esp_player_err_t pt_fixture_create_audio(uint8_t slot, uint32_t sample_rate,
                                         uint8_t bits_per_sample, uint8_t channels);

esp_player_err_t pt_fixture_create_video(uint8_t slot);

esp_player_err_t pt_fixture_create_av(uint8_t slot);

void pt_fixture_set_proc(uint8_t slot, const esp_audio_render_proc_type_t *procs, uint8_t count);

void pt_fixture_destroy_player_only(uint8_t slot);

void pt_fixture_cleanup_slot(uint8_t slot);

void pt_fixture_cleanup_all(void);

/* -------- Event & state helpers -------- */

void pt_clear_bits(pt_ctx_t *c, EventBits_t bits);

EventBits_t pt_wait_bits_any(pt_ctx_t *c, EventBits_t bits, uint32_t timeout_ms);

bool pt_wait_bits(pt_ctx_t *c, EventBits_t bits, uint32_t timeout_ms);

bool pt_wait_queue_event(QueueHandle_t queue, esp_player_event_type_t want, uint32_t timeout_ms);

bool pt_run_and_wait_played_timeout(pt_ctx_t *c, uint32_t timeout_ms);

bool pt_run_and_wait_played(pt_ctx_t *c);

bool pt_run_and_wait_http_played(pt_ctx_t *c);

bool pt_run_and_wait_prepared(pt_ctx_t *c);

bool pt_stop_and_wait(pt_ctx_t *c);

/* -------- 64-bit safe assertions & clock invariants -------- */

void pt_assert_u64_eq(uint64_t expected, uint64_t actual, const char *msg);

void pt_assert_u64_range(uint64_t lower, uint64_t upper, uint64_t actual, const char *msg);

void pt_assert_clock_advances(pt_ctx_t *c, uint64_t min_delta_ms, uint32_t max_wait_ms);

/* -------- Step DSL & directory runners -------- */

void pt_execute_steps(pt_ctx_t *c, const pt_step_t *steps, size_t step_count);

void pt_run_dir_steps(const char *test_name, uint8_t av_mask, const char *dir_path,
                      const char *file_ext, bool require_seekable_size,
                      const pt_step_t *steps, size_t step_count);

void pt_run_url_steps(const char *test_name, uint8_t av_mask, const char *url,
                      const pt_step_t *steps, size_t step_count);

bool pt_get_first_file(const char *dir_path, const char *ext, char *out, size_t out_sz);

/* -------- PCM frame-mode helpers -------- */

void pt_set_pcm_track(esp_player_handle_t player, uint32_t sample_rate,
                      uint8_t channels, uint8_t bits);

void pt_submit_pcm_silence(esp_player_handle_t player, uint32_t sample_rate,
                           uint8_t channels, uint8_t bits, uint32_t duration_ms,
                           uint64_t pts, bool eos);

void pt_run_submit_pcm_wait_finished(pt_ctx_t *c, uint32_t sample_rate,
                                     uint8_t channels, uint8_t bits, uint32_t duration_ms);

/* -------- Managed TCP stall server (auto-stopped on tearDown) -------- */

esp_err_t pt_stall_server_start(void);

void pt_stall_server_stop(void);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
