/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stddef.h>

#include "esp_types.h"
#include "esp_err.h"
#include "esp_bt_hub_le.h"
#include "esp_bt_audio_event.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

#if CONFIG_BT_AUDIO && CONFIG_BT_ISO

/**
 * @brief  Parsed LE Audio extended advertising report
 *
 *         Filled by `esp_bt_audio_le_adv_report_parse()` from a normalized host report.
 *         This structure keeps its own copies of all parsed fields.
 */
typedef struct {
    uint8_t   addr[6];                            /*!< Advertiser address */
    char      name[ESP_BT_HUB_MAX_DEV_NAME_LEN];  /*!< Remote device name, NUL-terminated */
    int32_t   rssi;                               /*!< Signal strength (RSSI) */
    uint8_t   addr_type;                          /*!< LE peer address type */
    uint8_t   sid;                                /*!< LE advertising SID */
    char      broadcast_name[30];                 /*!< LE broadcast name if present */
    uint32_t  broadcast_id;                       /*!< LE broadcast ID if present, otherwise invalid */
    bool      bass_included;                      /*!< True if BASS service is advertised */
    bool      pacs_included;                      /*!< True if PACS service is advertised */
    bool      connectable;                        /*!< True if the advertising event is connectable */
    uint16_t  tmap_role;                          /*!< Advertised ESP_BLE_AUDIO_TMAP_ROLE_* bits, or 0 if absent */
} esp_bt_audio_le_adv_report_t;

/**
 * @brief  Parse a normalized host advertising report into an LE Audio report
 *
 *         The caller first selects the backend-specific advertising-report event and calls
 *         `esp_bt_hub_le_adv_report_parse()`. This function then extracts the backend-independent
 *         LE Audio fields. The caller must use `report` before its borrowed advertising payload
 *         expires at the end of the GAP callback. Not ISR-safe.
 *
 * @param[in]   report  Normalized report filled by `esp_bt_hub_le_adv_report_parse()`
 * @param[out]  out     Parsed LE Audio report
 *
 * @return
 *       - ESP_OK               Report was parsed
 *       - ESP_ERR_INVALID_ARG  `report` or `out` is NULL
 */
esp_err_t esp_bt_audio_le_adv_report_parse(const esp_bt_hub_le_adv_report_t *report,
                                           esp_bt_audio_le_adv_report_t *out);

/**
 * @brief  Return whether a parsed report carries LE Audio data
 *
 *         True when the advertisement includes PACS, BASS, a TMAP role, a broadcast name, or a broadcast ID.
 *
 * @param[in]   report    Parsed advertising report
 * @param[out]  is_audio  Set to true when `report` carries LE Audio data. Unchanged when the call fails
 *
 * @return
 *       - ESP_OK               `is_audio` is set
 *       - ESP_ERR_INVALID_ARG  `report` or `is_audio` is NULL
 */
esp_err_t esp_bt_audio_le_adv_report_is_audio(const esp_bt_audio_le_adv_report_t *report, bool *is_audio);

/**
 * @brief  Start an LE Audio scan.
 *
 *         Holds the host LE scan lease until the scan completes or `esp_bt_audio_le_scan_stop()` is
 *         called. Reports arrive on the host GAP callback. Normalize each advertising-report event with
 *         `esp_bt_hub_le_adv_report_parse()`, then pass it to
 *         `esp_bt_audio_le_adv_report_parse()`. A generic LE scan uses `esp_bt_hub_le_scan_start()`.
 *
 * @param[in]  timeout_ms  Scan timeout in milliseconds. If 0, default timeout is used.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_scan_start(uint32_t timeout_ms);

/**
 * @brief  Stop the LE Audio scan and release the host LE scan lease.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_scan_stop(void);

/**
 * @brief  Enable or disable LE Audio advertising.
 *
 *         Disabling advertising keeps existing LE connections untouched, but
 *         prevents new phones from discovering and connecting to LE Audio.
 *
 * @param[in]  enable  True to start advertising, false to stop advertising.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_set_advertising(bool enable);

/**
 * @brief  Query whether LE Audio advertising is currently running.
 *
 * @param[out]  is_advertising  Set to true when extended advertising is running, otherwise false
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    `is_advertising` is NULL
 *       - ESP_ERR_INVALID_STATE  LE Audio is not initialized or not started
 */
esp_err_t esp_bt_audio_le_is_advertising(bool *is_advertising);

