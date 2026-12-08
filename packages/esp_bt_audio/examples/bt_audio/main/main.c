/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include "esp_bt_hub.h"
#if CONFIG_BT_CLASSIC_ENABLED
#include "esp_bt_hub_classic.h"
#include "esp_gap_bt_api.h"
#endif  /* CONFIG_BT_CLASSIC_ENABLED */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
#include "esp_bt_audio_classic.h"
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
#include "esp_bt_audio_le.h"
#include "esp_ble_audio_defs.h"
#include "esp_ble_audio_tmap_api.h"
#if CONFIG_BT_BLE_ENABLED
#include "esp_gap_ble_api.h"
#elif CONFIG_BT_NIMBLE_ENABLED
#include "host/ble_gap.h"
#endif  /* CONFIG_BT_BLE_ENABLED */
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
#include "esp_bt_hub_le.h"
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_event.h"
#include "esp_bt_audio_media.h"
#include "esp_bt_audio_playback.h"
#include "esp_bt_audio_stream.h"
#include "esp_bt_audio_tel.h"
#include "esp_bt_audio_pb.h"
#include "esp_bt_audio.h"
#include "esp_gmf_pool.h"

#include "esp_codec_dev.h"
#include "esp_codec_dev_types.h"
#include "esp_board_manager.h"
#include "esp_board_manager_defs.h"
#include "dev_audio_codec.h"
#ifdef CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
#include "esp_board_device.h"
#include "dev_display_lcd.h"
#endif  /* CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT */

#if CONFIG_EXAMPLE_BT_UI_ENABLE
#include "bt_ui.h"
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */

#include "cmd_reg.h"
#include "pool_reg.h"
#include "stream_proc.h"
#include "codec_defs.h"

#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
#define APP_LE_RECONNECT_RETRY_MS  3000
#define APP_LE_CONNECT_TIMEOUT_MS  10000
#define APP_LE_SCAN_TIMEOUT_MS     20000
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */

#define PHONEBOOK_ENTRY_LOG_BUF_SIZE  512
#define APP_CTRL_QUEUE_SIZE           12
#define APP_CTRL_TASK_STACK_SIZE      3072
#define APP_CTRL_TASK_PRIO            5
#define APP_CTRL_TASK_CORE_ID         0
#define APP_HOST_CLIENT_NAME          "bt_audio_example"
#if CONFIG_GMF_EXAMPLE_A2DP_SOURCE && !CONFIG_GMF_EXAMPLE_HFP_AG && !CONFIG_GMF_EXAMPLE_HFP_HF
#define APP_CLASSIC_DISCOVERABLE  ESP_BT_HUB_DISCOVERABLE_NONE
#else
#define APP_CLASSIC_DISCOVERABLE  ESP_BT_HUB_DISCOVERABLE_GENERAL
#endif  /* CONFIG_GMF_EXAMPLE_A2DP_SOURCE && !CONFIG_GMF_EXAMPLE_HFP_AG && !CONFIG_GMF_EXAMPLE_HFP_HF */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
#define APP_LE_MAX_TRACKED_PEERS  4
#define APP_LE_PEER_HANDLE_EMPTY  0xFFFF
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */

static const char *TAG = "BT_AUD_EXAMPLE";

#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
typedef enum {
    APP_LE_RECONNECT_IDLE,
    APP_LE_RECONNECT_SCANNING,
    APP_LE_RECONNECT_CONNECTING,
} app_le_reconnect_state_t;
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */

/**
 * @brief  Runtime state of the Bluetooth audio example
 */
typedef struct {
    esp_bt_hub_client_handle_t   host_client;                 /*!< Bluetooth host client */
    esp_bt_hub_gap_sub_handle_t  classic_gap_sub;             /*!< Classic GAP subscription */
    esp_bt_hub_gap_sub_handle_t  le_gap_sub;                  /*!< LE GAP subscription */
    esp_gmf_pool_handle_t        pool;                        /*!< GMF element pool */
    QueueHandle_t                ctrl_queue;                  /*!< Application control queue */
    bool                         phone_connected;             /*!< True while the active peer is connected */
    esp_bt_audio_tech_t          active_connected_tech;       /*!< Technology of the active connection */
    uint32_t                     classic_connected_profiles;  /*!< Connected Classic profile roles */
    uint8_t                      le_connected_peers;          /*!< Number of connected LE peers */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    bool      le_adv_withdrawn;                           /*!< LE advertising was turned off for a connecting peer */
    uint16_t  le_peer_handles[APP_LE_MAX_TRACKED_PEERS];  /*!< Conn handles counted in le_connected_peers */
#endif                                                    /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
    esp_timer_handle_t        le_reconnect_timer;        /*!< LE bonded-peer reconnect retry timer */
    esp_timer_handle_t        le_connect_timeout_timer;  /*!< LE connection attempt timeout timer */
    app_le_reconnect_state_t  le_reconnect_state;        /*!< Current bonded-peer reconnect state */
    uint32_t                  le_reconnect_attempt;      /*!< Monotonic reconnect attempt identifier */
    uint8_t                   le_connection_count;       /*!< Active LE audio connection count */
    uint8_t                   le_reconnect_target[6];    /*!< Peer address of the current reconnect */
#endif                                                   /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
#if CONFIG_EXAMPLE_BT_UI_ENABLE
    bt_ui_t *ui;                   /*!< On-device UI instance */
    char     playback_title[96];   /*!< Cached playback title */
    char     playback_artist[96];  /*!< Cached playback artist */
#endif                             /* CONFIG_EXAMPLE_BT_UI_ENABLE */
} bt_audio_app_t;

static bt_audio_app_t *s_app;

static const char *media_ctrl_cmd_str[] = {
    "UNKNOWN",
    "PLAY",
    "PAUSE",
    "STOP",
    "NEXT",
    "PREV",
};
static const char *playback_metadata_type_str[] = {
    "TITLE",
    "ARTIST",
    "ALBUM",
    "TRACK_NUM",
    "NUM_TRACKS",
    "GENRE",
    "PLAYING_TIME",
    "COVER_ART",
    "PLAYER_NAME",
};

static const char *call_state_str[] = {
    "INACTIVE",
    "INCOMING",
    "DIALING",
    "ALERTING",
    "ACTIVE",
    "LOCALLY_HELD",
    "REMOTELY_HELD",
    "LOCALLY_AND_REMOTELY_HELD",
    "UNKNOWN",
};

static const char *tel_event_str[] = {
    "BATTERY",
    "SIGNAL_STRENGTH",
    "ROAMING",
    "NETWORK",
    "OPERATOR",
    "UNKNOWN",
};

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
static const char *le_audio_locations_to_str(uint32_t locations)
{
    if ((locations & (ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT | ESP_BT_AUDIO_AUDIO_LOC_FRONT_RIGHT)) ==
        (ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT | ESP_BT_AUDIO_AUDIO_LOC_FRONT_RIGHT)) {
        return "Front left/right";
    }
    if (locations & ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT) {
        return "Front left";
    }
    if (locations & ESP_BT_AUDIO_AUDIO_LOC_FRONT_RIGHT) {
        return "Front right";
    }
    return "None";
}

static void app_le_peer_track(uint16_t conn_handle)
{
    for (size_t i = 0; i < APP_LE_MAX_TRACKED_PEERS; i++) {
        if (s_app->le_peer_handles[i] == conn_handle) {
            return;
        }
    }
    for (size_t i = 0; i < APP_LE_MAX_TRACKED_PEERS; i++) {
        if (s_app->le_peer_handles[i] == APP_LE_PEER_HANDLE_EMPTY) {
            s_app->le_peer_handles[i] = conn_handle;
            s_app->le_connected_peers++;
            return;
        }
    }
    ESP_LOGW(TAG, "LE peer tracking table full");
}

static bool app_le_peer_untrack(uint16_t conn_handle)
{
    for (size_t i = 0; i < APP_LE_MAX_TRACKED_PEERS; i++) {
        if (s_app->le_peer_handles[i] == conn_handle) {
            s_app->le_peer_handles[i] = APP_LE_PEER_HANDLE_EMPTY;
            if (s_app->le_connected_peers > 0) {
                s_app->le_connected_peers--;
            }
            return true;
        }
    }
    return false;
}
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */

typedef enum {
    VOLUME_CTRL_CMD_ABSOLUTE,
    VOLUME_CTRL_CMD_RELATIVE,
} volume_ctrl_cmd_type_t;

typedef struct {
    volume_ctrl_cmd_type_t         type;
    uint8_t                        vol;
    bool                           mute;
    bool                           up_down;
    esp_bt_audio_stream_context_t  context;
} volume_ctrl_cmd_t;

/**
 * @brief  Auto-connect request copied from a GAP callback
 */
typedef struct {
    esp_bt_audio_tech_t  tech;                               /*!< Bluetooth technology */
    char                 name[ESP_BT_HUB_MAX_DEV_NAME_LEN];  /*!< Discovered device name */
    uint8_t              addr[6];                            /*!< Discovered device address */
    uint8_t              addr_type;                          /*!< LE address type */
} app_auto_connect_request_t;

