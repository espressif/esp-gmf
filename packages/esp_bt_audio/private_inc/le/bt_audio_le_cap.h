/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_ble_audio_common_api.h"
#include "esp_bt_hub_le.h"
#include "esp_bt_audio_defs.h"
#include "bt_audio_le_adv_builder.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  CAP Acceptor features required by an application profile
 */
typedef enum {
    BT_AUDIO_LE_CAP_ACCEPTOR_PACS           = (1U << 0),  /*!< Published Audio Capabilities service */
    BT_AUDIO_LE_CAP_ACCEPTOR_UNICAST_SERVER = (1U << 1),  /*!< BAP Unicast Server */
    BT_AUDIO_LE_CAP_ACCEPTOR_BROADCAST_SINK = (1U << 2),  /*!< BAP Broadcast Sink */
    BT_AUDIO_LE_CAP_ACCEPTOR_SCAN_DELEGATOR = (1U << 3),  /*!< BAP Scan Delegator */
    BT_AUDIO_LE_CAP_ACCEPTOR_VCP_RENDERER   = (1U << 4),  /*!< VCP Volume Renderer */
    BT_AUDIO_LE_CAP_ACCEPTOR_SET_MEMBER     = (1U << 5),  /*!< CSIP Set Member included by CAS */
    BT_AUDIO_LE_CAP_ACCEPTOR_ANNOUNCEMENT   = (1U << 6),  /*!< CAP Announcement required by MICP, CCP, or MCP */
} bt_audio_le_cap_acceptor_feature_t;

/**
 * @brief  CAP Initiator features required by an application profile
 */
typedef enum {
    BT_AUDIO_LE_CAP_INITIATOR_UNICAST_CLIENT   = (1U << 0),  /*!< BAP Unicast Client */
    BT_AUDIO_LE_CAP_INITIATOR_BROADCAST_SOURCE = (1U << 1),  /*!< BAP Broadcast Source */
} bt_audio_le_cap_initiator_feature_t;

/**
 * @brief  CAP Commander features required by an application profile
 */
typedef enum {
    BT_AUDIO_LE_CAP_COMMANDER_VCP_CONTROLLER = (1U << 0),  /*!< VCP Volume Controller */
} bt_audio_le_cap_commander_feature_t;

/**
 * @brief  CAP role requirements resolved from an application profile
 */
typedef struct {
    uint32_t  acceptor;   /*!< BT_AUDIO_LE_CAP_ACCEPTOR_* feature mask */
    uint32_t  initiator;  /*!< BT_AUDIO_LE_CAP_INITIATOR_* feature mask */
    uint32_t  commander;  /*!< BT_AUDIO_LE_CAP_COMMANDER_* feature mask */
} bt_audio_le_cap_requirements_t;

/**
 * @brief  CAP-owned runtime modules
 */
typedef enum {
    BT_AUDIO_LE_CAP_MODULE_PACS,              /*!< PACS server */
    BT_AUDIO_LE_CAP_MODULE_UNICAST_SERVER,    /*!< BAP Unicast Server */
    BT_AUDIO_LE_CAP_MODULE_UNICAST_CLIENT,    /*!< BAP Unicast Client */
    BT_AUDIO_LE_CAP_MODULE_BROADCAST_SINK,    /*!< BAP Broadcast Sink */
    BT_AUDIO_LE_CAP_MODULE_BROADCAST_SOURCE,  /*!< BAP Broadcast Source */
    BT_AUDIO_LE_CAP_MODULE_SCAN_DELEGATOR,    /*!< BAP Scan Delegator */
    BT_AUDIO_LE_CAP_MODULE_CSIP_SET_MEMBER,   /*!< CSIP Set Member */
    BT_AUDIO_LE_CAP_MODULE_VCP_RENDERER,      /*!< VCP Volume Renderer */
    BT_AUDIO_LE_CAP_MODULE_VCP_CONTROLLER,    /*!< VCP Volume Controller */
} bt_audio_le_cap_module_t;

/**
 * @brief  Opaque CAP role lifecycle handle
 */
typedef struct bt_audio_le_cap *bt_audio_le_cap_handle_t;

/**
 * @brief  LE coordinator operations available to CAP Initiator modules
 */
typedef struct {
    esp_err_t (*scan_start)(uint32_t timeout_ms);                                         /*!< Start an internal LE scan */
    esp_err_t (*scan_stop)(void);                                                         /*!< Stop an internal LE scan */
    bool (*scan_is_running)(void);                                                        /*!< Query whether any LE scan is active */
    bool (*can_search)(void);                                                             /*!< Query whether another peer can be connected */
    bool (*peer_exists)(const uint8_t addr[6]);                                           /*!< Query whether an address is connected */
    bool (*peer_gatt_ready)(uint16_t conn_handle);                                        /*!< Query whether peer GATT discovery is complete */
    esp_err_t (*connect)(uint8_t addr_type, const uint8_t addr[6], uint32_t timeout_ms);  /*!< Start an LE connection */
    esp_err_t (*connect_cancel)(void);                                                    /*!< Cancel an LE connection attempt */
} bt_audio_le_cap_initiator_ops_t;

/**
 * @brief  Resolve explicit LE role flags into CAP requirements
 *
 * @param[in]   cfg           LE Audio configuration
 * @param[out]  requirements  Resolved CAP requirements
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  cfg or requirements is NULL
 */
esp_err_t bt_audio_le_cap_requirements_from_roles(
    const esp_bt_audio_le_cfg_t *cfg,
    bt_audio_le_cap_requirements_t *requirements);

