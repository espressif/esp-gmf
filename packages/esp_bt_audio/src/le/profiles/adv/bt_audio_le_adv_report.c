/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>

#include "esp_log.h"
#include "esp_ble_audio_bap_api.h"
#include "esp_ble_audio_defs.h"

#include "bt_audio_le_adv_report.h"
#include "bt_audio_le_tmap.h"

static const char *TAG = "BT_AUD_LE_ADV";

static inline uint16_t bt_audio_le_get_u16(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static inline uint32_t bt_audio_le_get_u24(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16);
}

void bt_audio_le_adv_data_parse(const uint8_t *ad, size_t ad_len, bool (*callback)(uint8_t type, const uint8_t *data, uint8_t data_len, void *user_ctx), void *user_ctx)
{
    if (!ad || !callback) {
        return;
    }

    size_t offset = 0;
    while (offset < ad_len) {
        uint8_t len = ad[offset];
        if (len == 0) {
            return;
        }
        if (len >= ad_len - offset) {
            ESP_LOGW(TAG, "Parse advertising data: malformed field");
            return;
        }
        if (!callback(ad[offset + 1], ad + offset + 2, len - 1, user_ctx)) {
            return;
        }
        offset += len + 1;
    }
}

static bool bt_audio_le_adv_report_field(uint8_t type, const uint8_t *data, uint8_t data_len, void *user_ctx)
{
    esp_bt_audio_le_adv_report_t *report = user_ctx;

    switch (type) {
        case BT_AUDIO_AD_TYPE_INCOMP_NAME:
        case BT_AUDIO_AD_TYPE_COMP_NAME:
            memcpy(report->name, data, MIN(data_len, sizeof(report->name) - 1));
            break;
        case BT_AUDIO_AD_TYPE_BROADCAST_NAME: {
            size_t name_capacity = sizeof(report->broadcast_name) - 1;
            memcpy(report->broadcast_name, data, MIN((size_t)data_len, name_capacity));
            break;
        }
        case BT_AUDIO_AD_TYPE_SVC_DATA_UUID16:
            if (data_len >= ESP_BLE_AUDIO_UUID_SIZE_16 + ESP_BLE_AUDIO_BROADCAST_ID_SIZE && bt_audio_le_get_u16(data) == ESP_BLE_AUDIO_UUID_BROADCAST_AUDIO_VAL) {
                report->broadcast_id = bt_audio_le_get_u24(data + ESP_BLE_AUDIO_UUID_SIZE_16);
            } else if (data_len >= ESP_BLE_AUDIO_UUID_SIZE_16 && bt_audio_le_get_u16(data) == ESP_BLE_AUDIO_UUID_BASS_VAL) {
                report->bass_included = true;
            } else {
                bt_audio_le_tmap_parse_service_data(data, data_len, &report->tmap_role);
            }
            break;
        case BT_AUDIO_AD_TYPE_INCOMP_UUIDS16:
        case BT_AUDIO_AD_TYPE_COMP_UUIDS16:
            for (uint8_t i = 0; i + ESP_BLE_AUDIO_UUID_SIZE_16 <= data_len; i += ESP_BLE_AUDIO_UUID_SIZE_16) {
                uint16_t uuid = bt_audio_le_get_u16(data + i);
                if (uuid == ESP_BLE_AUDIO_UUID_BASS_VAL) {
                    report->bass_included = true;
                } else if (uuid == ESP_BLE_AUDIO_UUID_PACS_VAL) {
                    report->pacs_included = true;
                }
            }
            break;
        default:
            break;
    }
    return true;
}

void bt_audio_le_adv_report_fill(esp_bt_audio_le_adv_report_t *report, const uint8_t addr[6], uint8_t addr_type, uint8_t sid, int32_t rssi, bool connectable, const uint8_t *ad, size_t ad_len)
{
    if (!report || !addr) {
        return;
    }
    memset(report, 0, sizeof(*report));
    memcpy(report->addr, addr, sizeof(report->addr));
    report->addr_type = addr_type;
    report->sid = sid;
    report->rssi = rssi;
    report->connectable = connectable;
    report->broadcast_id = ESP_BLE_AUDIO_BAP_INVALID_BROADCAST_ID;
    bt_audio_le_adv_data_parse(ad, ad_len, bt_audio_le_adv_report_field, report);
}

esp_err_t esp_bt_audio_le_adv_report_is_audio(const esp_bt_audio_le_adv_report_t *report, bool *is_audio)
{
    if (!report || !is_audio) {
        ESP_LOGE(TAG, "Check LE Audio advertising report failed: argument is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    *is_audio = report->pacs_included || report->bass_included || report->tmap_role != 0 || report->broadcast_name[0] != '\0' || report->broadcast_id != ESP_BLE_AUDIO_BAP_INVALID_BROADCAST_ID;
    return ESP_OK;
}

esp_err_t esp_bt_audio_le_adv_report_parse(const esp_bt_hub_le_adv_report_t *report, esp_bt_audio_le_adv_report_t *out)
{
    if (!report || !out) {
        ESP_LOGE(TAG, "Parse LE Audio advertising report failed: argument is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    bt_audio_le_adv_report_fill(out, report->addr, report->addr_type, report->sid, report->rssi, report->connectable, report->data, report->data_len);
    return ESP_OK;
}
