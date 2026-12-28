/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "esp_audio_simple_dec.h"
#include "esp_gmf_app_unit_test.h"
#include "esp_gmf_audio_param.h"
#include "esp_gmf_element.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_video_codec_types.h"
#include "unity.h"

#include "player_test_fixture.h"

typedef struct {
    int                listen_fd;
    volatile bool      running;
    SemaphoreHandle_t  done;
} pt_stall_srv_t;

static const char *TAG = "PT_FIXTURE";

static pt_ctx_t s_slots[PT_MAX_STREAMS];
static esp_audio_render_proc_type_t s_proc_types[PT_MAX_STREAMS][PT_MAX_PROC_PER_STREAM];
static uint8_t s_proc_counts[PT_MAX_STREAMS];
static pt_stall_srv_t s_stall_srv = {.listen_fd = -1, .running = false, .done = NULL};

extern void __real_tearDown(void);

static esp_player_err_t pt_event_cb(esp_player_event_msg_t *event, void *user_ctx)
{
    pt_ctx_t *c = (pt_ctx_t *)user_ctx;
    if (!c || !c->event_group) {
        return ESP_PLAYER_ERR_OK;
    }
    switch (event->event_type) {
        case ESP_PLAYER_EVENT_PLAYED:
            c->played_time_us = esp_timer_get_time();
            ESP_LOGD(TAG, "[stream%u] PLAYED", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_PLAYED);
            break;
        case ESP_PLAYER_EVENT_PAUSED:
            ESP_LOGD(TAG, "[stream%u] PAUSED", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_PAUSED);
            break;
        case ESP_PLAYER_EVENT_STOPPED:
            ESP_LOGD(TAG, "[stream%u] STOPPED", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_STOPPED);
            break;
        case ESP_PLAYER_EVENT_SEEK_DONE:
            c->seek_done_time_us = esp_timer_get_time();
            ESP_LOGD(TAG, "[stream%u] SEEK_DONE", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_SEEK_DONE);
            break;
        case ESP_PLAYER_EVENT_FINISHED:
            ESP_LOGD(TAG, "[stream%u] FINISHED", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_FINISHED);
            break;
        case ESP_PLAYER_EVENT_ERROR:
            c->error_count++;
            if (event->data != NULL && event->data_len >= sizeof(esp_player_error_source_t)) {
                c->last_error_source = *(esp_player_error_source_t *)event->data;
            } else {
                c->last_error_source = ESP_PLAYER_ERROR_SOURCE_NONE;
            }
            ESP_LOGW(TAG, "[stream%u] ERROR source=%d", c->stream_idx, (int)c->last_error_source);
            xEventGroupSetBits(c->event_group, PT_EVT_ERROR);
            break;
        case ESP_PLAYER_EVENT_BUFFERING:
            ESP_LOGW(TAG, "[stream%u] BUFFERING", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_BUFFERING);
            break;
        case ESP_PLAYER_EVENT_BUFFERED:
            ESP_LOGW(TAG, "[stream%u] BUFFERED", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_BUFFERED);
            break;
        case ESP_PLAYER_EVENT_TRACK_INFO_PARSED:
            ESP_LOGD(TAG, "[stream%u] TRACK_INFO_PARSED", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_TRACK_INFO);
            break;
        case ESP_PLAYER_EVENT_AUDIO_INFO_PARSED:
            ESP_LOGD(TAG, "[stream%u] AUDIO_INFO_PARSED", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_AUDIO_INFO);
            break;
        case ESP_PLAYER_EVENT_VIDEO_INFO_PARSED:
            ESP_LOGD(TAG, "[stream%u] VIDEO_INFO_PARSED", c->stream_idx);
            xEventGroupSetBits(c->event_group, PT_EVT_VIDEO_INFO);
            break;
        default:
            break;
    }
    return ESP_PLAYER_ERR_OK;
}

static void pt_stall_server_task(void *arg)
{
    pt_stall_srv_t *srv = (pt_stall_srv_t *)arg;
    int client_fd = -1;
    while (srv->running) {
        int fd = accept(srv->listen_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            break;
        }
        client_fd = fd;
        while (srv->running) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        close(client_fd);
        client_fd = -1;
    }
    if (client_fd >= 0) {
        close(client_fd);
    }
    xSemaphoreGive(srv->done);
    vTaskDelete(NULL);
}