typedef enum {
    APP_CTRL_MSG_VOLUME,
    APP_CTRL_MSG_CONNECTABLE_RESTORE,
    APP_CTRL_MSG_CONNECTABLE_DISABLE_PEER,
    APP_CTRL_MSG_AUTO_CONNECT,
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
    APP_CTRL_MSG_LE_RECONNECT_SCAN,
    APP_CTRL_MSG_LE_RECONNECT_SCAN_COMPLETE,
    APP_CTRL_MSG_LE_RECONNECT_CONNECT,
    APP_CTRL_MSG_LE_RECONNECT_TIMEOUT,
    APP_CTRL_MSG_LE_RECONNECT_FAILED,
    APP_CTRL_MSG_LE_CONNECTION_STATE,
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
} app_ctrl_msg_id_t;

#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
/**
 * @brief  LE bonded-peer reconnect candidate
 */
typedef struct {
    uint8_t  addr[6];    /*!< Peer address in LSB-first order */
    uint8_t  addr_type;  /*!< Peer address type */
} app_le_reconnect_candidate_t;
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */

typedef union {
    volume_ctrl_cmd_t           volume;
    esp_bt_audio_tech_t         tech;
    app_auto_connect_request_t  auto_connect;
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
    app_le_reconnect_candidate_t     le_candidate;
    esp_bt_audio_event_le_peer_st_t  le_peer;
    uint32_t                         le_attempt;
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
} app_ctrl_msg_data_t;

typedef struct {
    app_ctrl_msg_id_t    msg_id;
    app_ctrl_msg_data_t  msg_data;
} app_ctrl_msg_t;

static inline const char *media_ctrl_cmd_to_str(esp_bt_audio_media_ctrl_cmd_t cmd)
{
    return media_ctrl_cmd_str[cmd];
}

static inline const char *playback_metadata_type_to_str(uint32_t type)
{
    return playback_metadata_type_str[__builtin_ctz(type)];
}

static inline const char *call_state_to_str(esp_bt_audio_call_state_t state)
{
    unsigned i = (unsigned)state;
    return call_state_str[i < sizeof(call_state_str) / sizeof(call_state_str[0]) ? i : (sizeof(call_state_str) / sizeof(call_state_str[0]) - 1)];
}

static inline const char *tel_event_to_str(esp_bt_audio_tel_event_t type)
{
    unsigned i = (unsigned)type;
    return tel_event_str[i < sizeof(tel_event_str) / sizeof(tel_event_str[0]) ? i : (sizeof(tel_event_str) / sizeof(tel_event_str[0]) - 1)];
}

static bool app_ctrl_send_cmd(app_ctrl_msg_id_t msg_id, const app_ctrl_msg_data_t *msg_data)
{
    if (s_app->ctrl_queue == NULL) {
        ESP_LOGE(TAG, "App control task is not initialized");
        return false;
    }

    app_ctrl_msg_t msg = {
        .msg_id = msg_id,
    };
    if (msg_data) {
        msg.msg_data = *msg_data;
    }

    if (xQueueSend(s_app->ctrl_queue, &msg, 0) != pdTRUE) {
        ESP_LOGW(TAG, "App control queue full, drop msg %d", msg_id);
        return false;
    }
    return true;
}

static bool volume_ctrl_post_cmd(const volume_ctrl_cmd_t *cmd)
{
    app_ctrl_msg_data_t msg_data = {
        .volume = *cmd,
    };
    return app_ctrl_send_cmd(APP_CTRL_MSG_VOLUME, &msg_data);
}

static bool app_auto_connect_post(esp_bt_audio_tech_t tech, const char *name,
                                  const uint8_t *bda, uint8_t addr_type)
{
    app_ctrl_msg_data_t msg_data = {
        .auto_connect = {
            .tech = tech,
            .addr_type = addr_type,
        },
    };
    snprintf(msg_data.auto_connect.name, sizeof(msg_data.auto_connect.name), "%s", name);
    memcpy(msg_data.auto_connect.addr, bda, sizeof(msg_data.auto_connect.addr));
    return app_ctrl_send_cmd(APP_CTRL_MSG_AUTO_CONNECT, &msg_data);
}

static void app_auto_connect(const app_auto_connect_request_t *request)
{
    esp_err_t ret = ESP_FAIL;

    cli_bt_discovery_stop();
#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_A2DP_SOURCE
    if (request->tech == ESP_BT_AUDIO_TECH_CLASSIC) {
        ret = esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, (uint8_t *)request->addr);
    }
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_A2DP_SOURCE */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    if (request->tech == ESP_BT_AUDIO_TECH_LE) {
        ret = esp_bt_audio_le_connect(request->addr_type, request->addr, CONFIG_GMF_EXAMPLE_LE_SCAN_TIMEOUT_MS);
    }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */

    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Connecting to %s...", request->name);
    } else {
        ESP_LOGE(TAG, "Failed to connect to %s: %s", request->name, esp_err_to_name(ret));
    }
}

static void bt_audio_restore_connectable(esp_bt_audio_tech_t disconnected_tech)
{
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
    {
        esp_err_t ret = esp_bt_hub_classic_scan_mode_set(s_app->host_client, true, APP_CLASSIC_DISCOVERABLE);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Restore Classic scan mode failed: %s", esp_err_to_name(ret));
        }
    }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    if (s_app->le_adv_withdrawn) {
        s_app->le_adv_withdrawn = false;
        ESP_LOGI(TAG, "Restore LE advertising after %s peer disconnect",
                 disconnected_tech == ESP_BT_AUDIO_TECH_CLASSIC ? "Classic" : "LE");
        esp_err_t ret = esp_bt_audio_le_set_advertising(true);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Restore LE advertising failed: %s", esp_err_to_name(ret));
        }
    }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
}

static void bt_audio_disable_peer_connectable(esp_bt_audio_tech_t tech)
{
    if (tech == ESP_BT_AUDIO_TECH_CLASSIC) {
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
        s_app->le_adv_withdrawn = true;
        esp_err_t ret = esp_bt_audio_le_set_advertising(false);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Disable LE advertising failed: %s", esp_err_to_name(ret));
        }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
    } else if (tech == ESP_BT_AUDIO_TECH_LE) {
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
        esp_err_t ret = esp_bt_hub_classic_scan_mode_set(s_app->host_client, false, ESP_BT_HUB_DISCOVERABLE_NONE);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Disable Classic scan mode failed: %s", esp_err_to_name(ret));
        }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */
    }
}

static esp_err_t volume_ctrl_get_codec(dev_audio_codec_handles_t **codec_handle);

static void app_ctrl_handle_volume(const volume_ctrl_cmd_t *cmd)
{
    dev_audio_codec_handles_t *codec_handle = NULL;
    if (volume_ctrl_get_codec(&codec_handle) != ESP_OK) {
        return;
    }

    switch (cmd->type) {
        case VOLUME_CTRL_CMD_ABSOLUTE:
            ESP_LOGI(TAG, "Set absolute volume: vol %d, mute %d, context %d", cmd->vol, cmd->mute, cmd->context);
            esp_codec_dev_set_out_vol(codec_handle->codec_dev, cmd->mute ? 0 : cmd->vol);
            break;
        case VOLUME_CTRL_CMD_RELATIVE: {
            int current_volume = 0;
            esp_codec_dev_get_out_vol(codec_handle->codec_dev, &current_volume);
            current_volume = cmd->up_down ?
                             ((current_volume >= 90) ? 100 : current_volume + 10) :
                             ((current_volume <= 10) ? 0 : current_volume - 10);
            esp_codec_dev_set_out_vol(codec_handle->codec_dev, current_volume);
            ESP_LOGI(TAG, "Set relative volume: up_down %d, context %d, volume %d",
                     cmd->up_down, cmd->context, current_volume);
            break;
        }
        default:
            ESP_LOGW(TAG, "Unknown volume control action %d", cmd->type);
            break;
    }
}

#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
static void app_le_reconnect_timer_cb(void *arg)
{
    app_ctrl_send_cmd(APP_CTRL_MSG_LE_RECONNECT_SCAN, NULL);
}

static void app_le_connect_timeout_timer_cb(void *arg)
{
    app_ctrl_msg_data_t msg_data = {
        .le_attempt = s_app->le_reconnect_attempt,
    };
    app_ctrl_send_cmd(APP_CTRL_MSG_LE_RECONNECT_TIMEOUT, &msg_data);
}

static void app_le_reconnect_schedule(uint32_t delay_ms)
{
    if (!s_app->le_reconnect_timer) {
        return;
    }
    esp_timer_stop(s_app->le_reconnect_timer);
    esp_err_t ret = esp_timer_start_once(s_app->le_reconnect_timer, (uint64_t)delay_ms * 1000ULL);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Schedule LE reconnect failed: %s", esp_err_to_name(ret));
    }
}

static void app_le_connect_timeout_schedule(uint32_t delay_ms)
{
    if (!s_app->le_connect_timeout_timer) {
        return;
    }
    esp_timer_stop(s_app->le_connect_timeout_timer);
    esp_err_t ret = esp_timer_start_once(s_app->le_connect_timeout_timer, (uint64_t)delay_ms * 1000ULL);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Schedule LE connect timeout failed: %s", esp_err_to_name(ret));
    }
}

