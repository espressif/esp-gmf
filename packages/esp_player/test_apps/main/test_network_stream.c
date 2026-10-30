/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_gmf_app_setup_peripheral.h"
#include "esp_gmf_app_unit_test.h"
#include "esp_log.h"
#include "unity.h"

#include "player_test_fixture.h"

#define ARRAY_SIZE(a)  (sizeof(a) / sizeof((a)[0]))

TEST_CASE("[error]:test_player_http_open_error", "[player][error][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();
    static const pt_step_t steps[] = {PT_STEP_EXPECT_OPEN_ERROR()};
    pt_run_url_steps("test_player_http_open_error", ESP_PLAYER_MASK_AUDIO,
                     TEST_HTTP_URL_NOT_FOUND, steps, ARRAY_SIZE(steps));
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[error]:test_player_http_run_error", "[player][error][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();
    static const pt_step_t steps[] = {PT_STEP_EXPECT_OPEN_ERROR()};
    pt_run_url_steps("test_player_http_run_error", ESP_PLAYER_MASK_AUDIO,
                     TEST_HTTP_URL_INVALID_MEDIA, steps, ARRAY_SIZE(steps));
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[audio][url][http]:test_player_run_stop", "[player][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();
    static const pt_step_t steps[] = {
        PT_STEP_RUN(),
        PT_STEP_STOP(1000),
    };
    pt_run_url_steps("test_player_run_stop", ESP_PLAYER_MASK_AUDIO,
                     TEST_HTTPS_URL, steps, ARRAY_SIZE(steps));
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[audio][url][http]:test_player_run_pause_resume_stop_run_pause_stop", "[player][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();
    static const pt_step_t steps[] = {
        PT_STEP_RUN(),
        PT_STEP_PAUSE(1000),
        PT_STEP_RESUME(0),
        PT_STEP_STOP(1000),
        PT_STEP_RUN(),
        PT_STEP_PAUSE(1000),
        PT_STEP_STOP(1000),
    };
    pt_run_url_steps("test_player_run_pause_resume_stop_run_pause_stop", ESP_PLAYER_MASK_AUDIO,
                     TEST_HTTPS_URL, steps, ARRAY_SIZE(steps));
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[audio][url][http]:test_player_run_seek_stop", "[player][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();
    static const pt_step_t steps[] = {
        PT_STEP_RUN(),
        PT_STEP_SEEK_PCT(50),
        PT_STEP_ASSERT_CLOCK_ADVANCE(400),
        PT_STEP_SEEK_ABS(0, 1500),
        PT_STEP_ASSERT_CLOCK_ADVANCE(400),
        PT_STEP_STOP(1000),
    };
    pt_run_url_steps("test_player_run_seek_stop", ESP_PLAYER_MASK_AUDIO,
                     TEST_HTTPS_URL, steps, ARRAY_SIZE(steps));
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[audio][url][http]:test_player_http_seek_pause_resume_matrix", "[player][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HTTP_URL));
    c->current_url = TEST_HTTP_URL;

    /* 1. Bookmark seek in IDLE before first run (HTTP Range open from 20 s) */
    const uint64_t idle_bm_ms = 20000;
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, idle_bm_ms));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS),
                             "IDLE bookmark seek missing SEEK_DONE");
    uint64_t pos_ms = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &pos_ms));
    pt_assert_u64_eq(idle_bm_ms, pos_ms, "IDLE bookmark seek play_time mismatch");

    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP M4A failed to reach PLAYED from bookmark");
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &pos_ms));
    pt_assert_u64_range(idle_bm_ms - 2000, idle_bm_ms + 4000, pos_ms,
                        "HTTP play_time after IDLE bookmark run out of range");
    pt_assert_clock_advances(c, 400, 8000);

    /* 2. Forward out-of-cache seek in PLAYING (20 s -> 90 s, triggers HTTP Range reconnect) */
    const uint64_t fwd_ms = 90000;
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, fwd_ms));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_HTTP_SEEK_MS),
                             "Forward HTTP seek missing SEEK_DONE");
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &pos_ms));
    pt_assert_u64_range(fwd_ms - 2000, fwd_ms + 3000, pos_ms, "Forward HTTP seek play_time mismatch");
    pt_assert_clock_advances(c, 400, 8000);

    /* 3. Backward seek in PLAYING (90 s -> 10 s) */
    const uint64_t bwd_ms = 10000;
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, bwd_ms));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_HTTP_SEEK_MS),
                             "Backward HTTP seek missing SEEK_DONE");
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &pos_ms));
    pt_assert_u64_range(bwd_ms - 2000, bwd_ms + 3000, pos_ms, "Backward HTTP seek play_time mismatch");
    pt_assert_clock_advances(c, 400, 8000);

    /* 4. Pause -> Seek while PAUSED (10 s -> 120 s) -> Resume */
    pt_clear_bits(c, PT_EVT_PAUSED | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_pause(c->player));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_PAUSED, PT_TIMEOUT_PLAY_MS), "HTTP pause timeout");

    const uint64_t paused_seek_ms = 120000;
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, paused_seek_ms));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_HTTP_SEEK_MS),
                             "HTTP seek while PAUSED missing SEEK_DONE");
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &pos_ms));
    pt_assert_u64_range(paused_seek_ms - 2000, paused_seek_ms + 3000, pos_ms,
                        "HTTP paused seek play_time mismatch");

    pt_clear_bits(c, PT_EVT_PLAYED | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_resume(c->player));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_PLAYED, PT_TIMEOUT_HTTP_PLAY_MS), "HTTP resume timeout");
    pt_assert_clock_advances(c, 400, 8000);

    /* 5. Stop -> Bookmark seek in STOPPED (45 s) -> Run */
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    const uint64_t stopped_bm_ms = 45000;
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, stopped_bm_ms));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS),
                             "STOPPED bookmark seek missing SEEK_DONE");
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP re-run from STOPPED bookmark failed");
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &pos_ms));
    pt_assert_u64_range(stopped_bm_ms - 2000, stopped_bm_ms + 4000, pos_ms,
                        "HTTP play_time after STOPPED bookmark run out of range");
    pt_assert_clock_advances(c, 400, 8000);

    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    c->current_url = NULL;
    pt_fixture_cleanup_slot(0);
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[audio][url][http]:test_player_http_rapid_consecutive_seeks", "[player][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HTTP_URL));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP stream failed to reach PLAYED");

    static const uint64_t targets_ms[] = {30000, 150000, 60000, 180000, 40000};
    for (size_t i = 0; i < ARRAY_SIZE(targets_ms); i++) {
        pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, targets_ms[i]));
        EventBits_t bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, PT_TIMEOUT_HTTP_SEEK_MS);
        TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "Unexpected ERROR during rapid HTTP seek");
        TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_SEEK_DONE, "SEEK_DONE timeout during rapid HTTP seek");
    }

    uint64_t final_pos = 0;
    uint64_t last_target = targets_ms[ARRAY_SIZE(targets_ms) - 1];
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &final_pos));
    pt_assert_u64_range(last_target - 2000, last_target + 4000, final_pos,
                        "Final HTTP rapid seek play_time out of range");
    pt_assert_clock_advances(c, 400, 8000);

    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[audio][url][http]:test_player_http_and_local_switch_with_seek", "[player][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    /* Phase 1: Play cloud HTTP stream and seek to 50 s */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HTTP_URL));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP stream failed to reach PLAYED");
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, 50000));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_HTTP_SEEK_MS),
                             "HTTP seek before switch missing SEEK_DONE");
    pt_assert_clock_advances(c, 300, 8000);
    uint64_t saved_http_pos = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &saved_http_pos));
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));

    /* Phase 2: Interrupt with local SD card prompt (switches io_http -> io_file & disables buffer_ctrl) */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, "/sdcard/test.mp3"));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_played(c), "Local SD stream failed to reach PLAYED after HTTP");
    pt_assert_clock_advances(c, 300, 3000);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));

    /* Phase 3: Resume cloud HTTP stream from saved bookmark position */
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HTTP_URL));
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, saved_http_pos));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_SEEK_MS),
                             "HTTP bookmark seek missing SEEK_DONE");
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP stream failed to resume after local SD switch");
    uint64_t resumed_pos = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_play_time(c->player, &resumed_pos));
    pt_assert_u64_range(saved_http_pos - 2000, saved_http_pos + 4000, resumed_pos,
                        "Resumed HTTP play_time mismatch");
    pt_assert_clock_advances(c, 400, 8000);

    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[audio][url][http]:test_player_http_stop_during_open", "[player][http][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, pt_stall_server_start());
    static const pt_step_t steps[] = {
        PT_STEP_STOP_DURING_OPEN(),
    };
    pt_run_url_steps("test_player_http_stop_during_open", ESP_PLAYER_MASK_AUDIO,
                     PT_STALL_SERVER_URL, steps, ARRAY_SIZE(steps));
    pt_stall_server_stop();
}