/**
 * @brief  Connect to a LE device.
 *
 * @param[in]  addr_type    LE peer address type. Host-specific.
 * @param[in]  bt_dev_addr  LE peer address, LSB-first. `bt_dev_addr[0]` is the
 *                          least significant octet, the same order as LE scan
 *                          results. `esp_bt_hub` converts this before Bluedroid GAP calls.
 * @param[in]  timeout_ms   Connection timeout in milliseconds.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid argument
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_connect(uint8_t addr_type, const uint8_t *bt_dev_addr, uint32_t timeout_ms);

/**
 * @brief  Cancel a pending LE connection attempt.
 *
 *         Has no effect if the ACL is already established; use
 *         `esp_bt_audio_le_disconnect_peer()` to drop an active link.
 *
 * @return
 *       - ESP_OK                 On success, or if the ACL is already established
 *       - ESP_ERR_INVALID_STATE  If LE Audio is not initialized
 *       - Others                 Failure codes from the host connect-cancel path
 */
esp_err_t esp_bt_audio_le_connect_cancel(void);

/**
 * @brief  Disconnect current LE ACL connection.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_disconnect(void);

/**
 * @brief  Disconnect from a LE device.
 *
 * @param[in]  bt_dev_addr  LE peer address, LSB-first, or NULL to disconnect
 *                          the current ACL link. See `esp_bt_audio_le_connect()`.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_disconnect_peer(const uint8_t *bt_dev_addr);

/**
 * @brief  Get the current remote capability discovery snapshot for an LE peer
 *
 *         The snapshot is copied from component-owned state. This function is
 *         safe to call from application tasks, but not from an ISR. The peer
 *         and its snapshot cease to exist when the ACL disconnects.
 *         Before `ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITIES_COMPLETE`, the
 *         masks may represent a partial result. Discovery is complete when
 *         service discovery is terminal and `attempted` equals
 *         `available | unavailable | failed | skipped`.
 *
 * @param[in]   conn_handle  LE ACL handle
 * @param[out]  snapshot     Remote capability snapshot populated on success
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If snapshot is NULL
 *       - ESP_ERR_INVALID_STATE  If LE Audio is not initialized
 *       - ESP_ERR_NOT_FOUND      If conn_handle is not connected
 */
esp_err_t esp_bt_audio_le_get_remote_capabilities(uint16_t conn_handle,
                                                  esp_bt_audio_le_remote_capability_snapshot_t *snapshot);

#if CONFIG_BT_BAP_BROADCAST_SOURCE

/**
 * @brief  Start LE Audio broadcast source media streaming.
 *
 *         This starts the BIG/audio path for an initialized broadcast source.
 *         Extended and periodic advertising may already be running after LE
 *         Audio initialization so receivers can discover the broadcast first.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_broadcast_source_start(void);

/**
 * @brief  Stop LE Audio broadcast source media streaming.
 *
 *         This stops the BIG/audio path for an initialized broadcast source.
 *         Extended and periodic advertising remain available so receivers can
 *         discover the broadcast before a later restart.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_broadcast_source_stop(void);

#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */

#if CONFIG_BT_BAP_BROADCAST_SINK

/**
 * @brief  Sync to an LE Audio broadcast.
 *
 * @param[in]  broadcast_name  Broadcast name, or NULL to sync by discovered broadcast ID.
 * @param[in]  broadcast_code  Broadcast code, or NULL for unencrypted broadcast.
 * @param[in]  bit_field       BIS sync bit field.
 * @param[in]  timeout_ms      Sync timeout in milliseconds.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_broadcast_sync(const uint8_t *broadcast_name, const uint8_t *broadcast_code,
                                         uint32_t bit_field, uint32_t timeout_ms);

/**
 * @brief  Terminate LE periodic advertising sync.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_pa_sync_terminate(void);

#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */

#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR

/**
 * @brief  Request LE Audio unicast client media streaming to the connected peer.
 *
 *         Discovers remote Sink ASEs and runs BAP config/QoS/enable/ISO connect.
 *         Requires an established LE ACL link and completed GATT discovery.
 *         Local TX streams are reported as LE unicast SOURCE + MEDIA.
 *
 *         `ESP_OK` means the request was accepted. Discovery, CIS setup, and
 *         streaming complete asynchronously via stream state events. If no
 *         usable Sink ASE is found, or discovery times out, the client returns
 *         to idle and `esp_bt_audio_le_unicast_start()` may be called again.
 *
 * @return
 *       - ESP_OK                 Request accepted
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_unicast_start(void);

/**
 * @brief  Stop LE Audio unicast client media streaming and release ASEs.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Invalid state
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_le_unicast_stop(void);

#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */

#endif  /* CONFIG_BT_AUDIO && CONFIG_BT_ISO */

#ifdef __cplusplus
}
#endif  /* __cplusplus */