static void app_le_reconnect_scan(void)
{
    if (s_app->le_connection_count > 0 ||
        s_app->le_reconnect_state != APP_LE_RECONNECT_IDLE) {
        return;
    }
    size_t bond_count = 0;
    if (esp_bt_hub_le_bond_count(&bond_count) != ESP_OK || bond_count == 0) {
        ESP_LOGI(TAG, "No bonded LE Audio peer to reconnect");
        return;
    }

    esp_bt_audio_le_set_advertising(true);
    esp_err_t ret = esp_bt_audio_le_scan_start(APP_LE_SCAN_TIMEOUT_MS);
    if (ret == ESP_OK) {
        esp_timer_stop(s_app->le_reconnect_timer);
        s_app->le_reconnect_state = APP_LE_RECONNECT_SCANNING;
        ESP_LOGI(TAG, "Scanning for bonded LE Audio peers");
    } else {
        ESP_LOGW(TAG, "Start bonded-peer scan failed: %s", esp_err_to_name(ret));
        app_le_reconnect_schedule(APP_LE_RECONNECT_RETRY_MS);
    }
}

static void app_le_reconnect_scan_complete(void)
{
    if (s_app->le_reconnect_state != APP_LE_RECONNECT_SCANNING ||
        s_app->le_connection_count > 0) {
        return;
    }
    s_app->le_reconnect_state = APP_LE_RECONNECT_IDLE;
    app_le_reconnect_scan();
}

static void app_le_reconnect_connect(const app_le_reconnect_candidate_t *candidate)
{
    if (s_app->le_connection_count > 0 ||
        s_app->le_reconnect_state != APP_LE_RECONNECT_SCANNING) {
        return;
    }

    s_app->le_reconnect_state = APP_LE_RECONNECT_CONNECTING;
    s_app->le_reconnect_attempt++;
    memcpy(s_app->le_reconnect_target, candidate->addr, sizeof(s_app->le_reconnect_target));
    esp_bt_audio_le_scan_stop();
    esp_bt_audio_le_set_advertising(false);
    vTaskDelay(pdMS_TO_TICKS(100));

    ESP_LOGI(TAG, "Reconnect bonded LE Audio peer (LSB-first) %02x:%02x:%02x:%02x:%02x:%02x",
             candidate->addr[0], candidate->addr[1], candidate->addr[2],
             candidate->addr[3], candidate->addr[4], candidate->addr[5]);
    esp_err_t ret = esp_bt_audio_le_connect(candidate->addr_type, candidate->addr,
                                            APP_LE_CONNECT_TIMEOUT_MS);
    if (ret == ESP_OK) {
        app_le_connect_timeout_schedule(APP_LE_CONNECT_TIMEOUT_MS);
        return;
    }

    ESP_LOGW(TAG, "Reconnect API failed: %s", esp_err_to_name(ret));
    s_app->le_reconnect_state = APP_LE_RECONNECT_IDLE;
    esp_bt_audio_le_set_advertising(true);
    app_le_reconnect_schedule(APP_LE_RECONNECT_RETRY_MS);
}

static void app_le_reconnect_timeout(uint32_t attempt)
{
    if (s_app->le_reconnect_state != APP_LE_RECONNECT_CONNECTING ||
        attempt != s_app->le_reconnect_attempt) {
        return;
    }

    ESP_LOGW(TAG, "LE reconnect attempt timed out");
    esp_bt_audio_le_connect_cancel();
    s_app->le_reconnect_state = APP_LE_RECONNECT_IDLE;
    esp_bt_audio_le_set_advertising(true);
    app_le_reconnect_schedule(APP_LE_RECONNECT_RETRY_MS);
}

static void app_le_reconnect_failed(const esp_bt_audio_event_le_peer_st_t *peer)
{
    if (s_app->le_reconnect_state != APP_LE_RECONNECT_CONNECTING ||
        memcmp(peer->addr, s_app->le_reconnect_target, sizeof(s_app->le_reconnect_target)) != 0) {
        return;
    }

    ESP_LOGW(TAG, "LE reconnect failed, reason 0x%02" PRIx32, (uint32_t)peer->reason);
    esp_timer_stop(s_app->le_connect_timeout_timer);
    s_app->le_reconnect_state = APP_LE_RECONNECT_IDLE;
    esp_bt_audio_le_set_advertising(true);
    app_le_reconnect_schedule(APP_LE_RECONNECT_RETRY_MS);
}

static void app_le_connection_state_changed(const esp_bt_audio_event_le_peer_st_t *peer)
{
    if (peer->state == ESP_BT_AUDIO_LE_PEER_STATE_ACL_CONNECTED) {
        if (s_app->le_connection_count < UINT8_MAX) {
            s_app->le_connection_count++;
        }
        s_app->le_reconnect_state = APP_LE_RECONNECT_IDLE;
        esp_timer_stop(s_app->le_reconnect_timer);
        esp_timer_stop(s_app->le_connect_timeout_timer);
        return;
    }

    if (peer->state != ESP_BT_AUDIO_LE_PEER_STATE_DISCONNECTED) {
        return;
    }

    if (s_app->le_connection_count > 0) {
        s_app->le_connection_count--;
    }
    if (s_app->le_connection_count == 0) {
        app_le_reconnect_schedule(APP_LE_RECONNECT_RETRY_MS);
    }
}
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */

static void app_ctrl_task(void *arg)
{
    app_ctrl_msg_t msg = {0};

    while (true) {
        if (xQueueReceive(s_app->ctrl_queue, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        switch (msg.msg_id) {
            case APP_CTRL_MSG_VOLUME:
                app_ctrl_handle_volume(&msg.msg_data.volume);
                break;
            case APP_CTRL_MSG_CONNECTABLE_RESTORE:
                bt_audio_restore_connectable(msg.msg_data.tech);
                break;
            case APP_CTRL_MSG_CONNECTABLE_DISABLE_PEER:
                bt_audio_disable_peer_connectable(msg.msg_data.tech);
                break;
            case APP_CTRL_MSG_AUTO_CONNECT:
                app_auto_connect(&msg.msg_data.auto_connect);
                break;
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
            case APP_CTRL_MSG_LE_RECONNECT_SCAN:
                app_le_reconnect_scan();
                break;
            case APP_CTRL_MSG_LE_RECONNECT_SCAN_COMPLETE:
                app_le_reconnect_scan_complete();
                break;
            case APP_CTRL_MSG_LE_RECONNECT_CONNECT:
                app_le_reconnect_connect(&msg.msg_data.le_candidate);
                break;
            case APP_CTRL_MSG_LE_RECONNECT_TIMEOUT:
                app_le_reconnect_timeout(msg.msg_data.le_attempt);
                break;
            case APP_CTRL_MSG_LE_RECONNECT_FAILED:
                app_le_reconnect_failed(&msg.msg_data.le_peer);
                break;
            case APP_CTRL_MSG_LE_CONNECTION_STATE:
                app_le_connection_state_changed(&msg.msg_data.le_peer);
                break;
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
            default:
                ESP_LOGW(TAG, "Unknown app control msg %d", msg.msg_id);
                break;
        }
    }
}

static void setup_app_ctrl_task(void)
{
    if (s_app->ctrl_queue) {
        return;
    }

    s_app->ctrl_queue = xQueueCreate(APP_CTRL_QUEUE_SIZE, sizeof(app_ctrl_msg_t));
    if (s_app->ctrl_queue == NULL) {
        ESP_LOGE(TAG, "Create app control command queue failed");
        return;
    }

    BaseType_t ret = xTaskCreatePinnedToCoreWithCaps(app_ctrl_task, "app_ctrl_task", APP_CTRL_TASK_STACK_SIZE,
                                                     NULL, APP_CTRL_TASK_PRIO, NULL, APP_CTRL_TASK_CORE_ID,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Create app control task failed");
        vQueueDelete(s_app->ctrl_queue);
        s_app->ctrl_queue = NULL;
    }
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
    if (s_app->ctrl_queue) {
        esp_timer_create_args_t timer_args = {
            .callback = app_le_reconnect_timer_cb,
            .name = "le_app_reconnect",
        };
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_app->le_reconnect_timer));
        timer_args.callback = app_le_connect_timeout_timer_cb;
        timer_args.name = "le_app_connect_timeout";
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_app->le_connect_timeout_timer));
    }
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
}

static esp_err_t volume_ctrl_get_codec(dev_audio_codec_handles_t **codec_handle)
{
    esp_err_t ret = esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_DAC, (void **)codec_handle);
    if (ret != ESP_OK || *codec_handle == NULL || (*codec_handle)->codec_dev == NULL) {
        ESP_LOGE(TAG, "Failed to get audio DAC handle: %s", esp_err_to_name(ret));
        return ret == ESP_OK ? ESP_ERR_INVALID_STATE : ret;
    }
    return ESP_OK;
}

#if CONFIG_EXAMPLE_BT_UI_ENABLE
static void on_dial_cb(const char *number, void *ctx)
{
    if (number == NULL || number[0] == '\0') {
        return;
    }
    esp_err_t ret = esp_bt_audio_call_dial(number);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Dial failed: %s", esp_err_to_name(ret));
    }
}

static void on_end_call_cb(void *ctx)
{
    esp_err_t ret = esp_bt_audio_call_reject(0);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "End call failed: %s", esp_err_to_name(ret));
    }
}

static void on_answer_call_cb(void *ctx)
{
    esp_err_t ret = esp_bt_audio_call_answer(0);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Answer call failed: %s", esp_err_to_name(ret));
    }
}

static void on_play_pause_cb(bool want_play, void *ctx)
{
    esp_err_t ret = want_play ? esp_bt_audio_playback_play() : esp_bt_audio_playback_pause();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Playback %s failed: %s", want_play ? "play" : "pause", esp_err_to_name(ret));
    }
}

static void on_prev_cb(void *ctx)
{
    esp_err_t ret = esp_bt_audio_playback_prev();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Playback prev failed: %s", esp_err_to_name(ret));
    }
}