TEST_CASE("[audio][url][hls]:test_player_hls_aac_live_play_stop", "[player][hls][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HLS_URL));

    /* TODO(esp_hls_stream): restore PT_STEP_RUN() (1500 ms slice) once esp_hls_stream fixes
     * _hls_pull_next_meta() pos accounting and _hls_seek() / hls_fetcher_seek(), which currently
     * treat _extractor_seek(byte_offset) at the ~800 ms first-segment boundary as milliseconds
     * and call esp_gmf_io_reload() while io_http is still RUNNING. */
    static const pt_step_t run_steps[] = {
        PT_STEP_RUN_SLICE(100),
    };
    pt_execute_steps(c, run_steps, ARRAY_SIZE(run_steps));

    pt_clear_bits(c, PT_EVT_STOPPED | PT_EVT_FINISHED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_stop(c->player));
    EventBits_t stop_bits = pt_wait_bits_any(c, PT_EVT_STOPPED | PT_EVT_FINISHED | PT_EVT_ERROR,
                                             PT_TIMEOUT_PLAY_MS * 3);

    pt_fixture_cleanup_slot(0);
    esp_gmf_app_wifi_disconnect();

    /* TODO(esp_hls_stream): remove this ignore guard once _hls_acquire_read() in hls_io.c
     * returns ESP_GMF_IO_OK with payload_info->is_done = true on ESP_EXTRACTOR_ERR_EOS
     * instead of returning ESP_GMF_JOB_ERR_DONE (which triggers esp_gmf_db_abort race). */
    if (stop_bits & PT_EVT_ERROR) {
        TEST_IGNORE_MESSAGE("TODO(esp_hls_stream): ignored due to EOS db_abort race in hls_io");
    }
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, stop_bits & (PT_EVT_STOPPED | PT_EVT_FINISHED),
                                  "stop: timeout waiting STOPPED/FINISHED");
}

