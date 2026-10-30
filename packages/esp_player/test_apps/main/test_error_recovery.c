/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_random.h"
#include "unity.h"

#include "player_test_fixture.h"

typedef struct {
    esp_player_handle_t  player;
    int                  rounds;
    int                 *ok_count;
    SemaphoreHandle_t    counter_mutex;
    EventGroupHandle_t   done_group;
    EventBits_t          done_bit;
} mt_seek_arg_t;

typedef struct {
    esp_player_handle_t  player;
    int                  role;
    int                  rounds;
    EventGroupHandle_t   done_group;
    EventBits_t          done_bit;
} mt_stop_run_arg_t;

typedef struct {
    esp_player_handle_t  player;
    volatile bool       *running_flag;
    EventGroupHandle_t   done_group;
    EventBits_t          done_bit;
} mt_priority_arg_t;

typedef struct {
    esp_player_handle_t  player;
    esp_player_err_t     ret;
    EventGroupHandle_t   done_group;
} rte_task_arg_t;

static const char *TAG = "TEST_ERR_RECOVERY";

static rte_task_arg_t s_rte_arg;

static void trigger_full_error(pt_ctx_t *c, const char *error_url)
{
    pt_clear_bits(c, PT_EVT_ALL);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, error_url));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));

    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_ERROR | PT_EVT_FINISHED | PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS);
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "Expected ERROR from invalid media source");
    TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_PLAYED, "Full error source unexpectedly reached PLAYING");
}

static void recover_with_valid_audio(pt_ctx_t *c, const char *valid_url)
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, valid_url));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c),
                             "Expected valid audio source to recover and reach PLAYING");
}

static void run_to_end_worker(void *arg)
{
    rte_task_arg_t *a = (rte_task_arg_t *)arg;
    a->ret = esp_player_run_to_end(a->player);
    xEventGroupSetBits(a->done_group, (1 << 0));
    vTaskDelete(NULL);
}

static void concurrent_seek_worker(void *arg)
{
    mt_seek_arg_t *a = (mt_seek_arg_t *)arg;
    int local_ok = 0;
    for (int i = 0; i < a->rounds; i++) {
        uint64_t target_ms = (esp_random() % 10) * 200;
        if (esp_player_seek(a->player, target_ms) == ESP_PLAYER_ERR_OK) {
            local_ok++;
        }
        vTaskDelay(pdMS_TO_TICKS(50 + esp_random() % 100));
    }
    xSemaphoreTake(a->counter_mutex, portMAX_DELAY);
    *(a->ok_count) += local_ok;
    xSemaphoreGive(a->counter_mutex);
    xEventGroupSetBits(a->done_group, a->done_bit);
    vTaskDelete(NULL);
}

static void stop_run_race_worker(void *arg)
{
    mt_stop_run_arg_t *a = (mt_stop_run_arg_t *)arg;
    for (int i = 0; i < a->rounds; i++) {
        if (a->role == 0) {
            esp_player_run(a->player);
            vTaskDelay(pdMS_TO_TICKS(80 + esp_random() % 120));
            esp_player_stop(a->player);
        } else {
            esp_player_stop(a->player);
            vTaskDelay(pdMS_TO_TICKS(20 + esp_random() % 60));
            esp_player_run(a->player);
        }
        vTaskDelay(pdMS_TO_TICKS(40 + esp_random() % 80));
    }
    xEventGroupSetBits(a->done_group, a->done_bit);
    vTaskDelete(NULL);
}

static void high_priority_disruptor_worker(void *arg)
{
    mt_priority_arg_t *a = (mt_priority_arg_t *)arg;
    while (*(a->running_flag)) {
        switch (esp_random() % 3) {
            case 0:
                esp_player_pause(a->player);
                break;
            case 1:
                esp_player_resume(a->player);
                break;
            case 2:
                esp_player_seek(a->player, (esp_random() % 8) * 1000);
                break;
        }
        vTaskDelay(pdMS_TO_TICKS(300 + esp_random() % 700));
    }
    xEventGroupSetBits(a->done_group, a->done_bit);
    vTaskDelete(NULL);
}