/**
 * @brief  Load the requested CAP roles and their profile dependencies
 *
 * @param[in]   cfg            LE Audio configuration
 * @param[in]   builder        Advertising builder owned by the LE Audio core
 * @param[in]   requirements   CAP role feature requirements
 * @param[in]   initiator_ops  LE coordinator operations, required by unicast Initiator
 * @param[out]  start_info     BLE Audio start information populated by CAP services
 * @param[out]  handle         Receives the CAP lifecycle handle; set to NULL on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    An argument or role requirement is invalid
 *       - ESP_ERR_NOT_SUPPORTED  A required compile-time profile is disabled
 *       - ESP_ERR_NO_MEM         CAP lifecycle allocation failed
 *       - Other                  error returned by an initialized profile
 */
esp_err_t bt_audio_le_cap_load(
    const esp_bt_audio_le_cfg_t *cfg, bt_audio_le_adv_builder_t builder, const bt_audio_le_cap_requirements_t *requirements, const bt_audio_le_cap_initiator_ops_t *initiator_ops,
    esp_ble_audio_start_info_t *start_info, bt_audio_le_cap_handle_t *handle);

/**
 * @brief  Prepare CAP Initiator modules for profile unload
 *
 * @param[in]  handle  CAP lifecycle handle; NULL is accepted
 *
 * @return
 *       - ESP_OK                 On success or when no Initiator is loaded
 *       - ESP_ERR_INVALID_STATE  A coordinated-set connection task is still exiting
 */
esp_err_t bt_audio_le_cap_prepare_unload(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Unload CAP role dependencies in reverse role order
 *
 * @note  The handle stays valid when this function returns an error; the caller frees it only after ESP_OK.
 *
 * @param[in]  handle  CAP lifecycle handle; NULL is accepted
 *
 * @return
 *       - ESP_OK                 On success or when handle is NULL
 *       - ESP_ERR_INVALID_STATE  A coordinated-set connection task is still exiting
 *       - ESP_ERR_TIMEOUT        The BLE Audio host lock timed out
 *       - ESP_FAIL               Unicast group deletion failed
 *       - Others                 A loaded profile could not be torn down; the handle stays valid
 */
esp_err_t bt_audio_le_cap_unload(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Query whether a CAP lifecycle owns a module
 *
 * @param[in]  handle  CAP lifecycle handle
 * @param[in]  module  Module to query
 *
 * @return
 *       - true  when the module was initialized by this lifecycle
 */
bool bt_audio_le_cap_has_module(bt_audio_le_cap_handle_t handle, bt_audio_le_cap_module_t module);

/**
 * @brief  Start CAP Initiator unicast audio
 *
 * @param[in]  handle                CAP lifecycle handle
 * @param[in]  fallback_conn_handle  Connection to use when no ASE-ready member is selected
 *
 * @return
 *       - ESP_OK  on success, otherwise a state or profile operation error
 */
esp_err_t bt_audio_le_cap_initiator_unicast_start(bt_audio_le_cap_handle_t handle, uint16_t fallback_conn_handle);

/**
 * @brief  Stop CAP Initiator unicast audio and coordinated-set search
 *
 * @param[in]  handle  CAP lifecycle handle
 *
 * @return
 *       - ESP_OK  on success, otherwise a state or profile operation error
 */
esp_err_t bt_audio_le_cap_initiator_unicast_stop(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Notify CAP Initiator that an LE scan stopped
 *
 * @param[in]  handle  CAP lifecycle handle; NULL is accepted
 */
void bt_audio_le_cap_initiator_on_scan_stopped(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Notify CAP Initiator that the application cancelled connection establishment
 *
 * @param[in]  handle  CAP lifecycle handle; NULL is accepted
 */
void bt_audio_le_cap_initiator_on_connect_cancel(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Start CAP Initiator broadcast source audio
 *
 * @param[in]  handle  CAP lifecycle handle
 * @param[in]  adv     Extended advertising instance owned by the LE coordinator
 *
 * @return
 *       - ESP_OK  on success, otherwise a state or profile operation error
 */
esp_err_t bt_audio_le_cap_initiator_broadcast_source_start(bt_audio_le_cap_handle_t handle, esp_bt_hub_le_ext_adv_handle_t adv);

/**
 * @brief  Stop CAP Initiator broadcast source audio
 *
 * @param[in]  handle  CAP lifecycle handle
 *
 * @return
 *       - ESP_OK  on success, otherwise a state or profile operation error
 */
esp_err_t bt_audio_le_cap_initiator_broadcast_source_stop(bt_audio_le_cap_handle_t handle);

/**
 * @brief  Prepare CAP Acceptor broadcast sink synchronization
 *
 * @param[in]  handle          CAP lifecycle handle
 * @param[in]  broadcast_name  Optional broadcast name filter
 * @param[in]  broadcast_code  Optional broadcast code
 * @param[in]  bit_field       Requested BIS synchronization bit field
 * @param[in]  timeout_ms      Synchronization timeout in milliseconds
 *
 * @return
 *       - ESP_OK  on success, otherwise a state or profile operation error
 */
esp_err_t bt_audio_le_cap_acceptor_broadcast_sync(bt_audio_le_cap_handle_t handle, const uint8_t *broadcast_name, const uint8_t *broadcast_code, uint32_t bit_field, uint32_t timeout_ms);

/**
 * @brief  Terminate CAP Acceptor broadcast sink synchronization
 *
 * @param[in]  handle  CAP lifecycle handle
 *
 * @return
 *       - ESP_OK  on success, otherwise a state or profile operation error
 */
esp_err_t bt_audio_le_cap_acceptor_broadcast_sync_terminate(bt_audio_le_cap_handle_t handle);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
