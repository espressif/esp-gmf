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
#if CONFIG_BT_VCP_VOL_CTLR && CONFIG_BT_CAP_COMMANDER && CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
#include "bt_audio_le_vcp_ctlr.h"
#endif  /* CONFIG_BT_VCP_VOL_CTLR && CONFIG_BT_CAP_COMMANDER && CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */

static const char *TAG = "BT_AUDIO_CAP_CMD";

esp_err_t bt_audio_le_cap_commander_load(bt_audio_le_cap_handle_t handle, uint32_t features)
{
    if (!features) {
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "CAP Commander handle is NULL");

    if (features & BT_AUDIO_LE_CAP_COMMANDER_VCP_CONTROLLER) {
#if CONFIG_BT_VCP_VOL_CTLR && CONFIG_BT_CAP_COMMANDER && CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
        ESP_RETURN_ON_ERROR(bt_audio_le_vcp_ctlr_init(handle->cfg->max_unicast_members), TAG, "Failed to init VCP Volume Controller");
        handle->modules |= BT_AUDIO_LE_CAP_MODULE_BIT(BT_AUDIO_LE_CAP_MODULE_VCP_CONTROLLER);
#else
        ESP_LOGE(TAG, "CAP Commander requires VCP Volume Controller with BAP Unicast Client and CAP Initiator");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_VCP_VOL_CTLR && CONFIG_BT_CAP_COMMANDER && CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
    }
    return ESP_OK;
}

void bt_audio_le_cap_commander_unload(bt_audio_le_cap_handle_t handle)
{
    if (!handle) {
        return;
    }
#if CONFIG_BT_VCP_VOL_CTLR && CONFIG_BT_CAP_COMMANDER && CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    if (bt_audio_le_cap_has_module(handle, BT_AUDIO_LE_CAP_MODULE_VCP_CONTROLLER)) {
        bt_audio_le_vcp_ctlr_deinit();
    }
#endif  /* CONFIG_BT_VCP_VOL_CTLR && CONFIG_BT_CAP_COMMANDER && CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
}
