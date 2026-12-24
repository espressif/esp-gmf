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

#include "esp_audio_dec_default.h"
#include "esp_gmf_audio_dec.h"
#include "esp_gmf_element.h"
#include "esp_gmf_obj.h"
#include "esp_log.h"
#include "unity.h"

#include "player_test_fixture.h"

#define PLAYBACK_WAIT_MS  5000

#define SEEK_HOLD_ARM       (1u << 16)
#define SEEK_HOLD_ENTERED   (1u << 17)
#define SEEK_HOLD_FAIL      (1u << 18)
#define SEEK_HOLD_RESTORED  (1u << 19)
#define SEEK_HOLD_WAIT_MS   20

typedef struct {
    int       accept_calls;
    int       decline_calls;
    int       bad_tag_calls;
    uint32_t  last_codec_cc;
} factory_stats_t;

static const char *TAG = "TEST_CUSTOM_DEC";
static factory_stats_t s_stats;

static esp_gmf_err_t _make_builtin_aac_element(const esp_player_audio_stream_info_t *info,
                                               esp_gmf_element_handle_t *out_el)
{
    esp_aac_dec_cfg_t aac_cfg = {
        .sample_rate = info->sample_rate ? info->sample_rate : 22050,
        .channel = info->channels ? info->channels : 1,
        .bits_per_sample = info->bits_per_sample ? info->bits_per_sample : 16,
        .no_adts_header = false,
        .aac_plus_enable = false,
    };
    esp_audio_simple_dec_cfg_t cfg = {
        .dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC,
        .dec_cfg = &aac_cfg,
        .cfg_size = sizeof(aac_cfg),
    };
    return esp_gmf_audio_dec_init(&cfg, out_el);
}

static esp_player_err_t _accept_audio_factory(void *user_ctx,
                                              uint32_t codec_cc,
                                              const esp_player_audio_stream_info_t *info,
                                              esp_gmf_element_handle_t *out_element)
{
    factory_stats_t *st = (factory_stats_t *)user_ctx;
    st->accept_calls++;
    st->last_codec_cc = codec_cc;
    ESP_LOGI(TAG, "accept factory called with codec_cc=0x%08" PRIx32, codec_cc);

    if (codec_cc != (uint32_t)ESP_FOURCC_AAC) {
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (_make_builtin_aac_element(info, out_element) != ESP_GMF_ERR_OK) {
        return ESP_PLAYER_ERR_FAIL;
    }
    return ESP_PLAYER_ERR_OK;
}

static esp_player_err_t _decline_audio_factory(void *user_ctx,
                                               uint32_t codec_cc,
                                               const esp_player_audio_stream_info_t *info,
                                               esp_gmf_element_handle_t *out_element)
{
    (void)info;
    (void)out_element;
    factory_stats_t *st = (factory_stats_t *)user_ctx;
    st->decline_calls++;
    st->last_codec_cc = codec_cc;
    ESP_LOGI(TAG, "decline factory called with codec_cc=0x%08" PRIx32, codec_cc);
    return ESP_PLAYER_ERR_NOT_SUPPORT;
}

static esp_player_err_t _bad_tag_factory(void *user_ctx,
                                         uint32_t codec_cc,
                                         const esp_player_audio_stream_info_t *info,
                                         esp_gmf_element_handle_t *out_element)
{
    factory_stats_t *st = (factory_stats_t *)user_ctx;
    st->bad_tag_calls++;
    st->last_codec_cc = codec_cc;
    ESP_LOGI(TAG, "bad-tag factory called with codec_cc=0x%08" PRIx32, codec_cc);

    esp_gmf_element_handle_t el = NULL;
    if (_make_builtin_aac_element(info, &el) != ESP_GMF_ERR_OK || el == NULL) {
        return ESP_PLAYER_ERR_FAIL;
    }
    esp_gmf_obj_set_tag(el, "not_aud_dec");
    *out_element = el;
    return ESP_PLAYER_ERR_OK;
}

static pt_ctx_t *_setup_custom_player(esp_player_custom_elements_t *hooks)
{
    memset(&s_stats, 0, sizeof(s_stats));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_audio(0, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    if (hooks != NULL) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_custom_elements(c->player, hooks));
    }
    return c;
}

