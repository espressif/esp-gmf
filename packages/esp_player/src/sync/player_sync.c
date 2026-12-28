/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#if CONFIG_ESP_PLAYER_ENABLE_AUDIO
#include "esp_audio_render.h"
#endif  /* CONFIG_ESP_PLAYER_ENABLE_AUDIO */

#include "player_sync.h"
#include "player_events.h"
#include "player_stream.h"

#define MASTER_CLOCK_DROP_LATE_MIN_MS  30
#define MASTER_CLOCK_REANCHOR_LATE_MS  1000
#define SYNC_SLEEP_SLICE_MS            20
#define GET_CURRENT_TIME()             (pdTICKS_TO_MS(xTaskGetTickCount()))

typedef struct {
    player_sync_config_t  config;
    float                 speed;                /*!< Playback speed multiplier (default 1.0) */
    uint64_t              audio_render_pts_ms;  /*!< Audio render PTS (ms) */
    uint64_t              video_render_pts_ms;  /*!< Video render PTS (ms) */
    uint64_t              audio_decode_pts_ms;  /*!< Audio decode PTS (ms) */
    uint64_t              video_decode_pts_ms;  /*!< Video decode PTS (ms) */
    uint64_t              seek_target_ms;       /*!< Seek/start position (ms). Not a rendered frame; decoders use it while seeking */
    /* FPS synchronization related fields */
    float                 video_fps;            /*!< Video frame rate */
    uint64_t              frame_interval_ms;    /*!< Frame interval time in milliseconds */
    bool                  fps_sync_enabled;     /*!< Whether FPS sync is enabled */
    bool                  is_audio_paused;      /*!< Whether audio is paused */
    bool                  is_video_paused;      /*!< Whether video is paused */
    bool                  seek_in_progress;     /*!< CMD_SEEK is running; drop every render frame and never update render pts */
    uint64_t              sys_anchor_pts_ms;
    uint64_t              sys_anchor_wall_ms;
    uint64_t              next_frame_deadline_us;  /*!< Absolute deadline (us) of the next FPS-paced frame; 0 = re-anchor */
    uint64_t              sys_audio_render_wall_ms;
    uint64_t              sys_audio_decode_wall_ms;
    uint64_t              sys_video_decode_wall_ms;
} player_sync_internal_t;

static const char *TAG = "esp_player_sync";

static inline bool sync_validate_handle(player_sync_handle_t handle, player_sync_internal_t **sync)
{
    if (handle == NULL) {
        ESP_LOGE(TAG, "Invalid handle: %p", handle);
        return false;
    }
    *sync = (player_sync_internal_t *)handle;
    return true;
}

static inline void sync_master_clock_reset(player_sync_internal_t *sync)
{
    sync->sys_anchor_pts_ms = 0;
    sync->sys_anchor_wall_ms = 0;
    sync->next_frame_deadline_us = 0;
    sync->sys_audio_render_wall_ms = 0;
    sync->sys_audio_decode_wall_ms = 0;
    sync->sys_video_decode_wall_ms = 0;
}

static bool sync_sleep_interruptible(player_sync_internal_t *sync, uint64_t total_wait_ms)
{
    uint64_t remaining = total_wait_ms;
    esp_player_stream_t *stream = (esp_player_stream_t *)sync->config.bit_ctx;
    while (remaining > 0) {
        if (sync->seek_in_progress || sync->is_video_paused || (stream && stream->is_stop)) {
            return false;
        }
        uint64_t step = (remaining > SYNC_SLEEP_SLICE_MS) ? SYNC_SLEEP_SLICE_MS : remaining;
        TickType_t ticks = pdMS_TO_TICKS(step);
        if (ticks == 0 || pdTICKS_TO_MS(ticks) < step) {
            /* Never sleep less than requested: the truncated remainder would lift the rate. */
            ticks++;
        }
        vTaskDelay(ticks);
        remaining -= step;
    }
    return true;
}

static inline int64_t sync_master_clock_drop_late_ms(const player_sync_internal_t *sync)
{
    int64_t t = (int64_t)sync->frame_interval_ms;
    return (t < MASTER_CLOCK_DROP_LATE_MIN_MS) ? MASTER_CLOCK_DROP_LATE_MIN_MS : t;
}