static void on_next_cb(void *ctx)
{
    esp_err_t ret = esp_bt_audio_playback_next();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Playback next failed: %s", esp_err_to_name(ret));
    }
}
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */

static esp_err_t setup_device_name(char *device_name, size_t device_name_size)
{
    int written = snprintf(device_name, device_name_size, "%s", CONFIG_GMF_EXAMPLE_BT_DEVICE_NAME);
    if (written < 0 || (size_t)written >= device_name_size) {
        return ESP_ERR_INVALID_SIZE;
    }

#if CONFIG_GMF_EXAMPLE_BT_DEVICE_NAME_APPEND_MAC
    uint8_t mac[6] = {0};
    char default_name[ESP_BT_HUB_MAX_DEV_NAME_LEN] = {0};

    written = snprintf(default_name, sizeof(default_name), "%s", device_name);
    if (written < 0 || (size_t)written >= sizeof(default_name)) {
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t ret = esp_read_mac(mac, ESP_MAC_BT);
    if (ret != ESP_OK) {
        return ret;
    }

    written = snprintf(device_name, device_name_size, "%s_%02X%02X", default_name, mac[4], mac[5]);
    if (written < 0 || (size_t)written >= device_name_size) {
        return ESP_ERR_INVALID_SIZE;
    }
#endif  /* CONFIG_GMF_EXAMPLE_BT_DEVICE_NAME_APPEND_MAC */
    return ESP_OK;
}

#if CONFIG_GMF_EXAMPLE_LE_COORDINATE_SET_SIZE > 1
static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static void bytes_from_hex(const char *hex, uint8_t *out, size_t out_len)
{
    if (hex == NULL || out == NULL || out_len == 0) {
        return;
    }

    memset(out, 0, out_len);
    size_t hex_len = strlen(hex);
    for (size_t i = 0; i < out_len; i++) {
        if ((i * 2 + 1) < hex_len) {
            int high = hex_nibble(hex[i * 2]);
            int low = hex_nibble(hex[i * 2 + 1]);
            if (high >= 0 && low >= 0) {
                out[i] = (uint8_t)((high << 4) | low);
            }
        }
    }
}
#endif  /* CONFIG_GMF_EXAMPLE_LE_COORDINATE_SET_SIZE > 1 */

#if CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS
static void bytes_from_string(const char *str, uint8_t *out, size_t out_len)
{
    if (str == NULL || out == NULL || out_len == 0) {
        return;
    }

    memset(out, 0, out_len);
    memcpy(out, str, strnlen(str, out_len));
}

static esp_bt_audio_le_bsrc_lc3_preset_t bsrc_lc3_preset(void)
{
#if CONFIG_GMF_EXAMPLE_LE_BSRC_SAMPLE_RATE_16K
    return ESP_BT_AUDIO_LE_BSRC_LC3_PRESET_16KHZ_10MS_40B_HQ;
#elif CONFIG_GMF_EXAMPLE_LE_BSRC_SAMPLE_RATE_44_1K
    return ESP_BT_AUDIO_LE_BSRC_LC3_PRESET_44_1KHZ_10MS_130B_HQ;
#else
    return ESP_BT_AUDIO_LE_BSRC_LC3_PRESET_48KHZ_10MS_155B_HQ;
#endif  /* CONFIG_GMF_EXAMPLE_LE_BSRC_SAMPLE_RATE_16K */
}

static const char *bsrc_sample_rate_str(esp_bt_audio_le_bsrc_lc3_preset_t preset)
{
    switch (preset) {
        case ESP_BT_AUDIO_LE_BSRC_LC3_PRESET_16KHZ_10MS_40B_HQ:
            return "16000 Hz";
        case ESP_BT_AUDIO_LE_BSRC_LC3_PRESET_44_1KHZ_10MS_130B_HQ:
            return "44100 Hz";
        case ESP_BT_AUDIO_LE_BSRC_LC3_PRESET_48KHZ_10MS_155B_HQ:
            return "48000 Hz";
        default:
            return "unknown";
    }
}
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS */

static void setup_bt_audio_config_from_kconfig(esp_bt_audio_config_t *bt_config)
{
    if (bt_config == NULL) {
        return;
    }

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
#if CONFIG_GMF_EXAMPLE_A2DP_SOURCE
    bt_config->classic.roles = ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC;
#elif CONFIG_GMF_EXAMPLE_A2DP_SINK
    bt_config->classic.roles = ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK;
#else
    bt_config->classic.roles = 0;
#endif  /* CONFIG_GMF_EXAMPLE_A2DP_SOURCE */
#if CONFIG_GMF_EXAMPLE_HFP_HF
    bt_config->classic.roles |= ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF;
#endif  /* CONFIG_GMF_EXAMPLE_HFP_HF */
#if CONFIG_GMF_EXAMPLE_HFP_AG
    bt_config->classic.roles |= ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG;
#endif  /* CONFIG_GMF_EXAMPLE_HFP_AG */
#if CONFIG_GMF_EXAMPLE_AVRC_CT
    bt_config->classic.roles |= ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_CT;
#endif  /* CONFIG_GMF_EXAMPLE_AVRC_CT */
#if CONFIG_GMF_EXAMPLE_AVRC_TG
    bt_config->classic.roles |= ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_TG;
#endif  /* CONFIG_GMF_EXAMPLE_AVRC_TG */
#if CONFIG_GMF_EXAMPLE_PBAP_PCE
    bt_config->classic.roles |= ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE;
#endif  /* CONFIG_GMF_EXAMPLE_PBAP_PCE */
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    bt_config->le.user_case = ESP_BT_AUDIO_LE_USER_CASE_TMAP;
    bt_config->le.roles = 0;
#if CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_CT
    bt_config->le.roles |= ESP_BLE_AUDIO_TMAP_ROLE_CT;
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_CT */
#if CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMR
    bt_config->le.roles |= ESP_BLE_AUDIO_TMAP_ROLE_UMR;
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMR */
#if CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMR
    bt_config->le.roles |= ESP_BLE_AUDIO_TMAP_ROLE_BMR;
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMR */
#if CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS
    bt_config->le.roles |= ESP_BLE_AUDIO_TMAP_ROLE_BMS;
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS */
#if CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMS
    bt_config->le.roles |= ESP_BLE_AUDIO_TMAP_ROLE_UMS;
    bt_config->le.max_unicast_members = CONFIG_GMF_EXAMPLE_LE_UNICAST_MAX_MEMBERS;
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMS */

#if CONFIG_GMF_EXAMPLE_LE_LOCATION_FRONT_LEFT_RIGHT
    bt_config->le.snk_cnt = 2;
#else
    bt_config->le.snk_cnt = 1;
#endif  /* CONFIG_GMF_EXAMPLE_LE_LOCATION_FRONT_LEFT_RIGHT */
#if CONFIG_GMF_EXAMPLE_LE_SOURCE_ENABLE
    bt_config->le.src_cnt = 1;
#else
    bt_config->le.src_cnt = 0;
#endif  /* CONFIG_GMF_EXAMPLE_LE_SOURCE_ENABLE */

    bool pacs_needed = (bt_config->le.roles & (ESP_BLE_AUDIO_TMAP_ROLE_CT | ESP_BLE_AUDIO_TMAP_ROLE_UMR | ESP_BLE_AUDIO_TMAP_ROLE_BMR)) != 0;
    bt_config->le.pacs.sink_enabled = pacs_needed;
    bt_config->le.pacs.sink_context_mask = pacs_needed ? ESP_BLE_AUDIO_CONTEXT_TYPE_ANY : 0;
    uint32_t le_locations = 0;
#if CONFIG_GMF_EXAMPLE_LE_LOCATION_FRONT_LEFT
    le_locations |= ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT;
#endif  /* CONFIG_GMF_EXAMPLE_LE_LOCATION_FRONT_LEFT */
#if CONFIG_GMF_EXAMPLE_LE_LOCATION_FRONT_RIGHT
    le_locations |= ESP_BT_AUDIO_AUDIO_LOC_FRONT_RIGHT;
#endif  /* CONFIG_GMF_EXAMPLE_LE_LOCATION_FRONT_RIGHT */
#if CONFIG_GMF_EXAMPLE_LE_LOCATION_FRONT_LEFT_RIGHT
    le_locations |= ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT | ESP_BT_AUDIO_AUDIO_LOC_FRONT_RIGHT;
#endif  /* CONFIG_GMF_EXAMPLE_LE_LOCATION_FRONT_LEFT_RIGHT */
    bt_config->le.pacs.sink_locations = pacs_needed ? le_locations : 0;
    bt_config->le.pacs.source_locations = pacs_needed ? le_locations : 0;
#if CONFIG_GMF_EXAMPLE_LE_SOURCE_ENABLE
    bt_config->le.pacs.source_enabled = pacs_needed;
#else
    bt_config->le.pacs.source_enabled = 0;
#endif  /* CONFIG_GMF_EXAMPLE_LE_SOURCE_ENABLE */
    bt_config->le.pacs.source_context_mask = bt_config->le.pacs.source_enabled ? ESP_BLE_AUDIO_CONTEXT_TYPE_ANY : 0;
    if (bt_config->le.pacs.source_enabled == 0) {
        bt_config->le.pacs.source_locations = 0;
    }

    bt_config->le.csip_set_member.coordinate_set_size = CONFIG_GMF_EXAMPLE_LE_COORDINATE_SET_SIZE;
    bt_config->le.csip_set_member.rank = CONFIG_GMF_EXAMPLE_LE_COORDINATE_SET_RANK;
#if CONFIG_GMF_EXAMPLE_LE_COORDINATE_SET_SIZE > 1
    bytes_from_hex(CONFIG_GMF_EXAMPLE_LE_CSIP_SIRK, bt_config->le.csip_set_member.sirk,
                   sizeof(bt_config->le.csip_set_member.sirk));
#endif  /* CONFIG_GMF_EXAMPLE_LE_COORDINATE_SET_SIZE > 1 */

#if CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS
    snprintf((char *)bt_config->le.bsrc.broadcast_name, sizeof(bt_config->le.bsrc.broadcast_name),
             "%s", CONFIG_GMF_EXAMPLE_LE_BSRC_NAME);
    bytes_from_string(CONFIG_GMF_EXAMPLE_LE_BSRC_CODE, bt_config->le.bsrc.broadcast_code,
                      sizeof(bt_config->le.bsrc.broadcast_code));
    bt_config->le.bsrc.stream_num = CONFIG_GMF_EXAMPLE_LE_BSRC_STREAM_NUM;
    bt_config->le.bsrc.lc3_preset = bsrc_lc3_preset();
#if CONFIG_GMF_EXAMPLE_LE_BSRC_STREAM_NUM > 1
    bt_config->le.bsrc.stream_locations[0] = ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT;
    bt_config->le.bsrc.stream_locations[1] = ESP_BT_AUDIO_AUDIO_LOC_FRONT_RIGHT;
#endif  /* CONFIG_GMF_EXAMPLE_LE_BSRC_STREAM_NUM > 1 */
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS */
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
}

static void media_ctrl_cmd_proc(esp_bt_audio_media_ctrl_cmd_t cmd)
{
    ESP_LOGI(TAG, "Media control command: %s", media_ctrl_cmd_to_str(cmd));
    switch (cmd) {
        case ESP_BT_AUDIO_MEDIA_CTRL_CMD_PLAY:
            esp_bt_audio_media_start(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, NULL);
            break;
        case ESP_BT_AUDIO_MEDIA_CTRL_CMD_PAUSE:
            esp_bt_audio_media_stop(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC);
            break;
        case ESP_BT_AUDIO_MEDIA_CTRL_CMD_STOP:
            esp_bt_audio_media_stop(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC);
            break;
        case ESP_BT_AUDIO_MEDIA_CTRL_CMD_NEXT:
#if CONFIG_GMF_EXAMPLE_A2DP_SOURCE
            local2bt_play_next();
#else
            esp_bt_audio_playback_next();
#endif  /* CONFIG_GMF_EXAMPLE_A2DP_SOURCE */
            break;
        case ESP_BT_AUDIO_MEDIA_CTRL_CMD_PREV:
#if CONFIG_GMF_EXAMPLE_A2DP_SOURCE
            local2bt_play_prev();
#else
            esp_bt_audio_playback_prev();
#endif  /* CONFIG_GMF_EXAMPLE_A2DP_SOURCE */
            break;
        default:
            ESP_LOGW(TAG, "Media control command %d not supported", cmd);
            break;
    }
}

static void playback_status_chg_proc(esp_bt_audio_event_playback_st_t *event_data)
{
    switch (event_data->event) {
        case ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE:
            ESP_LOGI(TAG, "Playback status changed: %d", event_data->evt_param.play_status);
#if CONFIG_EXAMPLE_BT_UI_ENABLE
            bt_ui_update_playback_status(s_app->ui, event_data->evt_param.play_status);
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
            break;
        case ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE:
            ESP_LOGI(TAG, "Track changed, requesting metadata");
            esp_bt_audio_playback_request_metadata(ESP_BT_AUDIO_PLAYBACK_METADATA_TITLE |
                                                   ESP_BT_AUDIO_PLAYBACK_METADATA_ARTIST |
                                                   ESP_BT_AUDIO_PLAYBACK_METADATA_ALBUM |
                                                   ESP_BT_AUDIO_PLAYBACK_METADATA_GENRE |
                                                   ESP_BT_AUDIO_PLAYBACK_METADATA_COVER_ART);
            break;
        case ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED:
            ESP_LOGI(TAG, "Playback position changed: %d", event_data->evt_param.position);
            break;
        default:
            ESP_LOGW(TAG, "Playback event %02X", event_data->event);
            break;
    }
}

static void playback_metadata_proc(esp_bt_audio_event_playback_metadata_t *event_data)
{
    if (event_data->type == ESP_BT_AUDIO_PLAYBACK_METADATA_COVER_ART) {
        esp_bt_audio_playback_cover_art_t *cover_art = (esp_bt_audio_playback_cover_art_t *)event_data->value;
        if (cover_art != NULL && cover_art->data != NULL && cover_art->size > 0) {
            ESP_LOGI(TAG, "Cover art: size %d, format 0x%04X", cover_art->size, cover_art->format_fourcc);
#if CONFIG_EXAMPLE_BT_UI_ENABLE
            bt_ui_post_cover(s_app->ui, cover_art->data, cover_art->size);
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
        }
    } else {
        ESP_LOGI(TAG, "Metadata: %s:\t%.*s",
                 playback_metadata_type_to_str(event_data->type),
                 event_data->value && event_data->length > 0 ? (int)event_data->length : 0,
                 event_data->value ? (const char *)event_data->value : "");
#if CONFIG_EXAMPLE_BT_UI_ENABLE
        if (event_data->value != NULL && event_data->length > 0) {
            char *target = NULL;
            size_t target_size = 0;
            if (event_data->type == ESP_BT_AUDIO_PLAYBACK_METADATA_TITLE) {
                target = s_app->playback_title;
                target_size = sizeof(s_app->playback_title);
            } else if (event_data->type == ESP_BT_AUDIO_PLAYBACK_METADATA_ARTIST) {
                target = s_app->playback_artist;
                target_size = sizeof(s_app->playback_artist);
            }
            if (target != NULL) {
                size_t copy_len = event_data->length < target_size - 1 ? event_data->length : target_size - 1;
                memcpy(target, event_data->value, copy_len);
                target[copy_len] = '\0';
                bt_ui_update_track(s_app->ui, s_app->playback_title[0] ? s_app->playback_title : NULL,
                                   s_app->playback_artist[0] ? s_app->playback_artist : NULL);
            }
        }
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
    }
}

#if CONFIG_EXAMPLE_BT_UI_ENABLE
static void playback_metadata_clear_ui(void)
{
    s_app->playback_title[0] = '\0';
    s_app->playback_artist[0] = '\0';
    bt_ui_update_track(s_app->ui, "", "");
    bt_ui_post_cover(s_app->ui, NULL, 0);
}
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */

static void bt_audio_event_cb(esp_bt_audio_event_t event, void *event_data, void *user_data)
{
    switch (event) {
        case ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG: {
            esp_bt_audio_event_classic_profile_st_t *profile =
                (esp_bt_audio_event_classic_profile_st_t *)event_data;
            bool was_connected = s_app->classic_connected_profiles != 0;
            if (profile->state == ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_CONNECTED) {
                s_app->classic_connected_profiles |= profile->role;
            } else if (profile->state == ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_DISCONNECTED) {
                s_app->classic_connected_profiles &= ~profile->role;
            } else {
                break;
            }
            bool connected = s_app->classic_connected_profiles != 0;
            ESP_LOGI(TAG, "Classic profile 0x%04x %s", profile->role,
                     profile->state == ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_CONNECTED             ?
                                                                                    "connected" : "disconnected");
            if (connected && !was_connected) {
                s_app->phone_connected = true;
                s_app->active_connected_tech = ESP_BT_AUDIO_TECH_CLASSIC;
#if CONFIG_EXAMPLE_BT_UI_ENABLE
                bt_ui_set_connected(s_app->ui, true, ESP_BT_AUDIO_TECH_CLASSIC);
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
                app_ctrl_msg_data_t msg_data = {
                    .tech = ESP_BT_AUDIO_TECH_CLASSIC,
                };
                app_ctrl_send_cmd(APP_CTRL_MSG_CONNECTABLE_DISABLE_PEER, &msg_data);
#if CONFIG_GMF_EXAMPLE_PBAP_PCE
                if (profile->role != ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE) {
                    esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE, profile->addr);
                }
#endif  /* CONFIG_GMF_EXAMPLE_PBAP_PCE */
                cli_bt_device_conn_st_chg(profile->addr, true);
            } else if (!connected && was_connected) {
                if (s_app->le_connected_peers == 0) {
                    s_app->phone_connected = false;
                    app_ctrl_msg_data_t msg_data = {
                        .tech = ESP_BT_AUDIO_TECH_CLASSIC,
                    };
                    app_ctrl_send_cmd(APP_CTRL_MSG_CONNECTABLE_RESTORE, &msg_data);
#if CONFIG_EXAMPLE_BT_UI_ENABLE
                    bt_ui_set_connected(s_app->ui, false, ESP_BT_AUDIO_TECH_CLASSIC);
                    playback_metadata_clear_ui();
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
                    cli_bt_device_conn_st_chg(profile->addr, false);
                } else {
                    s_app->active_connected_tech = ESP_BT_AUDIO_TECH_LE;
                }
            }
            break;
        }
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
        case ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG: {
            esp_bt_audio_event_le_peer_st_t *peer = (esp_bt_audio_event_le_peer_st_t *)event_data;
            ESP_LOGI(TAG, "LE peer state %u, handle %u, reason %" PRId32,
                     peer->state, peer->conn_handle, peer->reason);
            if (peer->state == ESP_BT_AUDIO_LE_PEER_STATE_ACL_CONNECTED) {
                app_le_peer_track(peer->conn_handle);
            } else if (peer->state == ESP_BT_AUDIO_LE_PEER_STATE_SECURED) {
                s_app->phone_connected = true;
                s_app->active_connected_tech = ESP_BT_AUDIO_TECH_LE;
#if CONFIG_EXAMPLE_BT_UI_ENABLE
                bt_ui_set_connected(s_app->ui, true, ESP_BT_AUDIO_TECH_LE);
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
                app_ctrl_msg_data_t msg_data = {
                    .tech = ESP_BT_AUDIO_TECH_LE,
                };
                app_ctrl_send_cmd(APP_CTRL_MSG_CONNECTABLE_DISABLE_PEER, &msg_data);
                cli_bt_device_conn_st_chg(peer->addr, true);
            } else if (peer->state == ESP_BT_AUDIO_LE_PEER_STATE_DISCONNECTED) {
                if (app_le_peer_untrack(peer->conn_handle) &&
                    s_app->classic_connected_profiles == 0 && s_app->le_connected_peers == 0) {
                    s_app->phone_connected = false;
                    app_ctrl_msg_data_t msg_data = {
                        .tech = ESP_BT_AUDIO_TECH_LE,
                    };
                    app_ctrl_send_cmd(APP_CTRL_MSG_CONNECTABLE_RESTORE, &msg_data);
#if CONFIG_EXAMPLE_BT_UI_ENABLE
                    bt_ui_set_connected(s_app->ui, false, ESP_BT_AUDIO_TECH_LE);
                    playback_metadata_clear_ui();
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
                    cli_bt_device_conn_st_chg(peer->addr, false);
                }
            }
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
            if (peer->state == ESP_BT_AUDIO_LE_PEER_STATE_ACL_CONNECTED ||
                peer->state == ESP_BT_AUDIO_LE_PEER_STATE_DISCONNECTED) {
                app_ctrl_msg_data_t msg_data = {
                    .le_peer = *peer,
                };
                app_ctrl_send_cmd(APP_CTRL_MSG_LE_CONNECTION_STATE, &msg_data);
            }
            if (peer->state == ESP_BT_AUDIO_LE_PEER_STATE_FAILED) {
                app_ctrl_msg_data_t msg_data = {
                    .le_peer = *peer,
                };
                app_ctrl_send_cmd(APP_CTRL_MSG_LE_RECONNECT_FAILED, &msg_data);
            }
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
            break;
        }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
        case ESP_BT_AUDIO_EVENT_LE_SERVICE_DISCOVERY_STATE_CHG: {
            esp_bt_audio_event_le_service_discovery_st_t *discovery =
                (esp_bt_audio_event_le_service_discovery_st_t *)event_data;
            ESP_LOGI(TAG, "LE service discovery state %u on handle %u, status %" PRId32,
                     discovery->state, discovery->conn_handle, discovery->status);
            break;
        }
        case ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITY_STATE_CHG: {
            esp_bt_audio_event_le_remote_capability_st_t *capability =
                (esp_bt_audio_event_le_remote_capability_st_t *)event_data;
            ESP_LOGI(TAG, "LE remote capability 0x%04x state %u on handle %u, status %" PRId32,
                     capability->capability, capability->state,
                     capability->conn_handle, capability->status);
            if (capability->capability == ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP &&
                capability->state == ESP_BT_AUDIO_LE_CAPABILITY_STATE_AVAILABLE) {
                ESP_LOGI(TAG, "Remote TMAP roles 0x%08" PRIx32, capability->data.tmap.roles);
            }
            break;
        }
        case ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITIES_COMPLETE: {
            esp_bt_audio_le_remote_capability_snapshot_t *snapshot =
                (esp_bt_audio_le_remote_capability_snapshot_t *)event_data;
            ESP_LOGI(TAG,
                     "LE remote capabilities complete on handle %u: available 0x%08" PRIx32
                     ", unavailable 0x%08" PRIx32 ", failed 0x%08" PRIx32
                     ", skipped 0x%08" PRIx32 ", TMAP roles 0x%08" PRIx32,
                     snapshot->conn_handle, snapshot->available,
                     snapshot->unavailable, snapshot->failed, snapshot->skipped,
                     snapshot->tmap_role_mask);
            break;
        }
        case ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG: {
            esp_bt_audio_event_stream_st_t *stream_state = (esp_bt_audio_event_stream_st_t *)event_data;
            stream_proc_state_chg(stream_state->stream_handle, stream_state->state);
#if CONFIG_EXAMPLE_BT_UI_ENABLE
            bt_ui_update_stream_state(s_app->ui, stream_state->stream_handle, stream_state->state);
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
            esp_bt_audio_stream_dir_t dir = ESP_BT_AUDIO_STREAM_DIR_UNKNOWN;
            esp_bt_audio_stream_get_dir(stream_state->stream_handle, &dir);
            if (stream_state->state == ESP_BT_AUDIO_STREAM_STATE_ALLOCATED &&
                dir == ESP_BT_AUDIO_STREAM_DIR_SINK) {
                esp_bt_audio_playback_reg_notifications(ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE |
                                                        ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE |
                                                        ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_END |
                                                        ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_START |
                                                        ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED |
                                                        ESP_BT_AUDIO_PLAYBACK_EVENT_NOW_PLAYING_CHANGE |
                                                        ESP_BT_AUDIO_PLAYBACK_EVENT_AVAILABLE_PLAYERS_CHANGE |
                                                        ESP_BT_AUDIO_PLAYBACK_EVENT_ADDRESSED_PLAYER_CHANGE);
            }
            break;
        }
        case ESP_BT_AUDIO_EVENT_MEDIA_CTRL_CMD: {
            esp_bt_audio_event_media_ctrl_t *media_ctrl_cmd = (esp_bt_audio_event_media_ctrl_t *)event_data;
            media_ctrl_cmd_proc(media_ctrl_cmd->cmd);
            break;
        }
        case ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG: {
            esp_bt_audio_event_playback_st_t *playback_status = (esp_bt_audio_event_playback_st_t *)event_data;
            playback_status_chg_proc(playback_status);
            break;
        }
        case ESP_BT_AUDIO_EVENT_PLAYBACK_METADATA: {
            esp_bt_audio_event_playback_metadata_t *playback_metadata = (esp_bt_audio_event_playback_metadata_t *)event_data;
            playback_metadata_proc(playback_metadata);
            break;
        }
        case ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE: {
            esp_bt_audio_event_vol_absolute_t *vol_absolute = (esp_bt_audio_event_vol_absolute_t *)event_data;
            ESP_LOGI(TAG, "ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE vol %d, mute %d, context %d",
                     vol_absolute->vol, vol_absolute->mute, vol_absolute->context);
            volume_ctrl_cmd_t cmd = {
                .type = VOLUME_CTRL_CMD_ABSOLUTE,
                .vol = vol_absolute->vol,
                .mute = vol_absolute->mute,
                .context = vol_absolute->context,
            };
            volume_ctrl_post_cmd(&cmd);
#if CONFIG_EXAMPLE_BT_UI_ENABLE
            bt_ui_update_volume(s_app->ui, vol_absolute->vol);
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
            break;
        }
        case ESP_BT_AUDIO_EVENT_VOL_RELATIVE: {
            esp_bt_audio_event_vol_relative_t *vol_relative = (esp_bt_audio_event_vol_relative_t *)event_data;
            ESP_LOGI(TAG, "ESP_BT_AUDIO_EVENT_VOL_RELATIVE up_down %d, context %d", vol_relative->up_down, vol_relative->context);
            volume_ctrl_cmd_t cmd = {
                .type = VOLUME_CTRL_CMD_RELATIVE,
                .up_down = vol_relative->up_down,
                .context = vol_relative->context,
            };
            volume_ctrl_post_cmd(&cmd);
#if CONFIG_EXAMPLE_BT_UI_ENABLE
            bt_ui_update_volume(s_app->ui, bt_ui_get_volume(s_app->ui) + (vol_relative->up_down ? 10 : -10));
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
            break;
        }
        case ESP_BT_AUDIO_EVENT_TEL_STATUS_CHG: {
            esp_bt_audio_event_tel_status_chg_t *tel_status = (esp_bt_audio_event_tel_status_chg_t *)event_data;
            ESP_LOGI(TAG, "Telephony Status Changed:");
            ESP_LOGI(TAG, "  Type: %s", tel_event_to_str(tel_status->type));
            switch (tel_status->type) {
                case ESP_BT_AUDIO_TEL_STATUS_BATTERY:
                    ESP_LOGI(TAG, "  Battery level: %u%%", tel_status->data.battery.level);
                    break;
                case ESP_BT_AUDIO_TEL_STATUS_SIGNAL_STRENGTH:
                    ESP_LOGI(TAG, "  Signal strength: %d", tel_status->data.signal_strength.value);
                    break;
                case ESP_BT_AUDIO_TEL_STATUS_ROAMING:
                    ESP_LOGI(TAG, "  Roaming: %s", tel_status->data.roaming.active ? "active" : "inactive");
                    break;
                case ESP_BT_AUDIO_TEL_STATUS_NETWORK:
                    ESP_LOGI(TAG, "  Network: %s", tel_status->data.network.available ? "available" : "unavailable");
                    break;
                case ESP_BT_AUDIO_TEL_STATUS_OPERATOR:
                    ESP_LOGI(TAG, "  Operator: %s", tel_status->data.operator_name.name);
                    break;
                default:
                    break;
            }
            break;
        }
        case ESP_BT_AUDIO_EVENT_CALL_STATE_CHG: {
            esp_bt_audio_event_call_state_t *call_state = (esp_bt_audio_event_call_state_t *)event_data;
            ESP_LOGI(TAG, "Call State Changed: idx=%u dir=%s state=%s uri=%s",
                     call_state->idx,
                     call_state->dir == ESP_BT_AUDIO_CALL_DIR_INCOMING ? "INCOMING" : "OUTGOING",
                     call_state_to_str(call_state->state),
                     call_state->uri[0] ? call_state->uri : "(none)");
#if CONFIG_EXAMPLE_BT_UI_ENABLE
            const char *display_uri = call_state->uri[0] ? call_state->uri : NULL;
            if (display_uri) {
                const char *colon = strchr(display_uri, ':');
                if (colon && colon[1]) {
                    display_uri = colon + 1;
                }
            }
            bt_ui_update_call_state(s_app->ui, (int)call_state->state, display_uri);
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */
            break;
        }
        case ESP_BT_AUDIO_EVENT_PHONEBOOK_COUNT: {
            uint16_t count = *(uint16_t *)event_data;
            ESP_LOGI(TAG, "Phonebook count: %u", count);
            break;
        }
        case ESP_BT_AUDIO_EVENT_PHONEBOOK_ENTRY: {
            esp_bt_audio_pb_entry_t *entry = (esp_bt_audio_pb_entry_t *)event_data;
            char *buf = heap_caps_calloc_prefer(1, PHONEBOOK_ENTRY_LOG_BUF_SIZE, 2,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
            if (buf) {
                int n = snprintf(buf, PHONEBOOK_ENTRY_LOG_BUF_SIZE,
                                 "Phonebook entry: Fullname [%s], Last [%s], First [%s], Middle [%s]",
                                 entry->fullname ? entry->fullname : "",
                                 entry->name.last_name ? entry->name.last_name : "",
                                 entry->name.first_name ? entry->name.first_name : "",
                                 entry->name.middle_name ? entry->name.middle_name : "");
                for (size_t i = 0; i < entry->tel_count && n > 0 && (size_t)n < PHONEBOOK_ENTRY_LOG_BUF_SIZE; i++) {
                    if (entry->tel[i].number) {
                        n += snprintf(buf + n, PHONEBOOK_ENTRY_LOG_BUF_SIZE - (size_t)n, " | Tel [%s] (%s)",
                                      entry->tel[i].number, entry->tel[i].type ? entry->tel[i].type : "");
                    }
                }
                ESP_LOGI(TAG, "%s", buf);
                free(buf);
            }
            break;
        }
        case ESP_BT_AUDIO_EVENT_PHONEBOOK_HISTORY: {
            esp_bt_audio_pb_history_t *history = (esp_bt_audio_pb_history_t *)event_data;
            ESP_LOGI(TAG, "Phonebook history: Full name [%s], Property [%s], Tel [%s], Timestamp [%s]",
                     history->entry.fullname ? history->entry.fullname : "",
                     history->property ? history->property : "",
                     (history->entry.tel_count > 0 && history->entry.tel[0].number) ? history->entry.tel[0].number : "",
                     history->timestamp ? history->timestamp : "");
            break;
        }
        case ESP_BT_AUDIO_EVENT_BIG_SYNC_LOST: {
            ESP_LOGI(TAG, "BIG sync lost");
            break;
        }
        case ESP_BT_AUDIO_EVENT_PA_SYNC_LOST: {
            ESP_LOGI(TAG, "PA sync lost");
            break;
        }
        case ESP_BT_AUDIO_EVENT_UNICAST_REJECTED: {
            esp_bt_audio_event_unicast_rejected_t *rejected = event_data;
            ESP_LOGW(TAG, "Unicast rejected handle %u reason %d",
                     rejected->conn_handle, (int)rejected->reason);
            break;
        }
        case ESP_BT_AUDIO_EVENT_MIC_MUTE: {
            esp_bt_audio_event_mic_mute_t *mic_mute = event_data;
            ESP_LOGI(TAG, "Microphone mute %d", mic_mute->mute);
            break;
        }
        default:
            ESP_LOGI(TAG, "bt audio event %d", event);
            break;
    }
}

#ifdef CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
static void bt_audio_reconfig_lcd(void)
{
    dev_display_lcd_config_t lcd_cfg;
    dev_display_lcd_config_t *origin_cfg = NULL;
    esp_board_manager_get_device_config(ESP_BOARD_DEVICE_NAME_DISPLAY_LCD, (void **)&origin_cfg);
    if (origin_cfg == NULL) {
        ESP_LOGE(TAG, "Failed to get display config");
        return;
    }
    memcpy(&lcd_cfg, origin_cfg, sizeof(dev_display_lcd_config_t));
    if (strcmp(origin_cfg->sub_type, "rgb") == 0) {
#ifdef CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_SUPPORT
        lcd_cfg.sub_cfg.rgb.panel_config.num_fbs = 2;
#endif  /* CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_RGB_SUPPORT */
    } else if (strcmp(origin_cfg->sub_type, "dsi") == 0) {
#ifdef CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_DSI_SUPPORT
        lcd_cfg.sub_cfg.dsi.dpi_config.num_fbs = 2;
#endif  /* CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUB_DSI_SUPPORT */
    }
    esp_board_device_override_config(ESP_BOARD_DEVICE_NAME_DISPLAY_LCD, &lcd_cfg, sizeof(dev_display_lcd_config_t));
    ESP_LOGI(TAG, "LCD configuration overridden");
}
#endif  /* CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT */

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
static void gap_cb_classic(uint32_t event, void *param, void *user_ctx)
{
    switch ((esp_bt_gap_cb_event_t)event) {
        case ESP_BT_GAP_DISC_RES_EVT: {
            esp_bt_hub_classic_inquiry_result_t result;
            esp_err_t err = esp_bt_hub_classic_inquiry_result_parse(param, &result);

            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Parse Classic inquiry result failed: %s", esp_err_to_name(err));
                break;
            }
            ESP_LOGI(TAG, "Device discovered:");
            ESP_LOGI(TAG, "  Name: %s", result.name);
            ESP_LOGI(TAG, "  Address (MSB-first): %02x:%02x:%02x:%02x:%02x:%02x",
                     result.addr[0], result.addr[1], result.addr[2],
                     result.addr[3], result.addr[4], result.addr[5]);
            ESP_LOGI(TAG, "  RSSI: %d dBm", result.rssi);
            ESP_LOGI(TAG, "  CoD: 0x%06lx", (unsigned long)result.cod);
            if (cli_bt_device_found(ESP_BT_AUDIO_TECH_CLASSIC, result.name) &&
                app_auto_connect_post(ESP_BT_AUDIO_TECH_CLASSIC, result.name, result.addr, 0)) {
                cli_bt_target_consume();
            }
            break;
        }
        case ESP_BT_GAP_DISC_STATE_CHANGED_EVT: {
            const esp_bt_hub_gap_classic_param_t *gap = param;

            if (gap == NULL) {
                ESP_LOGW(TAG, "Classic inquiry state failed: parameter is NULL");
                break;
            }
            ESP_LOGI(TAG, "Classic inquiry %s",
                     gap->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED ? "started" : "stopped");
            break;
        }
        default:
            break;
    }
}
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
static void gap_cb_le_on_adv_report(const void *param)
{
    esp_bt_hub_le_adv_report_t host_report;
    esp_bt_audio_le_adv_report_t report;
    esp_err_t err = esp_bt_hub_le_adv_report_parse((const esp_bt_hub_gap_ble_param_t *)param, &host_report);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Parse LE advertising report failed: %s", esp_err_to_name(err));
        return;
    }
    err = esp_bt_audio_le_adv_report_parse(&host_report, &report);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Parse LE Audio advertising report failed: %s", esp_err_to_name(err));
        return;
    }
    if (!report.pacs_included) {
        return;
    }
    ESP_LOGI(TAG, "Device discovered:");
    ESP_LOGI(TAG, "  Name: %s", report.name);
    ESP_LOGI(TAG, "  Address (LSB-first): %02x:%02x:%02x:%02x:%02x:%02x",
             report.addr[0], report.addr[1], report.addr[2],
             report.addr[3], report.addr[4], report.addr[5]);
    ESP_LOGI(TAG, "  RSSI: %d dBm", (int)report.rssi);
    ESP_LOGI(TAG, "  Addr type: %u (use with le_connect)", report.addr_type);
    ESP_LOGI(TAG, "  PACS: %s, BASS: %s",
             report.pacs_included ? "yes" : "no",
             report.bass_included ? "yes" : "no");
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
    if (s_app->le_reconnect_state == APP_LE_RECONNECT_SCANNING &&
        s_app->le_connection_count == 0 &&
        report.connectable && (report.tmap_role & ESP_BLE_AUDIO_TMAP_ROLE_UMR)) {
        bool bonded = false;
        if (esp_bt_hub_le_bond_exists(report.addr_type, report.addr, &bonded) == ESP_OK && bonded) {
            app_ctrl_msg_data_t msg_data = {0};
            memcpy(msg_data.le_candidate.addr, report.addr, sizeof(msg_data.le_candidate.addr));
            msg_data.le_candidate.addr_type = report.addr_type;
            app_ctrl_send_cmd(APP_CTRL_MSG_LE_RECONNECT_CONNECT, &msg_data);
        }
    }
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
    if (cli_bt_device_found(ESP_BT_AUDIO_TECH_LE, report.name) &&
        app_auto_connect_post(ESP_BT_AUDIO_TECH_LE, report.name, report.addr, report.addr_type)) {
        cli_bt_target_consume();
    }
}

