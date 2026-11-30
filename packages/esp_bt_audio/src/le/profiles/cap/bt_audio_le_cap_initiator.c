/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include "sdkconfig.h"

#include "esp_check.h"
#include "esp_log.h"

#include "bt_audio_le_cap_internal.h"
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
#include "bt_audio_le_csip_scan.h"
#include "bt_audio_le_unicast_client.h"
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
#if CONFIG_BT_BAP_BROADCAST_SOURCE
#include "bt_audio_le_broadcast_source.h"
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */

static const char *TAG = "BT_AUDIO_CAP_INIT";

static void bt_audio_le_cap_initiator_mark(bt_audio_le_cap_handle_t handle, bt_audio_le_cap_module_t module)
{
    handle->modules |= BT_AUDIO_LE_CAP_MODULE_BIT(module);
}

esp_err_t bt_audio_le_cap_initiator_load(bt_audio_le_cap_handle_t handle, uint32_t features)
{
    if (!features) {
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "CAP Initiator handle is NULL");

    if (features & BT_AUDIO_LE_CAP_INITIATOR_UNICAST_CLIENT) {
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
        const bt_audio_le_cap_initiator_ops_t *ops = &handle->initiator_ops;
        ESP_RETURN_ON_FALSE(ops->scan_start && ops->scan_stop && ops->scan_is_running && ops->can_search && ops->peer_exists && ops->peer_gatt_ready && ops->connect && ops->connect_cancel,
                            ESP_ERR_INVALID_ARG, TAG, "CAP Initiator coordinator operations are incomplete");
        ESP_RETURN_ON_ERROR(bt_audio_le_unicast_client_init(handle->cfg), TAG, "Failed to init BAP Unicast Client");
        bt_audio_le_cap_initiator_mark(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_CLIENT);
        bt_audio_le_csip_scan_ops_t csip_scan_ops = {
            .scan_start = ops->scan_start,
            .scan_stop = ops->scan_stop,
            .scan_is_running = ops->scan_is_running,
            .can_search = ops->can_search,
            .peer_exists = ops->peer_exists,
            .connect = ops->connect,
            .connect_cancel = ops->connect_cancel,
        };
        ESP_RETURN_ON_ERROR(bt_audio_le_csip_scan_init(&csip_scan_ops), TAG, "Failed to init coordinated-set scan");
#else
        ESP_LOGE(TAG, "CAP Initiator requires BAP Unicast Client");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
    }
    if (features & BT_AUDIO_LE_CAP_INITIATOR_BROADCAST_SOURCE) {
#if CONFIG_BT_BAP_BROADCAST_SOURCE
        ESP_RETURN_ON_ERROR(bt_audio_le_broadcast_source_init(handle->cfg, handle->builder), TAG, "Failed to init BAP Broadcast Source");
        bt_audio_le_cap_initiator_mark(handle, BT_AUDIO_LE_CAP_MODULE_BROADCAST_SOURCE);
#else
        ESP_LOGE(TAG, "CAP Initiator requires BAP Broadcast Source");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */
    }
    return ESP_OK;
}

esp_err_t bt_audio_le_cap_initiator_unload(bt_audio_le_cap_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
#if CONFIG_BT_BAP_BROADCAST_SOURCE
    if (bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_BROADCAST_SOURCE)) {
        bt_audio_le_broadcast_source_deinit();
    }
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    if (bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_CLIENT)) {
        esp_err_t ret = bt_audio_le_csip_scan_unload();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to deinit coordinated-set scan: %s", esp_err_to_name(ret));
            return ret;
        }
        ret = bt_audio_le_unicast_client_deinit();
        if (ret != ESP_OK) {
            return ret;
        }
    }
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
    return ESP_OK;
}

esp_err_t bt_audio_le_cap_initiator_prepare_unload(bt_audio_le_cap_handle_t handle)
{
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    if (bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_CLIENT)) {
        return bt_audio_le_csip_scan_unload();
    }
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
    return ESP_OK;
}

esp_err_t bt_audio_le_cap_initiator_unicast_start(bt_audio_le_cap_handle_t handle, uint16_t fallback_conn_handle)
{
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    ESP_RETURN_ON_FALSE(bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_CLIENT), ESP_ERR_INVALID_STATE, TAG, "Unicast client not initialized");

    uint16_t conn_handle = fallback_conn_handle;
    uint16_t ready_handle = 0;
    esp_err_t ready_err = bt_audio_le_unicast_client_ready_conn(&ready_handle);
    if (ready_err == ESP_OK) {
        conn_handle = ready_handle;
        ESP_LOGI(TAG, "Unicast start uses ASE-ready handle %u", conn_handle);
    } else if (ready_err != ESP_ERR_NOT_FOUND) {
        return ready_err;
    }

    ESP_RETURN_ON_FALSE(handle->initiator_ops.peer_exists && handle->initiator_ops.peer_gatt_ready && handle->initiator_ops.peer_gatt_ready(conn_handle), ESP_ERR_INVALID_STATE, TAG,
                        "No GATT-ready LE ACL connection");
    return bt_audio_le_unicast_client_start(conn_handle);
#else
    ESP_LOGE(TAG, "CAP Initiator Unicast Client is disabled");
    return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
}

esp_err_t bt_audio_le_cap_initiator_unicast_stop(bt_audio_le_cap_handle_t handle)
{
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    ESP_RETURN_ON_FALSE(bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_CLIENT), ESP_ERR_INVALID_STATE, TAG, "Unicast client not initialized");
    esp_err_t ret = bt_audio_le_unicast_client_stop();
    bt_audio_le_csip_scan_search_stop();
    return ret;
#else
    ESP_LOGE(TAG, "CAP Initiator Unicast Client is disabled");
    return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
}

void bt_audio_le_cap_initiator_on_scan_stopped(bt_audio_le_cap_handle_t handle)
{
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    if (bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_CLIENT)) {
        bt_audio_le_csip_scan_resume();
    }
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
}

void bt_audio_le_cap_initiator_on_connect_cancel(bt_audio_le_cap_handle_t handle)
{
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    if (bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_CLIENT)) {
        bt_audio_le_csip_scan_cancel_connect();
    }
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
}

esp_err_t bt_audio_le_cap_initiator_broadcast_source_start(bt_audio_le_cap_handle_t handle, esp_bt_hub_le_ext_adv_handle_t adv)
{
#if CONFIG_BT_BAP_BROADCAST_SOURCE
    ESP_RETURN_ON_FALSE(bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_BROADCAST_SOURCE), ESP_ERR_INVALID_STATE, TAG, "Broadcast source not initialized");
    return bt_audio_le_broadcast_source_start(adv);
#else
    ESP_LOGE(TAG, "CAP Initiator Broadcast Source is disabled");
    return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */
}

esp_err_t bt_audio_le_cap_initiator_broadcast_source_stop(bt_audio_le_cap_handle_t handle)
{
#if CONFIG_BT_BAP_BROADCAST_SOURCE
    ESP_RETURN_ON_FALSE(bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_BROADCAST_SOURCE), ESP_ERR_INVALID_STATE, TAG, "Broadcast source not initialized");
    return bt_audio_le_broadcast_source_stop();
#else
    ESP_LOGE(TAG, "CAP Initiator Broadcast Source is disabled");
    return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */
}
