/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include "esp_types.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

#ifdef CONFIG_BT_CLASSIC_ENABLED

/**
 * @brief  Connect to a Classic Bluetooth device
 *
 * @param[in]  role         Classic Bluetooth role
 * @param[in]  bt_dev_addr  Bluetooth device address, MSB-first, the same order
 *                          as `esp_bd_addr_t`. `bt_dev_addr[0]` is the most
 *                          significant octet.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - ESP_ERR_INVALID_ARG    Invalid role
 *       - ESP_ERR_NOT_SUPPORTED  Role is not enabled in the build
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_classic_connect(uint32_t role, uint8_t *bt_dev_addr);

/**
 * @brief  Disconnect from a Classic Bluetooth device
 *
 * @param[in]  role         Classic Bluetooth role
 * @param[in]  bt_dev_addr  Bluetooth device address, MSB-first. See
 *                          `esp_bt_audio_classic_connect()`.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - ESP_ERR_INVALID_ARG    Invalid role
 *       - ESP_ERR_NOT_SUPPORTED  Role is not enabled in the build
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_classic_disconnect(uint32_t role, uint8_t *bt_dev_addr);

#endif  /* CONFIG_BT_CLASSIC_ENABLED */

#ifdef __cplusplus
}
#endif  /* __cplusplus */
