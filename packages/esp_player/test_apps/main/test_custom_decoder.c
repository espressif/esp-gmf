/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <inttypes.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_audio_dec_default.h"
#include "esp_gmf_audio_dec.h"
#include "esp_gmf_obj.h"
#include "esp_log.h"
#include "unity.h"

#include "player_test_fixture.h"

#define PLAYBACK_WAIT_MS  5000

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
