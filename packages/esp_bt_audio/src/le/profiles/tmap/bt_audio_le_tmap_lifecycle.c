/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include "sdkconfig.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "esp_ble_audio_tmap_api.h"

#include "bt_audio_le_tmap.h"
#include "bt_audio_le.h"
#include "bt_audio_le_event_dispatcher.h"
#if CONFIG_BT_MCC
#include "bt_audio_le_mcc.h"
#endif  /* CONFIG_BT_MCC */
#if CONFIG_BT_MICP_MIC_DEV
#include "bt_audio_le_micp.h"
#endif  /* CONFIG_BT_MICP_MIC_DEV */
#if CONFIG_BT_TBS_CLIENT
#include "bt_audio_le_ccp.h"
#endif  /* CONFIG_BT_TBS_CLIENT */

#define BT_AUDIO_LE_TMAP_KNOWN_ROLES  \
    (ESP_BLE_AUDIO_TMAP_ROLE_CG | ESP_BLE_AUDIO_TMAP_ROLE_CT | ESP_BLE_AUDIO_TMAP_ROLE_UMS | ESP_BLE_AUDIO_TMAP_ROLE_UMR | ESP_BLE_AUDIO_TMAP_ROLE_BMS | ESP_BLE_AUDIO_TMAP_ROLE_BMR)

#define BT_AUDIO_LE_TMAP_EXTRA_MCC   (1U << 0)
#define BT_AUDIO_LE_TMAP_EXTRA_MICP  (1U << 1)
#define BT_AUDIO_LE_TMAP_EXTRA_CCP   (1U << 2)

/**
 * @brief  TMAP-owned profile lifecycle state
 */
struct bt_audio_le_tmap {
    bt_audio_le_cap_handle_t  cap;     /*!< Owned CAP role lifecycle */
    uint32_t                  roles;   /*!< Configured ESP_BLE_AUDIO_TMAP_ROLE_* bits */
    uint32_t                  extras;  /*!< Initialized BT_AUDIO_LE_TMAP_EXTRA_* bits */
};

static const char *TAG = "BT_AUDIO_TMAP";

static void bt_audio_le_tmap_gap_hook(
    const esp_ble_audio_gap_app_event_t *event, void *user_ctx)
{
    if (event->type == ESP_BLE_AUDIO_GAP_EVENT_ACL_DISCONNECT) {
        bt_audio_le_tmap_on_disconnect(
            user_ctx, event->acl_disconnect.conn_handle);
    }
}

static esp_err_t bt_audio_le_tmap_validate(const esp_bt_audio_le_cfg_t *cfg)
{
    uint32_t roles = cfg->roles;

    ESP_RETURN_ON_FALSE(roles && (roles & ~BT_AUDIO_LE_TMAP_KNOWN_ROLES) == 0, ESP_ERR_INVALID_ARG, TAG, "Invalid TMAP role mask");
    ESP_RETURN_ON_FALSE(!(roles & ESP_BLE_AUDIO_TMAP_ROLE_UMR) || (roles & ESP_BLE_AUDIO_TMAP_ROLE_BMR), ESP_ERR_INVALID_ARG, TAG, "TMAP UMR also requires BMR");
    ESP_RETURN_ON_FALSE(!(roles & ESP_BLE_AUDIO_TMAP_ROLE_CG), ESP_ERR_NOT_SUPPORTED, TAG,
                        "TMAP CG requires a TBS (Call Control) Server, which is not implemented");

    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_CT) {
        ESP_RETURN_ON_FALSE(cfg->snk_cnt || cfg->src_cnt, ESP_ERR_INVALID_ARG, TAG, "TMAP CT requires an Audio Sink or Audio Source");
        ESP_RETURN_ON_FALSE(!cfg->snk_cnt || cfg->pacs.sink_enabled, ESP_ERR_INVALID_ARG, TAG, "TMAP CT Audio Sink requires a Sink PAC");
        ESP_RETURN_ON_FALSE(!cfg->src_cnt || cfg->pacs.source_enabled, ESP_ERR_INVALID_ARG, TAG, "TMAP CT Audio Source requires a Source PAC");
    }
    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_UMR) {
        ESP_RETURN_ON_FALSE(cfg->snk_cnt && cfg->pacs.sink_enabled, ESP_ERR_INVALID_ARG, TAG, "TMAP UMR requires an Audio Sink and Sink PAC");
    }
    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_BMR) {
        ESP_RETURN_ON_FALSE(cfg->pacs.sink_enabled, ESP_ERR_INVALID_ARG, TAG, "TMAP BMR requires a Sink PAC");
    }
    return ESP_OK;
}

