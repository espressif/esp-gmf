/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <errno.h>

#include "sdkconfig.h"

#include "esp_check.h"
#include "esp_log.h"

#include "esp_ble_audio_common_api.h"
#include "esp_ble_audio_defs.h"
#if CONFIG_BT_TMAP
#include "esp_ble_audio_tmap_api.h"
#endif  /* CONFIG_BT_TMAP */

#include "bt_audio_le.h"
#include "bt_audio_le_tmap.h"

bool bt_audio_le_tmap_parse_service_data(const uint8_t *data, size_t data_len, uint16_t *roles)
{
    if (!data || !roles || data_len < ESP_BLE_AUDIO_UUID_SIZE_16 + sizeof(uint16_t)) {
        return false;
    }
    uint16_t uuid = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    if (uuid != ESP_BLE_AUDIO_UUID_TMAS_VAL) {
        return false;
    }
    *roles = (uint16_t)data[ESP_BLE_AUDIO_UUID_SIZE_16] | ((uint16_t)data[ESP_BLE_AUDIO_UUID_SIZE_16 + 1] << 8);
    return true;
}

#if CONFIG_BT_TMAP
static const char *TAG = "BT_AUDIO_TMAP";

static void bt_audio_le_tmap_discovery_complete(esp_ble_audio_tmap_role_t peer_role, esp_ble_conn_t *conn, int err)
{
    if (!conn) {
        return;
    }

    ESP_LOGI(TAG, "Discovery complete, err %d, conn_handle %u, peer_role 0x%X", err, conn->handle, peer_role);

    if (err) {
        bool unavailable = err == -ENOENT || err == -ENODATA;
        bt_audio_le_remote_capability_update_with_data(
            conn->handle, ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP, unavailable ? ESP_BT_AUDIO_LE_CAPABILITY_STATE_UNAVAILABLE : ESP_BT_AUDIO_LE_CAPABILITY_STATE_FAILED, unavailable ? 0 : err, NULL);
    } else {
        esp_bt_audio_le_remote_capability_data_t data = {
            .tmap.roles = peer_role,
        };
        bt_audio_le_remote_capability_update_with_data(conn->handle, ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP, ESP_BT_AUDIO_LE_CAPABILITY_STATE_AVAILABLE, 0, &data);
    }
    bt_audio_le_profile_discovery_complete(conn->handle, ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP, ESP_OK);
}

static esp_err_t bt_audio_le_tmap_discovery_start(uint16_t conn_handle, void *user_ctx)
{
    static const esp_ble_audio_tmap_cb_t tmap_cbs = {
        .discovery_complete = bt_audio_le_tmap_discovery_complete,
    };
    return esp_ble_audio_tmap_discover(conn_handle, &tmap_cbs);
}

esp_err_t bt_audio_le_tmap_add_adv_data(bt_audio_le_adv_builder_t builder, uint32_t roles)
{
    ESP_RETURN_ON_FALSE(builder && roles, ESP_ERR_INVALID_ARG, TAG, "Invalid TMAP advertising arguments");

    ESP_RETURN_ON_ERROR(bt_audio_le_adv_builder_add_service_uuid16(builder, ESP_BLE_AUDIO_UUID_TMAS_VAL), TAG, "Add TMAS UUID failed");
    uint8_t tmap_data[] = {
        (uint8_t)(ESP_BLE_AUDIO_UUID_TMAS_VAL & 0xFF),
        (uint8_t)((ESP_BLE_AUDIO_UUID_TMAS_VAL >> 8) & 0xFF),
        (uint8_t)(roles & 0xFF),
        (uint8_t)((roles >> 8) & 0xFF),
    };
    return bt_audio_le_adv_builder_add_service_data(builder, tmap_data, sizeof(tmap_data));
}

esp_err_t bt_audio_le_tmap_profile_init(uint32_t roles)
{
    ESP_RETURN_ON_FALSE(roles, ESP_ERR_INVALID_ARG, TAG, "TMAP roles are not configured");

    esp_err_t ret = esp_ble_audio_tmap_register(roles);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Register roles 0x%08lx failed: %s", roles, esp_err_to_name(ret));
        if ((roles & ESP_BLE_AUDIO_TMAP_ROLE_UMS) &&
#if defined(CONFIG_BT_TMAP_UMS_SUPPORTED)
            !CONFIG_BT_TMAP_UMS_SUPPORTED
#else
            1
#endif  /* defined(CONFIG_BT_TMAP_UMS_SUPPORTED) */
        ) {
            ESP_LOGE(TAG,
                     "TMAP UMS requires CAP Commander, VCP Controller, "
                     "MCS, and the required remote-control profiles");
        }
        return ret;
    }

    bt_audio_le_discovery_entry_t discovery = {
        .capabilities = ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP,
        .priority = BT_AUDIO_LE_DISCOVERY_PRIORITY_TMAP,
        .start = bt_audio_le_tmap_discovery_start,
    };
    return bt_audio_le_profile_discovery_register(&discovery);
}
#endif  /* CONFIG_BT_TMAP */
