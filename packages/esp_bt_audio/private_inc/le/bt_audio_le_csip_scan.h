/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Host operations used by coordinated-set member search
 */
typedef struct {
    esp_err_t (*scan_start)(uint32_t timeout_ms);                                         /*!< Start an internal LE scan */
    esp_err_t (*scan_stop)(void);                                                         /*!< Stop the internal LE scan */
    bool (*scan_is_running)(void);                                                        /*!< Query whether any LE scan is active */
    bool (*can_search)(void);                                                             /*!< Query whether another peer can be connected */
    bool (*peer_exists)(const uint8_t addr[6]);                                           /*!< Query whether an address is connected */
    esp_err_t (*connect)(uint8_t addr_type, const uint8_t addr[6], uint32_t timeout_ms);  /*!< Start an LE connection */
    esp_err_t (*connect_cancel)(void);                                                    /*!< Cancel an LE connection attempt */
} bt_audio_le_csip_scan_ops_t;

/**
 * @brief  Initialize coordinated-set RSI scan orchestration
 *
 * @param[in]  ops  Host operations retained until deinitialization
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    ops is incomplete
 *       - ESP_ERR_INVALID_STATE  Already initialized
 *       - ESP_ERR_NO_MEM         Context, timer, or subscription mutex allocation failed
 *       - Others                 Event subscription failed
 */
esp_err_t bt_audio_le_csip_scan_init(const bt_audio_le_csip_scan_ops_t *ops);

/**
 * @brief  Unload the coordinated-set scan (stop only)
 *
 * @note  The context stays allocated because the BLE Audio host may still invoke module entries.
 *
 * @return
 *       - ESP_OK                 On success, when not initialized, or when already stopped
 *       - ESP_ERR_INVALID_STATE  Called from the connection task; retry after it exits
 *       - Others                 Event unsubscribe failed; the module is already stopped,
 *                                its callbacks are inert, and the dispatcher teardown
 *                                completes the subscription cleanup
 */
esp_err_t bt_audio_le_csip_scan_unload(void);

/**
 * @brief  Deinitialize coordinated-set RSI scan orchestration
 *
 * @note  Call only after the BLE Audio host has stopped; it may still invoke module entries before that.
 *
 * @return
 *       - ESP_OK                 On success or when not initialized
 *       - ESP_ERR_INVALID_STATE  Called from the connection task; retry after it exits
 */
esp_err_t bt_audio_le_csip_scan_deinit(void);

/**
 * @brief  Stop coordinated-set search
 */
void bt_audio_le_csip_scan_search_stop(void);

/**
 * @brief  Resume coordinated-set search after another scan completes
 */
void bt_audio_le_csip_scan_resume(void);

/**
 * @brief  Cancel a pending coordinated-set connection
 */
void bt_audio_le_csip_scan_cancel_connect(void);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