static inline bool sync_use_wall_clock_pacing(const player_sync_internal_t *sync)
{
    if (sync->config.audio_render_stream == NULL) {
        return false;
    }
    const esp_player_stream_t *stream = (const esp_player_stream_t *)sync->config.bit_ctx;
    if (sync->fps_sync_enabled && stream != NULL
        && !player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_RENDER)) {
        return false;
    }
    return (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_SYSTEM
            || (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_AUDIO
                && sync->audio_render_pts_ms == 0));
}

static inline void sync_handle_audio_pause(player_sync_internal_t *sync)
{
    if (sync->seek_in_progress) {
        return;
    }
    if (sync->is_audio_paused == true) {
        if (player_wait_events(sync->config.bit_ctx, sync->config.audio_resume_bit, UINT32_MAX) != ESP_PLAYER_ERR_OK) {
            return;
        }
        sync->is_audio_paused = false;
    }
}

static inline void sync_handle_video_pause(player_sync_internal_t *sync)
{
    if (sync->seek_in_progress) {
        return;
    }
    if (sync->is_video_paused == true) {
        if (player_wait_events(sync->config.bit_ctx, sync->config.video_resume_bit, UINT32_MAX) != ESP_PLAYER_ERR_OK) {
            return;
        }
        sync->is_video_paused = false;
    }
}

static inline bool sync_handle_system_mode(player_sync_internal_t *sync, uint64_t *pts_ptr)
{
    (void)sync;
    if (*pts_ptr == 0) {
        *pts_ptr = GET_CURRENT_TIME();
        return true;
    }
    return false;
}

static inline bool sync_check_delay(player_sync_internal_t *sync, uint64_t current_pts_ms,
                                    uint64_t last_pts_ms, float speed, int64_t threshold, const char *pts_name)
{
    int64_t delay = (int64_t)current_pts_ms - (int64_t)last_pts_ms;
    delay = (int64_t)(delay * speed);
    if (delay > threshold) {
        ESP_LOGD(TAG, "%s frame delayed: pts_ms=%" PRIu64 ", last_pts_ms=%" PRIu64 ", delay=%lld",
                 pts_name, current_pts_ms, last_pts_ms, delay);
        return false;
    }
    return true;
}

static bool sync_master_clock_pace(player_sync_internal_t *sync, uint64_t pts_ms)
{
    if (pts_ms == 0) {
        return true;
    }
    float speed = sync->speed;
    if (speed <= 0.f) {
        speed = 1.f;
    }
    if (sync->sys_anchor_pts_ms == 0) {
        sync->sys_anchor_pts_ms = pts_ms;
        sync->sys_anchor_wall_ms = GET_CURRENT_TIME();
        sync->next_frame_deadline_us = 0;
        sync->video_render_pts_ms = pts_ms;
        return true;
    }
    int64_t elapsed_pts_ms = (int64_t)pts_ms - (int64_t)sync->sys_anchor_pts_ms;
    if (elapsed_pts_ms < 0) {
        /* PTS went backwards (seek backwards, loop, new track): re-anchor silently. */
        sync->sys_anchor_pts_ms = pts_ms;
        sync->sys_anchor_wall_ms = GET_CURRENT_TIME();
        sync->next_frame_deadline_us = 0;
        sync->video_render_pts_ms = pts_ms;
        return true;
    }
    int64_t target_wall_ms = (int64_t)sync->sys_anchor_wall_ms
                             + (int64_t)((double)elapsed_pts_ms / (double)speed);
    int64_t now_wall_ms = (int64_t)GET_CURRENT_TIME();
    int64_t diff_ms = target_wall_ms - now_wall_ms;
    if (diff_ms > MASTER_CLOCK_REANCHOR_LATE_MS) {
        sync->sys_anchor_pts_ms = pts_ms;
        sync->sys_anchor_wall_ms = GET_CURRENT_TIME();
    } else if (diff_ms > 0) {
        if (!sync_sleep_interruptible(sync, (uint64_t)diff_ms)) {
            return false;
        }
    } else if (-diff_ms > MASTER_CLOCK_REANCHOR_LATE_MS) {
        sync->sys_anchor_pts_ms = pts_ms;
        sync->sys_anchor_wall_ms = GET_CURRENT_TIME();
    } else if (speed > 1.0f && -diff_ms > sync_master_clock_drop_late_ms(sync)) {
        sync->video_render_pts_ms = pts_ms;
        return false;
    }
    sync->next_frame_deadline_us = 0;
    sync->video_render_pts_ms = pts_ms;
    return true;
}

