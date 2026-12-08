/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "bt_audio_le_cap_internal.h"

#define BT_AUDIO_LE_CAP_ACCEPTOR_KNOWN_FEATURES  \
    (BT_AUDIO_LE_CAP_ACCEPTOR_PACS | BT_AUDIO_LE_CAP_ACCEPTOR_UNICAST_SERVER | BT_AUDIO_LE_CAP_ACCEPTOR_BROADCAST_SINK | BT_AUDIO_LE_CAP_ACCEPTOR_SCAN_DELEGATOR | BT_AUDIO_LE_CAP_ACCEPTOR_VCP_RENDERER | BT_AUDIO_LE_CAP_ACCEPTOR_SET_MEMBER | BT_AUDIO_LE_CAP_ACCEPTOR_ANNOUNCEMENT)

#define BT_AUDIO_LE_CAP_INITIATOR_KNOWN_FEATURES  (BT_AUDIO_LE_CAP_INITIATOR_UNICAST_CLIENT | BT_AUDIO_LE_CAP_INITIATOR_BROADCAST_SOURCE)

#define BT_AUDIO_LE_CAP_COMMANDER_KNOWN_FEATURES  BT_AUDIO_LE_CAP_COMMANDER_VCP_CONTROLLER

static const char *TAG = "BT_AUDIO_CAP";

static bool bt_audio_le_cap_pacs_enabled(
    const esp_bt_audio_le_pacs_cfg_t *pacs)
{
    return pacs->sink_enabled || pacs->source_enabled ||
           pacs->sink_locations || pacs->source_locations ||
           pacs->sink_context_mask || pacs->source_context_mask;
}

esp_err_t bt_audio_le_cap_requirements_from_roles(
    const esp_bt_audio_le_cfg_t *cfg,
    bt_audio_le_cap_requirements_t *requirements)
{
    ESP_RETURN_ON_FALSE(cfg && requirements, ESP_ERR_INVALID_ARG, TAG,
                        "Resolve CAP requirements failed: invalid argument");
    *requirements = (bt_audio_le_cap_requirements_t) {0};

    if (bt_audio_le_cap_pacs_enabled(&cfg->pacs)) {
        requirements->acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_PACS;
    }
    if (cfg->roles & ESP_BT_AUDIO_LE_ROLE_UNICAST_SERVER) {
        requirements->acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_UNICAST_SERVER;
    }
    if (cfg->roles & ESP_BT_AUDIO_LE_ROLE_UNICAST_CLIENT) {
        requirements->initiator |= BT_AUDIO_LE_CAP_INITIATOR_UNICAST_CLIENT;
#if CONFIG_BT_VCP_VOL_CTLR && CONFIG_BT_CAP_COMMANDER
        requirements->commander |= BT_AUDIO_LE_CAP_COMMANDER_VCP_CONTROLLER;
#endif  /* CONFIG_BT_VCP_VOL_CTLR && CONFIG_BT_CAP_COMMANDER */
    }
    if (cfg->roles & ESP_BT_AUDIO_LE_ROLE_BROADCAST_SINK) {
        requirements->acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_BROADCAST_SINK |
                                  BT_AUDIO_LE_CAP_ACCEPTOR_SCAN_DELEGATOR;
    }
    if (cfg->roles & ESP_BT_AUDIO_LE_ROLE_BROADCAST_SOURCE) {
        requirements->initiator |= BT_AUDIO_LE_CAP_INITIATOR_BROADCAST_SOURCE;
    }
    if (cfg->roles & ESP_BT_AUDIO_LE_ROLE_SCAN_DELEGATOR) {
        requirements->acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_SCAN_DELEGATOR;
    }
    if (requirements->acceptor &&
        cfg->csip_set_member.coordinate_set_size > 1) {
        requirements->acceptor |= BT_AUDIO_LE_CAP_ACCEPTOR_SET_MEMBER;
    }
    return ESP_OK;
}