static bt_audio_le_cap_requirements_t bt_audio_le_tmap_cap_requirements(const esp_bt_audio_le_cfg_t *cfg)
{
    bt_audio_le_cap_requirements_t requirements = {0};
    uint32_t roles = cfg->roles;
    bool acceptor = (roles & (ESP_BLE_AUDIO_TMAP_ROLE_CT | ESP_BLE_AUDIO_TMAP_ROLE_UMR | ESP_BLE_AUDIO_TMAP_ROLE_BMR)) != 0;

    if (acceptor) {
        requirements.acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_PACS;
    }
    if (roles & (ESP_BLE_AUDIO_TMAP_ROLE_CT | ESP_BLE_AUDIO_TMAP_ROLE_UMR)) {
        requirements.acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_UNICAST_SERVER;
    }
    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_UMS) {
        requirements.initiator |= BT_AUDIO_LE_CAP_INITIATOR_UNICAST_CLIENT;
        requirements.commander |= BT_AUDIO_LE_CAP_COMMANDER_VCP_CONTROLLER;
    }
    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_BMR) {
        requirements.acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_BROADCAST_SINK | BT_AUDIO_LE_CAP_ACCEPTOR_SCAN_DELEGATOR;
    }
    if ((roles & (ESP_BLE_AUDIO_TMAP_ROLE_UMR | ESP_BLE_AUDIO_TMAP_ROLE_BMR)) || ((roles & ESP_BLE_AUDIO_TMAP_ROLE_CT) && cfg->snk_cnt)) {
        requirements.acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_VCP_RENDERER;
    }
    if (acceptor && cfg->csip_set_member.coordinate_set_size > 1) {
        requirements.acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_SET_MEMBER;
    }
    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_BMS) {
        requirements.initiator |= BT_AUDIO_LE_CAP_INITIATOR_BROADCAST_SOURCE;
    }
#if CONFIG_BT_MCC
    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_UMR) {
        requirements.acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_ANNOUNCEMENT;
    }
#endif  /* CONFIG_BT_MCC */
#if CONFIG_BT_MICP_MIC_DEV
    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_CT) {
        requirements.acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_ANNOUNCEMENT;
    }
#endif  /* CONFIG_BT_MICP_MIC_DEV */
#if CONFIG_BT_TBS_CLIENT
    if (roles & ESP_BLE_AUDIO_TMAP_ROLE_CT) {
        requirements.acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_ANNOUNCEMENT;
    }
#endif  /* CONFIG_BT_TBS_CLIENT */
    return requirements;
}

esp_err_t bt_audio_le_tmap_unload(bt_audio_le_tmap_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
    esp_err_t ret = bt_audio_le_cap_prepare_unload(handle->cap);
    if (ret != ESP_OK) {
        return ret;
    }
#if CONFIG_BT_TBS_CLIENT
    if (handle->extras & BT_AUDIO_LE_TMAP_EXTRA_CCP) {
        bt_audio_le_ccp_unload();
    }
#endif  /* CONFIG_BT_TBS_CLIENT */
#if CONFIG_BT_MICP_MIC_DEV
    if (handle->extras & BT_AUDIO_LE_TMAP_EXTRA_MICP) {
        bt_audio_le_micp_deinit();
    }
#endif  /* CONFIG_BT_MICP_MIC_DEV */
#if CONFIG_BT_MCC
    if (handle->extras & BT_AUDIO_LE_TMAP_EXTRA_MCC) {
        bt_audio_le_mcc_unload();
    }
#endif  /* CONFIG_BT_MCC */
    ret = bt_audio_le_cap_unload(handle->cap);
    if (ret != ESP_OK) {
        return ret;
    }
    heap_caps_free(handle);
    return ESP_OK;
}

bt_audio_le_cap_handle_t bt_audio_le_tmap_get_cap(bt_audio_le_tmap_handle_t handle)
{
    return handle ? handle->cap : NULL;
}

