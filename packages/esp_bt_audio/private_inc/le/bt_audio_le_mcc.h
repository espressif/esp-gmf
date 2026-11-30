/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Initialize Media Control Client (MCC) for LE Audio (single-instance).
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If already initialized
 *       - Other                  non-zero codes from esp_ble_audio MCC registration
 */
esp_err_t bt_audio_le_mcc_init(void);

/**
 * @brief  Unload the MCC client (stop only).
 *
 * @note  The context stays allocated because the BLE Audio host may still invoke module entries.
 */
void bt_audio_le_mcc_unload(void);

/**
 * @brief  Deinitialize MCC client state.
 *
 * @note  Call only after the BLE Audio host has stopped; it may still invoke module entries before that.
 */
void bt_audio_le_mcc_deinit(void);

/**
 * @brief  Reset connection-scoped MCC state after ACL disconnection.
 *
 * @param[in]  conn_handle  Disconnected BLE connection handle.
 */
void bt_audio_le_mcc_on_disconnect(uint16_t conn_handle);

/**
 * @brief  Discover MCS on the given ACL connection.
 *
 * @param[in]  conn_handle  BLE connection handle.
 *
 * @return
 *       - Propagated  esp_err_t from the MCC discovery API.
 */
esp_err_t bt_audio_le_mcc_discover(uint16_t conn_handle);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
