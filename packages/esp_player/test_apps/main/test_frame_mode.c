/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_video_codec_types.h"
#include "unity.h"

#include "player_test_fixture.h"

static const char *TAG = "TEST_FRAME_MODE";

static void submit_aac_frames(esp_player_handle_t player, int count, uint64_t frame_dur_ms,
                              uint32_t timeout_ms, bool send_eos)
{
    int push_ok = 0;
    for (int i = 0; i < count; i++) {
        const uint8_t *data = (i % 2 == 0) ? test_data_aac_frame1 : test_data_aac_frame2;
        size_t len = (i % 2 == 0) ? TEST_DATA_AAC_FRAME1_COUNT : TEST_DATA_AAC_FRAME2_COUNT;
        esp_player_frame_t frame = {
            .data = (uint8_t *)data,
            .data_len = len,
            .pts = (uint64_t)i * frame_dur_ms,
            .frame_type = ESP_PLAYER_FRAME_TYPE_DEFAULT,
            .is_bad = false,
            .eos = false,
        };
        if (esp_player_submit_frame(player, &frame, timeout_ms) == ESP_PLAYER_ERR_OK) {
            push_ok++;
        }
    }
    if (send_eos) {
        esp_player_frame_t eos_frame = {
            .data = (uint8_t *)test_data_aac_frame1,
            .data_len = TEST_DATA_AAC_FRAME1_COUNT,
            .pts = (uint64_t)count * frame_dur_ms,
            .frame_type = ESP_PLAYER_FRAME_TYPE_DEFAULT,
            .is_bad = false,
            .eos = true,
        };
        TEST_ASSERT_EQUAL_MESSAGE(ESP_PLAYER_ERR_OK,
                                  esp_player_submit_frame(player, &eos_frame, timeout_ms),
                                  "EOS frame submission failed");
    }
    if (count >= 10) {
        TEST_ASSERT_GREATER_OR_EQUAL((int)(count * 9 / 10), push_ok);
    }
}

static void run_av_frame_mode_test(const char *scheme_url, uint32_t timeout_ms)
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_av(0));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    esp_player_track_info_t vtrack = {
        .track_type = ESP_PLAYER_TRACK_TYPE_VIDEO,
        .video_info = {.format = ESP_FOURCC_H264, .width = 320, .height = 240, .fps = 15},
    };
    esp_player_track_info_t atrack = {
        .track_type = ESP_PLAYER_TRACK_TYPE_AUDIO,
        .audio_info = {.format = ESP_FOURCC_AAC, .sample_rate = 22050, .channels = 1, .bits_per_sample = 16},
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_track_info(c->player, &vtrack));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_track_info(c->player, &atrack));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_sync_mode(c->player, ESP_PLAYER_SYNC_MODE_AUDIO));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, scheme_url));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));

    esp_player_frame_t auto_frame = {
        .track_type = ESP_PLAYER_TRACK_TYPE_NONE,
        .data = (uint8_t *)test_data_aac_frame1,
        .data_len = TEST_DATA_AAC_FRAME1_COUNT,
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_INVALID_ARG, esp_player_submit_frame(c->player, &auto_frame, timeout_ms));

    for (int i = 0; i <= 5; i++) {
        esp_player_frame_t af = {
            .track_type = ESP_PLAYER_TRACK_TYPE_AUDIO,
            .data = (uint8_t *)test_data_aac_frame1,
            .data_len = TEST_DATA_AAC_FRAME1_COUNT,
            .pts = (uint64_t)i * 23,
            .eos = (i == 5),
        };
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_submit_frame(c->player, &af, timeout_ms));
    }

    uint8_t dummy_v = 0;
    int video_ok = 0;
    for (int i = 0; i <= 3; i++) {
        esp_player_frame_t vf = {
            .track_type = ESP_PLAYER_TRACK_TYPE_VIDEO,
            .data = &dummy_v,
            .data_len = 1,
            .pts = (uint64_t)i * 66,
            .eos = (i == 3),
        };
        if (esp_player_submit_frame(c->player, &vf, timeout_ms) == ESP_PLAYER_ERR_OK && i < 3) {
            video_ok++;
        }
    }
    TEST_ASSERT_GREATER_THAN_MESSAGE(0, video_ok, "At least one VIDEO frame should enqueue");

    (void)pt_wait_bits(c, PT_EVT_FINISHED | PT_EVT_ERROR, 8000);
    (void)pt_stop_and_wait(c);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame]:test_player_submit_block_frame_stop", "[player][frame]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_BLOCK_URL_AAC));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
    submit_aac_frames(c->player, 1, 23, 0, true);
    (void)pt_wait_bits(c, PT_EVT_FINISHED | PT_EVT_ERROR, 5000);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame]:test_player_submit_fill_frame_stop", "[player][frame]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_FILL_URL_AAC));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
    submit_aac_frames(c->player, 1, 23, 1000, true);
    (void)pt_wait_bits(c, PT_EVT_FINISHED | PT_EVT_ERROR, 5000);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame_mode]:test_player_continuous_frame_push_stress", "[player][scenario]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_FILL_URL_AAC));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
    submit_aac_frames(c->player, 50, 23, 2000, true);
    (void)pt_wait_bits(c, PT_EVT_FINISHED | PT_EVT_ERROR, 5000);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame_mode]:test_player_fill_vs_block_mode", "[player][scenario]")
{
    const char *mode_urls[] = {TEST_FILL_URL_AAC, TEST_BLOCK_URL_AAC};
    const uint32_t timeouts[] = {1000, 0};

    for (int m = 0; m < 2; m++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
        pt_ctx_t *c = pt_fixture_get_slot(0);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, mode_urls[m]));
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
        submit_aac_frames(c->player, 1, 23, timeouts[m], true);
        (void)pt_wait_bits(c, PT_EVT_FINISHED | PT_EVT_ERROR, 5000);
        pt_fixture_cleanup_slot(0);
    }
}

