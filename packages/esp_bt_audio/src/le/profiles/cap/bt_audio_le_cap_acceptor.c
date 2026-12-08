/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include "sdkconfig.h"

#include "esp_check.h"
#include "esp_log.h"

#include "esp_ble_audio_defs.h"
#include "bt_audio_le_cap_internal.h"
#if CONFIG_BT_PACS
#include "bt_audio_le_pacs.h"
#endif  /* CONFIG_BT_PACS */
#if CONFIG_BT_BAP_UNICAST_SERVER
#include "bt_audio_le_unicast_server.h"
#endif  /* CONFIG_BT_BAP_UNICAST_SERVER */
#if CONFIG_BT_BAP_BROADCAST_SINK
#include "bt_audio_le_broadcast_sink.h"
#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */
#if CONFIG_BT_BAP_SCAN_DELEGATOR
#include "bt_audio_le_scan_delegator.h"
#endif  /* CONFIG_BT_BAP_SCAN_DELEGATOR */
#if CONFIG_BT_VCP_VOL_REND
#include "bt_audio_le_vcp_rend.h"
#endif  /* CONFIG_BT_VCP_VOL_REND */
#if CONFIG_BT_CSIP_SET_MEMBER
#include "bt_audio_le_csip_set_member.h"
#endif  /* CONFIG_BT_CSIP_SET_MEMBER */

static const char *TAG = "BT_AUDIO_CAP_ACC";

static bool bt_audio_le_cap_acceptor_has(bt_audio_le_cap_handle_t handle, bt_audio_le_cap_module_t module)
{
    return bt_audio_le_cap_has_module(handle, module);
}

static void bt_audio_le_cap_acceptor_mark(bt_audio_le_cap_handle_t handle, bt_audio_le_cap_module_t module)
{
    handle->modules |= BT_AUDIO_LE_CAP_MODULE_BIT(module);
}

static esp_err_t bt_audio_le_cap_acceptor_add_adv(bt_audio_le_cap_handle_t handle, uint32_t features)
{
    if (!features) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(bt_audio_le_adv_builder_add_service_uuid16(handle->builder, ESP_BLE_AUDIO_UUID_CAS_VAL), TAG, "Add CAS UUID failed");

    if (features & (BT_AUDIO_LE_CAP_ACCEPTOR_SCAN_DELEGATOR |
                    BT_AUDIO_LE_CAP_ACCEPTOR_VCP_RENDERER |
                    BT_AUDIO_LE_CAP_ACCEPTOR_ANNOUNCEMENT)) {
        uint8_t cap_data[] = {
            (uint8_t)(ESP_BLE_AUDIO_UUID_CAS_VAL & 0xFF),
            (uint8_t)((ESP_BLE_AUDIO_UUID_CAS_VAL >> 8) & 0xFF),
            ESP_BLE_AUDIO_UNICAST_ANNOUNCEMENT_TARGETED,
        };
        ESP_RETURN_ON_ERROR(bt_audio_le_adv_builder_add_service_data(handle->builder, cap_data, sizeof(cap_data)), TAG, "Add CAP service data failed");
    }
    if (features & BT_AUDIO_LE_CAP_ACCEPTOR_PACS) {
        ESP_RETURN_ON_ERROR(bt_audio_le_adv_builder_add_service_uuid16(handle->builder, ESP_BLE_AUDIO_UUID_PACS_VAL), TAG, "Add PACS UUID failed");
    }
    return ESP_OK;
}