void __wrap_tearDown(void)
{
    /* Always stop and release active players/renders before leak checking */
    pt_stall_server_stop();
    pt_fixture_cleanup_all();
    __real_tearDown();
}

pt_ctx_t *pt_fixture_get_slot(uint8_t slot)
{
    if (slot >= PT_MAX_STREAMS) {
        TEST_FAIL_MESSAGE("slot index out of range");
        return NULL;
    }
    return &s_slots[slot];
}

void pt_fixture_set_proc(uint8_t slot, const esp_audio_render_proc_type_t *procs, uint8_t count)
{
    TEST_ASSERT_LESS_THAN_UINT8(PT_MAX_STREAMS, slot);
    TEST_ASSERT_LESS_OR_EQUAL_UINT8(PT_MAX_PROC_PER_STREAM, count);
    if (count > 0 && procs != NULL) {
        memcpy(s_proc_types[slot], procs, count * sizeof(esp_audio_render_proc_type_t));
    }
    s_proc_counts[slot] = count;
}

esp_player_err_t pt_fixture_create_with_mask(uint8_t slot, uint8_t av_mask,
                                             uint32_t sample_rate, uint8_t bits_per_sample, uint8_t channels)
{
    if (slot >= PT_MAX_STREAMS) {
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (s_slots[slot].active) {
        pt_fixture_cleanup_slot(slot);
    }

    pt_ctx_t *c = &s_slots[slot];
    memset(c, 0, sizeof(*c));
    c->stream_idx = slot;
    c->av_mask = av_mask;

    c->event_group = xEventGroupCreate();
    if (!c->event_group) {
        ESP_LOGE(TAG, "xEventGroupCreate failed for slot %u", slot);
        return ESP_PLAYER_ERR_NO_MEM;
    }

    esp_player_err_t ret = ESP_PLAYER_ERR_OK;
    if (av_mask & ESP_PLAYER_MASK_AUDIO) {
        ret = audio_render_create_handle((esp_audio_render_stream_handle_t *)&c->audio_stream_handle,
                                         sample_rate, bits_per_sample, channels,
                                         ESP_AUDIO_RENDER_STREAM_ID(slot));
        if (ret != ESP_PLAYER_ERR_OK) {
            vEventGroupDelete(c->event_group);
            c->event_group = NULL;
            return ret;
        }
        if (s_proc_counts[slot] > 0) {
            esp_audio_render_stream_add_proc(c->audio_stream_handle,
                                             s_proc_types[slot], s_proc_counts[slot]);
        }
    }

    if (av_mask & ESP_PLAYER_MASK_VIDEO) {
        ret = video_render_create_handle(&c->video_stream_handle, ESP_VIDEO_CODEC_PIXEL_FMT_RGB888, 30);
        if (ret != ESP_PLAYER_ERR_OK) {
            if (c->audio_stream_handle) {
                audio_render_destroy_handle();
                c->audio_stream_handle = NULL;
            }
            vEventGroupDelete(c->event_group);
            c->event_group = NULL;
            return ret;
        }
    }

    esp_player_config_t cfg = ESP_PLAYER_CONFIG_DEFAULT();
    cfg.audio_render_hd = c->audio_stream_handle;
    cfg.video_render_hd = c->video_stream_handle;

    ret = esp_player_init(&cfg, &c->player);
    if (ret != ESP_PLAYER_ERR_OK) {
        if (c->video_stream_handle) {
            video_render_destroy_handle();
            c->video_stream_handle = NULL;
        }
        if (c->audio_stream_handle) {
            audio_render_destroy_handle();
            c->audio_stream_handle = NULL;
        }
        vEventGroupDelete(c->event_group);
        c->event_group = NULL;
        return ret;
    }

    c->active = true;
    esp_player_set_event_cb(c->player, pt_event_cb, c);
    esp_player_set_av_mask(c->player, av_mask);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t pt_fixture_create_audio(uint8_t slot, uint32_t sample_rate,
                                         uint8_t bits_per_sample, uint8_t channels)
{
    return pt_fixture_create_with_mask(slot, ESP_PLAYER_MASK_AUDIO, sample_rate, bits_per_sample, channels);
}

esp_player_err_t pt_fixture_create_video(uint8_t slot)
{
    return pt_fixture_create_with_mask(slot, ESP_PLAYER_MASK_VIDEO, 44100, 16, 2);
}

esp_player_err_t pt_fixture_create_av(uint8_t slot)
{
    return pt_fixture_create_with_mask(slot, ESP_PLAYER_MASK_AV, 44100, 16, 2);
}

void pt_fixture_destroy_player_only(uint8_t slot)
{
    if (slot >= PT_MAX_STREAMS) {
        return;
    }
    pt_ctx_t *c = &s_slots[slot];
    if (c->player) {
        esp_player_state_t st = ESP_PLAYER_STATE_IDLE;
        if (esp_player_get_state(c->player, &st) == ESP_PLAYER_ERR_OK
            && st != ESP_PLAYER_STATE_IDLE
            && st != ESP_PLAYER_STATE_STOPPED) {
            (void)esp_player_stop(c->player);
        }
        esp_player_set_event_cb(c->player, NULL, NULL);
        esp_player_deinit(c->player);
        c->player = NULL;
    }
    if (c->event_group) {
        vEventGroupDelete(c->event_group);
        c->event_group = NULL;
    }
}

void pt_fixture_cleanup_slot(uint8_t slot)
{
    if (slot >= PT_MAX_STREAMS) {
        return;
    }
    pt_ctx_t *c = &s_slots[slot];
    pt_fixture_destroy_player_only(slot);

    bool other_has_audio = false;
    bool other_has_video = false;
    for (uint8_t i = 0; i < PT_MAX_STREAMS; i++) {
        if (i != slot && s_slots[i].active) {
            if (s_slots[i].audio_stream_handle != NULL) {
                other_has_audio = true;
            }
            if (s_slots[i].video_stream_handle != NULL) {
                other_has_video = true;
            }
        }
    }

    if (c->video_stream_handle) {
        if (!other_has_video) {
            video_render_destroy_handle();
        }
        c->video_stream_handle = NULL;
    }
    if (c->audio_stream_handle) {
        if (!other_has_audio) {
            audio_render_destroy_handle();
            audio_render_set_max_stream_num(1);
        }
        c->audio_stream_handle = NULL;
    }
    s_proc_counts[slot] = 0;
    c->active = false;
}

void pt_fixture_cleanup_all(void)
{
    for (uint8_t i = 0; i < PT_MAX_STREAMS; i++) {
        if (s_slots[i].active || s_slots[i].player || s_slots[i].event_group) {
            pt_fixture_destroy_player_only(i);
            s_slots[i].audio_stream_handle = NULL;
            s_slots[i].video_stream_handle = NULL;
            s_slots[i].active = false;
            s_proc_counts[i] = 0;
        }
    }
    video_render_destroy_handle();
    audio_render_destroy_handle();
    audio_render_set_max_stream_num(1);
}

void pt_clear_bits(pt_ctx_t *c, EventBits_t bits)
{
    if (c && c->event_group) {
        xEventGroupClearBits(c->event_group, bits);
    }
}

EventBits_t pt_wait_bits_any(pt_ctx_t *c, EventBits_t bits, uint32_t timeout_ms)
{
    TEST_ASSERT_NOT_NULL_MESSAGE(c, "pt_ctx_t is NULL");
    TEST_ASSERT_NOT_NULL_MESSAGE(c->event_group, "event_group is NULL");
    return xEventGroupWaitBits(c->event_group, bits, pdTRUE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
}

bool pt_wait_bits(pt_ctx_t *c, EventBits_t bits, uint32_t timeout_ms)
{
    EventBits_t got = pt_wait_bits_any(c, bits, timeout_ms);
    return (got & bits) != 0;
}

bool pt_wait_queue_event(QueueHandle_t queue, esp_player_event_type_t want, uint32_t timeout_ms)
{
    esp_player_event_msg_t msg;
    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < deadline_us) {
        if (xQueueReceive(queue, &msg, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (msg.event_type == want) {
                return true;
            }
            if (msg.event_type == ESP_PLAYER_EVENT_ERROR) {
                return false;
            }
        }
    }
    return false;
}

bool pt_run_and_wait_played_timeout(pt_ctx_t *c, uint32_t timeout_ms)
{
    pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_ERROR | PT_EVT_FINISHED);
    c->played_time_us = 0;
    c->run_time_us = esp_timer_get_time();
    if (esp_player_run(c->player) != ESP_PLAYER_ERR_OK) {
        return false;
    }
    EventBits_t got = pt_wait_bits_any(c, PT_EVT_PLAYED | PT_EVT_ERROR | PT_EVT_FINISHED, timeout_ms);
    return (got & PT_EVT_PLAYED) != 0 && (got & PT_EVT_ERROR) == 0;
}

bool pt_run_and_wait_played(pt_ctx_t *c)
{
    return pt_run_and_wait_played_timeout(c, PT_TIMEOUT_PLAY_MS);
}

bool pt_run_and_wait_http_played(pt_ctx_t *c)
{
    return pt_run_and_wait_played_timeout(c, PT_TIMEOUT_HTTP_PLAY_MS);
}

bool pt_run_and_wait_prepared(pt_ctx_t *c)
{
    pt_clear_bits(c, PT_EVT_TRACK_INFO | PT_EVT_ERROR);
    c->run_time_us = esp_timer_get_time();
    if (esp_player_run(c->player) != ESP_PLAYER_ERR_OK) {
        return false;
    }
    EventBits_t got = pt_wait_bits_any(c, PT_EVT_TRACK_INFO | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS);
    return (got & PT_EVT_TRACK_INFO) != 0;
}

bool pt_stop_and_wait(pt_ctx_t *c)
{
    pt_clear_bits(c, PT_EVT_STOPPED | PT_EVT_FINISHED);
    esp_player_stop(c->player);
    return pt_wait_bits(c, PT_EVT_STOPPED | PT_EVT_FINISHED, PT_TIMEOUT_STOP_MS);
}

void pt_assert_u64_eq(uint64_t expected, uint64_t actual, const char *msg)
{
    if (expected != actual) {
        ESP_LOGE(TAG, "%s: expected=%" PRIu64 " actual=%" PRIu64, msg ? msg : "u64 mismatch", expected, actual);
        TEST_FAIL_MESSAGE(msg ? msg : "64-bit equality assertion failed");
    }
}

void pt_assert_u64_range(uint64_t lower, uint64_t upper, uint64_t actual, const char *msg)
{
    if (actual < lower || actual > upper) {
        ESP_LOGE(TAG, "%s: actual=%" PRIu64 " not in [%" PRIu64 ", %" PRIu64 "]",
                 msg ? msg : "u64 out of range", actual, lower, upper);
        TEST_FAIL_MESSAGE(msg ? msg : "64-bit range assertion failed");
    }
}

void pt_assert_clock_advances(pt_ctx_t *c, uint64_t min_delta_ms, uint32_t max_wait_ms)
{
    uint64_t start_pos = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &start_pos));
    uint64_t cur_pos = start_pos;
    int64_t deadline_us = esp_timer_get_time() + (int64_t)max_wait_ms * 1000;
    while (esp_timer_get_time() < deadline_us && cur_pos < start_pos + min_delta_ms) {
        vTaskDelay(pdMS_TO_TICKS(50));
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &cur_pos));
        if (cur_pos + 200 < start_pos) {
            ESP_LOGE(TAG, "Clock rewound: start=%" PRIu64 " cur=%" PRIu64, start_pos, cur_pos);
            TEST_FAIL_MESSAGE("Play clock rewound unexpectedly during playback");
        }
    }
    TEST_ASSERT_EQUAL_MESSAGE(0, xEventGroupGetBits(c->event_group) & PT_EVT_ERROR,
                              "Unexpected ERROR while checking clock advance");
    pt_assert_u64_range(start_pos + min_delta_ms, UINT64_MAX, cur_pos,
                        "Play clock failed to advance by expected delta");
}