/* ============================================================================
 * Error Injection & Partial/Full Error Handling (M5)
 * ============================================================================ */

TEST_CASE("[error]:test_player_submit_frame_error", "[player][error]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_FILL_URL_AAC));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));

    uint8_t bad_data[TEST_DATA_AAC_FRAME1_COUNT];
    memset(bad_data, 0, sizeof(bad_data));
    esp_player_frame_t frame = {
        .data = (uint8_t *)test_data_aac_frame1,
        .data_len = TEST_DATA_AAC_FRAME1_COUNT,
        .pts = 0,
        .frame_type = ESP_PLAYER_FRAME_TYPE_DEFAULT,
        .is_bad = false,
        .eos = false,
    };
    esp_player_submit_frame(c->player, &frame, 1000);

    memcpy(bad_data, test_data_aac_frame1, TEST_DATA_AAC_FRAME1_COUNT - 10);
    frame.data = bad_data;
    for (int i = 0; i < 25; i++) {
        esp_player_submit_frame(c->player, &frame, 1000);
    }

    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS * 3),
                             "frame error: timeout waiting ERROR");
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[error]:test_player_error_handling", "[player][error]")
{
    static const pt_step_t steps[] = {PT_STEP_EXPECT_OPEN_ERROR()};
    pt_run_dir_steps("test_player_error_handling", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_ERROR_PATH, NULL, false, steps, 1);
}

TEST_CASE("[error]:test_player_part_error_handling", "[player][error]")
{
    static const pt_step_t steps[] = {PT_STEP_EXPECT_PARTIAL_ERROR()};
    pt_run_dir_steps("test_player_part_error_handling", ESP_PLAYER_MASK_AV,
                     TEST_FILE_PERROR_PATH, NULL, false, steps, 1);
}

