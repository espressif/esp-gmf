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
 * @brief  Initialize Telephone Bearer Service client (CCP) for LE Audio.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If already initialized
 *       - Other                  non-zero codes from TBS client registration
 */
esp_err_t bt_audio_le_ccp_init(void);

/**
 * @brief  Unload the CCP client (stop only).
 *
 * @note  The context stays allocated because the BLE Audio host may still invoke module entries.
 */
void bt_audio_le_ccp_unload(void);

/**
 * @brief  Deinitialize CCP client.
 *
 * @note  Call only after the BLE Audio host has stopped; it may still invoke module entries before that.
 */
void bt_audio_le_ccp_deinit(void);

/**
 * @brief  Reset connection-scoped CCP state after ACL disconnection.
 *
 * @param[in]  conn_handle  Disconnected BLE connection handle.
 */
void bt_audio_le_ccp_on_disconnect(uint16_t conn_handle);

/**
 * @brief  Discover TBS instances on the given connection.
 *
 * @param[in]  conn_handle  BLE connection handle.
 *
 * @return
 *       - Propagated  esp_err_t from the TBS client discovery API.
 */
esp_err_t bt_audio_le_ccp_discover(uint16_t conn_handle);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