void pt_execute_steps(pt_ctx_t *c, const pt_step_t *steps, size_t step_count)
{
    uint64_t duration = 0;
    uint64_t current_time = 0;
    for (size_t i = 0; i < step_count; i++) {
        const pt_step_t *s = &steps[i];
        switch (s->op) {
            case PT_OP_RUN: {
                pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_ERROR | PT_EVT_FINISHED);
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_PLAYED | PT_EVT_ERROR, PT_TIMEOUT_FINISH_MS / 4);
                TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "run: unexpected ERROR event");
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_PLAYED, "run: timeout waiting PLAYED");
                esp_player_get_duration(c->player, &duration);
                duration = (duration == 0) ? 10000 : duration;
                uint32_t slice = (s->arg_u32 == UINT32_MAX)
                                     ? (uint32_t)((duration / 10 > 1500) ? 1500 : duration / 10)
                                     : s->arg_u32;
                if (slice > 0) {
                    vTaskDelay(pdMS_TO_TICKS(slice));
                }
                break;
            }
            case PT_OP_RUN_TO_END: {
                pt_clear_bits(c, PT_EVT_FINISHED | PT_EVT_ERROR);
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run_to_end(c->player));
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_FINISHED | PT_EVT_ERROR, PT_TIMEOUT_FINISH_MS);
                TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "run_to_end: unexpected ERROR event");
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_FINISHED, "run_to_end: timeout waiting FINISHED");
                break;
            }
            case PT_OP_WAIT_FINISH: {
                uint32_t wait_ms = s->arg_u32 ? s->arg_u32 : PT_TIMEOUT_FINISH_MS;
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_FINISHED | PT_EVT_ERROR, wait_ms);
                TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "finish: unexpected ERROR event");
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_FINISHED, "finish: timeout waiting FINISHED");
                break;
            }
            case PT_OP_PAUSE: {
                pt_clear_bits(c, PT_EVT_PAUSED | PT_EVT_ERROR);
                if (esp_player_pause(c->player) == ESP_PLAYER_ERR_OK) {
                    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_PAUSED | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS);
                    TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "pause: unexpected ERROR event");
                    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_PAUSED, "pause: timeout waiting PAUSED");
                    uint32_t hold_ms = s->arg_u32 ? s->arg_u32 : 1000;
                    vTaskDelay(pdMS_TO_TICKS(hold_ms));
                }
                break;
            }
            case PT_OP_RESUME: {
                pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_ERROR);
                if (esp_player_resume(c->player) == ESP_PLAYER_ERR_OK) {
                    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_PLAYED | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS);
                    TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "resume: unexpected ERROR event");
                    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_PLAYED, "resume: timeout waiting PLAYED");
                    uint32_t play_ms = s->arg_u32 ? s->arg_u32 : (uint32_t)((duration / 10 > 20000) ? 20000 : duration / 10);
                    if (play_ms > 0) {
                        vTaskDelay(pdMS_TO_TICKS(play_ms));
                    }
                }
                break;
            }
            case PT_OP_STOP: {
                pt_clear_bits(c, PT_EVT_STOPPED | PT_EVT_FINISHED | PT_EVT_ERROR);
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_stop(c->player));
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_STOPPED | PT_EVT_FINISHED | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS * 3);
                TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "stop: unexpected ERROR event");
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & (PT_EVT_STOPPED | PT_EVT_FINISHED),
                                              "stop: timeout waiting STOPPED/FINISHED");
                break;
            }
            case PT_OP_SEEK_ABS: {
                pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, s->arg_u64));
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS * 3);
                TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "seek: unexpected ERROR event");
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_SEEK_DONE, "seek: timeout waiting SEEK_DONE");
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &current_time));
                uint32_t tol = s->arg_u32 ? s->arg_u32 : 1500;
                const char *dot = c->current_url ? strrchr(c->current_url, '.') : NULL;
                bool is_flac = (dot != NULL) && (strcasecmp(dot, ".flac") == 0);
                if (!is_flac) {
                    uint64_t lower = (s->arg_u64 > tol) ? (s->arg_u64 - tol) : 0;
                    uint64_t upper = s->arg_u64 + tol;
                    pt_assert_u64_range(lower, upper, current_time, "seek: play_time outside target window");
                }
                break;
            }
            case PT_OP_SEEK_PCT: {
                esp_player_get_duration(c->player, &duration);
                uint64_t target = (duration * s->arg_u32) / 100U;
                pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, target));
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS * 3);
                TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "seek_pct: unexpected ERROR");
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_SEEK_DONE, "seek_pct: timeout waiting SEEK_DONE");
                break;
            }
            case PT_OP_SEEK_BOOKMARK: {
                pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, s->arg_u64));
                TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS),
                                         "bookmark seek: timeout waiting SEEK_DONE");
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &current_time));
                pt_assert_u64_eq(s->arg_u64, current_time, "bookmark seek: get_play_time != bookmark before run");
                break;
            }
            case PT_OP_ASSERT_TIME_NEAR: {
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &current_time));
                uint64_t lower = (s->arg_u64 > s->arg_u32) ? (s->arg_u64 - s->arg_u32) : 0;
                uint64_t upper = s->arg_u64 + s->arg_u32;
                pt_assert_u64_range(lower, upper, current_time, "assert_time_near failed");
                break;
            }
            case PT_OP_ASSERT_CLOCK_ADVANCE:
                pt_assert_clock_advances(c, s->arg_u32, 8000);
                break;
            case PT_OP_SPEED_SWEEP: {
                static const float speeds[] = {0.5f, 1.0f, 2.0f, 1.0f};
                esp_player_get_duration(c->player, &duration);
                uint32_t delay_ms = (duration / 10 > 20000) ? 20000 : (uint32_t)(duration / 10);
                if (delay_ms == 0) {
                    delay_ms = 500;
                }
                for (size_t si = 0; si < sizeof(speeds) / sizeof(speeds[0]); si++) {
                    uint64_t t0 = 0, t1 = 0;
                    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_speed(c->player, speeds[si]));
                    esp_player_get_play_time(c->player, &t0);
                    vTaskDelay(pdMS_TO_TICKS(delay_ms));
                    esp_player_get_play_time(c->player, &t1);
                    ESP_LOGI(TAG, "Speed %.1fx delta=%" PRIu64 " ms", speeds[si], (t1 >= t0) ? (t1 - t0) : 0);
                }
                break;
            }
            case PT_OP_GAIN_SWEEP: {
                static const int gains[] = {-10, 0, 10, 0};
                esp_player_get_duration(c->player, &duration);
                uint32_t delay_ms = (duration / 10 > 20000) ? 20000 : (uint32_t)(duration / 10);
                if (delay_ms == 0) {
                    delay_ms = 500;
                }
                esp_gmf_element_handle_t element = NULL;
                esp_audio_render_stream_get_element(c->audio_stream_handle, ESP_AUDIO_RENDER_PROC_ALC, &element);
                if (element) {
                    for (size_t gi = 0; gi < sizeof(gains) / sizeof(gains[0]); gi++) {
                        esp_gmf_audio_param_set_alc_gain(element, gains[gi]);
                        vTaskDelay(pdMS_TO_TICKS(delay_ms));
                    }
                }
                break;
            }
            case PT_OP_EXPECT_OPEN_ERROR: {
                pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_ERROR);
                esp_player_run(c->player);
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_PLAYED | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS * 3);
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "Expected ESP_PLAYER_EVENT_ERROR");
                break;
            }
            case PT_OP_EXPECT_PARTIAL_ERROR: {
                pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_ERROR | PT_EVT_FINISHED);
                esp_player_run(c->player);
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_PLAYED | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS * 3);
                if ((bits & PT_EVT_ERROR) && !(bits & PT_EVT_PLAYED)) {
                    bits = pt_wait_bits_any(c, PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS * 3);
                }
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_PLAYED, "Surviving stream did not reach PLAYING");
                bits = pt_wait_bits_any(c, PT_EVT_FINISHED, PT_TIMEOUT_FINISH_MS);
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_FINISHED, "Surviving stream did not finish");
                uint64_t fin_pos = 0;
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &fin_pos));
                TEST_ASSERT_GREATER_THAN_MESSAGE(0, (uint32_t)fin_pos, "Surviving stream play_time stayed 0");
                break;
            }
            case PT_OP_STOP_DURING_OPEN: {
                pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_ERROR | PT_EVT_STOPPED);
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
                vTaskDelay(pdMS_TO_TICKS(1000));
                EventBits_t pre = xEventGroupGetBits(c->event_group);
                TEST_ASSERT_EQUAL_MESSAGE(0, pre & (PT_EVT_PLAYED | PT_EVT_ERROR | PT_EVT_STOPPED),
                                          "stop during open: open already settled before stop");
                TickType_t t0 = xTaskGetTickCount();
                TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_stop(c->player));
                uint32_t stop_ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
                EventBits_t bits = pt_wait_bits_any(c, PT_EVT_STOPPED | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS * 3);
                TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_STOPPED, "stop during open: expected STOPPED");
                TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "stop during open: unexpected ERROR");
                TEST_ASSERT_TRUE_MESSAGE(stop_ms < 5000, "stop during open: stop() did not abort promptly");
                break;
            }
        }
    }
}

