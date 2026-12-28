/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "esp_audio_simple_dec_default.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "unity.h"

#include "player_test_fixture.h"

#define ARRAY_SIZE(a)  (sizeof(a) / sizeof((a)[0]))

static const char *TAG = "TEST_LIFECYCLE_SEEK";

static const pt_step_t k_seq_rf[] = {
    PT_STEP_RUN(),
    PT_STEP_WAIT_FINISH(0),
};

static const pt_step_t k_seq_rs[] = {
    PT_STEP_RUN(),
    PT_STEP_STOP(1000),
};

static const pt_step_t k_seq_rs_loop5[] = {
    PT_STEP_RUN(), PT_STEP_STOP(1000),
    PT_STEP_RUN(), PT_STEP_STOP(1000),
    PT_STEP_RUN(), PT_STEP_STOP(1000),
    PT_STEP_RUN(), PT_STEP_STOP(1000),
    PT_STEP_RUN(), PT_STEP_STOP(1000),
};

static const pt_step_t k_seq_rte[] = {
    PT_STEP_RUN_TO_END(),
};

static const pt_step_t k_seq_rpes[] = {
    PT_STEP_RUN(),
    PT_STEP_PAUSE(1000),
    PT_STEP_RESUME(0),
    PT_STEP_STOP(1000),
};

static const pt_step_t k_seq_rps[] = {
    PT_STEP_RUN(),
    PT_STEP_PAUSE(1000),
    PT_STEP_STOP(1000),
};

static const pt_step_t k_seq_rkpkeks[] = {
    PT_STEP_RUN(),
    PT_STEP_SEEK_ABS(0, 1500),
    PT_STEP_PAUSE(1000),
    PT_STEP_SEEK_ABS(0, 1500),
    PT_STEP_RESUME(0),
    PT_STEP_SEEK_ABS(0, 1500),
    PT_STEP_STOP(1000),
};

static const pt_step_t k_seq_rdf[] = {
    PT_STEP_RUN(),
    PT_STEP_SPEED_SWEEP(),
    PT_STEP_WAIT_FINISH(0),
};

static const pt_step_t k_seq_rgf[] = {
    PT_STEP_RUN(),
    PT_STEP_GAIN_SWEEP(),
    PT_STEP_WAIT_FINISH(0),
};