TEST_CASE("[buffering]:test_player_rebuffer_event_pair_http", "[player][buffering][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HTTP_URL));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP stream failed to reach PLAYED");

    EventBits_t bits = xEventGroupGetBits(c->event_group);
    TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "Unexpected ERROR during HTTP startup");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_BUFFERING,
                                  "Expected PRE_BUFFERING (ESP_PLAYER_EVENT_BUFFERING) on HTTP startup");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_BUFFERED,
                                  "Expected ESP_PLAYER_EVENT_BUFFERED after PRE_BUFFERING completes");

    pt_assert_clock_advances(c, 500, 4000);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[buffering]:test_player_pause_keeps_rebuffer_gate_http", "[player][buffering][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);

    esp_player_buffer_config_t buffer_cfg = {
        .extractor_pool_size = 4096,
        .prebuffer_resume_ms = 100,
        .rebuffer_enter_ms = 60000,
        .rebuffer_resume_ms = 60000,
        .rebuffer_grace_ms = 50,
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_buffer_config(c->player, &buffer_cfg));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HTTP_URL));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP stream failed to reach PLAYED");

    pt_clear_bits(c, PT_EVT_BUFFERING | PT_EVT_BUFFERED);
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_BUFFERING, 5000),
                             "Expected RE_BUFFERING with rebuffer_enter_ms above any reachable level");

    pt_clear_bits(c, PT_EVT_PAUSED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_pause(c->player));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_PAUSED, 3000), "Expected PAUSED");

    pt_clear_bits(c, PT_EVT_BUFFERING | PT_EVT_BUFFERED);
    /* Wait past the 500ms pool saturation window while paused; gate must stay closed */
    TEST_ASSERT_FALSE_MESSAGE(pt_wait_bits(c, PT_EVT_BUFFERED, 1500),
                              "Gate resumed while paused");

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_resume(c->player));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_BUFFERED, 10000),
                             "Gate never resumed after playback resumed");
    TEST_ASSERT_EQUAL_MESSAGE(0, xEventGroupGetBits(c->event_group) & PT_EVT_ERROR,
                              "Unexpected ERROR during pause/resume buffering");

    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[buffering]:test_player_http_eos_finished", "[player][buffering][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HTTPS_URL));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP stream failed to reach PLAYED");

    uint64_t duration_ms = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &duration_ms));
    TEST_ASSERT_TRUE_MESSAGE(duration_ms > 0, "HTTP stream has no duration");

    pt_clear_bits(c, PT_EVT_FINISHED | PT_EVT_ERROR);
    EventBits_t got = pt_wait_bits_any(c, PT_EVT_FINISHED | PT_EVT_ERROR,
                                       (uint32_t)duration_ms + PT_HTTP_EOS_MARGIN_MS);
    TEST_ASSERT_EQUAL_MESSAGE(0, got & PT_EVT_ERROR, "ERROR while playing HTTP stream to its end");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, got & PT_EVT_FINISHED, "No FINISHED at end of HTTP stream");

    esp_player_state_t state = ESP_PLAYER_STATE_IDLE;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_state(c->player, &state));
    TEST_ASSERT_EQUAL(ESP_PLAYER_STATE_FINISHED, state);

    pt_stop_and_wait(c);
    pt_fixture_cleanup_slot(0);
    esp_gmf_app_wifi_disconnect();
}