TEST_CASE("[frame_mode]:test_player_frame_pts_tracking", "[player][scenario]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_FILL_URL_AAC));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
    submit_aac_frames(c->player, 19, 46, 3000, true);
    (void)pt_wait_bits(c, PT_EVT_FINISHED | PT_EVT_ERROR, 5000);
    uint64_t final_time = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &final_time));
    ESP_LOGI(TAG, "[PtsTracking] final_time=%" PRIu64 " ms", final_time);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame_mode]:test_player_submit_frame_eos_finished_multi_round", "[player][scenario]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    for (int round = 0; round < 3; round++) {
        pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_FINISHED | PT_EVT_ERROR | PT_EVT_STOPPED);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_FILL_URL_AAC));
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
        submit_aac_frames(c->player, 20, 23, 1000, true);
        EventBits_t got = pt_wait_bits_any(c, PT_EVT_FINISHED | PT_EVT_ERROR, 10000);
        TEST_ASSERT_EQUAL_MESSAGE(0, got & PT_EVT_ERROR, "Unexpected ERROR in submit_frame round");
        TEST_ASSERT_NOT_EQUAL_MESSAGE(0, got & PT_EVT_FINISHED, "FINISHED not received after EOS frame");
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame_mode]:test_player_reuse_render_sample_info", "[player][scenario][audio]")
{
    const uint32_t duration_ms = 80;
    const uint32_t sr_mono = 8000;
    const uint32_t sr_stereo = 48000;
    const uint32_t render_sr = 44100;
    const uint8_t render_ch = 2;
    const uint8_t bits = 16;
    const uint32_t expected_out_bytes = render_sr * render_ch * (bits / 8U) * duration_ms / 1000U;

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, render_sr, bits, render_ch));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, "fill:///test.pcm"));

    pt_set_pcm_track(c->player, sr_mono, 1, bits);
    audio_render_reset_write_bytes();
    pt_run_submit_pcm_wait_finished(c, sr_mono, 1, bits, duration_ms);
    uint32_t first_out = audio_render_get_write_bytes();
    TEST_ASSERT_GREATER_OR_EQUAL(expected_out_bytes / 2U, first_out);
    TEST_ASSERT_LESS_OR_EQUAL(expected_out_bytes * 2U, first_out);

    pt_set_pcm_track(c->player, sr_stereo, 2, bits);
    audio_render_reset_write_bytes();
    pt_run_submit_pcm_wait_finished(c, sr_stereo, 2, bits, duration_ms);
    uint32_t second_out = audio_render_get_write_bytes();
    TEST_ASSERT_GREATER_OR_EQUAL(expected_out_bytes / 2U, second_out);
    TEST_ASSERT_LESS_OR_EQUAL(expected_out_bytes * 2U, second_out);

    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame_mode]:test_player_render_frame_whole_samples", "[player][scenario][audio]")
{
    const uint32_t duration_ms = 200;
    const uint32_t sample_rates[] = {8000, 11025, 16000, 22050, 32000, 44100, 48000, 96000};
    const uint8_t channels[] = {1, 2};
    const uint8_t bits[] = {16, 24, 32};

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, "fill:///test.pcm"));

    for (size_t ri = 0; ri < sizeof(sample_rates) / sizeof(sample_rates[0]); ri++) {
        for (size_t ci = 0; ci < sizeof(channels) / sizeof(channels[0]); ci++) {
            for (size_t bi = 0; bi < sizeof(bits) / sizeof(bits[0]); bi++) {
                pt_set_pcm_track(c->player, sample_rates[ri], channels[ci], bits[bi]);
                pt_run_submit_pcm_wait_finished(c, sample_rates[ri], channels[ci], bits[bi], duration_ms);
            }
        }
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame_mode]:test_player_submit_frame_av_fill", "[player][scenario]")
{
    run_av_frame_mode_test("fill:///", 2000);
}

