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
#include "esp_ble_audio_common_api.h"
#include "esp_bt_audio_le.h"
#include "bt_audio_le_adv_builder.h"
#include "bt_audio_le_cap.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Opaque TMAP profile lifecycle handle
 */
typedef struct bt_audio_le_tmap *bt_audio_le_tmap_handle_t;

/**
 * @brief  Parse TMAP service data from an advertising report
 *
 * @param[in]   data      Complete 16-bit UUID service-data field
 * @param[in]   data_len  Service-data field length
 * @param[out]  roles     Remote ESP_BLE_AUDIO_TMAP_ROLE_* bit mask
 *
 * @return
 *       - true  when data is a valid TMAP service-data field
 */
bool bt_audio_le_tmap_parse_service_data(const uint8_t *data, size_t data_len, uint16_t *roles);

/**
 * @brief  Add TMAP and related CAP data to an advertising payload
 *
 * @param[in]  builder  Advertising builder owned by the LE Audio core
 * @param[in]  roles    Local ESP_BLE_AUDIO_TMAP_ROLE_* bit mask
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  builder is NULL or roles is zero
 *       - Other                error returned by the advertising builder
 */
esp_err_t bt_audio_le_tmap_add_adv_data(bt_audio_le_adv_builder_t builder, uint32_t roles);

/**
 * @brief  Register local TMAP roles and remote TMAP discovery
 *
 * @param[in]  roles  Local ESP_BLE_AUDIO_TMAP_ROLE_* bit mask
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  roles is zero
 *       - Other                error returned by ESP-BLE-Audio or the discovery manager
 */
esp_err_t bt_audio_le_tmap_profile_init(uint32_t roles);

/**
 * @brief  Load TMAP and all modules required by its configured roles
 *
 * @param[in]   cfg            LE Audio configuration
 * @param[in]   builder        Advertising builder owned by the LE Audio core
 * @param[in]   initiator_ops  LE coordinator operations for CAP Initiator
 * @param[out]  start_info     BLE Audio start information populated by CAP services
 * @param[out]  handle         Receives the TMAP lifecycle handle; set to NULL on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    An argument or the TMAP role mask is invalid
 *       - ESP_ERR_NOT_SUPPORTED  A required profile is disabled
 *       - ESP_ERR_NO_MEM         TMAP lifecycle allocation failed
 *       - Other                  error returned by an initialized profile
 */
esp_err_t bt_audio_le_tmap_load(const esp_bt_audio_le_cfg_t *cfg, bt_audio_le_adv_builder_t builder, const bt_audio_le_cap_initiator_ops_t *initiator_ops, esp_ble_audio_start_info_t *start_info,
                                bt_audio_le_tmap_handle_t *handle);

/**
 * @brief  Unload TMAP extras and its owned CAP lifecycle
 *
 * @note  The TMAP handle stays valid when unload fails, so unload can be retried.
 *
 * @param[in]  handle  TMAP lifecycle handle; NULL is accepted
 *
 * @return
 *       - ESP_OK                 On success or when handle is NULL
 *       - ESP_ERR_INVALID_STATE  A coordinated-set connection task is still exiting
 *       - ESP_ERR_TIMEOUT        The BLE Audio host lock timed out
 *       - ESP_FAIL               Unicast group deletion failed
 *       - Others                 CAP teardown failed; the TMAP handle stays valid
 */
esp_err_t bt_audio_le_tmap_unload(bt_audio_le_tmap_handle_t handle);

/**
 * @brief  Get the CAP lifecycle owned by a loaded TMAP instance
 *
 * @param[in]  handle  TMAP lifecycle handle
 *
 * @note  The returned handle remains valid until `bt_audio_le_tmap_unload()` succeeds.
 *
 * @return
 *       - Borrowed  CAP lifecycle handle, or NULL
 */
bt_audio_le_cap_handle_t bt_audio_le_tmap_get_cap(bt_audio_le_tmap_handle_t handle);

/**
 * @brief  Notify TMAP client profiles that an ACL disconnected
 *
 * @param[in]  handle       TMAP lifecycle handle
 * @param[in]  conn_handle  Disconnected LE ACL handle
 */
void bt_audio_le_tmap_on_disconnect(bt_audio_le_tmap_handle_t handle, uint16_t conn_handle);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