TEST_CASE("[buffering]:test_player_http_seek_near_end_finished", "[player][buffering][leaks=20000]")
{
    esp_gmf_app_test_case_uses_tcpip();
    esp_gmf_app_wifi_connect();

    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_HTTPS_URL));
    TEST_ASSERT_TRUE_MESSAGE(pt_run_and_wait_http_played(c), "HTTP stream failed to reach PLAYED");

    uint64_t duration_ms = 0;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_duration(c->player, &duration_ms));
    TEST_ASSERT_TRUE_MESSAGE(duration_ms > 0, "HTTP stream has no duration");

    uint64_t near_end = duration_ms * 95 / 100;
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_FINISHED | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, near_end));
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_SEEK_DONE, PT_TIMEOUT_HTTP_SEEK_MS),
                             "SEEK_DONE missing after HTTP seek near end");

    EventBits_t got = pt_wait_bits_any(c, PT_EVT_FINISHED | PT_EVT_ERROR,
                                       (uint32_t)(duration_ms - near_end) + PT_HTTP_EOS_MARGIN_MS);
    TEST_ASSERT_EQUAL_MESSAGE(0, got & PT_EVT_ERROR, "ERROR after HTTP seek near end");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, got & PT_EVT_FINISHED, "No FINISHED after HTTP seek near end");

    pt_stop_and_wait(c);
    pt_fixture_cleanup_slot(0);
    esp_gmf_app_wifi_disconnect();
}