static esp_player_err_t player_sync_wait_for_next_frame(player_sync_handle_t handle, uint64_t timeout_ms)
{
    player_sync_internal_t *sync = (player_sync_internal_t *)handle;

    float speed = sync->speed;
    if (speed <= 0.f) {
        speed = 1.f;
    }

    /* Pace against an absolute deadline, not against "time since the last wait returned":
     * vTaskDelay() only sleeps whole ticks, so measuring each frame from the previous return
     * discards the sub-tick remainder on every frame and lifts the frame rate (30 fps becomes
     * 33.3 fps when one tick is 10 ms). With a deadline the next frame absorbs the overshoot. */
    uint64_t base_interval_us = (sync->video_fps > 0.0f)
                                    ? (uint64_t)(1000000.0 / (double)sync->video_fps)
                                    : (sync->frame_interval_ms * 1000ULL);
    uint64_t interval_us = (uint64_t)((double)base_interval_us / (double)speed);
    if (interval_us == 0) {
        interval_us = base_interval_us;
    }
    uint64_t effective_timeout_ms = (interval_us + 999ULL) / 1000ULL;
    if (timeout_ms > 0) {
        uint64_t scaled_timeout_ms = (uint64_t)((double)timeout_ms / (double)speed);
        if (scaled_timeout_ms == 0) {
            scaled_timeout_ms = timeout_ms;
        }
        if (scaled_timeout_ms > effective_timeout_ms) {
            effective_timeout_ms = scaled_timeout_ms;
        }
    }
    uint64_t now_us = (uint64_t)esp_timer_get_time();
    uint64_t deadline_us = sync->next_frame_deadline_us;
    if (deadline_us == 0) {
        deadline_us = now_us;
    }
    if (deadline_us <= now_us) {
        /* First paced frame, or the deadline already passed: re-anchor, never burst. */
        sync->next_frame_deadline_us = now_us + interval_us;
        return ESP_PLAYER_ERR_OK;
    }

    uint64_t wait_time_ms = (deadline_us - now_us + 999ULL) / 1000ULL;

    bool timeout_reached = false;
    if (effective_timeout_ms > 0 && wait_time_ms > effective_timeout_ms) {
        wait_time_ms = effective_timeout_ms;
        timeout_reached = true;
    }
    bool slept = sync_sleep_interruptible(sync, wait_time_ms);
    now_us = (uint64_t)esp_timer_get_time();
    while (slept && !timeout_reached && sync->next_frame_deadline_us == deadline_us && now_us < deadline_us) {
        uint64_t rem_ms = (deadline_us - now_us + 999ULL) / 1000ULL;
        slept = sync_sleep_interruptible(sync, rem_ms);
        now_us = (uint64_t)esp_timer_get_time();
    }
    if (!slept || timeout_reached || sync->next_frame_deadline_us != deadline_us) {
        sync->next_frame_deadline_us = now_us + interval_us;
        ESP_LOGD(TAG, "FPS sync wait re-anchored, waited %" PRIu64 " ms", wait_time_ms);
        return timeout_reached ? ESP_PLAYER_ERR_TIMEOUT : ESP_PLAYER_ERR_OK;
    }
    deadline_us += interval_us;
    if (deadline_us <= now_us) {
        /* Stalled for at least one whole interval: catch up without a burst. */
        deadline_us = now_us + interval_us;
    }
    sync->next_frame_deadline_us = deadline_us;

    ESP_LOGD(TAG, "FPS sync wait completed, waited %" PRIu64 " ms", wait_time_ms);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_create(player_sync_config_t *config, player_sync_handle_t *handle)
{
    if (handle == NULL || config == NULL) {
        ESP_LOGE(TAG, "Invalid argument. config %p, handle %p, line %d", config, handle, __LINE__);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    player_sync_internal_t *sync = (player_sync_internal_t *)calloc(1, sizeof(player_sync_internal_t));
    if (sync == NULL) {
        ESP_LOGE(TAG, "Failed to allocate memory. line %d", __LINE__);
        return ESP_PLAYER_ERR_NO_MEM;
    }
    memcpy(&sync->config, config, sizeof(player_sync_config_t));
    sync->speed = 1.0f;
    sync->video_fps = 0.0f;
    sync->fps_sync_enabled = false;

    sync->audio_render_pts_ms = 0;
    sync->video_render_pts_ms = 0;
    sync->audio_decode_pts_ms = 0;
    sync->video_decode_pts_ms = 0;

    sync->is_audio_paused = false;
    sync->is_video_paused = false;
    *handle = (player_sync_handle_t)sync;
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_set_mode(player_sync_handle_t handle, esp_player_sync_mode_t sync_mode)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (sync_mode >= ESP_PLAYER_SYNC_MODE_MAX) {
        ESP_LOGE(TAG, "Invalid sync_mode: %d", (int)sync_mode);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    sync->config.sync_mode = sync_mode;
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_get_mode(player_sync_handle_t handle, esp_player_sync_mode_t *sync_mode)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync) || sync_mode == NULL) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    *sync_mode = sync->config.sync_mode;
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_destroy(player_sync_handle_t handle)
{
    if (handle == NULL) {
        return ESP_PLAYER_ERR_OK;
    }
    player_sync_internal_t *sync = (player_sync_internal_t *)handle;
    free(sync);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_set_speed(player_sync_handle_t handle, float speed)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    sync->speed = speed;
    sync_master_clock_reset(sync);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_set_audio_delay_threshold(player_sync_handle_t handle, int64_t audio_delay_threshold)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    sync->config.audio_delay_threshold = audio_delay_threshold;
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_set_video_delay_threshold(player_sync_handle_t handle, int64_t video_delay_threshold)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    sync->config.video_delay_threshold = video_delay_threshold;
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_set_video_fps(player_sync_handle_t handle, float fps)
{
    if (handle == NULL || fps <= 0.0f) {
        ESP_LOGE(TAG, "Invalid parameters: handle=%p, fps=%.2f", handle, fps);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }

    player_sync_internal_t *sync = (player_sync_internal_t *)handle;
    uint64_t frame_interval_ms = (uint64_t)(1000.0f / fps);
    if (sync->video_fps != fps || sync->frame_interval_ms != frame_interval_ms) {
        /* The deadline was derived from the previous interval: invalidate it so the next frame
         * re-anchors instead of honouring a schedule that no longer matches the frame rate. */
        sync->next_frame_deadline_us = 0;
        sync->frame_interval_ms = frame_interval_ms;
    }
    sync->video_fps = fps;
    ESP_LOGI(TAG, "Video FPS set to %.2f, frame interval: %" PRIu64 " ms", fps, sync->frame_interval_ms);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_enable_video_fps_sync(player_sync_handle_t handle, bool enable)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (sync->fps_sync_enabled != enable) {
        sync->fps_sync_enabled = enable;
        sync->next_frame_deadline_us = 0;
    }
    return ESP_PLAYER_ERR_OK;
}

bool player_sync_audio_render_frame(player_sync_handle_t handle, uint64_t pts_ms)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return false;
    }
    /* Seek gate: drop frames during CMD_SEEK without touching the render clock. */
    if (sync->seek_in_progress) {
        return false;
    }
    sync_handle_audio_pause(sync);
    /* Re-check after possible unblock from sync_handle_audio_pause() */
    if (sync->seek_in_progress) {
        return false;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)sync->config.bit_ctx;
    if (stream && stream->is_stop) {
        return false;
    }
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_NONE) {
        if (pts_ms > 0) {
            sync->audio_render_pts_ms = pts_ms;
        }
        return true;
    }
    uint64_t last_pts_ms = sync->audio_render_pts_ms;
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_AUDIO) {
        /* 0 means no frame has been accepted yet. The first PTS anchors the clock,
         * including a post-seek frame that lands far from the seek target. */
        if (last_pts_ms == 0) {
            sync->audio_render_pts_ms = pts_ms;
            return true;
        }
        if (pts_ms < last_pts_ms) {
            /* AUDIO master still renders backward or unset PTS and leaves the render clock unchanged. */
            ESP_LOGD(TAG, "Keep audio render clock on backward PTS: pts_ms=%" PRIu64 " clock_ms=%" PRIu64,
                     pts_ms, last_pts_ms);
            return true;
        }
        if (!sync_check_delay(sync, pts_ms, last_pts_ms,
                              sync->speed, sync->config.audio_delay_threshold, "Audio")) {
            sync->audio_render_pts_ms = pts_ms;
            return false;
        }
        sync->audio_render_pts_ms = pts_ms;
        return true;
    }
    // System time sync mode - sync after decode
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_SYSTEM) {
        if (pts_ms > 0) {
            sync->audio_render_pts_ms = pts_ms;
        }
        if (sync_handle_system_mode(sync, &sync->sys_audio_render_wall_ms)) {
            return true;
        }
        uint64_t current_wall_ms = GET_CURRENT_TIME();
        uint64_t last_wall_ms = sync->sys_audio_render_wall_ms;
        sync->sys_audio_render_wall_ms = current_wall_ms;
        if (!sync_check_delay(sync, current_wall_ms, last_wall_ms,
                              sync->speed, sync->config.audio_delay_threshold, "Audio")) {
            return false;
        }
        return true;
    }
    last_pts_ms = sync->audio_render_pts_ms;
    if (last_pts_ms == 0) {
        if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_VIDEO) {
            sync->audio_render_pts_ms = pts_ms;
        }
        return true;
    }
    bool ok = sync_check_delay(sync, pts_ms, last_pts_ms,
                               sync->speed, sync->config.audio_delay_threshold, "Audio");
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_VIDEO) {
        sync->audio_render_pts_ms = pts_ms;
    }
    return ok;
}

