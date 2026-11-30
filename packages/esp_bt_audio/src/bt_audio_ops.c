/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_err.h"
#include "esp_log.h"

#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_tel.h"
#include "esp_bt_audio_pb.h"
#include "bt_audio_ops.h"
#if CONFIG_BT_CLASSIC_ENABLED
#include "bt_audio_a2dp.h"
#include "bt_audio_hfp.h"
#include "bt_audio_pbac.h"
#endif  /* CONFIG_BT_CLASSIC_ENABLED */

#define BT_AUDIO_RETURN_ON_NO_OP(ops, op) do { \
    if (!bt_ops || !bt_ops->ops.op) {          \
        ESP_LOGE(TAG, "Operation failed: " #ops "." #op " is not registered"); \
        return ESP_ERR_INVALID_STATE;          \
    }                                          \
} while (0)

static const char *TAG = "BT_AUD_OPS";

typedef struct {
    esp_bt_audio_playback_ops_t  playback_ops;
    esp_bt_audio_vol_ops_t       vol_ops;
    esp_bt_audio_call_ops_t      call_ops;
} gmf_bt_ops_t;

static gmf_bt_ops_t *bt_ops;

esp_err_t bt_audio_ops_init(void)
{
    if (bt_ops) {
        ESP_LOGE(TAG, "Init failed: operations already initialized");
        return ESP_ERR_INVALID_STATE;
    }
    bt_ops = heap_caps_calloc_prefer(1, sizeof(gmf_bt_ops_t), 2,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                     MALLOC_CAP_DEFAULT);
    if (!bt_ops) {
        ESP_LOGE(TAG, "Init failed: no memory for operations");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void bt_audio_ops_deinit(void)
{
    if (bt_ops) {
        free(bt_ops);
        bt_ops = NULL;
    }
}

esp_err_t bt_audio_ops_get_playback(esp_bt_audio_playback_ops_t *playback_ops)
{
    if (!bt_ops) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!playback_ops) {
        return ESP_ERR_INVALID_ARG;
    }
    *playback_ops = bt_ops->playback_ops;
    return ESP_OK;
}

esp_err_t bt_audio_ops_set_playback(esp_bt_audio_playback_ops_t *playback_ops)
{
    if (!bt_ops) {
        return ESP_ERR_INVALID_STATE;
    }
    if (playback_ops) {
        memcpy(&bt_ops->playback_ops, playback_ops, sizeof(esp_bt_audio_playback_ops_t));
    } else {
        bt_ops->playback_ops = (esp_bt_audio_playback_ops_t) {0};
    }
    return ESP_OK;
}

esp_err_t bt_audio_ops_get_vol(esp_bt_audio_vol_ops_t *vol_ops)
{
    if (!bt_ops) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!vol_ops) {
        return ESP_ERR_INVALID_ARG;
    }
    *vol_ops = bt_ops->vol_ops;
    return ESP_OK;
}

esp_err_t bt_audio_ops_set_vol(esp_bt_audio_vol_ops_t *vol_ops)
{
    if (!bt_ops) {
        return ESP_ERR_INVALID_STATE;
    }
    if (vol_ops) {
        memcpy(&bt_ops->vol_ops, vol_ops, sizeof(esp_bt_audio_vol_ops_t));
    } else {
        bt_ops->vol_ops = (esp_bt_audio_vol_ops_t) {0};
    }
    return ESP_OK;
}

esp_err_t bt_audio_ops_get_call(esp_bt_audio_call_ops_t *call_ops)
{
    if (!bt_ops) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!call_ops) {
        return ESP_ERR_INVALID_ARG;
    }
    *call_ops = bt_ops->call_ops;
    return ESP_OK;
}

esp_err_t bt_audio_ops_set_call(esp_bt_audio_call_ops_t *call_ops)
{
    if (!bt_ops) {
        return ESP_ERR_INVALID_STATE;
    }
    if (call_ops) {
        memcpy(&bt_ops->call_ops, call_ops, sizeof(esp_bt_audio_call_ops_t));
    } else {
        bt_ops->call_ops = (esp_bt_audio_call_ops_t) {0};
    }
    return ESP_OK;
}

esp_err_t esp_bt_audio_playback_play(void)
{
    BT_AUDIO_RETURN_ON_NO_OP(playback_ops, play);
    return bt_ops->playback_ops.play();
}

esp_err_t esp_bt_audio_playback_pause(void)
{
    BT_AUDIO_RETURN_ON_NO_OP(playback_ops, pause);
    return bt_ops->playback_ops.pause();
}

esp_err_t esp_bt_audio_playback_stop(void)
{
    BT_AUDIO_RETURN_ON_NO_OP(playback_ops, stop);
    return bt_ops->playback_ops.stop();
}

esp_err_t esp_bt_audio_playback_next(void)
{
    BT_AUDIO_RETURN_ON_NO_OP(playback_ops, next);
    return bt_ops->playback_ops.next();
}

esp_err_t esp_bt_audio_playback_prev(void)
{
    BT_AUDIO_RETURN_ON_NO_OP(playback_ops, prev);
    return bt_ops->playback_ops.prev();
}