esp_err_t bt_audio_le_cap_acceptor_load(bt_audio_le_cap_handle_t handle, uint32_t features)
{
    if (!features) {
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "CAP Acceptor handle is NULL");
#if !CONFIG_BT_CAP_ACCEPTOR
    ESP_LOGE(TAG, "CAP Acceptor is disabled");
    return ESP_ERR_NOT_SUPPORTED;
#endif  /* !CONFIG_BT_CAP_ACCEPTOR */
    ESP_RETURN_ON_ERROR(bt_audio_le_cap_acceptor_add_adv(handle, features), TAG, "Prepare CAP Acceptor advertising failed");

    if (features & BT_AUDIO_LE_CAP_ACCEPTOR_PACS) {
#if CONFIG_BT_PACS
        ESP_RETURN_ON_ERROR(bt_audio_le_pacs_register(&handle->cfg->pacs), TAG, "Failed to register PACS");
        bt_audio_le_cap_acceptor_mark(handle, BT_AUDIO_LE_CAP_MODULE_PACS);
#else
        ESP_LOGE(TAG, "CAP Acceptor requires PACS");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_PACS */
    }
    if (features & BT_AUDIO_LE_CAP_ACCEPTOR_UNICAST_SERVER) {
#if CONFIG_BT_BAP_UNICAST_SERVER
        ESP_RETURN_ON_ERROR(bt_audio_le_unicast_server_init(handle->cfg, handle->builder), TAG, "Failed to init BAP Unicast Server");
        bt_audio_le_cap_acceptor_mark(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_SERVER);
#else
        ESP_LOGE(TAG, "CAP Acceptor requires BAP Unicast Server");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_UNICAST_SERVER */
    }
    if (features & BT_AUDIO_LE_CAP_ACCEPTOR_SCAN_DELEGATOR) {
#if CONFIG_BT_BAP_SCAN_DELEGATOR
        ESP_RETURN_ON_ERROR(bt_audio_le_scan_delegator_init(handle->builder), TAG, "Failed to init BAP Scan Delegator");
        bt_audio_le_cap_acceptor_mark(handle, BT_AUDIO_LE_CAP_MODULE_SCAN_DELEGATOR);
#else
        ESP_LOGE(TAG, "CAP Acceptor requires BAP Scan Delegator");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_SCAN_DELEGATOR */
    }
    if (features & BT_AUDIO_LE_CAP_ACCEPTOR_BROADCAST_SINK) {
#if CONFIG_BT_BAP_BROADCAST_SINK
        ESP_RETURN_ON_ERROR(bt_audio_le_broadcast_sink_init(handle->cfg->pacs.sink_locations), TAG, "Failed to init BAP Broadcast Sink");
        bt_audio_le_cap_acceptor_mark(handle, BT_AUDIO_LE_CAP_MODULE_BROADCAST_SINK);
#else
        ESP_LOGE(TAG, "CAP Acceptor requires BAP Broadcast Sink");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */
    }
    if (features & BT_AUDIO_LE_CAP_ACCEPTOR_VCP_RENDERER) {
#if CONFIG_BT_VCP_VOL_REND
        ESP_RETURN_ON_ERROR(bt_audio_le_vcp_rend_init(&handle->cfg->vcp_rend, handle->builder), TAG, "Failed to init VCP Volume Renderer");
        bt_audio_le_cap_acceptor_mark(handle, BT_AUDIO_LE_CAP_MODULE_VCP_RENDERER);
#else
        ESP_LOGE(TAG, "CAP Acceptor requires VCP Volume Renderer");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_VCP_VOL_REND */
    }
    if (features & BT_AUDIO_LE_CAP_ACCEPTOR_SET_MEMBER) {
#if CONFIG_BT_CSIP_SET_MEMBER
        uint8_t csis_rsi[ESP_BLE_AUDIO_CSIP_RSI_SIZE] = {0};
        handle->start_info->csis_insts[0].svc_inst = NULL;
        handle->start_info->csis_insts[0].included_by_cas = true;
        ESP_RETURN_ON_ERROR(
            bt_audio_le_csip_set_member_init(&handle->cfg->csip_set_member, &handle->start_info->csis_insts[0].svc_inst, csis_rsi, handle->start_info->csis_insts[0].included_by_cas, handle->builder),
            TAG,
            "Failed to init CAP Set Member");
        bt_audio_le_cap_acceptor_mark(handle, BT_AUDIO_LE_CAP_MODULE_CSIP_SET_MEMBER);
#else
        ESP_LOGE(TAG, "CAP Acceptor requires CSIP Set Member");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_CSIP_SET_MEMBER */
    }
    return ESP_OK;
}

