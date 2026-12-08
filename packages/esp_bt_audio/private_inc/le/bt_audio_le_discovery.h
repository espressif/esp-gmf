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
#include "esp_bt_audio_event.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Opaque LE Audio discovery manager handle
 */
typedef struct bt_audio_le_discovery *bt_audio_le_discovery_handle_t;

/**
 * @brief  Default ordering for registered LE Audio profile discovery
 */
typedef enum {
    BT_AUDIO_LE_DISCOVERY_PRIORITY_TMAP    = 10,  /*!< Discover remote TMAP roles first */
    BT_AUDIO_LE_DISCOVERY_PRIORITY_UNICAST = 20,  /*!< Discover CAP, CSIS, PACS, and ASCS */
    BT_AUDIO_LE_DISCOVERY_PRIORITY_VCS     = 30,  /*!< Discover Volume Control Service */
    BT_AUDIO_LE_DISCOVERY_PRIORITY_TBS     = 40,  /*!< Discover Telephone Bearer Services */
    BT_AUDIO_LE_DISCOVERY_PRIORITY_MCS     = 50,  /*!< Discover Media Control Services */
} bt_audio_le_discovery_priority_t;

/**
 * @brief  Start one registered profile discovery operation
 *
 * @param[in]  conn_handle  LE ACL handle
 * @param[in]  user_ctx     Registration context retained by the registrant
 *
 * @return
 *       - ESP_OK                 Discovery started; completion is asynchronous
 *       - ESP_ERR_NOT_SUPPORTED  Discovery does not apply to this peer
 *       - Other                  Discovery could not be started
 */
typedef esp_err_t (*bt_audio_le_discovery_start_cb_t)(uint16_t conn_handle, void *user_ctx);

/**
 * @brief  Registration descriptor for one profile discovery operation
 *
 * @note  The registrant retains ownership of user_ctx and must keep it valid until manager destruction.
 */
typedef struct {
    uint32_t                          capabilities;           /*!< Remote capability bits produced by this operation */
    uint32_t                          required_capabilities;  /*!< Capability bits that must be available before start */
    uint32_t                          required_tmap_roles;    /*!< ESP_BLE_AUDIO_TMAP_ROLE_* bits required on the peer */
    uint16_t                          priority;               /*!< Lower values run first */
    uint32_t                          timeout_ms;             /*!< Completion timeout, or zero for the manager default */
    bt_audio_le_discovery_start_cb_t  start;                  /*!< Asynchronous discovery start callback */
    void                             *user_ctx;               /*!< Registrant-owned callback context */
} bt_audio_le_discovery_entry_t;

/**
 * @brief  Create an LE Audio discovery manager
 *
 * @param[in]   max_peers  Maximum number of simultaneous LE peers
 * @param[out]  handle     Created manager handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  max_peers is zero or handle is NULL
 *       - ESP_ERR_NO_MEM       Allocation failed
 */
esp_err_t bt_audio_le_discovery_create(size_t max_peers, bt_audio_le_discovery_handle_t *handle);

/**
 * @brief  Destroy an LE Audio discovery manager
 *
 * @note  The handle is invalid after a successful call. No discovery callback may use it afterward.
 *
 * @param[in]  handle  Manager handle, or NULL
 *
 * @return
 *       - ESP_OK  On success or if handle is NULL
 *       - Others  Timer shutdown failed; handle remains valid
 */
esp_err_t bt_audio_le_discovery_destroy(bt_audio_le_discovery_handle_t handle);

/**
 * @brief  Stop an LE Audio discovery manager before its profile contexts are freed
 *
 * @note  bt_audio_le_discovery_destroy() completes the teardown after the host stack stops.
 *
 * @param[in]  handle  Manager handle, or NULL
 *
 * @return
 *       - ESP_OK  On success or if handle is NULL
 *       - Others  Timer shutdown failed
 */
esp_err_t bt_audio_le_discovery_stop(bt_audio_le_discovery_handle_t handle);

/**
 * @brief  Register one profile discovery operation
 *
 * @note  Registration is allowed only before bt_audio_le_discovery_seal().
 *
 * @param[in]  handle  Manager handle
 * @param[in]  entry   Registration descriptor copied by the manager
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid descriptor or overlapping capability bits
 *       - ESP_ERR_INVALID_STATE  Registration is sealed
 *       - ESP_ERR_NO_MEM         Registry capacity is exhausted
 */
