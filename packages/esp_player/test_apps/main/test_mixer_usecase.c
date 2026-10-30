/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "unity.h"

#include "player_test_fixture.h"

static const char *TAG = "TEST_MIXER_PERF";

typedef struct {
    pt_ctx_t           *ctx;
    const char         *url;
    EventGroupHandle_t  done_group;
    EventBits_t         done_bit;
} mixer_task_arg_t;

static void mixer_play_stop_worker(void *arg)
{
    mixer_task_arg_t *a = (mixer_task_arg_t *)arg;
    pt_ctx_t *c = a->ctx;
    if (a->url) {
        esp_player_set_url(c->player, a->url);
    }
    if (pt_run_and_wait_played(c)) {
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
    pt_stop_and_wait(c);
    if (a->done_group) {
        xEventGroupSetBits(a->done_group, a->done_bit);
    }
    vTaskDelete(NULL);
}

TEST_CASE("[mixer]:test_player_3stream_concurrent", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    char mp3[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".mp3", mp3, sizeof(mp3))) {
        strlcpy(mp3, m4a, sizeof(mp3));
    }

    audio_render_set_max_stream_num(3);
    for (uint8_t i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(i, 44100, 16, 2));
    }

    EventGroupHandle_t done_group = xEventGroupCreate();
    TEST_ASSERT_NOT_NULL(done_group);

    const char *urls[] = {m4a, mp3, m4a};
    EventBits_t done_bits[] = {(1 << 0), (1 << 1), (1 << 2)};
    mixer_task_arg_t args[3];

    for (uint8_t i = 0; i < 3; i++) {
        args[i].ctx = pt_fixture_get_slot(i);
        args[i].url = urls[i];
        args[i].done_group = done_group;
        args[i].done_bit = done_bits[i];
        xTaskCreate(mixer_play_stop_worker, "pt_mix_task", 20480, &args[i], 5, NULL);
    }

    EventBits_t all = done_bits[0] | done_bits[1] | done_bits[2];
    EventBits_t got = xEventGroupWaitBits(done_group, all, pdTRUE, pdTRUE, pdMS_TO_TICKS(PT_TIMEOUT_FINISH_MS));
    vEventGroupDelete(done_group);
    TEST_ASSERT_EQUAL_MESSAGE(all, got & all, "Not all 3 mixer tasks completed");

    pt_fixture_cleanup_all();
}

TEST_CASE("[mixer]:test_player_mixer_independent_control", "[player][scenario]")
{
    char file_a[TEST_PATH_MAX_LEN] = {0};
    char file_b[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", file_a, sizeof(file_a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".aac", file_b, sizeof(file_b))) {
        strlcpy(file_b, file_a, sizeof(file_b));
    }

    audio_render_set_max_stream_num(2);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(1, 44100, 16, 2));
    pt_ctx_t *c0 = pt_fixture_get_slot(0);
    pt_ctx_t *c1 = pt_fixture_get_slot(1);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c0->player, file_a));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c0));

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c1->player, file_b));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c1));

    pt_clear_bits(c1, PT_EVT_PAUSED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_pause(c1->player));
    TEST_ASSERT_TRUE(pt_wait_bits(c1, PT_EVT_PAUSED, PT_TIMEOUT_PLAY_MS));

    /* Stream 0 must keep advancing while stream 1 is paused */
    pt_assert_clock_advances(c0, 300, 2500);

    pt_clear_bits(c1, PT_EVT_PLAYED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_resume(c1->player));
    TEST_ASSERT_TRUE(pt_wait_bits(c1, PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS));
    pt_assert_clock_advances(c1, 200, 2000);

    pt_stop_and_wait(c0);
    pt_stop_and_wait(c1);
    pt_fixture_cleanup_all();
}

TEST_CASE("[mixer]:test_player_mixer_stream_end_continue", "[player][scenario]")
{
    char long_file[TEST_PATH_MAX_LEN] = {0};
    char short_file[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", long_file, sizeof(long_file))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".mp3", short_file, sizeof(short_file))) {
        strlcpy(short_file, long_file, sizeof(short_file));
    }

    audio_render_set_max_stream_num(2);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(1, 44100, 16, 2));
    pt_ctx_t *c_long = pt_fixture_get_slot(0);
    pt_ctx_t *c_short = pt_fixture_get_slot(1);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c_long->player, long_file));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c_long));

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c_short->player, short_file));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c_short));

    (void)pt_wait_bits(c_short, PT_EVT_FINISHED | PT_EVT_STOPPED, PT_TIMEOUT_FINISH_MS);

    uint64_t cur_time = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c_long->player, &cur_time));
    TEST_ASSERT_GREATER_THAN(0, (uint32_t)cur_time);

    pt_stop_and_wait(c_long);
    pt_fixture_cleanup_all();
}

TEST_CASE("[usecase]:test_player_bgm_pause_for_prompt", "[player][scenario]")
{
    char bgm[TEST_PATH_MAX_LEN] = {0};
    char prompt[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", bgm, sizeof(bgm))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".mp3", prompt, sizeof(prompt))) {
        strlcpy(prompt, bgm, sizeof(prompt));
    }

    audio_render_set_max_stream_num(2);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(1, 44100, 16, 2));
    pt_ctx_t *bgm_ctx = pt_fixture_get_slot(0);
    pt_ctx_t *prompt_ctx = pt_fixture_get_slot(1);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(bgm_ctx->player, bgm));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(bgm_ctx));
    pt_assert_clock_advances(bgm_ctx, 500, 3000);

    pt_clear_bits(bgm_ctx, PT_EVT_PAUSED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_pause(bgm_ctx->player));
    TEST_ASSERT_TRUE(pt_wait_bits(bgm_ctx, PT_EVT_PAUSED, PT_TIMEOUT_PLAY_MS));

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(prompt_ctx->player, prompt));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(prompt_ctx));
    (void)pt_wait_bits(prompt_ctx, PT_EVT_FINISHED | PT_EVT_STOPPED, PT_TIMEOUT_FINISH_MS);

    pt_clear_bits(bgm_ctx, PT_EVT_PLAYED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_resume(bgm_ctx->player));
    TEST_ASSERT_TRUE(pt_wait_bits(bgm_ctx, PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS));

    uint64_t resumed_time = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(bgm_ctx->player, &resumed_time));
    TEST_ASSERT_GREATER_THAN(400, (uint32_t)resumed_time);

    pt_stop_and_wait(bgm_ctx);
    pt_fixture_cleanup_all();
}

