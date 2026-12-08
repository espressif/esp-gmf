/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include "esp_err.h"
#include "esp_bt_audio_defs.h"
#include "bt_audio_le_discovery.h"
#include "bt_audio_le_event_dispatcher.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Initialize LE Audio support.
 *
 * @param[in]  cfg  LE Audio configuration.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If cfg is NULL or inconsistent
 *       - ESP_ERR_INVALID_STATE  If already initialized
 *       - ESP_ERR_NO_MEM         If a submodule allocation fails
 *       - Other                  non-zero codes from ESP-BLE-Audio or the host
 */
esp_err_t bt_audio_le_init(const esp_bt_audio_le_cfg_t *cfg);

/**
 * @brief  Deinitialize LE Audio support
 *
 * @return
 *       - ESP_OK                 On success, or if LE Audio is not initialized
 *       - ESP_ERR_INVALID_STATE  Event dispatch is active, a host lease remains, or the common layer is busy
 *       - ESP_ERR_TIMEOUT        Host lock or BLE Audio common deinit timed out; the context stays allocated
 *       - ESP_FAIL               Unicast group deletion or advertising stop failed; the context stays allocated
 *       - Others                 Another profile or host error; the context stays allocated for retry
 */
esp_err_t bt_audio_le_deinit(void);

/**
 * @brief  Update one remote LE Audio capability discovery state
 *
 * @param[in]  conn_handle  LE ACL handle
 * @param[in]  capability   Capability being discovered
 * @param[in]  state        New capability state
 * @param[in]  status       Backend status associated with the state
 */
void bt_audio_le_remote_capability_update(uint16_t conn_handle, esp_bt_audio_le_remote_capability_t capability,
                                          esp_bt_audio_le_capability_state_t state, int32_t status);

/**
 * @brief  Update one remote LE Audio capability with capability-specific data
 *
 * @note  The discovery manager copies data before this function returns.
 *
 * @param[in]  conn_handle  LE ACL handle
 * @param[in]  capability   Capability being discovered
 * @param[in]  state        New capability state
 * @param[in]  status       Backend status associated with the state
 * @param[in]  data         Capability-specific data, or NULL when none applies
 */
void bt_audio_le_remote_capability_update_with_data(
    uint16_t conn_handle, esp_bt_audio_le_remote_capability_t capability, esp_bt_audio_le_capability_state_t state, int32_t status, const esp_bt_audio_le_remote_capability_data_t *data);

/**
 * @brief  Register one profile discovery operation during role initialization
 *
 * @param[in]  entry  Descriptor copied by the LE discovery manager
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid or overlapping capability descriptor
 *       - ESP_ERR_INVALID_STATE  LE Audio is not initialized or registration is sealed
 *       - ESP_ERR_NO_MEM         Registry capacity is exhausted
 */
esp_err_t bt_audio_le_profile_discovery_register(const bt_audio_le_discovery_entry_t *entry);

/**
 * @brief  Complete the active profile discovery operation
 *
 * @param[in]  conn_handle   LE ACL handle
 * @param[in]  capabilities  Capability bits identifying the registered operation
 * @param[in]  status        ESP_OK, ESP_ERR_NOT_SUPPORTED, or a discovery failure
 */
void bt_audio_le_profile_discovery_complete(uint16_t conn_handle,
                                            uint32_t capabilities,
                                            esp_err_t status);

/**
 * @brief  Subscribe LE event callbacks during role initialization
 *
 * @note  Not thread-safe with subscribe or seal. Subscription must be the final role initialization step, before the dispatcher is sealed.
 *
 * @param[in]   callbacks         Callbacks copied by the dispatcher; caller retains the input
 * @param[out]  out_subscription  Optional subscription. NULL selects an untracked
 *                                entry that lives until the dispatcher is destroyed.
 *                                Otherwise the subscription on success, or NULL
 *                                when subscription fails
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    callbacks is invalid
 *       - ESP_ERR_INVALID_STATE  LE Audio is not initialized or subscription is sealed
 *       - ESP_ERR_NO_MEM         Dispatcher is full, or a tracked subscription mutex could not be created
 */
esp_err_t bt_audio_le_event_subscribe(const bt_audio_le_event_callbacks_t *callbacks,
                                      bt_audio_le_event_subscription_t *out_subscription);

/**
 * @brief  Unsubscribe one tracked LE event callback entry
 *
 * @note  Not safe concurrently with dispatcher destruction.
 *
 * @param[in]  subscription  Token returned by bt_audio_le_event_subscribe()
 *
 * @return
 *       - ESP_OK                 On success, including a disabled entry whose callbacks have finished
 *       - ESP_ERR_INVALID_ARG    subscription is NULL or is not tracked
 *       - ESP_ERR_INVALID_STATE  Called from this subscription's callback; retry after it returns
 */
esp_err_t bt_audio_le_event_unsubscribe(bt_audio_le_event_subscription_t subscription);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
