/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include "bt_audio_le_cap.h"

#define BT_AUDIO_LE_CAP_MODULE_BIT(module)  (1U << (module))

/**
 * @brief  CAP role lifecycle state shared by role implementations
 */
struct bt_audio_le_cap {
    const esp_bt_audio_le_cfg_t     *cfg;            /*!< Borrowed LE Audio configuration */
    bt_audio_le_adv_builder_t        builder;        /*!< Borrowed advertising builder */
    esp_ble_audio_start_info_t      *start_info;     /*!< Borrowed common start information */
    bt_audio_le_cap_initiator_ops_t  initiator_ops;  /*!< LE coordinator operations for Initiator modules */
    uint32_t                         modules;        /*!< Initialized BT_AUDIO_LE_CAP_MODULE_* bits */
};

/**
 * @brief  Load requested CAP Acceptor features
 *
 * @param[in]  handle    CAP lifecycle context
 * @param[in]  features  BT_AUDIO_LE_CAP_ACCEPTOR_* feature mask
 *
 * @return
 *       - ESP_OK  on success, otherwise an initialization error
 */
esp_err_t bt_audio_le_cap_acceptor_load(bt_audio_le_cap_handle_t handle, uint32_t features);

/**
 * @brief  Unload initialized CAP Acceptor features
 *
 * @param[in]  handle  CAP lifecycle context
 */
void bt_audio_le_cap_acceptor_unload(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Load requested CAP Initiator features
 *
 * @param[in]  handle    CAP lifecycle context
 * @param[in]  features  BT_AUDIO_LE_CAP_INITIATOR_* feature mask
 *
 * @return
 *       - ESP_OK  on success, otherwise an initialization error
 */
esp_err_t bt_audio_le_cap_initiator_load(bt_audio_le_cap_handle_t handle, uint32_t features);

/**
 * @brief  Unload initialized CAP Initiator features
 *
 * @note  Does not free @p handle. On failure the unicast client context stays allocated so unload can be retried.
 *
 * @param[in]  handle  CAP lifecycle context
 *
 * @return
 *       - ESP_OK                 On success, or when handle is NULL
 *       - ESP_ERR_INVALID_STATE  A coordinated-set connection task is still exiting
 *       - ESP_ERR_TIMEOUT        The BLE Audio host lock timed out
 *       - ESP_FAIL               Unicast group deletion failed
 *       - Others                 Unicast client teardown failed; its context stays allocated
 */
esp_err_t bt_audio_le_cap_initiator_unload(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Prepare initialized CAP Initiator features for unload
 *
 * @param[in]  handle  CAP lifecycle context
 *
 * @return
 *       - ESP_OK  on success, otherwise an active-operation error
 */
esp_err_t bt_audio_le_cap_initiator_prepare_unload(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Load requested CAP Commander features
 *
 * @param[in]  handle    CAP lifecycle context
 * @param[in]  features  BT_AUDIO_LE_CAP_COMMANDER_* feature mask
 *
 * @return
 *       - ESP_OK  on success, otherwise an initialization error
 */
esp_err_t bt_audio_le_cap_commander_load(bt_audio_le_cap_handle_t handle, uint32_t features);

/**
 * @brief  Unload initialized CAP Commander features
 *
 * @param[in]  handle  CAP lifecycle context
 */
void bt_audio_le_cap_commander_unload(bt_audio_le_cap_handle_t handle);
