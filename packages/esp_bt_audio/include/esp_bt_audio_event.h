/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */
#pragma once

#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_stream.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Enumeration for Bluetooth events
 */
typedef enum {
    ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG,        /*!< Classic profile state event, data is esp_bt_audio_event_classic_profile_st_t */
    ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG,                /*!< LE peer state event, data is esp_bt_audio_event_le_peer_st_t */
    ESP_BT_AUDIO_EVENT_LE_SERVICE_DISCOVERY_STATE_CHG,   /*!< LE service discovery event, data is esp_bt_audio_event_le_service_discovery_st_t */
    ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITY_STATE_CHG,   /*!< Remote capability event, data is esp_bt_audio_event_le_remote_capability_st_t */
    ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITIES_COMPLETE,  /*!< Remote capability completion event, data is esp_bt_audio_le_remote_capability_snapshot_t */
    ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG,                 /*!< Stream state changed event, the event data is esp_bt_audio_event_stream_st_t */
    ESP_BT_AUDIO_EVENT_MEDIA_CTRL_CMD,                   /*!< Media control command received event, the event data is esp_bt_audio_event_media_ctrl_t */
    ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG,              /*!< Playback status changed event, the event data is esp_bt_audio_event_playback_status_t */
    ESP_BT_AUDIO_EVENT_PLAYBACK_METADATA,                /*!< Playback metadata event, the event data is esp_bt_audio_event_playback_metadata_t */
    ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE,                     /*!< Absolute volume set event, the event data is esp_bt_audio_event_vol_absolute_t */
    ESP_BT_AUDIO_EVENT_VOL_RELATIVE,                     /*!< Relative volume set event, the event data is esp_bt_audio_event_vol_relative_t */
    ESP_BT_AUDIO_EVENT_TEL_STATUS_CHG,                   /*!< Telephony status changed event, the event data is esp_bt_audio_event_tel_status_chg_t */
    ESP_BT_AUDIO_EVENT_CALL_STATE_CHG,                   /*!< Call state changed event, the event data is esp_bt_audio_event_call_state_t */
    ESP_BT_AUDIO_EVENT_PHONEBOOK_COUNT,                  /*!< Phonebook count event, the event data is uint16_t */
    ESP_BT_AUDIO_EVENT_PHONEBOOK_ENTRY,                  /*!< Phonebook entry event, the event data is esp_bt_audio_pb_entry_t */
    ESP_BT_AUDIO_EVENT_PHONEBOOK_HISTORY,                /*!< Phonebook history event, the event data is esp_bt_audio_pb_history_t */
    ESP_BT_AUDIO_EVENT_BIG_SYNC_LOST,                    /*!< LE Audio BIG sync lost event */
    ESP_BT_AUDIO_EVENT_PA_SYNC_LOST,                     /*!< LE Audio PA sync lost event */
    ESP_BT_AUDIO_EVENT_UNICAST_REJECTED,                 /*!< Unicast rejected an acceptor, the event data is esp_bt_audio_event_unicast_rejected_t */
    ESP_BT_AUDIO_EVENT_MIC_MUTE,                         /*!< Microphone mute changed, the event data is esp_bt_audio_event_mic_mute_t */
} esp_bt_audio_event_t;

/**
 * @brief  Why a unicast acceptor was left out of the start
 */
typedef enum {
    ESP_BT_AUDIO_UNICAST_REJECT_CONTEXT_UNKNOWN = 0, /*!< Available or Supported Audio Contexts were not discovered */
    ESP_BT_AUDIO_UNICAST_REJECT_CONTEXT_UNAVAILABLE, /*!< The use-case context is supported but not currently available */
    ESP_BT_AUDIO_UNICAST_REJECT_CODEC,               /*!< No sink PAC record contains the codec configuration that will be applied */
    ESP_BT_AUDIO_UNICAST_REJECT_LOCATION,            /*!< Sink Audio Locations do not include a channel this acceptor would carry */
} esp_bt_audio_unicast_reject_reason_t;

/**
 * @brief  Classic profile state changed event data
 *
 * @note  A2DP and HFP report all four profile states. AVRCP and PBAP report
 *       connected and disconnected states because their backends expose no
 *       intermediate transition callbacks.
 */
typedef struct {
    esp_bt_audio_role_t                   role;     /*!< Local Classic profile role */
    esp_bt_audio_classic_profile_state_t  state;    /*!< Profile connection state */
    uint8_t                               addr[6];  /*!< Remote address, MSB-first */
    uint32_t                              reason;   /*!< Backend status or disconnection reason, zero when unavailable */
} esp_bt_audio_event_classic_profile_st_t;

/**
 * @brief  LE peer state changed event data
 */
typedef struct {
    esp_bt_audio_le_peer_state_t  state;        /*!< LE peer lifecycle state */
    uint8_t                       addr[6];      /*!< Remote address, LSB-first */
    uint16_t                      conn_handle;  /*!< LE ACL handle, or UINT16_MAX before ACL establishment */
    int32_t                       reason;       /*!< Host, controller, or security status; zero on success */
} esp_bt_audio_event_le_peer_st_t;

/**
 * @brief  LE service discovery state changed event data
 */
typedef struct {
    uint16_t                                   conn_handle;  /*!< LE ACL handle */
    esp_bt_audio_le_service_discovery_state_t  state;        /*!< Current service discovery state */
    int32_t                                    status;       /*!< Backend status, zero on success */
} esp_bt_audio_event_le_service_discovery_st_t;

/**
 * @brief  Data discovered for a remote TMAP capability
 */
typedef struct {
    uint32_t  roles;  /*!< ESP_BLE_AUDIO_TMAP_ROLE_* bits reported by remote TMAS */
} esp_bt_audio_le_remote_tmap_capability_data_t;