static void test_fast_seek(bool av)
{
    char path[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(av ? TEST_FILE_AV_PATH : TEST_FILE_AUDIO_PATH, av ? ".mp4" : ".m4a",
                           path, sizeof(path))) {
        TEST_IGNORE_MESSAGE(av ? "No .mp4 file found, skip" : "No .m4a file found, skip");
    }
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK,
                      pt_fixture_create_with_mask(0, av ? ESP_PLAYER_MASK_AV : ESP_PLAYER_MASK_AUDIO, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_seek_mode(c->player, ESP_PLAYER_SEEK_MODE_FAST));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, path));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, 200));
    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, PT_TIMEOUT_SEEK_MS);
    TEST_ASSERT_NOT_EQUAL(0, bits & PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL(0, bits & PT_EVT_ERROR);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

/* ============================================================================
 * Audio / Video / AV Directory Playback Matrix
 * ============================================================================ */

TEST_CASE("[audio]:test_player_run_finish", "[player][audio]")
{
    pt_run_dir_steps("test_player_run_finish", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_AUDIO_PATH, NULL, false, k_seq_rf, ARRAY_SIZE(k_seq_rf));
}

TEST_CASE("[audio]:test_player_run_stop", "[player][audio]")
{
    pt_run_dir_steps("test_player_run_stop", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_AUDIO_PATH, NULL, false, k_seq_rs, ARRAY_SIZE(k_seq_rs));
}

TEST_CASE("[audio]:test_player_run_to_end", "[player][audio]")
{
    pt_run_dir_steps("test_player_run_to_end", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_AUDIO_PATH, NULL, false, k_seq_rte, ARRAY_SIZE(k_seq_rte));
}

TEST_CASE("[audio]:test_player_run_pause_resume_stop", "[player][audio]")
{
    pt_run_dir_steps("test_player_run_pause_resume_stop", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_AUDIO_PATH, NULL, false, k_seq_rpes, ARRAY_SIZE(k_seq_rpes));
}

TEST_CASE("[audio]:test_player_run_pause_stop", "[player][audio]")
{
    pt_run_dir_steps("test_player_run_pause_stop", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_AUDIO_PATH, NULL, false, k_seq_rps, ARRAY_SIZE(k_seq_rps));
}

TEST_CASE("[audio]:test_player_run_seek_pause_seek_resume_seek_stop", "[player][audio]")
{
    pt_run_dir_steps("test_player_run_seek_pause_seek_resume_seek_stop", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_AUDIO_PATH, NULL, true, k_seq_rkpkeks, ARRAY_SIZE(k_seq_rkpkeks));
}

TEST_CASE("[audio]:test_player_set_speed", "[player][audio]")
{
    const esp_audio_render_proc_type_t procs[] = {ESP_AUDIO_RENDER_PROC_SONIC};
    pt_fixture_set_proc(0, procs, 1);
    pt_run_dir_steps("test_player_set_speed", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_AUDIO_PATH, NULL, false, k_seq_rdf, ARRAY_SIZE(k_seq_rdf));
}

TEST_CASE("[audio]:test_player_set_gain", "[player][audio]")
{
    const esp_audio_render_proc_type_t procs[] = {ESP_AUDIO_RENDER_PROC_ALC};
    pt_fixture_set_proc(0, procs, 1);
    pt_run_dir_steps("test_player_set_gain", ESP_PLAYER_MASK_AUDIO,
                     TEST_FILE_AUDIO_PATH, NULL, false, k_seq_rgf, ARRAY_SIZE(k_seq_rgf));
}

TEST_CASE("[video]:test_player_run_finish_v", "[player][video]")
{
    pt_run_dir_steps("test_player_run_finish_v", ESP_PLAYER_MASK_VIDEO,
                     TEST_FILE_VIDEO_PATH, NULL, false, k_seq_rf, ARRAY_SIZE(k_seq_rf));
}

TEST_CASE("[video]:test_player_run_stop_v_loop", "[player][video]")
{
    pt_run_dir_steps("test_player_run_stop_v_loop", ESP_PLAYER_MASK_VIDEO,
                     TEST_FILE_VIDEO_PATH, NULL, false, k_seq_rs_loop5, ARRAY_SIZE(k_seq_rs_loop5));
}

TEST_CASE("[video]:test_player_run_pause_stop_v", "[player][video]")
{
    pt_run_dir_steps("test_player_run_pause_stop_v", ESP_PLAYER_MASK_VIDEO,
                     TEST_FILE_VIDEO_PATH, NULL, false, k_seq_rps, ARRAY_SIZE(k_seq_rps));
}

TEST_CASE("[video]:test_player_run_pause_resume_stop_v", "[player][video]")
{
    pt_run_dir_steps("test_player_run_pause_resume_stop_v", ESP_PLAYER_MASK_VIDEO,
                     TEST_FILE_VIDEO_PATH, NULL, false, k_seq_rpes, ARRAY_SIZE(k_seq_rpes));
}

TEST_CASE("[video]:test_player_run_seek_pause_seek_resume_seek_stop_v", "[player][video]")
{
    pt_run_dir_steps("test_player_run_seek_pause_seek_resume_seek_stop_v", ESP_PLAYER_MASK_VIDEO,
                     TEST_FILE_VIDEO_PATH, NULL, true, k_seq_rkpkeks, ARRAY_SIZE(k_seq_rkpkeks));
}

TEST_CASE("[video]:test_player_set_speed_video", "[player][video]")
{
    pt_run_dir_steps("test_player_set_speed_v", ESP_PLAYER_MASK_VIDEO,
                     TEST_FILE_VIDEO_PATH, NULL, false, k_seq_rdf, ARRAY_SIZE(k_seq_rdf));
}

TEST_CASE("[av]:test_player_run_finish_av", "[player][av]")
{
    pt_run_dir_steps("test_player_run_finish_av", ESP_PLAYER_MASK_AV,
                     TEST_FILE_AV_PATH, NULL, false, k_seq_rf, ARRAY_SIZE(k_seq_rf));
}

TEST_CASE("[av]:test_player_run_stop_av_loop", "[player][av]")
{
    pt_run_dir_steps("test_player_run_stop_av_loop", ESP_PLAYER_MASK_AV,
                     TEST_FILE_AV_PATH, NULL, false, k_seq_rs_loop5, ARRAY_SIZE(k_seq_rs_loop5));
}

TEST_CASE("[av]:test_player_run_pause_stop_av", "[player][av]")
{
    pt_run_dir_steps("test_player_run_pause_stop_av", ESP_PLAYER_MASK_AV,
                     TEST_FILE_AV_PATH, NULL, false, k_seq_rps, ARRAY_SIZE(k_seq_rps));
}

TEST_CASE("[av]:test_player_run_pause_resume_stop_av", "[player][av]")
{
    pt_run_dir_steps("test_player_run_pause_resume_stop_av", ESP_PLAYER_MASK_AV,
                     TEST_FILE_AV_PATH, NULL, false, k_seq_rpes, ARRAY_SIZE(k_seq_rpes));
}

TEST_CASE("[av]:test_player_run_seek_pause_seek_resume_seek_stop_av", "[player][av]")
{
    pt_run_dir_steps("test_player_run_seek_pause_seek_resume_seek_stop_av", ESP_PLAYER_MASK_AV,
                     TEST_FILE_AV_PATH, NULL, true, k_seq_rkpkeks, ARRAY_SIZE(k_seq_rkpkeks));
}

TEST_CASE("[av]:test_player_set_speed_av", "[player][av]")
{
    const esp_audio_render_proc_type_t procs[] = {ESP_AUDIO_RENDER_PROC_SONIC};
    pt_fixture_set_proc(0, procs, 1);
    pt_run_dir_steps("test_player_set_speed_av", ESP_PLAYER_MASK_AV,
                     TEST_FILE_AV_PATH, NULL, false, k_seq_rdf, ARRAY_SIZE(k_seq_rdf));
}

/* ============================================================================
 * Metadata, Event Queue, URL/Format/Track/Mask Switching & Reuse Matrix (M3)
 * ============================================================================ */

TEST_CASE("[metadata]:test_player_get_id3_info_mp3", "[player][scenario]")
{
    const char *mp3_file = "/sdcard/test.mp3";
    struct stat st;
    if (stat(mp3_file, &st) != 0) {
        TEST_IGNORE_MESSAGE("Missing /sdcard/test.mp3 on SD card");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_enable_id3_parse(c->player, true));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, mp3_file));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_prepared(c), "Expected TRACK_INFO_PARSED before reading ID3");

    const esp_extractor_id3_info_t *id3 = NULL;
    esp_player_err_t ret = esp_player_get_id3_info(c->player, &id3);
    if (ret == ESP_PLAYER_ERR_FAIL) {
        pt_stop_and_wait(c);
        pt_fixture_cleanup_slot(0);
        TEST_IGNORE_MESSAGE("MP3 test file has no ID3 tags");
    }
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, ret);
    TEST_ASSERT_NOT_NULL(id3);

    bool has_text = (id3->title && id3->title[0] != '\0')
                    || (id3->author && id3->author[0] != '\0')
                    || (id3->album && id3->album[0] != '\0');
    TEST_ASSERT_TRUE_MESSAGE(has_text, "ID3 parsed but title/author/album are all empty");

    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[event]:test_player_event_queue_delivery", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_event_cb(c->player, NULL, NULL));

    QueueHandle_t queue = xQueueCreate(10, sizeof(esp_player_event_msg_t));
    TEST_ASSERT_NOT_NULL(queue);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_event_queue(c->player, queue));

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_queue_event(queue, ESP_PLAYER_EVENT_PLAYED, PT_TIMEOUT_PLAY_MS),
                             "Expected PLAYED via event queue");

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_stop(c->player));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_queue_event(queue, ESP_PLAYER_EVENT_STOPPED, PT_TIMEOUT_STOP_MS),
                             "Expected STOPPED via event queue");

    esp_player_set_event_queue(c->player, NULL);
    vQueueDelete(queue);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[switch]:test_player_sequential_url_switch", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    char mp3[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))
        || !pt_get_first_file(TEST_FILE_AUDIO_PATH, ".mp3", mp3, sizeof(mp3))) {
        TEST_IGNORE_MESSAGE("No .m4a or .mp3 file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    const char *urls[] = {m4a, mp3, m4a, mp3};

    for (size_t i = 0; i < ARRAY_SIZE(urls); i++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, urls[i]));
        TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "Expected PLAYED event");
        pt_assert_clock_advances(c, 300, 2500);
        TEST_ASSERT_TRUE_MESSAGE(pt_stop_and_wait(c), "Expected STOPPED event");
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[switch]:test_player_run_to_end_sequential", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    esp_player_data_src_t src = ESP_PLAYER_DATA_SRC(m4a, ESP_PLAYER_MASK_AUDIO);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_data_src(c->player, &src));

    for (int round = 0; round < 2; round++) {
        pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_FINISHED | PT_EVT_ERROR);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run_to_end(c->player));
        esp_player_state_t state = ESP_PLAYER_STATE_IDLE;
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_state(c->player, &state));
        TEST_ASSERT_EQUAL(ESP_PLAYER_STATE_FINISHED, state);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_data_src(c->player, &src));
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[switch]:test_player_rapid_url_switch_stress", "[player][scenario]")
{
    char file_a[TEST_PATH_MAX_LEN] = {0};
    char file_b[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", file_a, sizeof(file_a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".mp3", file_b, sizeof(file_b))) {
        strlcpy(file_b, file_a, sizeof(file_b));
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    const char *toggle[] = {file_a, file_b};
    const int rounds = 15;
    int stop_ok = 0;

    for (int i = 0; i < rounds; i++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, toggle[i % 2]));
        pt_clear_bits(c, PT_EVT_STOPPED | PT_EVT_FINISHED | PT_EVT_ERROR);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
        if (pt_stop_and_wait(c)) {
            stop_ok++;
        }
    }
    ESP_LOGI(TAG, "Rapid switch: %d/%d stop events received", stop_ok, rounds);
    TEST_ASSERT_EQUAL(rounds, stop_ok);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[switch]:test_player_format_switch_m4a_mp3", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    char mp3[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))
        || !pt_get_first_file(TEST_FILE_AUDIO_PATH, ".mp3", mp3, sizeof(mp3))) {
        TEST_IGNORE_MESSAGE("No .m4a or .mp3 file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    const char *seq[] = {m4a, mp3, m4a};

    for (size_t i = 0; i < ARRAY_SIZE(seq); i++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, seq[i]));
        TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
        pt_assert_clock_advances(c, 300, 2500);
        TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[switch]:test_player_av_mask_dynamic_switch", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    char mp4[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))
        || !pt_get_first_file(TEST_FILE_AV_PATH, ".mp4", mp4, sizeof(mp4))) {
        TEST_IGNORE_MESSAGE("No .m4a or .mp4 file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_av(0));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    const struct {
        uint8_t  mask;
        const char *url;
        const char *name;
    } rounds[] = {
        {ESP_PLAYER_MASK_AUDIO, m4a, "AUDIO_ONLY + M4A"},
        {ESP_PLAYER_MASK_AV, mp4, "AV + MP4"},
        {ESP_PLAYER_MASK_VIDEO, mp4, "VIDEO_ONLY + MP4"},
        {ESP_PLAYER_MASK_AUDIO, m4a, "AUDIO_ONLY + M4A (re-switch)"},
    };

    for (size_t i = 0; i < ARRAY_SIZE(rounds); i++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_av_mask(c->player, rounds[i].mask));
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, rounds[i].url));
        TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), rounds[i].name);
        pt_assert_clock_advances(c, 400, 3000);
        TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[switch]:test_player_runtime_track_switch", "[player][scenario]")
{
    char mp4[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AV_PATH, ".mp4", mp4, sizeof(mp4))) {
        TEST_IGNORE_MESSAGE("No .mp4 file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_av(0));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, mp4));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "AV stream failed to start");

    pt_clear_bits(c, PT_EVT_ERROR);
    pt_assert_clock_advances(c, 300, 2000);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_enable_track(c->player, ESP_PLAYER_TRACK_TYPE_AUDIO, 0, false));
    pt_assert_clock_advances(c, 200, 2000);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_enable_track(c->player, ESP_PLAYER_TRACK_TYPE_AUDIO, 0, true));
    pt_assert_clock_advances(c, 200, 2000);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_enable_track(c->player, ESP_PLAYER_TRACK_TYPE_VIDEO, 0, false));
    pt_assert_clock_advances(c, 200, 2000);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_enable_track(c->player, ESP_PLAYER_TRACK_TYPE_VIDEO, 0, true));
    pt_assert_clock_advances(c, 200, 2000);

    TEST_ASSERT_EQUAL_MESSAGE(0, xEventGroupGetBits(c->event_group) & PT_EVT_ERROR,
                              "Unexpected ERROR during track switch");
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[scenario]:test_player_av_sync_mode_play", "[player][scenario]")
{
    char mp4[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AV_PATH, ".mp4", mp4, sizeof(mp4))) {
        TEST_IGNORE_MESSAGE("No .mp4 file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_av(0));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, mp4));

    static const esp_player_sync_mode_t modes[] = {
        ESP_PLAYER_SYNC_MODE_SYSTEM,
        ESP_PLAYER_SYNC_MODE_AUDIO,
        ESP_PLAYER_SYNC_MODE_VIDEO,
        ESP_PLAYER_SYNC_MODE_NONE,
    };

    for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_sync_mode(c->player, modes[i]));
        TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "Expected PLAYED with sync mode");
        pt_assert_clock_advances(c, 400, 3000);
        TEST_ASSERT_EQUAL_MESSAGE(0, xEventGroupGetBits(c->event_group) & PT_EVT_ERROR,
                                  "Unexpected ERROR during sync mode playback");
        TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[switch]:test_player_same_url_reuse_video_fps_pacing", "[player][scenario]")
{
    char vid[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_VIDEO_PATH, NULL, vid, sizeof(vid))) {
        TEST_IGNORE_MESSAGE("No video file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_video(0));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, vid));

    /* Round 1 & Round 2 reuse the same URL across stop->run; both must pace frames properly */
    for (int round = 0; round < 2; round++) {
        TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "Video same-URL run failed");
        pt_assert_clock_advances(c, 300, 3000);
        TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    }
    pt_fixture_cleanup_slot(0);
}