esp_err_t esp_bt_audio_playback_request_metadata(uint32_t mask)
{
    BT_AUDIO_RETURN_ON_NO_OP(playback_ops, request_metadata);
    return bt_ops->playback_ops.request_metadata(mask);
}

esp_err_t esp_bt_audio_playback_reg_notifications(uint32_t mask)
{
    BT_AUDIO_RETURN_ON_NO_OP(playback_ops, reg_notifications);
    return bt_ops->playback_ops.reg_notifications(mask);
}

esp_err_t esp_bt_audio_media_start(uint32_t role, void *config)
{
    if (role != ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC) {
        return ESP_ERR_INVALID_STATE;
    }
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE
    return bt_audio_a2dp_src_media_start(config);
#else
    ESP_LOGE(TAG, "Media start failed: A2DP source is not enabled");
    return ESP_ERR_INVALID_STATE;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE */
}

esp_err_t esp_bt_audio_media_stop(uint32_t role)
{
    if (role != ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC) {
        return ESP_ERR_INVALID_STATE;
    }
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE
    return bt_audio_a2dp_src_media_stop();
#else
    ESP_LOGE(TAG, "Media stop failed: A2DP source is not enabled");
    return ESP_ERR_INVALID_STATE;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE */
}

esp_err_t esp_bt_audio_vol_notify(uint32_t vol)
{
    BT_AUDIO_RETURN_ON_NO_OP(vol_ops, notify);
    return bt_ops->vol_ops.notify(vol);
}

esp_err_t esp_bt_audio_vol_set_absolute(uint32_t vol)
{
    BT_AUDIO_RETURN_ON_NO_OP(vol_ops, set_absolute);
    return bt_ops->vol_ops.set_absolute(vol);
}

esp_err_t esp_bt_audio_vol_set_relative(bool up_down)
{
    BT_AUDIO_RETURN_ON_NO_OP(vol_ops, set_relative);
    return bt_ops->vol_ops.set_relative(up_down);
}

esp_err_t esp_bt_audio_pb_fetch(esp_bt_audio_pb_fetch_target_t target, uint16_t start_idx, uint16_t count)
{
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_PBAC_ENABLED
    return bt_audio_pbac_fetch((uint8_t)target, start_idx, count);
#else
    ESP_LOGE(TAG, "Phonebook fetch failed: PBAC is not enabled");
    return ESP_ERR_INVALID_STATE;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_PBAC_ENABLED */
}

esp_err_t esp_bt_audio_classic_connect(uint32_t role, uint8_t *bt_dev_addr)
{
    if (!bt_ops) {
        return ESP_ERR_INVALID_STATE;
    }
    switch (role) {
        case ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE
            return bt_audio_a2dp_src_connect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE */
        case ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE
            return bt_audio_a2dp_sink_connect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE */
        case ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_HFP_CLIENT_ENABLE
            return bt_audio_hfp_hf_connect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_HFP_CLIENT_ENABLE */
        case ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_HFP_AG_ENABLE
            return bt_audio_hfp_ag_connect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_HFP_AG_ENABLE */
        case ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_PBAC_ENABLED
            return bt_audio_pbac_connect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_PBAC_ENABLED */
        default:
            ESP_LOGE(TAG, "Classic connect failed: invalid role %u", (unsigned)role);
            return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGE(TAG, "Classic connect failed: role %u is not enabled", (unsigned)role);
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_bt_audio_classic_disconnect(uint32_t role, uint8_t *bt_dev_addr)
{
    if (!bt_ops) {
        return ESP_ERR_INVALID_STATE;
    }
    switch (role) {
        case ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE
            return bt_audio_a2dp_src_disconnect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE */
        case ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE
            return bt_audio_a2dp_sink_disconnect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_A2DP_ENABLE */
        case ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_HFP_CLIENT_ENABLE
            return bt_audio_hfp_hf_disconnect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_HFP_CLIENT_ENABLE */
        case ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_HFP_AG_ENABLE
            return bt_audio_hfp_ag_disconnect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_HFP_AG_ENABLE */
        case ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE:
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_PBAC_ENABLED
            return bt_audio_pbac_disconnect(bt_dev_addr);
#else
            break;
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_BT_PBAC_ENABLED */
        default:
            ESP_LOGE(TAG, "Classic disconnect failed: invalid role %u", (unsigned)role);
            return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGE(TAG, "Classic disconnect failed: role %u is not enabled", (unsigned)role);
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_bt_audio_call_answer(uint8_t idx)
{
    BT_AUDIO_RETURN_ON_NO_OP(call_ops, answer_call);
    return bt_ops->call_ops.answer_call(idx);
}

esp_err_t esp_bt_audio_call_reject(uint8_t idx)
{
    BT_AUDIO_RETURN_ON_NO_OP(call_ops, reject_call);
    return bt_ops->call_ops.reject_call(idx);
}

esp_err_t esp_bt_audio_call_dial(const char *number)
{
    BT_AUDIO_RETURN_ON_NO_OP(call_ops, dial);
    return bt_ops->call_ops.dial(number);
}