TEST_CASE("[frame_mode]:test_player_submit_frame_av_block", "[player][scenario]")
{
    run_av_frame_mode_test("block:///", 0);
}

TEST_CASE("[frame_mode]:test_player_file_and_frame_mode_switch", "[player][scenario]")
{
    char m4a[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AUDIO_PATH, ".m4a", m4a, sizeof(m4a))) {
        TEST_IGNORE_MESSAGE("No .m4a file found, skip");
    }

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    for (int round = 0; round < 2; round++) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, m4a));
        TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "File playback failed to reach PLAYED");
        TEST_ASSERT_TRUE_MESSAGE(pt_stop_and_wait(c), "File playback failed to stop");

        pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_FINISHED | PT_EVT_ERROR | PT_EVT_STOPPED);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_FILL_URL_AAC));
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
        submit_aac_frames(c->player, 10, 23, 1000, true);
        EventBits_t got = pt_wait_bits_any(c, PT_EVT_FINISHED | PT_EVT_ERROR, 10000);
        TEST_ASSERT_EQUAL_MESSAGE(0, got & PT_EVT_ERROR, "Unexpected ERROR in frame mode");
        TEST_ASSERT_NOT_EQUAL_MESSAGE(0, got & PT_EVT_FINISHED, "FINISHED not received in frame mode");
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame_mode]:test_player_video_frame_mode_reuse_fps_sync", "[player][scenario]")
{
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_video(0));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    esp_player_track_info_t vtrack = {
        .track_type = ESP_PLAYER_TRACK_TYPE_VIDEO,
        .video_info = {.format = ESP_FOURCC_H264, .width = 320, .height = 240, .fps = 25},
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_track_info(c->player, &vtrack));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, "fill:///"));

    uint8_t dummy_v = 0;
    for (int round = 0; round < 2; round++) {
        pt_clear_bits(c, PT_EVT_ALL);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));
        esp_player_frame_t vf = {
            .track_type = ESP_PLAYER_TRACK_TYPE_VIDEO,
            .data = &dummy_v,
            .data_len = 1,
            .pts = 40,
            .eos = true,
        };
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_submit_frame(c->player, &vf, 1000));
        TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    }
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[frame_mode]:test_player_submit_pcm_url_query_params", "[player][scenario][audio]")
{
    const uint32_t duration_ms = 120;
    const uint32_t render_sr = 44100;
    const uint8_t render_ch = 2;
    const uint8_t bits = 16;
    const uint32_t expected_out_bytes = render_sr * render_ch * (bits / 8U) * duration_ms / 1000U;

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, render_sr, bits, render_ch));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    /* Round 1: Parse 16 kHz mono 16-bit PCM directly from URL query without set_track_info() */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK,
                      esp_player_set_url(c->player, "fill:///test.pcm?sr=16000&ch=1&bits=16"));
    audio_render_reset_write_bytes();
    pt_run_submit_pcm_wait_finished(c, 16000, 1, bits, duration_ms);
    uint32_t first_out = audio_render_get_write_bytes();
    TEST_ASSERT_GREATER_OR_EQUAL(expected_out_bytes / 2U, first_out);
    TEST_ASSERT_LESS_OR_EQUAL(expected_out_bytes * 2U, first_out);

    /* Round 2: Switch URL query to 48 kHz stereo 16-bit PCM on the same instance */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK,
                      esp_player_set_url(c->player, "fill:///test.pcm?sr=48000&ch=2&bits=16"));
    audio_render_reset_write_bytes();
    pt_run_submit_pcm_wait_finished(c, 48000, 2, bits, duration_ms);
    uint32_t second_out = audio_render_get_write_bytes();
    TEST_ASSERT_GREATER_OR_EQUAL(expected_out_bytes / 2U, second_out);
    TEST_ASSERT_LESS_OR_EQUAL(expected_out_bytes * 2U, second_out);

    pt_fixture_cleanup_slot(0);
}