/* ============================================================================
 * Seek Lifecycle & Orthogonal Matrix (M2)
 * ============================================================================ */

TEST_CASE("[edge]:test_player_seek_while_paused", "[player][scenario]")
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
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &dur));
    pt_assert_clock_advances(c, 200, 2000);

    pt_clear_bits(c, PT_EVT_PAUSED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_pause(c->player));
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_PAUSED, PT_TIMEOUT_PLAY_MS));

    uint64_t seek_target = dur / 2;
    pt_clear_bits(c, PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, seek_target));
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS));

    pt_clear_bits(c, PT_EVT_PLAYED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_resume(c->player));
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS));

    pt_assert_clock_advances(c, 300, 2500);
    uint64_t resumed_pos = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &resumed_pos));
    pt_assert_u64_range(seek_target, UINT64_MAX, resumed_pos, "Resumed position behind seek target");

    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_seek_clock_keeps_advancing", "[player][scenario]")
{
    const char *url = "/sdcard/test.mp3";
    struct stat url_st;
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (stat(url, &url_st) != 0) {
        if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
            TEST_IGNORE_MESSAGE("No audio file found, skip");
        }
        url = m4a;
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, url));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));

    uint64_t dur = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &dur));
    if (dur < 15000) {
        pt_stop_and_wait(c);
        pt_fixture_cleanup_slot(0);
        TEST_IGNORE_MESSAGE("Audio shorter than 15s, skip seek clock advance");
    }

    uint64_t seek_target = dur / 2;
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, seek_target));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS),
                             "seek: timeout waiting SEEK_DONE");

    uint64_t pos_at_seek = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &pos_at_seek));
    pt_assert_u64_range(seek_target - 2000, UINT64_MAX, pos_at_seek,
                        "play_time rewound well before seek target");

    pt_assert_clock_advances(c, 1000, 3000);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_get_play_time_before_render", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));

    pt_assert_clock_advances(c, 50, 2000);
    uint64_t dur = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &dur));
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    if (dur < 1500) {
        pt_fixture_cleanup_slot(0);
        TEST_IGNORE_MESSAGE("Audio shorter than 1.5s, skip bookmark play_time");
    }

    uint64_t bookmark = dur / 3;
    pt_clear_bits(c, PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, bookmark));
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS));
    uint64_t play_time = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &play_time));
    pt_assert_u64_eq(bookmark, play_time, "STOPPED seek: play_time is not the bookmark before run");
    pt_fixture_cleanup_slot(0);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    pt_clear_bits(c, PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, bookmark));
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS));
    play_time = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &play_time));
    pt_assert_u64_eq(bookmark, play_time, "IDLE seek: play_time is not the bookmark before run");
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_get_play_time_mask_av_single_track", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    char vid[TEST_PATH_MAX_LEN] = {0};
    char mp4[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))
        || !pt_get_first_file(TEST_FILE_VIDEO_PATH, NULL, vid, sizeof(vid))
        || !pt_get_first_file(TEST_FILE_AV_PATH, ".mp4", mp4, sizeof(mp4))) {
        TEST_IGNORE_MESSAGE("Missing audio, video, or av test file, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_av(0));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    /* 1. Audio-only file under ESP_PLAYER_MASK_AV: play, seek, and stop position */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    pt_assert_clock_advances(c, 300, 3000);

    uint64_t dur = 0;
    if (esp_player_get_duration(c->player, &dur) == ESP_PLAYER_ERR_OK && dur >= 4000) {
        uint64_t target = dur / 2;
        pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, target));
        TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS));
        pt_assert_clock_advances(c, 300, 3000);
    }
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    uint64_t stopped_pos = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &stopped_pos));
    TEST_ASSERT_GREATER_THAN(0, (uint32_t)stopped_pos);

    /* 2. Video-only (or surviving video) file under ESP_PLAYER_MASK_AV: play and stop position */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, vid));
    pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_ERROR | PT_EVT_FINISHED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS));
    pt_clear_bits(c, PT_EVT_ERROR);
    pt_assert_clock_advances(c, 200, 3000);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    stopped_pos = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &stopped_pos));
    TEST_ASSERT_GREATER_THAN(0, (uint32_t)stopped_pos);

    /* 3. Dual-track AV file: play_time must not jump ahead on video and rewind when audio starts */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, mp4));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    uint64_t max_seen = 0;
    uint64_t cur_pos = 0;
    int64_t deadline_us = esp_timer_get_time() + 4000000;
    while (esp_timer_get_time() < deadline_us && cur_pos < 400) {
        vTaskDelay(pdMS_TO_TICKS(20));
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &cur_pos));
        TEST_ASSERT_TRUE_MESSAGE(cur_pos + 100 >= max_seen, "AV play_time rewound during startup");
        if (cur_pos > max_seen) {
            max_seen = cur_pos;
        }
    }
    pt_assert_u64_range(400, UINT64_MAX, cur_pos, "AV play_time did not advance");
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_seek_boundaries", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_INVALID_STATE, esp_player_seek(c->player, 0));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));

    uint64_t dur = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &dur));
    TEST_ASSERT_GREATER_THAN(0, (uint32_t)dur);
    uint64_t mid = dur / 2;

    const pt_step_t boundary_steps[] = {
        PT_STEP_SEEK_ABS(0, 1500),
        PT_STEP_SEEK_ABS(mid, 1500),
        PT_STEP_SEEK_ABS(dur, 2000),
        PT_STEP_PAUSE(100),
        PT_STEP_SEEK_ABS(mid, 1500),
        PT_STEP_STOP(0),
        PT_STEP_SEEK_BOOKMARK(dur / 3),
        PT_STEP_RUN_SLICE(500),
        PT_STEP_ASSERT_TIME_NEAR(dur / 3 + 500, 1200),
        PT_STEP_STOP(0),
    };
    pt_execute_steps(c, boundary_steps, ARRAY_SIZE(boundary_steps));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_rapid_consecutive_seeks", "[player][scenario]")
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
    for (int i = 0; i < 5; i++) {
        uint64_t pos = (uint32_t)((int64_t)dur * (esp_random() % 80 + 5) / 100);
        pt_clear_bits(c, PT_EVT_SEEK_DONE);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, pos));
        TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS));
    }
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_seek_near_end_auto_finish", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));

    const pt_step_t steps[] = {
        PT_STEP_RUN_SLICE(100),
        PT_STEP_SEEK_PCT(95),
        PT_STEP_WAIT_FINISH(15000),
    };
    pt_execute_steps(c, steps, ARRAY_SIZE(steps));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_seek_before_run_idle", "[player][scenario]")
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
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &dur));
    TEST_ASSERT_GREATER_THAN(3000, (uint32_t)dur);
    pt_fixture_cleanup_slot(0);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_INVALID_STATE, esp_player_seek(c->player, 0));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));

    uint64_t bookmark = dur / 3;
    const pt_step_t steps[] = {
        PT_STEP_SEEK_BOOKMARK(bookmark),
        PT_STEP_RUN_SLICE(0),
        PT_STEP_ASSERT_TIME_NEAR(bookmark, 1000),
        PT_STEP_STOP(0),
    };
    pt_execute_steps(c, steps, ARRAY_SIZE(steps));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_seek_bookmark_play_time_immediate", "[player][scenario]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, "/sdcard/test.mp3"));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));

    uint64_t dur = 0;
    esp_player_get_duration(c->player, &dur);
    TEST_ASSERT_GREATER_THAN_MESSAGE(3000, (uint32_t)dur, "Test file too short for bookmark seek test");
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));

    uint64_t bookmark = dur / 3;
    const pt_step_t steps[] = {
        PT_STEP_SEEK_BOOKMARK(bookmark),
        PT_STEP_RUN_SLICE(0),
        /* TODO(esp_extractor): uncomment once audio_es_extractor_open() initializes es->avg_bitrate:
         * PT_STEP_ASSERT_TIME_NEAR(bookmark, 2000),
         * PT_STEP_ASSERT_CLOCK_ADVANCE(500),
         */
        PT_STEP_STOP(0),
    };
    pt_execute_steps(c, steps, ARRAY_SIZE(steps));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_seek_bookmark_after_finished", "[player][scenario]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, "/sdcard/test.mp3"));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));

    uint64_t dur = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &dur));
    TEST_ASSERT_GREATER_THAN_MESSAGE(3000, (uint32_t)dur, "Test file too short for finished bookmark seek test");

    uint64_t bookmark = dur / 3;
    const pt_step_t steps[] = {
        PT_STEP_SEEK_PCT(95),
        PT_STEP_WAIT_FINISH(15000),
        PT_STEP_SEEK_BOOKMARK(bookmark),
        PT_STEP_RUN_SLICE(0),
        /* TODO(esp_extractor): uncomment once audio_es_extractor_open() initializes es->avg_bitrate:
         * PT_STEP_ASSERT_TIME_NEAR(bookmark, 1000),
         * PT_STEP_ASSERT_CLOCK_ADVANCE(500),
         */
        PT_STEP_STOP(0),
    };
    pt_execute_steps(c, steps, ARRAY_SIZE(steps));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[edge]:test_player_seek_orthogonal_matrix", "[player][scenario]")
{
    char mp4[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AV_PATH, ".mp4", mp4, sizeof(mp4))) {
        TEST_IGNORE_MESSAGE("No .mp4 file found, skip");
    }

    static const uint8_t masks[] = {
        ESP_PLAYER_MASK_AUDIO,
        ESP_PLAYER_MASK_VIDEO,
        ESP_PLAYER_MASK_AV,
    };

    for (size_t mi = 0; mi < ARRAY_SIZE(masks); mi++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_with_mask(0, masks[mi], 44100, 16, 2));
        pt_ctx_t *c = pt_fixture_get_slot(0);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, mp4));

        /* Probe duration on first run, then test IDLE/PLAYING/PAUSED/STOPPED seek matrix */
        TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
        uint64_t dur = 0;
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &dur));
        if (dur < 4000) {
            pt_stop_and_wait(c);
            pt_fixture_cleanup_slot(0);
            continue;
        }
        uint64_t bm = dur / 3;
        uint64_t mid = dur / 2;

        const pt_step_t matrix_steps[] = {
            PT_STEP_SEEK_ABS(mid, 2000),
            PT_STEP_ASSERT_CLOCK_ADVANCE(400),
            PT_STEP_PAUSE(100),
            PT_STEP_SEEK_ABS(bm, 2000),
            PT_STEP_RESUME(100),
            PT_STEP_ASSERT_CLOCK_ADVANCE(400),
            PT_STEP_STOP(0),
            PT_STEP_SEEK_BOOKMARK(bm),
            PT_STEP_RUN_SLICE(0),
            PT_STEP_ASSERT_TIME_NEAR(bm, 2000),
            PT_STEP_ASSERT_CLOCK_ADVANCE(400),
            PT_STEP_STOP(0),
        };
        pt_execute_steps(c, matrix_steps, ARRAY_SIZE(matrix_steps));
        pt_fixture_cleanup_slot(0);
    }
}