esp_err_t bt_audio_le_discovery_register(bt_audio_le_discovery_handle_t handle,
                                         const bt_audio_le_discovery_entry_t *entry);

/**
 * @brief  Seal the registry before LE Audio starts
 *
 * @param[in]  handle  Manager handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Registry is already sealed
 */
esp_err_t bt_audio_le_discovery_seal(bt_audio_le_discovery_handle_t handle);

/**
 * @brief  Add one connected peer to discovery tracking
 *
 * @param[in]  handle       Manager handle
 * @param[in]  conn_handle  LE ACL handle
 *
 * @return
 *       - ESP_OK                 On success or when already tracked
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Registry is not sealed
 *       - ESP_ERR_NO_MEM         No peer slot is available
 */
esp_err_t bt_audio_le_discovery_peer_add(bt_audio_le_discovery_handle_t handle,
                                         uint16_t conn_handle);

/**
 * @brief  Start the registered capability plan for a secured peer
 *
 * @param[in]  handle       Manager handle
 * @param[in]  conn_handle  LE ACL handle
 *
 * @return
 *       - ESP_OK             On success or when already started
 *       - ESP_ERR_NOT_FOUND  Peer is not tracked
 */
esp_err_t bt_audio_le_discovery_peer_start(bt_audio_le_discovery_handle_t handle,
                                           uint16_t conn_handle);

/**
 * @brief  Update the underlying GATT service discovery state
 *
 * @param[in]  handle       Manager handle
 * @param[in]  conn_handle  LE ACL handle
 * @param[in]  state        New GATT discovery state
 * @param[in]  status       Backend status, zero on success
 */
void bt_audio_le_discovery_service_update(bt_audio_le_discovery_handle_t handle,
                                          uint16_t conn_handle,
                                          esp_bt_audio_le_service_discovery_state_t state,
                                          int32_t status);

/**
 * @brief  Update one remote capability result
 *
 * @param[in]  handle       Manager handle
 * @param[in]  conn_handle  LE ACL handle
 * @param[in]  capability   Single remote capability bit
 * @param[in]  state        Terminal capability state
 * @param[in]  status       Backend status, zero when unavailable or successful
 * @param[in]  data         Capability-specific data, or NULL
 */
void bt_audio_le_discovery_capability_update(
    bt_audio_le_discovery_handle_t handle, uint16_t conn_handle,
    esp_bt_audio_le_remote_capability_t capability,
    esp_bt_audio_le_capability_state_t state, int32_t status,
    const esp_bt_audio_le_remote_capability_data_t *data);

/**
 * @brief  Complete the active registered discovery operation
 *
 * @param[in]  handle        Manager handle
 * @param[in]  conn_handle   LE ACL handle
 * @param[in]  capabilities  Capability bits identifying the registered operation
 * @param[in]  status        ESP_OK, ESP_ERR_NOT_SUPPORTED, or a start/completion failure
 */
void bt_audio_le_discovery_entry_complete(bt_audio_le_discovery_handle_t handle,
                                          uint16_t conn_handle,
                                          uint32_t capabilities,
                                          esp_err_t status);

/**
 * @brief  Remove a peer and terminate any pending discovery results
 *
 * @param[in]  handle       Manager handle
 * @param[in]  conn_handle  LE ACL handle
 * @param[in]  reason       Disconnection or cancellation reason
 */
void bt_audio_le_discovery_peer_remove(bt_audio_le_discovery_handle_t handle,
                                       uint16_t conn_handle,
                                       int32_t reason);

/**
 * @brief  Copy the current remote capability snapshot
 *
 * @param[in]   handle       Manager handle
 * @param[in]   conn_handle  LE ACL handle
 * @param[out]  snapshot     Snapshot populated on success
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or snapshot is NULL
 *       - ESP_ERR_NOT_FOUND    Peer is not tracked
 */
esp_err_t bt_audio_le_discovery_get_snapshot(
    bt_audio_le_discovery_handle_t handle, uint16_t conn_handle,
    esp_bt_audio_le_remote_capability_snapshot_t *snapshot);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
