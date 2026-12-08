/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdio.h>
#include <string.h>

#include "esp_log.h"

#include "esp_ble_audio_aics_api.h"
#include "esp_ble_audio_defs.h"
#include "esp_ble_audio_micp_api.h"
#include "esp_bt_audio_mic.h"

#include "bt_audio_event_notify.h"
#include "bt_audio_le_micp.h"

static const char *TAG = "BT_AUD_LE_MICP";

static bool s_mic_ready;
static bool s_mute_valid;
static esp_bt_audio_mic_mute_state_t s_mute;

static void bt_audio_le_micp_mute_cb(uint8_t mute_value)
{
    if (mute_value > ESP_BT_AUDIO_MIC_DISABLED) {
        ESP_LOGW(TAG, "Ignore unknown MICP mute value %u", mute_value);
        return;
    }

    s_mute = (esp_bt_audio_mic_mute_state_t)mute_value;
    s_mute_valid = true;
    ESP_LOGI(TAG, "MICP mute value: %u", mute_value);

    esp_bt_audio_event_mic_mute_t event = {
        .mute = s_mute,
    };
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_MIC_MUTE, &event);
}

esp_err_t esp_bt_audio_mic_set_mute(bool mute)
{
    if (!s_mic_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = mute ? esp_ble_audio_micp_mic_dev_mute() : esp_ble_audio_micp_mic_dev_unmute();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Set microphone mute failed: mute %d, err %s", mute, esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t esp_bt_audio_mic_get_mute(esp_bt_audio_mic_mute_state_t *mute)
{
    if (!mute) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_mic_ready || !s_mute_valid) {
        return ESP_ERR_INVALID_STATE;
    }
    *mute = s_mute;
    return ESP_OK;
}

esp_err_t bt_audio_le_micp_init(bt_audio_le_adv_builder_t adv_builder)
{
    static const esp_ble_audio_micp_mic_dev_cb_t micp_cbs = {
        .mute = bt_audio_le_micp_mute_cb,
    };
    static esp_ble_audio_aics_register_param_t aics_param[CONFIG_BT_MICP_MIC_DEV_AICS_INSTANCE_COUNT];
    static char aics_desc[CONFIG_BT_MICP_MIC_DEV_AICS_INSTANCE_COUNT][32];
    esp_ble_audio_micp_mic_dev_register_param_t micp_param = {0};

    memset(aics_param, 0, sizeof(aics_param));
    micp_param.aics_param = aics_param;
    micp_param.cb = (esp_ble_audio_micp_mic_dev_cb_t *)&micp_cbs;
    for (size_t i = 0; i < CONFIG_BT_MICP_MIC_DEV_AICS_INSTANCE_COUNT; i++) {
        aics_param[i].gain_mode = ESP_BLE_AUDIO_AICS_MODE_MANUAL;
        aics_param[i].units = 1;
        aics_param[i].min_gain = -100;
        aics_param[i].max_gain = 100;
        aics_param[i].type = ESP_BLE_AUDIO_AICS_INPUT_TYPE_UNSPECIFIED;
        aics_param[i].status = true;
        aics_param[i].desc_writable = true;
        snprintf(aics_desc[i], sizeof(aics_desc[i]), "Input %u", (unsigned)(i + 1));
        aics_param[i].description = aics_desc[i];
    }

    if (adv_builder) {
        esp_err_t ret = bt_audio_le_adv_builder_add_service_uuid16(adv_builder, ESP_BLE_AUDIO_UUID_MICS_VAL);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Init MICP failed: add MICS UUID error %s", esp_err_to_name(ret));
            return ret;
        }
    }
    esp_err_t ret = esp_ble_audio_micp_mic_dev_register(&micp_param);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Init MICP failed: register microphone device error %s", esp_err_to_name(ret));
        return ret;
    }

    s_mic_ready = true;
    s_mute_valid = false;
    ret = esp_ble_audio_micp_mic_dev_mute_get();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Read initial microphone mute failed: %s", esp_err_to_name(ret));
    }
    return ESP_OK;
}

void bt_audio_le_micp_deinit(void)
{
    s_mic_ready = false;
    s_mute_valid = false;
    ESP_LOGD(TAG, "MICP microphone device deinit");
}