TEST_CASE("[recovery]:test_player_errors_then_valid_url", "[player][scenario]")
{
    char error_file[TEST_PATH_MAX_LEN] = {0};
    char valid_file[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_ERROR_PATH, NULL, error_file, sizeof(error_file))
        || !pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", valid_file, sizeof(valid_file))) {
        TEST_IGNORE_MESSAGE("Missing error or valid audio file, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    for (int i = 0; i < 3; i++) {
        trigger_full_error(c, error_file);
    }

    recover_with_valid_audio(c, valid_file);
    uint64_t dur = 0;
    esp_player_get_duration(c->player, &dur);
    TEST_ASSERT_GREATER_THAN(0, (uint32_t)dur);
    pt_assert_clock_advances(c, 300, 2500);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[recovery]:test_player_after_full_error_stop_then_run", "[player][scenario]")
{
    char error_file[TEST_PATH_MAX_LEN] = {0};
    char valid_file[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_ERROR_PATH, NULL, error_file, sizeof(error_file))
        || !pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", valid_file, sizeof(valid_file))) {
        TEST_IGNORE_MESSAGE("Missing error or valid audio file, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    trigger_full_error(c, error_file);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_stop(c->player));
    recover_with_valid_audio(c, valid_file);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[recovery]:test_player_after_full_error_api_matrix", "[player][scenario]")
{
    char error_file[TEST_PATH_MAX_LEN] = {0};
    char valid_file[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_ERROR_PATH, NULL, error_file, sizeof(error_file))
        || !pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", valid_file, sizeof(valid_file))) {
        TEST_IGNORE_MESSAGE("Missing error or valid audio file, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    trigger_full_error(c, error_file);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_stop(c->player));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_INVALID_STATE, esp_player_pause(c->player));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_INVALID_STATE, esp_player_resume(c->player));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, 0));
    pt_clear_bits(c, PT_EVT_SEEK_DONE);

    /* Re-running the same bad URL should report ERROR again */
    pt_clear_bits(c, PT_EVT_ERROR | PT_EVT_PLAYED | PT_EVT_FINISHED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_ERROR | PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS);
    TEST_ASSERT_NOT_EQUAL(0, bits & PT_EVT_ERROR);

    recover_with_valid_audio(c, valid_file);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[recovery]:test_player_after_error_stop_recover_audio", "[player][scenario]")
{
    char error_file[TEST_PATH_MAX_LEN] = {0};
    char valid_file[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_ERROR_PATH, NULL, error_file, sizeof(error_file))
        || !pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", valid_file, sizeof(valid_file))) {
        TEST_IGNORE_MESSAGE("Missing error or valid audio file, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    trigger_full_error(c, error_file);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_stop(c->player));
    recover_with_valid_audio(c, valid_file);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[recovery]:test_player_after_error_recover_pause_seek_resume", "[player][scenario]")
{
    char error_file[TEST_PATH_MAX_LEN] = {0};
    char valid_file[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_ERROR_PATH, NULL, error_file, sizeof(error_file))
        || !pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", valid_file, sizeof(valid_file))) {
        TEST_IGNORE_MESSAGE("Missing error or valid audio file, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    trigger_full_error(c, error_file);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_INVALID_STATE, esp_player_pause(c->player));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, 0));
    pt_clear_bits(c, PT_EVT_SEEK_DONE);

    recover_with_valid_audio(c, valid_file);

    const pt_step_t steps[] = {
        PT_STEP_PAUSE(100),
        PT_STEP_SEEK_ABS(0, 1500),
        PT_STEP_RESUME(100),
        PT_STEP_STOP(0),
    };
    pt_execute_steps(c, steps, sizeof(steps) / sizeof(steps[0]));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[recovery]:test_player_run_to_end_playing_error", "[player][scenario]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_FILL_URL_AAC));

    EventGroupHandle_t done_group = xEventGroupCreate();
    TEST_ASSERT_NOT_NULL(done_group);
    s_rte_arg.player = c->player;
    s_rte_arg.ret = ESP_PLAYER_ERR_FAIL;
    s_rte_arg.done_group = done_group;
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(run_to_end_worker, "pt_rte", 4096, &s_rte_arg, 5, NULL));

    esp_player_frame_t frame = {
        .data = (uint8_t *)test_data_aac_frame1,
        .data_len = TEST_DATA_AAC_FRAME1_COUNT,
        .pts = 0,
        .frame_type = ESP_PLAYER_FRAME_TYPE_DEFAULT,
        .is_bad = false,
        .eos = false,
    };
    for (int i = 0; i < 200; i++) {
        esp_player_state_t state = ESP_PLAYER_STATE_IDLE;
        if (esp_player_get_state(c->player, &state) == ESP_PLAYER_ERR_OK
            && state == ESP_PLAYER_STATE_PLAYING) {
            break;
        }
        if (esp_player_submit_frame(c->player, &frame, 200) != ESP_PLAYER_ERR_OK) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS));

    uint8_t bad[TEST_DATA_AAC_FRAME1_COUNT];
    memset(bad, 0, sizeof(bad));
    memcpy(bad, test_data_aac_frame1, TEST_DATA_AAC_FRAME1_COUNT - 10);
    frame.data = bad;
    for (int i = 0; i < 25; i++) {
        esp_player_submit_frame(c->player, &frame, 1000);
    }

    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS));
    EventBits_t got = xEventGroupWaitBits(done_group, (1 << 0), pdTRUE, pdFALSE,
                                          pdMS_TO_TICKS(PT_TIMEOUT_PLAY_MS));
    TEST_ASSERT_NOT_EQUAL(0, got & (1 << 0));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_FAIL, s_rte_arg.ret);

    vEventGroupDelete(done_group);
    pt_fixture_cleanup_slot(0);
}

/* ============================================================================
 * Asynchronous Interruption & Concurrency Matrix (M4)
 * ============================================================================ */

TEST_CASE("[recovery]:test_player_preparing_interrupt_and_reuse_matrix", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    /* 3 rounds: start local file -> seek in PREPARING/PLAYING -> immediate stop -> replay */
    for (int round = 0; round < 3; round++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
        pt_clear_bits(c, PT_EVT_ALL);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));

        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, 500));
        TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS));
        TEST_ASSERT_TRUE(pt_stop_and_wait(c));

        /* Immediately run again; stale pipe_gen events from interrupted run must be ignored */
        TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "Failed to play local file after PREPARING stop");
        pt_assert_clock_advances(c, 200, 2000);
        TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    }

    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[multithread]:test_player_concurrent_seek", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));

    SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
    EventGroupHandle_t done_group = xEventGroupCreate();
    TEST_ASSERT_NOT_NULL(mutex);
    TEST_ASSERT_NOT_NULL(done_group);

    int ok_count = 0;
    mt_seek_arg_t args[4];
    EventBits_t all_done = 0;
    int priorities[] = {4, 5, 6, 7};

    for (int i = 0; i < 4; i++) {
        args[i].player = c->player;
        args[i].rounds = 10;
        args[i].ok_count = &ok_count;
        args[i].counter_mutex = mutex;
        args[i].done_group = done_group;
        args[i].done_bit = (1 << i);
        all_done |= (1 << i);
        xTaskCreate(concurrent_seek_worker, "mt_seek", 4096, &args[i], priorities[i], NULL);
    }

    xEventGroupWaitBits(done_group, all_done, pdTRUE, pdTRUE, pdMS_TO_TICKS(60000));
    ESP_LOGI(TAG, "[ConcurrentSeek] Total successful seeks: %d / 40", ok_count);
    TEST_ASSERT_GREATER_THAN(0, ok_count);

    pt_stop_and_wait(c);
    vSemaphoreDelete(mutex);
    vEventGroupDelete(done_group);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[multithread]:test_player_stop_run_race", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));

    EventGroupHandle_t done_group = xEventGroupCreate();
    TEST_ASSERT_NOT_NULL(done_group);

    mt_stop_run_arg_t args[4];
    EventBits_t all_done = 0;
    int priorities[] = {5, 6, 7, 8};

    for (int i = 0; i < 4; i++) {
        args[i].player = c->player;
        args[i].role = i % 2;
        args[i].rounds = 25;
        args[i].done_group = done_group;
        args[i].done_bit = (1 << i);
        all_done |= (1 << i);
        xTaskCreate(stop_run_race_worker, "mt_stop_run", 4096, &args[i], priorities[i], NULL);
    }

    EventBits_t got = xEventGroupWaitBits(done_group, all_done, pdTRUE, pdTRUE, pdMS_TO_TICKS(60000));
    TEST_ASSERT_EQUAL_MESSAGE(all_done, got & all_done, "stop/run race tasks did not all finish");

    esp_player_stop(c->player);
    (void)pt_wait_bits(c, PT_EVT_STOPPED | PT_EVT_FINISHED, PT_TIMEOUT_STOP_MS);
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "Player should recover after stop/run race");
    TEST_ASSERT_EQUAL_MESSAGE(0, xEventGroupGetBits(c->event_group) & PT_EVT_ERROR,
                              "Unexpected ERROR after stop/run race recovery");
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));

    vEventGroupDelete(done_group);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[multithread]:test_player_priority_high_low_contention", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));

    volatile bool running = true;
    EventGroupHandle_t done = xEventGroupCreate();
    TEST_ASSERT_NOT_NULL(done);

    mt_priority_arg_t disruptor_arg = {
        .player = c->player,
        .running_flag = &running,
        .done_group = done,
        .done_bit = (1 << 0),
    };
    xTaskCreate(high_priority_disruptor_worker, "mt_disruptor", 4096, &disruptor_arg, 10, NULL);

    vTaskDelay(pdMS_TO_TICKS(15000));
    running = false;
    xEventGroupWaitBits(done, (1 << 0), pdTRUE, pdTRUE, pdMS_TO_TICKS(5000));
    vEventGroupDelete(done);

    pt_stop_and_wait(c);
    pt_fixture_cleanup_slot(0);
}