static esp_err_t bt_audio_le_cap_validate(const bt_audio_le_cap_requirements_t *requirements)
{
    ESP_RETURN_ON_FALSE(requirements, ESP_ERR_INVALID_ARG, TAG, "CAP requirements are NULL");
    ESP_RETURN_ON_FALSE(!(requirements->acceptor & ~BT_AUDIO_LE_CAP_ACCEPTOR_KNOWN_FEATURES), ESP_ERR_INVALID_ARG, TAG, "Unknown CAP Acceptor feature");
    ESP_RETURN_ON_FALSE(!(requirements->initiator & ~BT_AUDIO_LE_CAP_INITIATOR_KNOWN_FEATURES), ESP_ERR_INVALID_ARG, TAG, "Unknown CAP Initiator feature");
    ESP_RETURN_ON_FALSE(!(requirements->commander & ~BT_AUDIO_LE_CAP_COMMANDER_KNOWN_FEATURES), ESP_ERR_INVALID_ARG, TAG, "Unknown CAP Commander feature");
    ESP_RETURN_ON_FALSE(requirements->acceptor || requirements->initiator || requirements->commander, ESP_ERR_INVALID_ARG, TAG, "No CAP role feature is requested");
    ESP_RETURN_ON_FALSE(!(requirements->acceptor & BT_AUDIO_LE_CAP_ACCEPTOR_BROADCAST_SINK) || (requirements->acceptor & BT_AUDIO_LE_CAP_ACCEPTOR_SCAN_DELEGATOR),
                        ESP_ERR_INVALID_ARG,
                        TAG,
                        "CAP Broadcast Sink requires Scan Delegator");
    return ESP_OK;
}

esp_err_t bt_audio_le_cap_unload(bt_audio_le_cap_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
    esp_err_t ret = bt_audio_le_cap_prepare_unload(handle);
    if (ret != ESP_OK) {
        return ret;
    }
    bt_audio_le_cap_commander_unload(handle);
    ret = bt_audio_le_cap_initiator_unload(handle);
    if (ret != ESP_OK) {
        return ret;
    }
    bt_audio_le_cap_acceptor_unload(handle);
    heap_caps_free(handle);
    return ESP_OK;
}

bool bt_audio_le_cap_has_module(bt_audio_le_cap_handle_t handle, bt_audio_le_cap_module_t module)
{
    if (!handle || module > BT_AUDIO_LE_CAP_MODULE_VCP_CONTROLLER) {
        return false;
    }
    return (handle->modules & BT_AUDIO_LE_CAP_MODULE_BIT(module)) != 0;
}

esp_err_t bt_audio_le_cap_prepare_unload(bt_audio_le_cap_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
    return bt_audio_le_cap_initiator_prepare_unload(handle);
}

esp_err_t bt_audio_le_cap_load(
    const esp_bt_audio_le_cfg_t *cfg, bt_audio_le_adv_builder_t builder, const bt_audio_le_cap_requirements_t *requirements, const bt_audio_le_cap_initiator_ops_t *initiator_ops,
    esp_ble_audio_start_info_t *start_info, bt_audio_le_cap_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(cfg && builder && start_info && handle, ESP_ERR_INVALID_ARG, TAG, "Invalid CAP load arguments");
    *handle = NULL;
    ESP_RETURN_ON_ERROR(bt_audio_le_cap_validate(requirements), TAG, "Invalid CAP role requirements");

    bt_audio_le_cap_handle_t cap = heap_caps_calloc_prefer(1, sizeof(*cap), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(cap, ESP_ERR_NO_MEM, TAG, "No memory for CAP lifecycle");
    cap->cfg = cfg;
    cap->builder = builder;
    cap->start_info = start_info;
    if (initiator_ops) {
        cap->initiator_ops = *initiator_ops;
    }

    esp_err_t ret = ESP_OK;
    esp_err_t cleanup_ret;
    ESP_GOTO_ON_ERROR(bt_audio_le_cap_acceptor_load(cap, requirements->acceptor), fail, TAG, "Failed to load CAP Acceptor");
    ESP_GOTO_ON_ERROR(bt_audio_le_cap_initiator_load(cap, requirements->initiator), fail, TAG, "Failed to load CAP Initiator");
    ESP_GOTO_ON_ERROR(bt_audio_le_cap_commander_load(cap, requirements->commander), fail, TAG, "Failed to load CAP Commander");

    *handle = cap;
    return ESP_OK;

fail:
    cleanup_ret = bt_audio_le_cap_unload(cap);
    if (cleanup_ret != ESP_OK) {
        ESP_LOGE(TAG, "CAP load rollback failed: %s", esp_err_to_name(cleanup_ret));
    }
    return ret;
}