TEST_CASE("[usecase]:test_player_voice_mix_over_bgm", "[player][scenario]")
{
    char bgm[TEST_PATH_MAX_LEN] = {0};
    char voice[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", bgm, sizeof(bgm))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".mp3", voice, sizeof(voice))) {
        strlcpy(voice, bgm, sizeof(voice));
    }

    audio_render_set_max_stream_num(2);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(1, 44100, 16, 2));
    pt_ctx_t *bgm_ctx = pt_fixture_get_slot(0);
    pt_ctx_t *voice_ctx = pt_fixture_get_slot(1);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(bgm_ctx->player, bgm));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(bgm_ctx));

    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(voice_ctx->player, voice));
        TEST_ASSERT_TRUE(pt_run_and_wait_played(voice_ctx));
        if (!pt_wait_bits(voice_ctx, PT_EVT_FINISHED | PT_EVT_ERROR, 10000)) {
            pt_stop_and_wait(voice_ctx);
        }
    }

    pt_stop_and_wait(bgm_ctx);
    pt_fixture_cleanup_all();
}

TEST_CASE("[perf]:test_player_startup_latency", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));

    const int N = 5;
    int64_t sum = 0, max_us = 0;
    const int64_t limit_us = 3000000LL;

    for (int i = 0; i < N; i++) {
        TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "Startup: no PLAYED event");
        TEST_ASSERT_TRUE_MESSAGE(c->played_time_us != 0, "Startup: PLAYED time not recorded");
        int64_t latency_us = c->played_time_us - c->run_time_us;
        TEST_ASSERT_TRUE_MESSAGE(latency_us >= 0, "Startup: PLAYED recorded before run");
        sum += latency_us;
        if (latency_us > max_us) {
            max_us = latency_us;
        }
        TEST_ASSERT_LESS_OR_EQUAL_MESSAGE((int32_t)limit_us, (int32_t)latency_us, "Startup latency exceeds 3s limit");
        TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    }

    ESP_LOGI(TAG, "[StartupLatency] AVG: %.2f ms  MAX: %.2f ms", sum / N / 1000.0, max_us / 1000.0);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[perf]:test_player_seek_latency", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));

    uint64_t dur = 0;
    esp_player_get_duration(c->player, &dur);
    if (dur == 0) {
        dur = 30000;
    }

    const int N = 5;
    int64_t sum = 0, max_us = 0;
    const int64_t limit_us = 2000000LL;

    for (int i = 0; i < N; i++) {
        pt_clear_bits(c, PT_EVT_SEEK_DONE);
        uint64_t target_ms = (uint32_t)((int64_t)dur * (i + 1) / (N + 1));
        c->seek_time_us = esp_timer_get_time();
        c->seek_done_time_us = 0;
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, target_ms));
        TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS), "Seek: no SEEK_DONE event");

        int64_t latency_us = c->seek_done_time_us - c->seek_time_us;
        if (latency_us < 0) {
            latency_us = 0;
        }
        sum += latency_us;
        if (latency_us > max_us) {
            max_us = latency_us;
        }
        TEST_ASSERT_LESS_OR_EQUAL_MESSAGE((int32_t)limit_us, (int32_t)latency_us, "Seek latency exceeds 2s limit");
    }

    ESP_LOGI(TAG, "[SeekLatency] AVG: %.2f ms  MAX: %.2f ms", sum / N / 1000.0, max_us / 1000.0);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[perf]:test_player_memory_stability", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    esp_player_set_url(c->player, m4a);
    pt_run_and_wait_played(c);
    pt_stop_and_wait(c);
    pt_fixture_cleanup_slot(0);

    size_t heap_baseline = esp_get_free_heap_size();
    const int ROUNDS = 20;
    for (int i = 0; i < ROUNDS; i++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
        c = pt_fixture_get_slot(0);
        esp_player_set_url(c->player, m4a);
        pt_run_and_wait_played(c);
        pt_stop_and_wait(c);
        pt_fixture_cleanup_slot(0);
    }

    size_t heap_after = esp_get_free_heap_size();
    int32_t leaked = (int32_t)heap_baseline - (int32_t)heap_after;
    ESP_LOGI(TAG, "[MemStability] After %d rounds: delta = %" PRId32 " bytes", ROUNDS, leaked);
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(2048, leaked, "Memory leak detected after 20 play/stop cycles");
}

TEST_CASE("[perf]:test_player_high_freq_run_stop_stress", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));

    const int ROUNDS = 50;
    int ok_cnt = 0;
    for (int i = 0; i < ROUNDS; i++) {
        pt_clear_bits(c, PT_EVT_ALL);
        esp_player_run(c->player);
        if (pt_stop_and_wait(c)) {
            ok_cnt++;
        }
    }
    ESP_LOGI(TAG, "[HighFreq] %d/%d runs produced stop event", ok_cnt, ROUNDS);
    TEST_ASSERT_GREATER_OR_EQUAL((int)(ROUNDS * 4 / 5), ok_cnt);
    pt_fixture_cleanup_slot(0);
}