static EventBits_t _run_fill_mode_aac(pt_ctx_t *c, bool expect_submit_ok)
{
    pt_clear_bits(c, PT_EVT_ALL);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, TEST_FILL_URL_AAC));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));

    esp_player_frame_t frame = {
        .data = (uint8_t *)test_data_aac_frame1,
        .data_len = TEST_DATA_AAC_FRAME1_COUNT,
        .pts = 0,
        .frame_type = ESP_PLAYER_FRAME_TYPE_DEFAULT,
        .is_bad = false,
        .eos = false,
    };
    esp_player_err_t r1 = esp_player_submit_frame(c->player, &frame, 1000);
    frame.pts = 23;
    frame.eos = true;
    esp_player_err_t r2 = esp_player_submit_frame(c->player, &frame, 1000);
    if (expect_submit_ok) {
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, r1);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, r2);
    }

    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_FINISHED | PT_EVT_ERROR, PLAYBACK_WAIT_MS);
    (void)pt_stop_and_wait(c);
    return bits;
}

static esp_gmf_job_err_t _hold_process(esp_gmf_element_handle_t handle, void *para)
{
    pt_ctx_t *c = pt_fixture_get_slot(0);
    xEventGroupSetBits(c->event_group, SEEK_HOLD_ENTERED);
    EventBits_t bits = xEventGroupWaitBits(c->event_group, SEEK_HOLD_FAIL, pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(SEEK_HOLD_WAIT_MS));
    if ((bits & SEEK_HOLD_FAIL) != 0) {
        return ESP_GMF_JOB_ERR_FAIL;
    }
    if ((bits & SEEK_HOLD_ARM) == 0) {
        ESP_GMF_ELEMENT_GET(handle)->ops.process = c->decoder_process;
        esp_gmf_job_err_t ret = c->decoder_process(handle, para);
        if (ret != ESP_GMF_JOB_ERR_FAIL) {
            xEventGroupSetBits(c->event_group, SEEK_HOLD_RESTORED);
        }
        return ret;
    }
    return ESP_GMF_JOB_ERR_CONTINUE;
}

static esp_gmf_job_err_t _hold_reset(esp_gmf_element_handle_t handle, void *para)
{
    pt_ctx_t *c = pt_fixture_get_slot(0);
    esp_gmf_job_err_t ret = c->decoder_reset(handle, para);
    if ((xEventGroupGetBits(c->event_group) & SEEK_HOLD_ARM) != 0) {
        ESP_GMF_ELEMENT_GET(handle)->ops.process = _hold_process;
    } else {
        ESP_GMF_ELEMENT_GET(handle)->ops.process = c->decoder_process;
    }
    return ret;
}