void pt_run_url_steps(const char *test_name, uint8_t av_mask, const char *url,
                      const pt_step_t *steps, size_t step_count)
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_with_mask(0, av_mask, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL_MESSAGE(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, url), "esp_player_set_url failed");
    c->current_url = url;
    pt_execute_steps(c, steps, step_count);
    c->current_url = NULL;
    pt_fixture_cleanup_slot(0);
    ESP_LOGI(TAG, "%s completed", test_name);
}

void pt_run_dir_steps(const char *test_name, uint8_t av_mask, const char *dir_path,
                      const char *file_ext, bool require_seekable_size,
                      const pt_step_t *steps, size_t step_count)
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_with_mask(0, av_mask, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    DIR *dir = opendir(dir_path);
    TEST_ASSERT_NOT_NULL_MESSAGE(dir, "opendir failed (SD card not mounted or path missing)");

    struct dirent *entry = NULL;
    char full_path[TEST_PATH_MAX_LEN];
    uint32_t candidate_num = 0;
    uint32_t executed_num = 0;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, entry->d_name);
        struct stat st;
        if (stat(full_path, &st) == 0 && S_ISREG(st.st_mode)) {
            if (file_ext) {
                const char *dot = strrchr(entry->d_name, '.');
                if (dot == NULL || strcasecmp(dot, file_ext) != 0) {
                    continue;
                }
            }
            candidate_num++;
            if (require_seekable_size && (uint64_t)st.st_size < PT_MIN_SEEK_FILE_BYTES) {
                continue;
            }
            ESP_LOGI(TAG, "[%s] file: %s", test_name, full_path);
            TEST_ASSERT_EQUAL_MESSAGE(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, full_path),
                                      "esp_player_set_url (local file)");
            c->current_url = full_path;
            pt_execute_steps(c, steps, step_count);
            c->current_url = NULL;
            executed_num++;
        }
    }
    closedir(dir);

    TEST_ASSERT_GREATER_THAN_MESSAGE(0, candidate_num, "No matching media files in directory");
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, executed_num, "No media files executed in directory");

    pt_fixture_cleanup_slot(0);
}