bool player_sync_video_render_frame(player_sync_handle_t handle, uint64_t pts_ms)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return false;
    }
    if (sync->seek_in_progress) {
        return false;
    }
    sync_handle_video_pause(sync);
    if (sync->seek_in_progress) {
        return false;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)sync->config.bit_ctx;
    if (stream && stream->is_stop) {
        return false;
    }
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_NONE) {
        if (pts_ms > 0) {
            sync->video_render_pts_ms = pts_ms;
        }
        return true;
    }

    /* AUDIO master: drop video that is too far behind the audio render clock (uses render-side PTS). */
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_AUDIO && pts_ms > 0) {
        uint64_t aud_ref = sync->audio_render_pts_ms;
        if (aud_ref > 0) {
            int64_t late_by_ms = (int64_t)aud_ref - (int64_t)pts_ms;
            if (late_by_ms > sync->config.video_delay_threshold) {
                ESP_LOGD(TAG, "Video render drop (late vs audio): vid_pts=%" PRIu64 " aud_pts=%" PRIu64
                              " late_ms=%lld thr=%lld",
                         pts_ms, aud_ref, (long long)late_by_ms, (long long)sync->config.video_delay_threshold);
                return false;
            }
        }
    }

    if (sync_use_wall_clock_pacing(sync)) {
        return sync_master_clock_pace(sync, pts_ms);
    }

    /* Frame-rate pacing is driven by player_sync_video_fps_sync() when fps_sync_enabled is set;
     * for fps==0 live sources, accept frames without inter-frame gap dropping. */
    if (pts_ms > 0) {
        sync->video_render_pts_ms = pts_ms;
    }
    return true;
}