/**
 * @brief  Capability-specific data discovered for a remote LE Audio peer
 */
typedef union {
    esp_bt_audio_le_remote_tmap_capability_data_t  tmap;  /*!< Data for ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP */
} esp_bt_audio_le_remote_capability_data_t;

/**
 * @brief  Remote LE capability state changed event data
 */
typedef struct {
    uint16_t                                  conn_handle;  /*!< LE ACL handle */
    esp_bt_audio_le_remote_capability_t       capability;   /*!< Remote capability whose state changed */
    esp_bt_audio_le_capability_state_t        state;        /*!< Current discovery state */
    int32_t                                   status;       /*!< Backend status; zero for available, unavailable or skipped */
    esp_bt_audio_le_remote_capability_data_t  data;         /*!< Capability-specific data; valid when state is available */
} esp_bt_audio_event_le_remote_capability_st_t;

/**
 * @brief  Remote LE capability discovery snapshot
 */
typedef struct {
    uint16_t  conn_handle;     /*!< LE ACL handle */
    uint32_t  attempted;       /*!< Remote capabilities included in discovery */
    uint32_t  available;       /*!< Successfully discovered remote capabilities */
    uint32_t  unavailable;     /*!< Optional remote capabilities not found */
    uint32_t  failed;          /*!< Remote capabilities whose discovery failed */
    uint32_t  skipped;         /*!< Capabilities whose discovery was skipped (prerequisite missing) */
    uint32_t  tmap_role_mask;  /*!< ESP_BLE_AUDIO_TMAP_ROLE_* bits reported by remote TMAS */
} esp_bt_audio_le_remote_capability_snapshot_t;

/**
 * @brief  Stream state changed event data
 *
 * @note  `stream_handle` is borrowed and remains valid only until the event callback returns.
 *        Call esp_bt_audio_stream_retain() during the callback before storing it, and pair
 *        every successful retain with esp_bt_audio_stream_release().
 */
typedef struct {
    esp_bt_audio_stream_handle_t  stream_handle;  /*!< Borrowed stream handle, valid only during the event callback;
                                                       retain it to store beyond the callback */
    esp_bt_audio_stream_state_t   state;          /*!< Stream state */
} esp_bt_audio_event_stream_st_t;

/**
 * @brief  Media control command received event data
 */
typedef struct {
    esp_bt_audio_media_ctrl_cmd_t  cmd;  /*!< Media control command */
} esp_bt_audio_event_media_ctrl_t;

/**
 * @brief  Playback state changed event data
 */
typedef struct {
    uint32_t  event;  /*!< Playback event: `esp_bt_audio_playback_event_mask_t` */
    union {
        uint32_t  play_status;  /*!< Playback status, data for `ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE` */
        uint32_t  position;     /*!< Playback position in milliseconds, data for `ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED` */
    } evt_param;
} esp_bt_audio_event_playback_st_t;

/**
 * @brief  Playback metadata event data
 */
typedef struct {
    uint32_t  type;    /*!< Metadata type: `esp_bt_audio_playback_metadata_mask_t`*/
    uint32_t  length;  /*!< Metadata value length */
    uint8_t  *value;   /*!< Metadata value */
} esp_bt_audio_event_playback_metadata_t;

/**
 * @brief  Absolute volume set event data
 */
typedef struct {
    esp_bt_audio_stream_context_t  context;  /*!< Audio context */
    bool                           mute;     /*!< Volume mute state: true if muted */
    uint8_t                        vol;      /*!< Volume level */
} esp_bt_audio_event_vol_absolute_t;

/**
 * @brief  Relative volume set event data
 */
typedef struct {
    esp_bt_audio_stream_context_t  context;  /*!< Audio context */
    bool                           up_down;  /*!< Volume up/down direction: true: up, false: down */
} esp_bt_audio_event_vol_relative_t;

/**
 * @brief  Unicast rejected one acceptor
 *
 *         Posted when CAP admission fails for a connected acceptor. The start
 *         continues with any acceptor that did pass. When none pass, the
 *         start is aborted.
 */
typedef struct {
    uint16_t                              conn_handle;  /*!< LE ACL handle of the rejected acceptor */
    esp_bt_audio_unicast_reject_reason_t  reason;       /*!< Why this acceptor was rejected */
} esp_bt_audio_event_unicast_rejected_t;

/**
 * @brief  Microphone mute state changed
 *
 *         Posted when the local MICP Microphone Device reports its mute value,
 *         including a remote write and the completion of a local mute change.
 */
typedef struct {
    esp_bt_audio_mic_mute_state_t  mute;  /*!< Microphone mute state */
} esp_bt_audio_event_mic_mute_t;

/**
 * @brief  Callback function type for Bluetooth events
 *
 * @note  The callback is invoked synchronously in the context that reports the
 *         event; there is no dedicated event-dispatch task. Return promptly and
 *         do not block or call APIs that may wait on the same Bluetooth host or
 *         profile task. `esp_bt_audio_deinit()` waits for an active callback to
 *         return. Calling it from this callback returns ESP_ERR_INVALID_STATE
 *         and does not change lifecycle state.
 *
 * @note  The callback is not ISR-safe. `event_data` and any memory referenced
 *         by it remain valid only until the callback returns. Deep-copy ordinary
 *         payloads before queuing them. For stream events, retain `stream_handle`
 *         during the callback and release it after asynchronous use.
 *
 * @param[in]  event       Event ID
 * @param[in]  event_data  Pointer to callback-scoped event data
 * @param[in]  user_data   User data pointer
 */
typedef void (*esp_bt_audio_event_cb_t)(esp_bt_audio_event_t event, void *event_data, void *user_data);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