bool pt_get_first_file(const char *dir_path, const char *ext, char *out, size_t out_sz)
{
    DIR *d = opendir(dir_path);
    if (!d) {
        ESP_LOGW(TAG, "pt_get_first_file: opendir(%s) failed: %s", dir_path, strerror(errno));
        return false;
    }
    struct dirent *entry = NULL;
    char tmp[TEST_PATH_MAX_LEN];
    struct stat st;
    while ((entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        if (ext) {
            const char *dot = strrchr(entry->d_name, '.');
            if (!dot || strcasecmp(dot, ext) != 0) {
                continue;
            }
        }
        snprintf(tmp, sizeof(tmp), "%s/%s", dir_path, entry->d_name);
        if (stat(tmp, &st) == 0 && S_ISREG(st.st_mode)) {
            strlcpy(out, tmp, out_sz);
            closedir(d);
            return true;
        }
    }
    closedir(d);
    return false;
}

void pt_set_pcm_track(esp_player_handle_t player, uint32_t sample_rate,
                      uint8_t channels, uint8_t bits)
{
    esp_player_track_info_t info = {
        .track_type = ESP_PLAYER_TRACK_TYPE_AUDIO,
        .audio_info = {
            .format = (esp_player_format_t)ESP_AUDIO_SIMPLE_DEC_TYPE_PCM,
            .sample_rate = sample_rate,
            .channels = channels,
            .bits_per_sample = bits,
        },
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_track_info(player, &info));
}

void pt_submit_pcm_silence(esp_player_handle_t player, uint32_t sample_rate,
                           uint8_t channels, uint8_t bits, uint32_t duration_ms,
                           uint64_t pts, bool eos)
{
    uint32_t frame_bytes = (uint32_t)channels * ((uint32_t)bits / 8U);
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, frame_bytes, "PCM frame size must be > 0");
    uint32_t nbytes = sample_rate * frame_bytes * duration_ms / 1000U;
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, nbytes, "PCM payload size must be > 0");

    uint32_t chunk = PT_PCM_SUBMIT_CHUNK_BYTES - (PT_PCM_SUBMIT_CHUNK_BYTES % frame_bytes);
    if (chunk > nbytes) {
        chunk = nbytes;
    }

    uint8_t *buf = (uint8_t *)calloc(1, chunk);
    TEST_ASSERT_NOT_NULL(buf);
    uint32_t sent = 0;
    while (sent < nbytes) {
        uint32_t n = nbytes - sent;
        if (n > chunk) {
            n = chunk;
        }
        esp_player_frame_t frame = {
            .data = buf,
            .data_len = n,
            .pts = pts,
            .frame_type = ESP_PLAYER_FRAME_TYPE_DEFAULT,
            .is_bad = false,
            .eos = eos && (sent + n == nbytes),
        };
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_submit_frame(player, &frame, 3000));
        sent += n;
    }
    free(buf);
}