esp_player_err_t player_sync_video_fps_sync(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    /* Skip when wall-clock PTS pacing is active in player_sync_video_render_frame()
     * to avoid double-pacing. Condition mirrors the gate there. */
    if (sync_use_wall_clock_pacing(sync) && sync->sys_anchor_pts_ms > 0) {
        return ESP_PLAYER_ERR_OK;
    }
    if (sync->fps_sync_enabled) {
        // Use blocking wait mechanism to ensure precise FPS control
        // Timeout set to frame interval time (1000/fps milliseconds)
        ESP_LOGD(TAG, "FPS sync enabled: fps=%.2f, deadline_us=%" PRIu64,
                 sync->video_fps, sync->next_frame_deadline_us);
        esp_player_err_t ret = player_sync_wait_for_next_frame(handle, sync->frame_interval_ms);
        if (ret == ESP_PLAYER_ERR_OK) {
            ESP_LOGD(TAG, "Video frame rendered at FPS sync: deadline_us=%" PRIu64, sync->next_frame_deadline_us);
            return ESP_PLAYER_ERR_OK;
        } else if (ret == ESP_PLAYER_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "FPS sync wait timeout, rendering frame anyway: deadline_us=%" PRIu64,
                     sync->next_frame_deadline_us);
            return ESP_PLAYER_ERR_TIMEOUT;  // Play even on timeout to avoid blocking
        } else {
            ESP_LOGW(TAG, "FPS sync wait failed: %d, deadline_us=%" PRIu64, ret, sync->next_frame_deadline_us);
            return ESP_PLAYER_ERR_FAIL;
        }
    }
    return ESP_PLAYER_ERR_OK;
}