#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
static void gap_cb_le_on_scan_finished(void)
{
    if (s_app->le_reconnect_state == APP_LE_RECONNECT_SCANNING &&
        s_app->le_connection_count == 0) {
        app_ctrl_send_cmd(APP_CTRL_MSG_LE_RECONNECT_SCAN_COMPLETE, NULL);
    }
}
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */

static void gap_cb_le(uint32_t event, void *param, void *user_ctx)
{
#if CONFIG_BT_NIMBLE_ENABLED
    switch (event) {
        case BLE_GAP_EVENT_EXT_DISC:
            gap_cb_le_on_adv_report(param);
            break;
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
        case BLE_GAP_EVENT_DISC_COMPLETE:
            gap_cb_le_on_scan_finished();
            break;
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
        default:
            break;
    }
#elif CONFIG_BT_BLE_ENABLED
    switch ((esp_gap_ble_cb_event_t)event) {
        case ESP_GAP_BLE_EXT_ADV_REPORT_EVT:
            gap_cb_le_on_adv_report(param);
            break;
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
        case ESP_GAP_BLE_EXT_SCAN_STOP_COMPLETE_EVT:
        case ESP_GAP_BLE_SCAN_TIMEOUT_EVT:
            gap_cb_le_on_scan_finished();
            break;
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
        default:
            break;
    }
#endif  /* CONFIG_BT_NIMBLE_ENABLED */
}
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */

void app_main()
{
    s_app = heap_caps_calloc_prefer(1, sizeof(*s_app), 2,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    if (s_app == NULL) {
        ESP_LOGE(TAG, "Allocate app context failed");
        return;
    }
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    for (size_t i = 0; i < APP_LE_MAX_TRACKED_PEERS; i++) {
        s_app->le_peer_handles[i] = APP_LE_PEER_HANDLE_EMPTY;
    }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
    s_app->active_connected_tech = ESP_BT_AUDIO_TECH_CLASSIC;

    /* Initialize NVS flash which is used by bluetooth */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* Initialize only the audio codec devices in monitor mode to keep monitor GPIOs available. */
#if CONFIG_ESP_BT_AUDIO_MONITOR
    ESP_ERROR_CHECK(esp_board_manager_init_device_by_name(ESP_BOARD_DEVICE_NAME_AUDIO_ADC));
    ESP_ERROR_CHECK(esp_board_manager_init_device_by_name(ESP_BOARD_DEVICE_NAME_AUDIO_DAC));
#else
    /* Reconfigure LCD to use double framebuffer */
#ifdef CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
    bt_audio_reconfig_lcd();
#endif  /* CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT */

    /* Initialize all devices with board manager */
    ESP_ERROR_CHECK(esp_board_manager_init());
#endif  /* CONFIG_ESP_BT_AUDIO_MONITOR */

    /* Initialize codec devices */
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = CODEC_DAC_SAMPLE_RATE,
        .bits_per_sample = CODEC_DAC_BITS_PER_SAMPLE,
        .channel = CODEC_DAC_CHANNELS,
    };
    dev_audio_codec_handles_t *codec_handle = NULL;
    ESP_ERROR_CHECK(esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_DAC, (void **)&codec_handle));
    ESP_ERROR_CHECK(esp_codec_dev_open(codec_handle->codec_dev, &fs));
    ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(codec_handle->codec_dev, 50));
    setup_app_ctrl_task();

    fs = (esp_codec_dev_sample_info_t) {
        .sample_rate = CODEC_ADC_SAMPLE_RATE,
        .bits_per_sample = CODEC_ADC_BITS_PER_SAMPLE,
        .channel = CODEC_ADC_CHANNELS,
    };
    ESP_ERROR_CHECK(esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_ADC, (void **)&codec_handle));
    ESP_ERROR_CHECK(esp_codec_dev_open(codec_handle->codec_dev, &fs));
    ESP_ERROR_CHECK(esp_codec_dev_set_in_gain(codec_handle->codec_dev, 40.0f));

    /* Initialize GMF pool */
    ESP_ERROR_CHECK(esp_gmf_pool_init(&s_app->pool));

    /* Register elements and IO types to GMF pool */
    ESP_ERROR_CHECK(pool_reg(s_app->pool));

    /* Setup pipelines for bluetooth audio */
    stream_proc_init(s_app->pool);

    char device_name[ESP_BT_HUB_MAX_DEV_NAME_LEN] = {0};
    ESP_ERROR_CHECK(setup_device_name(device_name, sizeof(device_name)));