void pt_run_submit_pcm_wait_finished(pt_ctx_t *c, uint32_t sample_rate,
                                     uint8_t channels, uint8_t bits, uint32_t duration_ms)
{
    pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_FINISHED | PT_EVT_ERROR | PT_EVT_STOPPED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));

    pt_submit_pcm_silence(c->player, sample_rate, channels, bits, duration_ms, 0, false);
    EventBits_t got = pt_wait_bits_any(c, PT_EVT_PLAYED | PT_EVT_FINISHED | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS);
    TEST_ASSERT_EQUAL_MESSAGE(0, got & PT_EVT_ERROR, "Unexpected ERROR while starting PCM render");
    TEST_ASSERT_EQUAL_MESSAGE(0, got & PT_EVT_FINISHED, "PCM playback finished before EOS");
    TEST_ASSERT_TRUE_MESSAGE((got & PT_EVT_PLAYED) != 0, "PCM render did not reach PLAYED before EOS");

    pt_submit_pcm_silence(c->player, sample_rate, channels, bits, 1, duration_ms, true);

    got = pt_wait_bits_any(c, PT_EVT_FINISHED | PT_EVT_ERROR, 8000);
    TEST_ASSERT_EQUAL_MESSAGE(0, got & PT_EVT_ERROR, "Unexpected ERROR during PCM fill playback");
    TEST_ASSERT_TRUE_MESSAGE((got & PT_EVT_FINISHED) != 0, "FINISHED not received after PCM EOS");
}