void bt_audio_le_tmap_on_disconnect(bt_audio_le_tmap_handle_t handle, uint16_t conn_handle)
{
    if (!handle) {
        return;
    }
#if CONFIG_BT_MCC
    if (handle->extras & BT_AUDIO_LE_TMAP_EXTRA_MCC) {
        bt_audio_le_mcc_on_disconnect(conn_handle);
    }
#endif  /* CONFIG_BT_MCC */
#if CONFIG_BT_TBS_CLIENT
    if (handle->extras & BT_AUDIO_LE_TMAP_EXTRA_CCP) {
        bt_audio_le_ccp_on_disconnect(conn_handle);
    }
#endif  /* CONFIG_BT_TBS_CLIENT */
}

esp_err_t bt_audio_le_tmap_load(const esp_bt_audio_le_cfg_t *cfg, bt_audio_le_adv_builder_t builder, const bt_audio_le_cap_initiator_ops_t *initiator_ops, esp_ble_audio_start_info_t *start_info,
                                bt_audio_le_tmap_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(cfg && builder && start_info && handle, ESP_ERR_INVALID_ARG, TAG, "Invalid TMAP load arguments");
    *handle = NULL;
    ESP_RETURN_ON_ERROR(bt_audio_le_tmap_validate(cfg), TAG, "Invalid TMAP role configuration");

    bt_audio_le_tmap_handle_t tmap = heap_caps_calloc_prefer(1, sizeof(*tmap), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(tmap, ESP_ERR_NO_MEM, TAG, "No memory for TMAP lifecycle");
    tmap->roles = cfg->roles;

    esp_err_t ret = ESP_OK;
    esp_err_t cleanup_ret;
    ESP_LOGI(TAG, "Loading roles 0x%08lx", (unsigned long)tmap->roles);

    bt_audio_le_cap_requirements_t requirements = bt_audio_le_tmap_cap_requirements(cfg);
    ESP_GOTO_ON_ERROR(bt_audio_le_cap_load(cfg, builder, &requirements, initiator_ops, start_info, &tmap->cap), fail, TAG, "Failed to load TMAP CAP roles");

    if (tmap->roles & ESP_BLE_AUDIO_TMAP_ROLE_UMS) {
        /* The unicast client owns the MCS server and the local player CCID. */
#if !(CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR && CONFIG_BT_MCS)
        ESP_LOGE(TAG, "TMAP UMS requires an MCS server");
        ret = ESP_ERR_NOT_SUPPORTED;
        goto fail;
#endif  /* !(CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR && CONFIG_BT_MCS) */
    }

#if CONFIG_BT_MCC
    if (tmap->roles & ESP_BLE_AUDIO_TMAP_ROLE_UMR) {
        ESP_GOTO_ON_ERROR(bt_audio_le_mcc_init(), fail, TAG, "Failed to init optional MCC");
        tmap->extras |= BT_AUDIO_LE_TMAP_EXTRA_MCC;
    }
#endif  /* CONFIG_BT_MCC */
#if CONFIG_BT_MICP_MIC_DEV
    if (tmap->roles & ESP_BLE_AUDIO_TMAP_ROLE_CT) {
        ESP_GOTO_ON_ERROR(bt_audio_le_micp_init(builder), fail, TAG, "Failed to init optional MICP device");
        tmap->extras |= BT_AUDIO_LE_TMAP_EXTRA_MICP;
    }
#endif  /* CONFIG_BT_MICP_MIC_DEV */
#if CONFIG_BT_TBS_CLIENT
    if (tmap->roles & ESP_BLE_AUDIO_TMAP_ROLE_CT) {
        ESP_GOTO_ON_ERROR(bt_audio_le_ccp_init(), fail, TAG, "Failed to init optional CCP client");
        tmap->extras |= BT_AUDIO_LE_TMAP_EXTRA_CCP;
    }
#endif  /* CONFIG_BT_TBS_CLIENT */

    ESP_GOTO_ON_ERROR(bt_audio_le_tmap_profile_init(tmap->roles), fail, TAG, "Failed to register TMAP");
    bt_audio_le_event_callbacks_t callbacks = {
        .on_gap_event = bt_audio_le_tmap_gap_hook,
        .user_ctx = tmap,
    };
    ESP_GOTO_ON_ERROR(bt_audio_le_event_subscribe(&callbacks, NULL), fail, TAG,
                      "Failed to subscribe TMAP events");
    *handle = tmap;
    return ESP_OK;

fail:
    cleanup_ret = bt_audio_le_tmap_unload(tmap);
    if (cleanup_ret != ESP_OK) {
        ESP_LOGE(TAG, "TMAP load rollback failed: %s", esp_err_to_name(cleanup_ret));
    }
    return ret;
}