#if CONFIG_EXAMPLE_BT_UI_ENABLE
    bt_ui_config_t ui_cfg = {
        .dial_cb = on_dial_cb,
        .dial_ctx = NULL,
        .end_call_cb = on_end_call_cb,
        .end_call_ctx = NULL,
        .answer_call_cb = on_answer_call_cb,
        .answer_call_ctx = NULL,
        .play_pause_cb = on_play_pause_cb,
        .play_pause_ctx = NULL,
        .prev_cb = on_prev_cb,
        .next_cb = on_next_cb,
        .prev_next_ctx = NULL,
    };
    ESP_ERROR_CHECK(bt_ui_init());
    s_app->ui = bt_ui_create(device_name, &ui_cfg);
#endif  /* CONFIG_EXAMPLE_BT_UI_ENABLE */

    esp_bt_hub_config_t host_cfg = ESP_BT_HUB_CONFIG_DEFAULT();
    snprintf(host_cfg.device_name, sizeof(host_cfg.device_name), "%s", device_name);
    host_cfg.pairing_auto_reply = true;
    host_cfg.classic_pin_len = 4;
    host_cfg.classic_pin[0] = '1';
    host_cfg.classic_pin[1] = '2';
    host_cfg.classic_pin[2] = '3';
    host_cfg.classic_pin[3] = '4';
    ESP_ERROR_CHECK(esp_bt_hub_init(&host_cfg));
    ESP_ERROR_CHECK(esp_bt_hub_client_open(APP_HOST_CLIENT_NAME, &s_app->host_client));
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
    ESP_ERROR_CHECK(esp_bt_hub_gap_subscribe(ESP_BT_HUB_GAP_DOMAIN_CLASSIC, gap_cb_classic, NULL,
                                             &s_app->classic_gap_sub));
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    ESP_ERROR_CHECK(esp_bt_hub_gap_subscribe(ESP_BT_HUB_GAP_DOMAIN_BLE, gap_cb_le, NULL,
                                             &s_app->le_gap_sub));
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
    ESP_ERROR_CHECK(esp_bt_hub_start());

    esp_bt_audio_config_t bt_config = {
        .event_cb = bt_audio_event_cb,
        .event_user_ctx = NULL,
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
        .le.vcp_rend.volume = 50,
        .le.vcp_rend.mute = 0,
        .le.vcp_rend.step = 10,
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
    };
    setup_bt_audio_config_from_kconfig(&bt_config);
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
    ESP_LOGI(TAG, "Classic Audio configuration:");
    ESP_LOGI(TAG, "  Roles: 0x%08" PRIX32, bt_config.classic.roles);
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    ESP_LOGI(TAG, "LE Audio configuration:");
    ESP_LOGI(TAG, "  User case: %s",
             bt_config.le.user_case == ESP_BT_AUDIO_LE_USER_CASE_TMAP ? "TMAP" : "UNKNOWN");
    ESP_LOGI(TAG, "  Roles: 0x%08" PRIX32, bt_config.le.roles);
    ESP_LOGI(TAG, "  Sink count: %u, Source count: %u",
             bt_config.le.snk_cnt, bt_config.le.src_cnt);
    ESP_LOGI(TAG, "  Coordinate set size: %u", bt_config.le.csip_set_member.coordinate_set_size);
    ESP_LOGI(TAG, "  Coordinate set rank: %u", bt_config.le.csip_set_member.rank);
    ESP_LOGI(TAG, "  PACS sink locations: %s", le_audio_locations_to_str(bt_config.le.pacs.sink_locations));
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
    ESP_LOGI(TAG, "  Bonded peer auto reconnect: enabled");
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
#if CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS
    ESP_LOGI(TAG, "  Broadcast source name: %s", bt_config.le.bsrc.broadcast_name);
    ESP_LOGI(TAG, "  Broadcast source: 1 BIG / %u BIS, %s", bt_config.le.bsrc.stream_num,
             bsrc_sample_rate_str(bt_config.le.bsrc.lc3_preset));
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS */
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
    ESP_ERROR_CHECK(esp_bt_audio_init(&bt_config));
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
    ESP_ERROR_CHECK(esp_bt_hub_classic_scan_mode_set(s_app->host_client, true, APP_CLASSIC_DISCOVERABLE));
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */
#if CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT
    app_ctrl_send_cmd(APP_CTRL_MSG_LE_RECONNECT_SCAN, NULL);
#endif  /* CONFIG_GMF_EXAMPLE_LE_UNICAST_AUTO_RECONNECT */
    /* Initialize console for user interaction */
    cli_init();
}