bool player_sync_audio_decode_frame(player_sync_handle_t handle, uint64_t pts_ms)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return false;
    }
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_NONE) {
        if (pts_ms > 0) {
            sync->audio_decode_pts_ms = pts_ms;
        }
        return true;
    }
    uint64_t last_pts_ms = sync->audio_decode_pts_ms;
    // Audio sync mode
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_AUDIO) {
        sync->audio_decode_pts_ms = pts_ms;
        return true;
    }
    // System time sync mode
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_SYSTEM) {
        if (pts_ms > 0) {
            sync->audio_decode_pts_ms = pts_ms;
        }
        if (sync_handle_system_mode(sync, &sync->sys_audio_decode_wall_ms)) {
            return true;
        }
        uint64_t current_wall_ms = GET_CURRENT_TIME();
        uint64_t last_wall_ms = sync->sys_audio_decode_wall_ms;
        sync->sys_audio_decode_wall_ms = current_wall_ms;
        if (!sync_check_delay(sync, current_wall_ms, last_wall_ms,
                              sync->speed, sync->config.audio_delay_threshold, "Audio")) {
            return false;
        }
        return true;
    }
    last_pts_ms = sync->audio_decode_pts_ms;
    if (last_pts_ms == 0) {
        if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_VIDEO) {
            sync->audio_decode_pts_ms = pts_ms;
        }
        return true;
    }
    bool ok = sync_check_delay(sync, pts_ms, last_pts_ms,
                               sync->speed, sync->config.audio_delay_threshold, "Audio");
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_VIDEO) {
        sync->audio_decode_pts_ms = pts_ms;
    }
    return ok;
}

bool player_sync_video_decode_frame(player_sync_handle_t handle, uint64_t pts_ms)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return false;
    }

    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_NONE) {
        if (pts_ms > 0) {
            sync->video_decode_pts_ms = pts_ms;
        }
        return true;
    }
    uint64_t last_pts_ms = sync->video_decode_pts_ms;
    // Video sync mode
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_VIDEO) {
        sync->video_decode_pts_ms = pts_ms;
        return true;
    }
    // System time sync mode
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_SYSTEM) {
        if (pts_ms > 0) {
            sync->video_decode_pts_ms = pts_ms;
        }
        if (sync_handle_system_mode(sync, &sync->sys_video_decode_wall_ms)) {
            return true;
        }
        uint64_t current_wall_ms = GET_CURRENT_TIME();
        uint64_t last_wall_ms = sync->sys_video_decode_wall_ms;
        sync->sys_video_decode_wall_ms = current_wall_ms;
        if (!sync_check_delay(sync, current_wall_ms, last_wall_ms,
                              sync->speed, sync->config.video_delay_threshold, "Video")) {
            return false;
        }
        return true;
    }
    last_pts_ms = sync->video_decode_pts_ms;
    if (last_pts_ms == 0) {
        if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_AUDIO) {
            sync->video_decode_pts_ms = pts_ms;
        }
        return true;
    }
    bool ok = sync_check_delay(sync, pts_ms, last_pts_ms,
                               sync->speed, sync->config.video_delay_threshold, "Video");
    if (sync->config.sync_mode == ESP_PLAYER_SYNC_MODE_AUDIO) {
        sync->video_decode_pts_ms = pts_ms;
    }
    return ok;
}

