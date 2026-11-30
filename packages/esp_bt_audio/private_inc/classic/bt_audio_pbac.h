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
 * @brief  Initialize phonebook access profile client
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_NO_MEM         No memory available
 *       - ESP_ERR_INVALID_STATE  If already initialized
 */
esp_err_t bt_audio_pbac_init(void);

/**
 * @brief  Deinitialize phonebook access profile client
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If not initialized
 */
esp_err_t bt_audio_pbac_deinit(void);

/**
 * @brief  Connect the phonebook client to a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If bda is NULL
 *       - ESP_ERR_INVALID_STATE  If PBAC is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_pbac_connect(uint8_t *bda);

/**
 * @brief  Disconnect the phonebook client from its peer
 *
 * @param[in]  bda  Peer Bluetooth address; unused by the PBAC stack
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If PBAC is not initialized or connected
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_pbac_disconnect(uint8_t *bda);

/**
 * @brief  Fetch phonebook entries
 *
 * @param[in]  target     Phonebook target
 * @param[in]  start_idx  First entry index
 * @param[in]  count      Maximum entries to fetch
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If target is invalid
 *       - ESP_ERR_INVALID_STATE  If PBAC is not initialized, not connected, or busy
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_pbac_fetch(uint8_t target, uint16_t start_idx, uint16_t count);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