TEST_CASE("[edge]:test_player_seek_bookmark_overwrite_and_preparing_seek", "[player][scenario]")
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
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &dur));
    TEST_ASSERT_GREATER_THAN(2500, (uint32_t)dur);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));

    /* 1. Overwrite bookmark seek in STOPPED state: second bookmark must supersede first */
    uint64_t bm1 = dur / 6;
    uint64_t bm2 = dur / 3;
    const pt_step_t overwrite_steps[] = {
        PT_STEP_SEEK_BOOKMARK(bm1),
        PT_STEP_SEEK_BOOKMARK(bm2),
        PT_STEP_RUN_SLICE(0),
        PT_STEP_ASSERT_TIME_NEAR(bm2, 1000),
        PT_STEP_ASSERT_CLOCK_ADVANCE(300),
        PT_STEP_STOP(0),
    };
    pt_execute_steps(c, overwrite_steps, ARRAY_SIZE(overwrite_steps));

    /* 2. Seek immediately after esp_player_run() (during PREPARING / early startup) */
    uint64_t prep_target = dur / 2;
    pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_SEEK_DONE | PT_EVT_ERROR | PT_EVT_FINISHED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, prep_target));

    EventBits_t got = pt_wait_bits_any(c, PT_EVT_PLAYED | PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS);
    TEST_ASSERT_EQUAL_MESSAGE(0, got & PT_EVT_ERROR, "Unexpected ERROR during preparing seek");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, got & PT_EVT_PLAYED, "PLAYED not reached after preparing seek");
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS),
                             "SEEK_DONE missing for preparing seek");

    uint64_t cur_pos = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &cur_pos));
    pt_assert_u64_range(prep_target > 1000 ? prep_target - 1000 : 0, prep_target + 1500, cur_pos,
                        "play_time after preparing seek out of range");
    pt_assert_clock_advances(c, 300, 3000);

    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[scenario]:test_player_set_dec_cfg_and_reconfig", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    /* Configure AAC sub-cfg in IDLE state before pipeline creation */
    esp_aac_dec_cfg_t aac_cfg = {
        .sample_rate = 44100,
        .channel = 2,
        .bits_per_sample = 16,
        .no_adts_header = false,
        .aac_plus_enable = true,
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK,
                      esp_player_set_dec_cfg(c->player, ESP_FOURCC_AAC, &aac_cfg, sizeof(aac_cfg)));

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    pt_assert_clock_advances(c, 300, 3000);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));

    /* Reconfigure decoder in STOPPED state when decoder element already exists */
    esp_pcm_dec_cfg_t pcm_cfg = {
        .sample_rate = 16000,
        .channel = 1,
        .bits_per_sample = 16,
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK,
                      esp_player_set_dec_cfg(c->player, (esp_player_format_t)ESP_AUDIO_SIMPLE_DEC_TYPE_PCM,
                                             &pcm_cfg, sizeof(pcm_cfg)));

    esp_player_format_t mp3_fmt = (esp_player_format_t)ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK,
                      esp_player_set_dec_cfg(c->player, mp3_fmt, &mp3_fmt, 0));

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, "/sdcard/test.mp3"));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    pt_assert_clock_advances(c, 300, 3000);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));

    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[scenario]:test_player_set_loop_playback", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    QueueHandle_t evt_q = xQueueCreate(32, sizeof(esp_player_event_msg_t));
    TEST_ASSERT_NOT_NULL(evt_q);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_event_queue(c->player, evt_q));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));

    /* 1. Baseline: single play (loop_count = 0) */
    audio_render_reset_write_bytes();
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_loop(c->player, ESP_PLAYER_LOOP_NONE));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run_to_end(c->player));
    uint32_t single_bytes = audio_render_get_write_bytes();
    TEST_ASSERT_GREATER_THAN_UINT32(0, single_bytes);
    xQueueReset(evt_q);

    /* 2. Repeat once (loop_count = 1 -> 2 total plays): exactly 1 PLAYED and 1 FINISHED */
    audio_render_reset_write_bytes();
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_loop(c->player, 1));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run_to_end(c->player));
    uint32_t loop_bytes = audio_render_get_write_bytes();
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(single_bytes * 18U / 10U, loop_bytes);

    uint32_t played_cnt = 0;
    uint32_t finished_cnt = 0;
    esp_player_event_msg_t msg = {0};
    while (xQueueReceive(evt_q, &msg, 0) == pdTRUE) {
        if (msg.event_type == ESP_PLAYER_EVENT_PLAYED) {
            played_cnt++;
        } else if (msg.event_type == ESP_PLAYER_EVENT_FINISHED) {
            finished_cnt++;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(1, played_cnt);
    TEST_ASSERT_EQUAL_UINT32(1, finished_cnt);

    /* 3. Infinite loop + dynamic cancel (set_loop(0) while PLAYING) finishes after current pass */
    audio_render_reset_write_bytes();
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_loop(c->player, ESP_PLAYER_LOOP_INFINITE));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(15000);
    uint32_t target_bytes = single_bytes + single_bytes / 4U;
    while (audio_render_get_write_bytes() < target_bytes && (int32_t)(xTaskGetTickCount() - deadline) < 0) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(target_bytes, audio_render_get_write_bytes());
    TEST_ASSERT_EQUAL_MESSAGE(0, xEventGroupGetBits(c->event_group) & PT_EVT_FINISHED,
                              "Infinite loop must not emit FINISHED between passes");
    esp_player_state_t state = ESP_PLAYER_STATE_IDLE;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_state(c->player, &state));
    TEST_ASSERT_EQUAL(ESP_PLAYER_STATE_PLAYING, state);

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_loop(c->player, ESP_PLAYER_LOOP_NONE));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_FINISHED, 10000),
                             "Playback did not finish after cancelling loop");
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_state(c->player, &state));
    TEST_ASSERT_EQUAL(ESP_PLAYER_STATE_FINISHED, state);

    /* 4. esp_player_stop() clears loop_count so the next run plays only once unless set again */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_loop(c->player, ESP_PLAYER_LOOP_INFINITE));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    audio_render_reset_write_bytes();
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run_to_end(c->player));
    TEST_ASSERT_UINT32_WITHIN(single_bytes / 5U, single_bytes, audio_render_get_write_bytes());

    /* 5. Pause/resume and seek across loop pass boundaries (while next pass brings up pipelines) */
    audio_render_reset_write_bytes();
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_loop(c->player, 2));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    TEST_ASSERT_TRUE(pt_wait_queue_event(evt_q, ESP_PLAYER_EVENT_AUDIO_INFO_PARSED, 3000));
    uint64_t play_ms = 0;
    deadline = xTaskGetTickCount() + pdMS_TO_TICKS(10000);
    while ((esp_player_get_play_time(c->player, &play_ms) != ESP_PLAYER_ERR_OK || play_ms < 500)
           && (int32_t)(xTaskGetTickCount() - deadline) < 0) {
        taskYIELD();
    }
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(500, (uint32_t)play_ms);
    xQueueReset(evt_q);
    /* start_playback() of pass 2 resets sync_handle (play_ms -> 0) before starting the extractor. */
    deadline = xTaskGetTickCount() + pdMS_TO_TICKS(10000);
    while ((esp_player_get_play_time(c->player, &play_ms) != ESP_PLAYER_ERR_OK || play_ms != 0)
           && (int32_t)(xTaskGetTickCount() - deadline) < 0) {
        taskYIELD();
    }
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)play_ms);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_pause(c->player));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_queue_event(evt_q, ESP_PLAYER_EVENT_AUDIO_INFO_PARSED, 3000),
                             "Pass 2 REPORT_TRACK_INFO/REPORT_AUDIO_INFO must be processed while PAUSED");
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_resume(c->player));

    deadline = xTaskGetTickCount() + pdMS_TO_TICKS(10000);
    while ((esp_player_get_play_time(c->player, &play_ms) != ESP_PLAYER_ERR_OK || play_ms < 500)
           && (int32_t)(xTaskGetTickCount() - deadline) < 0) {
        taskYIELD();
    }
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(500, (uint32_t)play_ms);
    deadline = xTaskGetTickCount() + pdMS_TO_TICKS(10000);
    while ((esp_player_get_play_time(c->player, &play_ms) != ESP_PLAYER_ERR_OK || play_ms != 0)
           && (int32_t)(xTaskGetTickCount() - deadline) < 0) {
        taskYIELD();
    }
    TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)play_ms);
    pt_clear_bits(c, PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, 500));
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_FINISHED, 10000),
                             "Loop playback did not finish after boundary pause/resume and seek");
    TEST_ASSERT_EQUAL_MESSAGE(0, xEventGroupGetBits(c->event_group) & PT_EVT_ERROR,
                              "Unexpected error during loop boundary pause/seek");

    esp_player_set_event_queue(c->player, NULL);
    vQueueDelete(evt_q);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("seek FAST - audio-only m4a: SEEK_DONE without ERROR", "[player][scenario]")
{
    test_fast_seek(false);
}

TEST_CASE("seek FAST - AV MP4: SEEK_DONE without ERROR", "[player][scenario]")
{
    test_fast_seek(true);
}