esp_player_err_t player_sync_pause(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (sync->config.bit_ctx) {
        player_clear_events((esp_player_stream_t *)sync->config.bit_ctx,
                            sync->config.audio_resume_bit | sync->config.video_resume_bit);
    }
    sync->is_audio_paused = true;
    sync->is_video_paused = true;
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_resume(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (sync->is_audio_paused || sync->is_video_paused) {
        /* Re-anchor wall-clock references on resume so pause duration is not treated as lag. */
        sync_master_clock_reset(sync);
    }
    if (sync->is_audio_paused) {
        player_set_events(sync->config.bit_ctx, sync->config.audio_resume_bit);
    }
    if (sync->is_video_paused) {
        player_set_events(sync->config.bit_ctx, sync->config.video_resume_bit);
    }
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t player_sync_reset(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    sync->audio_render_pts_ms = 0;
    sync->video_render_pts_ms = 0;
    sync->audio_decode_pts_ms = 0;
    sync->video_decode_pts_ms = 0;
    sync->fps_sync_enabled = false;
    sync->video_fps = 0.0f;
    sync->frame_interval_ms = 0;
    sync_master_clock_reset(sync);
    return ESP_PLAYER_ERR_OK;
}

uint64_t player_sync_get_audio_render_pts_ms_with_latency(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return 0;
    }
    uint64_t pts = sync->audio_render_pts_ms;
#if CONFIG_ESP_PLAYER_ENABLE_AUDIO
    if (sync->config.audio_render_stream && sync->config.bit_ctx) {
        esp_player_stream_t *stream = (esp_player_stream_t *)sync->config.bit_ctx;
        if (player_pipe_get_state(stream, PLAYER_PIPE_AUDIO_RENDER) == PLAYER_PIPE_STATE_RUNNING) {
            uint32_t latency_ms = 0;
            if (esp_audio_render_stream_get_latency(
                    (esp_audio_render_stream_handle_t)sync->config.audio_render_stream,
                    &latency_ms) == ESP_AUDIO_RENDER_ERR_OK) {
                pts = (pts > latency_ms) ? (pts - latency_ms) : 0;
            }
        }
    }
#endif  /* CONFIG_ESP_PLAYER_ENABLE_AUDIO */
    return pts;
}

uint64_t player_sync_get_audio_render_pts_ms(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return 0;
    }
    return sync->audio_render_pts_ms;
}

uint64_t player_sync_get_audio_decode_pts_ms(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return 0;
    }
    return sync->audio_decode_pts_ms;
}

uint64_t player_sync_get_video_render_pts_ms(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return 0;
    }
    return sync->video_render_pts_ms;
}

esp_player_err_t player_sync_set_seek_target(player_sync_handle_t handle, uint64_t time_ms)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    sync->seek_target_ms = time_ms;
    return ESP_PLAYER_ERR_OK;
}

uint64_t player_sync_get_seek_target(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return 0;
    }
    return sync->seek_target_ms;
}

esp_player_err_t player_sync_set_seek_in_progress(player_sync_handle_t handle, bool in_progress)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    sync->seek_in_progress = in_progress;
    return ESP_PLAYER_ERR_OK;
}

bool player_sync_get_seek_in_progress(player_sync_handle_t handle)
{
    player_sync_internal_t *sync = NULL;
    if (!sync_validate_handle(handle, &sync)) {
        return false;
    }
    return sync->seek_in_progress;
}

bool player_sync_is_stopping_or_seeking(player_sync_handle_t handle)
{
    if (handle == NULL) {
        return false;
    }
    player_sync_internal_t *sync = (player_sync_internal_t *)handle;
    const esp_player_stream_t *stream = (const esp_player_stream_t *)sync->config.bit_ctx;
    return sync->seek_in_progress || (stream && (stream->is_stop || player_seek_in_progress(stream)));
}