void bt_audio_le_cap_acceptor_unload(bt_audio_le_cap_handle_t handle)
{
    if (!handle) {
        return;
    }
#if CONFIG_BT_CSIP_SET_MEMBER
    if (bt_audio_le_cap_acceptor_has(handle, BT_AUDIO_LE_CAP_MODULE_CSIP_SET_MEMBER)) {
        bt_audio_le_csip_set_member_deinit();
        handle->start_info->csis_insts[0].svc_inst = NULL;
    }
#endif  /* CONFIG_BT_CSIP_SET_MEMBER */
#if CONFIG_BT_VCP_VOL_REND
    if (bt_audio_le_cap_acceptor_has(handle, BT_AUDIO_LE_CAP_MODULE_VCP_RENDERER)) {
        bt_audio_le_vcp_rend_deinit();
    }
#endif  /* CONFIG_BT_VCP_VOL_REND */
#if CONFIG_BT_BAP_BROADCAST_SINK
    if (bt_audio_le_cap_acceptor_has(handle, BT_AUDIO_LE_CAP_MODULE_BROADCAST_SINK)) {
        bt_audio_le_broadcast_sink_unload();
    }
#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */
#if CONFIG_BT_BAP_SCAN_DELEGATOR
    if (bt_audio_le_cap_acceptor_has(handle, BT_AUDIO_LE_CAP_MODULE_SCAN_DELEGATOR)) {
        bt_audio_le_scan_delegator_deinit();
    }
#endif  /* CONFIG_BT_BAP_SCAN_DELEGATOR */
#if CONFIG_BT_BAP_UNICAST_SERVER
    if (bt_audio_le_cap_acceptor_has(handle, BT_AUDIO_LE_CAP_MODULE_UNICAST_SERVER)) {
        bt_audio_le_unicast_server_deinit();
    }
#endif  /* CONFIG_BT_BAP_UNICAST_SERVER */
#if CONFIG_BT_PACS
    if (bt_audio_le_cap_acceptor_has(handle, BT_AUDIO_LE_CAP_MODULE_PACS)) {
        bt_audio_le_pacs_unregister();
    }
#endif  /* CONFIG_BT_PACS */
}

esp_err_t bt_audio_le_cap_acceptor_broadcast_sync(bt_audio_le_cap_handle_t handle, const uint8_t *broadcast_name, const uint8_t *broadcast_code, uint32_t bit_field, uint32_t timeout_ms)
{
#if CONFIG_BT_BAP_BROADCAST_SINK
    ESP_RETURN_ON_FALSE(bt_audio_le_cap_acceptor_has(handle, BT_AUDIO_LE_CAP_MODULE_BROADCAST_SINK), ESP_ERR_INVALID_STATE, TAG, "Broadcast sink not initialized");
    return bt_audio_le_broadcast_sink_sync(broadcast_name, broadcast_code, bit_field, timeout_ms);
#else
    ESP_LOGE(TAG, "CAP Acceptor Broadcast Sink is disabled");
    return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */
}

esp_err_t bt_audio_le_cap_acceptor_broadcast_sync_terminate(bt_audio_le_cap_handle_t handle)
{
#if CONFIG_BT_BAP_BROADCAST_SINK
    ESP_RETURN_ON_FALSE(bt_audio_le_cap_acceptor_has(handle, BT_AUDIO_LE_CAP_MODULE_BROADCAST_SINK), ESP_ERR_INVALID_STATE, TAG, "Broadcast sink not initialized");
    return bt_audio_le_broadcast_sink_pa_sync_terminate();
#else
    ESP_LOGE(TAG, "CAP Acceptor Broadcast Sink is disabled");
    return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */
}