esp_err_t pt_stall_server_start(void)
{
    esp_gmf_app_test_case_uses_tcpip();
    pt_stall_server_stop();
    s_stall_srv.listen_fd = -1;
    s_stall_srv.done = xSemaphoreCreateBinary();
    if (s_stall_srv.done == NULL) {
        return ESP_FAIL;
    }
    s_stall_srv.listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s_stall_srv.listen_fd < 0) {
        vSemaphoreDelete(s_stall_srv.done);
        s_stall_srv.done = NULL;
        return ESP_FAIL;
    }
    int opt = 1;
    setsockopt(s_stall_srv.listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct timeval tv = {.tv_sec = 0, .tv_usec = 200 * 1000};
    setsockopt(s_stall_srv.listen_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(PT_STALL_SERVER_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(s_stall_srv.listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0
        || listen(s_stall_srv.listen_fd, 1) != 0) {
        close(s_stall_srv.listen_fd);
        s_stall_srv.listen_fd = -1;
        vSemaphoreDelete(s_stall_srv.done);
        s_stall_srv.done = NULL;
        return ESP_FAIL;
    }
    s_stall_srv.running = true;
    if (xTaskCreate(pt_stall_server_task, "pt_stall_srv", 4096, &s_stall_srv, 5, NULL) != pdPASS) {
        s_stall_srv.running = false;
        close(s_stall_srv.listen_fd);
        s_stall_srv.listen_fd = -1;
        vSemaphoreDelete(s_stall_srv.done);
        s_stall_srv.done = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

void pt_stall_server_stop(void)
{
    if (!s_stall_srv.running && s_stall_srv.done == NULL) {
        return;
    }
    s_stall_srv.running = false;
    if (s_stall_srv.listen_fd >= 0) {
        shutdown(s_stall_srv.listen_fd, SHUT_RDWR);
    }
    if (s_stall_srv.done) {
        xSemaphoreTake(s_stall_srv.done, portMAX_DELAY);
        vSemaphoreDelete(s_stall_srv.done);
        s_stall_srv.done = NULL;
    }
    if (s_stall_srv.listen_fd >= 0) {
        close(s_stall_srv.listen_fd);
        s_stall_srv.listen_fd = -1;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
}