static esp_player_err_t _hold_aac_factory(void *user_ctx, uint32_t codec_cc,
                                          const esp_player_audio_stream_info_t *info,
                                          esp_gmf_element_handle_t *out_element)
{
    pt_ctx_t *c = (pt_ctx_t *)user_ctx;
    if (codec_cc != (uint32_t)ESP_FOURCC_AAC) {
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (_make_builtin_aac_element(info, out_element) != ESP_GMF_ERR_OK) {
        return ESP_PLAYER_ERR_FAIL;
    }
    c->decoder_process = ESP_GMF_ELEMENT_GET(*out_element)->ops.process;
    c->decoder_reset = ESP_GMF_ELEMENT_GET(*out_element)->ops.reset;
    ESP_GMF_ELEMENT_GET(*out_element)->ops.reset = _hold_reset;
    return ESP_PLAYER_ERR_OK;
}

static pt_ctx_t *_seek_hold_start(bool av, uint32_t timeout_ms, char *path)
{
    if (!pt_get_first_file(av ? TEST_FILE_AV_PATH : TEST_FILE_AUDIO_PATH, av ? ".mp4" : ".m4a",
                           path, TEST_PATH_MAX_LEN)) {
        TEST_IGNORE_MESSAGE(av ? "No .mp4 file found, skip" : "No .m4a file found, skip");
    }
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK,
                      pt_fixture_create_with_mask(0, av ? ESP_PLAYER_MASK_AV : ESP_PLAYER_MASK_AUDIO, 44100, 16, 2));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    esp_player_custom_elements_t hooks = {.adec_factory = _hold_aac_factory, .user_ctx = c};
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_custom_elements(c->player, &hooks));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_seek_timeout(c->player, timeout_ms));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, path));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    if (c->decoder_reset == NULL) {
        TEST_IGNORE_MESSAGE("First media file has no AAC audio, skip hold seek test");
    }
    pt_clear_bits(c, SEEK_HOLD_ARM | SEEK_HOLD_ENTERED | SEEK_HOLD_FAIL | SEEK_HOLD_RESTORED);
    xEventGroupSetBits(c->event_group, SEEK_HOLD_ARM);
    return c;
}

static void _seek_hold_enter(pt_ctx_t *c, uint64_t seek_ms)
{
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR | SEEK_HOLD_ENTERED);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, seek_ms));
    TEST_ASSERT_TRUE(pt_wait_bits(c, SEEK_HOLD_ENTERED, PT_TIMEOUT_SEEK_MS));
}

static void _seek_hold_expect_timeout(pt_ctx_t *c, esp_player_state_t expect_state)
{
    _seek_hold_enter(c, 200);
    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, 3000);
    TEST_ASSERT_NOT_EQUAL(0, bits & PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(0, bits & PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL_UINT32(1, c->error_count);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERROR_SOURCE_SEEK_TIMEOUT, c->last_error_source);
    esp_player_state_t st = ESP_PLAYER_STATE_ERROR;
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_get_state(c->player, &st));
    TEST_ASSERT_EQUAL(expect_state, st);
}

TEST_CASE("[custom]:test_custom_decoder_hooks_init_deinit", "[player][custom]")
{
    esp_player_custom_elements_t hooks = {
        .adec_factory = _accept_audio_factory,
        .vdec_factory = NULL,
        .user_ctx = &s_stats,
    };
    (void)_setup_custom_player(&hooks);
    TEST_ASSERT_EQUAL(0, s_stats.accept_calls);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[custom]:test_custom_decoder_hooks_copied", "[player][custom]")
{
    pt_ctx_t *c = _setup_custom_player(NULL);
    esp_player_custom_elements_t hooks = {
        .adec_factory = _accept_audio_factory,
        .vdec_factory = NULL,
        .user_ctx = &s_stats,
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_custom_elements(c->player, &hooks));
    /* Clobber caller's struct while still in scope: a borrowed pointer would see NULL factory. */
    memset(&hooks, 0, sizeof(hooks));

    EventBits_t bits = _run_fill_mode_aac(c, true);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(1, s_stats.accept_calls);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)ESP_FOURCC_AAC, s_stats.last_codec_cc);
    TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "Unexpected ERROR during hooks_copied playthrough");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_FINISHED, "Player did not reach FINISHED within timeout");
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[custom]:test_custom_decoder_accept_playthrough", "[player][custom]")
{
    esp_player_custom_elements_t hooks = {
        .adec_factory = _accept_audio_factory,
        .vdec_factory = NULL,
        .user_ctx = &s_stats,
    };
    pt_ctx_t *c = _setup_custom_player(&hooks);
    EventBits_t bits = _run_fill_mode_aac(c, true);

    TEST_ASSERT_GREATER_OR_EQUAL_INT(1, s_stats.accept_calls);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)ESP_FOURCC_AAC, s_stats.last_codec_cc);
    TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "Unexpected ERROR during accept playthrough");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_FINISHED, "Player did not reach FINISHED within timeout");
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[custom]:test_custom_decoder_decline_fallback", "[player][custom]")
{
    esp_player_custom_elements_t hooks = {
        .adec_factory = _decline_audio_factory,
        .vdec_factory = NULL,
        .user_ctx = &s_stats,
    };
    pt_ctx_t *c = _setup_custom_player(&hooks);
    EventBits_t bits = _run_fill_mode_aac(c, true);

    TEST_ASSERT_GREATER_OR_EQUAL_INT(1, s_stats.decline_calls);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)ESP_FOURCC_AAC, s_stats.last_codec_cc);
    TEST_ASSERT_EQUAL_MESSAGE(0, bits & PT_EVT_ERROR, "Unexpected ERROR during fallback playthrough");
    TEST_ASSERT_NOT_EQUAL_MESSAGE(0, bits & PT_EVT_FINISHED, "Player did not reach FINISHED within timeout");
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[custom]:test_custom_decoder_bad_tag_rejected", "[player][custom]")
{
    esp_player_custom_elements_t hooks = {
        .adec_factory = _bad_tag_factory,
        .vdec_factory = NULL,
        .user_ctx = &s_stats,
    };
    pt_ctx_t *c = _setup_custom_player(&hooks);
    EventBits_t bits = _run_fill_mode_aac(c, false);

    TEST_ASSERT_GREATER_OR_EQUAL_INT(1, s_stats.bad_tag_calls);
    TEST_ASSERT_EQUAL_HEX32((uint32_t)ESP_FOURCC_AAC, s_stats.last_codec_cc);
    TEST_ASSERT_TRUE_MESSAGE((bits & PT_EVT_ERROR) != 0,
                             "Player must report ERROR when the custom element has a bad tag");
    TEST_ASSERT_FALSE_MESSAGE((bits & PT_EVT_FINISHED) != 0,
                              "Player must not successfully finish with a bad-tag element");
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("[custom]:test_custom_decoder_av_partial_error_seek", "[player][custom]")
{
    char mp4[TEST_PATH_MAX_LEN] = {0};
    if (!pt_get_first_file(TEST_FILE_AV_PATH, ".mp4", mp4, sizeof(mp4))) {
        TEST_IGNORE_MESSAGE("No .mp4 file found, skip");
    }

    memset(&s_stats, 0, sizeof(s_stats));
    esp_player_custom_elements_t hooks = {
        .adec_factory = _bad_tag_factory,
        .vdec_factory = NULL,
        .user_ctx = &s_stats,
    };
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, pt_fixture_create_av(0));
    pt_ctx_t *c = pt_fixture_get_slot(0);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_custom_elements(c->player, &hooks));

    pt_clear_bits(c, PT_EVT_ALL);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, mp4));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_run(c->player));

    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_ERROR, PT_TIMEOUT_PLAY_MS),
                             "Expected partial ERROR from bad audio decoder");
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER, c->last_error_source);
    TEST_ASSERT_TRUE_MESSAGE(pt_wait_bits(c, PT_EVT_PLAYED, PT_TIMEOUT_PLAY_MS),
                             "Surviving video stream did not reach PLAYING");

    uint64_t dur = 0;
    if (esp_player_get_duration(c->player, &dur) == ESP_PLAYER_ERR_OK && dur >= 2000) {
        pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
        TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, dur / 2));
        EventBits_t seek_bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, PT_TIMEOUT_SEEK_MS);
        TEST_ASSERT_NOT_EQUAL_MESSAGE(0, seek_bits & PT_EVT_SEEK_DONE,
                                      "Surviving stream seek failed to emit SEEK_DONE");
        TEST_ASSERT_EQUAL_MESSAGE(0, seek_bits & PT_EVT_ERROR,
                                  "Surviving stream seek unexpectedly re-entered ERROR");
    }

    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("seek timeout - custom AAC hold: PLAYING/PAUSED keep state", "[player][custom]")
{
    char path[TEST_PATH_MAX_LEN] = {0};
    pt_ctx_t *c = _seek_hold_start(false, 1000, path);
    _seek_hold_expect_timeout(c, ESP_PLAYER_STATE_PLAYING);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);

    c = _seek_hold_start(false, 1000, path);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_pause(c->player));
    TEST_ASSERT_TRUE(pt_wait_bits(c, PT_EVT_PAUSED, PT_TIMEOUT_PLAY_MS));
    _seek_hold_expect_timeout(c, ESP_PLAYER_STATE_PAUSED);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("seek timeout - custom AAC AV MP4: later seek restores audio process", "[player][custom]")
{
    char path[TEST_PATH_MAX_LEN] = {0};
    pt_ctx_t *c = _seek_hold_start(true, 1000, path);
    _seek_hold_expect_timeout(c, ESP_PLAYER_STATE_PLAYING);
    xEventGroupClearBits(c->event_group, SEEK_HOLD_ARM);
    EventBits_t bits = pt_wait_bits_any(c, SEEK_HOLD_RESTORED | PT_EVT_ERROR, PT_TIMEOUT_SEEK_MS);
    TEST_ASSERT_NOT_EQUAL(0, bits & SEEK_HOLD_RESTORED);
    TEST_ASSERT_EQUAL(0, bits & PT_EVT_ERROR);
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, 400));
    bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, PT_TIMEOUT_SEEK_MS);
    TEST_ASSERT_NOT_EQUAL(0, bits & PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL(0, bits & PT_EVT_ERROR);
    TEST_ASSERT_EQUAL_UINT32(1, c->error_count);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("seek cancel - custom AAC hold then stop: no fake event", "[player][custom]")
{
    char path[TEST_PATH_MAX_LEN] = {0};
    pt_ctx_t *c = _seek_hold_start(false, 20000, path);
    pt_clear_bits(c, PT_EVT_STOPPED);
    _seek_hold_enter(c, 300);
    TickType_t t0 = xTaskGetTickCount();
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_stop(c->player));
    TEST_ASSERT_LESS_THAN_UINT32(PT_TIMEOUT_STOP_MS, (xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_STOPPED | PT_EVT_ERROR, PT_TIMEOUT_STOP_MS);
    TEST_ASSERT_NOT_EQUAL(0, bits & PT_EVT_STOPPED);
    TEST_ASSERT_EQUAL(0, bits & PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(0, xEventGroupGetBits(c->event_group) & PT_EVT_SEEK_DONE);
    pt_fixture_cleanup_slot(0);
}

TEST_CASE("seek fail - custom AAC job FAIL: one AUDIO_DECODER error then recover", "[player][custom]")
{
    char path[TEST_PATH_MAX_LEN] = {0};
    pt_ctx_t *c = _seek_hold_start(false, 5000, path);
    _seek_hold_enter(c, 250);
    xEventGroupSetBits(c->event_group, SEEK_HOLD_FAIL);
    EventBits_t bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, PT_TIMEOUT_SEEK_MS);
    TEST_ASSERT_NOT_EQUAL(0, bits & PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(0, bits & PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL_UINT32(1, c->error_count);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERROR_SOURCE_AUDIO_DECODER, c->last_error_source);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_custom_elements(c->player, NULL));
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_set_url(c->player, path));
    TEST_ASSERT_TRUE(pt_run_and_wait_played(c));
    pt_clear_bits(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR);
    TEST_ASSERT_EQUAL(ESP_PLAYER_ERR_OK, esp_player_seek(c->player, 200));
    bits = pt_wait_bits_any(c, PT_EVT_SEEK_DONE | PT_EVT_ERROR, PT_TIMEOUT_SEEK_MS);
    TEST_ASSERT_NOT_EQUAL(0, bits & PT_EVT_SEEK_DONE);
    TEST_ASSERT_EQUAL(0, bits & PT_EVT_ERROR);
    TEST_ASSERT_TRUE(pt_stop_and_wait(c));
    pt_fixture_cleanup_slot(0);
}
