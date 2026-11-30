/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_check.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_playback.h"
#include "esp_ble_iso_common_api.h"
#include "esp_ble_audio_mcc_api.h"
#include "esp_ble_audio_mcs_defs.h"
#include "bt_audio_event_notify.h"
#include "bt_audio_ops.h"

#include "bt_audio_le.h"
#include "bt_audio_le_mcc.h"

#define BT_AUDIO_LE_MCC_CONN_HANDLE_NONE  UINT16_MAX
#define BT_AUDIO_LE_MCC_DURATION_STR_LEN  16
#define BT_AUDIO_LE_MCC_OP_TIMEOUT_MS  \
    3000
#define BT_AUDIO_LE_MCC_OP_TIMEOUT_US  \
    (BT_AUDIO_LE_MCC_OP_TIMEOUT_MS * 1000)
#define BT_AUDIO_LE_MCC_OP_KICK_DELAY_US  \
    1000
#if CONFIG_BT_MCC_OTS
#define BT_AUDIO_LE_MCC_METADATA_SUPPORTED_MASK  \
    (ESP_BT_AUDIO_PLAYBACK_METADATA_TITLE | ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYING_TIME | ESP_BT_AUDIO_PLAYBACK_METADATA_COVER_ART | ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYER_NAME)
#else
#define BT_AUDIO_LE_MCC_METADATA_SUPPORTED_MASK  \
    (ESP_BT_AUDIO_PLAYBACK_METADATA_TITLE | ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYING_TIME | ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYER_NAME)
#endif  /* CONFIG_BT_MCC_OTS */

typedef enum {
    BT_AUDIO_LE_MCC_OP_CMD,
    BT_AUDIO_LE_MCC_OP_READ_CONTENT_CONTROL_ID,
    BT_AUDIO_LE_MCC_OP_READ_OPCODES_SUPPORTED,
    BT_AUDIO_LE_MCC_OP_READ_MEDIA_STATE,
    BT_AUDIO_LE_MCC_OP_READ_PLAYING_ORDERS_SUPPORTED,
    BT_AUDIO_LE_MCC_OP_READ_PLAYING_ORDER,
    BT_AUDIO_LE_MCC_OP_READ_SEEKING_SPEED,
    BT_AUDIO_LE_MCC_OP_READ_PLAYBACK_SPEED,
    BT_AUDIO_LE_MCC_OP_READ_TRACK_POSITION,
    BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION,
    BT_AUDIO_LE_MCC_OP_READ_TRACK_TITLE,
    BT_AUDIO_LE_MCC_OP_READ_PLAYER_NAME,
#if CONFIG_BT_MCC_OTS
    BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT_ID,
    BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT,
#endif  /* CONFIG_BT_MCC_OTS */
} bt_audio_le_mcc_op_type_t;

typedef struct bt_audio_le_mcc_op_node {
    bt_audio_le_mcc_op_type_t       type;
    uint16_t                        conn_handle;
    uint8_t                         opcode;
    struct bt_audio_le_mcc_op_node *next;
} bt_audio_le_mcc_op_node_t;

/**
 * @brief  Runtime context for the Media Control Client.
 */
typedef struct {
    uint16_t                   conn_handle;                                     /*!< Discovered MCS connection handle */
    uint32_t                   opcodes;                                         /*!< Supported MCS opcodes bitmask */
    uint32_t                   notify_mask;                                     /*!< Playback notification subscription mask */
    uint8_t                    content_control_id;                              /*!< MCS content control ID */
    bool                       op_busy;                                         /*!< A MCC operation is waiting for completion */
    bt_audio_le_mcc_op_type_t  active_op_type;                                  /*!< Current MCC operation type */
    uint16_t                   active_op_conn_handle;                           /*!< Current MCC operation connection handle */
    uint8_t                    active_op_opcode;                                /*!< Current MCC command opcode */
    int64_t                    active_op_started_us;                            /*!< Active MCC operation start time */
    bt_audio_le_mcc_op_node_t *op_head;                                         /*!< Pending MCC operation list head */
    bt_audio_le_mcc_op_node_t *op_tail;                                         /*!< Pending MCC operation list tail */
    SemaphoreHandle_t          op_lock;                                         /*!< Protects the pending MCC operation list */
    esp_timer_handle_t         op_timer;                                        /*!< Watchdog timer for active MCC operation */
    esp_timer_handle_t         op_kick_timer;                                   /*!< Defers the next operation outside the caller's context */
    bool                       no_track_obj_id;                                 /*!< Peer's MCS has no Current Track Object ID */
    char                       duration_str[BT_AUDIO_LE_MCC_DURATION_STR_LEN];  /*!< Cached duration string */
    bool                       stopped;                                         /*!< Teardown in progress; entry points reject new work */
} bt_audio_le_mcc_ctx_t;

static const char *TAG = "BT_AUD_LE_MCC";
static bt_audio_le_mcc_ctx_t *s_mcc;

static inline uint32_t bt_audio_le_mcc_media_state_to_playback_status(uint8_t state)
{
    switch (state) {
        case ESP_BLE_AUDIO_MCS_MEDIA_STATE_INACTIVE:
            return ESP_BT_AUDIO_PLAYBACK_STATUS_STOPPED;
        case ESP_BLE_AUDIO_MCS_MEDIA_STATE_PLAYING:
            return ESP_BT_AUDIO_PLAYBACK_STATUS_PLAYING;
        case ESP_BLE_AUDIO_MCS_MEDIA_STATE_PAUSED:
            return ESP_BT_AUDIO_PLAYBACK_STATUS_PAUSED;
        case ESP_BLE_AUDIO_MCS_MEDIA_STATE_SEEKING:
            return ESP_BT_AUDIO_PLAYBACK_STATUS_FWD_SEEK;
        default:
            ESP_LOGW(TAG, "Unknown MCC media state %u", state);
            return ESP_BT_AUDIO_PLAYBACK_STATUS_ERROR;
    }
}

static inline esp_err_t bt_audio_le_mcc_merge_read_result(esp_err_t current, esp_err_t next, bool *requested)
{
    if (next == ESP_OK) {
        *requested = true;
        return ESP_OK;
    }
    return current == ESP_OK ? next : current;
}

static inline void bt_audio_le_mcc_dispatch_metadata(uint32_t type, uint8_t *value, uint32_t length)
{
    esp_bt_audio_event_playback_metadata_t event = {
        .type = type,
        .length = length,
        .value = value,
    };
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_METADATA, &event);
}

static inline void bt_audio_le_mcc_dispatch_playback_status(uint32_t event_mask, uint32_t value)
{
    esp_bt_audio_event_playback_st_t event = {
        .event = event_mask,
    };

    if (event_mask == ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE) {
        event.evt_param.play_status = value;
    } else if (event_mask == ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED) {
        event.evt_param.position = value;
    }
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event);
}

#if CONFIG_BT_MCC_OTS
#define BT_AUDIO_LE_MCC_ID3_TAG_SIZE          10
#define BT_AUDIO_LE_MCC_ID3V2_FRAME_HDR_SIZE  6
#define BT_AUDIO_LE_MCC_ID3_FRAME_HDR_SIZE    10
#define BT_AUDIO_LE_MCC_ID3_FLAG_UNSYNC       0x80
#define BT_AUDIO_LE_MCC_ID3_FLAG_EXTENDED     0x40
#define BT_AUDIO_LE_MCC_ID3_VER_2             2
#define BT_AUDIO_LE_MCC_ID3_VER_3             3
#define BT_AUDIO_LE_MCC_ID3_VER_4             4
#define BT_AUDIO_LE_MCC_ID3_ENC_UTF16         1
#define BT_AUDIO_LE_MCC_ID3_ENC_UTF16BE       2

static bool bt_audio_le_mcc_detect_image_format(const uint8_t *data, size_t len, uint32_t *format_fourcc)
{
    if (data == NULL || format_fourcc == NULL) {
        return false;
    }
    if (len >= 8 &&
        data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G' &&
        data[4] == 0x0d && data[5] == 0x0a && data[6] == 0x1a && data[7] == 0x0a) {
        *format_fourcc = ESP_BT_AUDIO_FOURCC_PNG;
        return true;
    }
    if (len >= 3 && data[0] == 0xff && data[1] == 0xd8 && data[2] == 0xff) {
        *format_fourcc = ESP_BT_AUDIO_FOURCC_JPEG;
        return true;
    }
    if (len >= 6 &&
        data[0] == 'G' && data[1] == 'I' && data[2] == 'F' &&
        data[3] == '8' && (data[4] == '7' || data[4] == '9') && data[5] == 'a') {
        *format_fourcc = ESP_BT_AUDIO_FOURCC_GIF;
        return true;
    }
    if (len >= 12 &&
        data[0] == 'R' && data[1] == 'I' && data[2] == 'F' && data[3] == 'F' &&
        data[8] == 'W' && data[9] == 'E' && data[10] == 'B' && data[11] == 'P') {
        *format_fourcc = ESP_BT_AUDIO_FOURCC_WEBP;
        return true;
    }
    if (len >= 2 && data[0] == 'B' && data[1] == 'M') {
        *format_fourcc = ESP_BT_AUDIO_FOURCC_BMP;
        return true;
    }
    return false;
}

static uint32_t bt_audio_le_mcc_id3_synchsafe(const uint8_t *data)
{
    return ((uint32_t)(data[0] & 0x7f) << 21) |
           ((uint32_t)(data[1] & 0x7f) << 14) |
           ((uint32_t)(data[2] & 0x7f) << 7) |
           (uint32_t)(data[3] & 0x7f);
}

static uint32_t bt_audio_le_mcc_id3_be32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | (uint32_t)data[3];
}

static const uint8_t *bt_audio_le_mcc_id3_skip_text(const uint8_t *data, const uint8_t *end, uint8_t encoding)
{
    if (encoding == BT_AUDIO_LE_MCC_ID3_ENC_UTF16 || encoding == BT_AUDIO_LE_MCC_ID3_ENC_UTF16BE) {
        while (data + 1 < end) {
            if (data[0] == 0 && data[1] == 0) {
                return data + 2;
            }
            data += 2;
        }
        return NULL;
    }

    while (data < end) {
        if (*data == 0) {
            return data + 1;
        }
        data++;
    }
    return NULL;
}

static bool bt_audio_le_mcc_id3_picture(const uint8_t *frame, size_t frame_len, bool v22,
                                        const uint8_t **pic, size_t *pic_len)
{
    const uint8_t *end = frame + frame_len;
    const uint8_t *text;
    uint8_t encoding;

    if (v22) {
        if (frame_len < 5) {
            return false;
        }
        encoding = frame[0];
        text = frame + 5;
    } else {
        if (frame_len < 2) {
            return false;
        }
        encoding = frame[0];
        text = bt_audio_le_mcc_id3_skip_text(frame + 1, end, 0);
        if (text == NULL || text >= end) {
            return false;
        }
        text++;
    }

    if (text >= end) {
        return false;
    }
    text = bt_audio_le_mcc_id3_skip_text(text, end, encoding);
    if (text == NULL || text >= end) {
        return false;
    }

    *pic = text;
    *pic_len = (size_t)(end - text);
    return true;
}

static bool bt_audio_le_mcc_id3_apic(const uint8_t *data, size_t len, const uint8_t **pic, size_t *pic_len)
{
    const uint8_t *cursor;
    const uint8_t *end;
    uint32_t tag_size;
    uint8_t version;
    uint8_t flags;

    if (len < BT_AUDIO_LE_MCC_ID3_TAG_SIZE || memcmp(data, "ID3", 3) != 0) {
        return false;
    }

    version = data[3];
    flags = data[5];
    if (version < BT_AUDIO_LE_MCC_ID3_VER_2 || version > BT_AUDIO_LE_MCC_ID3_VER_4 ||
        (flags & BT_AUDIO_LE_MCC_ID3_FLAG_UNSYNC) != 0) {
        return false;
    }
    if (version == BT_AUDIO_LE_MCC_ID3_VER_2 && (flags & BT_AUDIO_LE_MCC_ID3_FLAG_EXTENDED) != 0) {
        return false;
    }

    tag_size = bt_audio_le_mcc_id3_synchsafe(data + 6);
    cursor = data + BT_AUDIO_LE_MCC_ID3_TAG_SIZE;
    if (tag_size > len - BT_AUDIO_LE_MCC_ID3_TAG_SIZE) {
        end = data + len;
    } else {
        end = cursor + tag_size;
    }

    if (version >= BT_AUDIO_LE_MCC_ID3_VER_3 && (flags & BT_AUDIO_LE_MCC_ID3_FLAG_EXTENDED) != 0) {
        uint32_t ext_size;
        if ((size_t)(end - cursor) < 4) {
            return false;
        }
        if (version == BT_AUDIO_LE_MCC_ID3_VER_4) {
            ext_size = bt_audio_le_mcc_id3_synchsafe(cursor);
            if (ext_size < 4 || ext_size > (size_t)(end - cursor)) {
                return false;
            }
            cursor += ext_size;
        } else {
            ext_size = bt_audio_le_mcc_id3_be32(cursor);
            if (ext_size > (size_t)(end - cursor) - 4) {
                return false;
            }
            cursor += 4 + ext_size;
        }
    }

    while (cursor < end) {
        uint32_t frame_size;
        const uint8_t *frame;
        bool v22 = version == BT_AUDIO_LE_MCC_ID3_VER_2;
        size_t hdr_size = v22 ? BT_AUDIO_LE_MCC_ID3V2_FRAME_HDR_SIZE : BT_AUDIO_LE_MCC_ID3_FRAME_HDR_SIZE;

        if ((size_t)(end - cursor) < hdr_size || cursor[0] == 0) {
            break;
        }
        if (v22) {
            frame_size = ((uint32_t)cursor[3] << 16) | ((uint32_t)cursor[4] << 8) | cursor[5];
        } else if (version == BT_AUDIO_LE_MCC_ID3_VER_4) {
            frame_size = bt_audio_le_mcc_id3_synchsafe(cursor + 4);
        } else {
            frame_size = bt_audio_le_mcc_id3_be32(cursor + 4);
        }
        frame = cursor + hdr_size;
        if (frame_size == 0 || frame_size > (size_t)(end - frame)) {
            break;
        }

        if ((v22 && memcmp(cursor, "PIC", 3) == 0) ||
            (!v22 && memcmp(cursor, "APIC", 4) == 0 && cursor[8] == 0 && cursor[9] == 0)) {
            if (bt_audio_le_mcc_id3_picture(frame, frame_size, v22, pic, pic_len)) {
                return true;
            }
        }
        cursor = frame + frame_size;
    }
    return false;
}

static bool bt_audio_le_mcc_dispatch_image(const uint8_t *data, size_t len)
{
    uint32_t format_fourcc = 0;
    esp_bt_audio_playback_cover_art_t cover_art;

    if (data == NULL || len == 0 ||
        !bt_audio_le_mcc_detect_image_format(data, len, &format_fourcc)) {
        return false;
    }

    cover_art.format_fourcc = format_fourcc;
    cover_art.size = (uint32_t)len;
    cover_art.data = (uint8_t *)data;
    bt_audio_le_mcc_dispatch_metadata(ESP_BT_AUDIO_PLAYBACK_METADATA_COVER_ART,
                                      (uint8_t *)&cover_art,
                                      sizeof(cover_art));
    return true;
}
#endif  /* CONFIG_BT_MCC_OTS */

static esp_err_t bt_audio_le_mcc_execute_op(const bt_audio_le_mcc_op_node_t *op)
{
    esp_err_t ret = ESP_FAIL;

    switch (op->type) {
        case BT_AUDIO_LE_MCC_OP_CMD: {
            esp_ble_audio_mpl_cmd_t cmd = {
                .opcode = op->opcode,
                .use_param = false,
            };
            ret = esp_ble_audio_mcc_send_cmd(op->conn_handle, &cmd);
            break;
        }
        case BT_AUDIO_LE_MCC_OP_READ_CONTENT_CONTROL_ID:
            ret = esp_ble_audio_mcc_read_content_control_id(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_OPCODES_SUPPORTED:
            ret = esp_ble_audio_mcc_read_opcodes_supported(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_MEDIA_STATE:
            ret = esp_ble_audio_mcc_read_media_state(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_PLAYING_ORDERS_SUPPORTED:
            ret = esp_ble_audio_mcc_read_playing_orders_supported(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_PLAYING_ORDER:
            ret = esp_ble_audio_mcc_read_playing_order(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_SEEKING_SPEED:
            ret = esp_ble_audio_mcc_read_seeking_speed(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_PLAYBACK_SPEED:
            ret = esp_ble_audio_mcc_read_playback_speed(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_TRACK_POSITION:
            ret = esp_ble_audio_mcc_read_track_position(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION:
            ret = esp_ble_audio_mcc_read_track_duration(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_TRACK_TITLE:
            ret = esp_ble_audio_mcc_read_track_title(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_PLAYER_NAME:
            ret = esp_ble_audio_mcc_read_player_name(op->conn_handle);
            break;
#if CONFIG_BT_MCC_OTS
        case BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT_ID:
            ret = esp_ble_audio_mcc_read_current_track_obj_id(op->conn_handle);
            break;
        case BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT:
            ret = esp_ble_audio_mcc_otc_read_current_track_object(op->conn_handle);
            break;
#endif  /* CONFIG_BT_MCC_OTS */
        default:
            ESP_LOGE(TAG, "Unknown MCC operation type %d", op->type);
            return ESP_ERR_INVALID_ARG;
    }

    if (ret != ESP_OK) {
#if CONFIG_BT_MCC_OTS
        if (op->type == BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT_ID && s_mcc) {
            s_mcc->no_track_obj_id = true;
            ESP_LOGI(TAG, "Peer has no Current Track Object ID, cover art unavailable");
            return ret;
        }
#endif  /* CONFIG_BT_MCC_OTS */
        ESP_LOGE(TAG, "MCC operation failed: type %d, opcode %u, err %s",
                 op->type, op->opcode, esp_err_to_name(ret));
    }
    return ret;
}

static void bt_audio_le_mcc_clear_pending_ops(void)
{
    if (!s_mcc) {
        return;
    }

    bt_audio_le_mcc_op_node_t *node = s_mcc->op_head;
    s_mcc->op_head = NULL;
    s_mcc->op_tail = NULL;
    while (node) {
        bt_audio_le_mcc_op_node_t *next = node->next;
        heap_caps_free(node);
        node = next;
    }
}

static void bt_audio_le_mcc_free_context(bool stop_timer)
{
    if (!s_mcc) {
        return;
    }

    if (s_mcc->op_timer) {
        if (stop_timer) {
            esp_timer_stop(s_mcc->op_timer);
        }
        esp_timer_delete(s_mcc->op_timer);
    }
    if (s_mcc->op_kick_timer) {
        if (stop_timer) {
            esp_timer_stop(s_mcc->op_kick_timer);
        }
        esp_timer_delete(s_mcc->op_kick_timer);
    }
    if (s_mcc->op_lock) {
        vSemaphoreDelete(s_mcc->op_lock);
    }
    heap_caps_free(s_mcc);
    s_mcc = NULL;
}

static void bt_audio_le_mcc_insert_pending_op(bt_audio_le_mcc_op_node_t *node)
{
    node->next = NULL;

    if (s_mcc->op_tail) {
        s_mcc->op_tail->next = node;
    } else {
        s_mcc->op_head = node;
    }
    s_mcc->op_tail = node;
}

static inline void bt_audio_le_mcc_reset_active_op(void)
{
    s_mcc->op_busy = false;
    s_mcc->active_op_type = 0;
    s_mcc->active_op_conn_handle = BT_AUDIO_LE_MCC_CONN_HANDLE_NONE;
    s_mcc->active_op_opcode = 0;
    s_mcc->active_op_started_us = 0;
}

static inline void bt_audio_le_mcc_start_op_timer(bt_audio_le_mcc_op_type_t type, uint16_t conn_handle, uint8_t opcode)
{
    if (!s_mcc || !s_mcc->op_lock || !s_mcc->op_timer) {
        return;
    }

    if (xSemaphoreTake(s_mcc->op_lock, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "Take MCC operation lock failed");
        return;
    }
    if (s_mcc->stopped ||
        !s_mcc->op_busy ||
        s_mcc->active_op_type != type ||
        s_mcc->active_op_conn_handle != conn_handle ||
        s_mcc->active_op_opcode != opcode) {
        xSemaphoreGive(s_mcc->op_lock);
        return;
    }
    s_mcc->active_op_started_us = esp_timer_get_time();
    esp_timer_stop(s_mcc->op_timer);
    esp_err_t ret = esp_timer_start_once(s_mcc->op_timer, BT_AUDIO_LE_MCC_OP_TIMEOUT_US);
    xSemaphoreGive(s_mcc->op_lock);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Start MCC operation timer failed: %s", esp_err_to_name(ret));
    }
}

static inline void bt_audio_le_mcc_stop_op_timer(void)
{
    if (s_mcc && s_mcc->op_timer) {
        esp_timer_stop(s_mcc->op_timer);
    }
}

static inline void bt_audio_le_mcc_schedule_next(void)
{
    if (!s_mcc || !s_mcc->op_kick_timer) {
        return;
    }

    esp_timer_stop(s_mcc->op_kick_timer);
    esp_err_t ret = esp_timer_start_once(s_mcc->op_kick_timer, BT_AUDIO_LE_MCC_OP_KICK_DELAY_US);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Schedule next MCC operation failed: %s", esp_err_to_name(ret));
    }
}

static void bt_audio_le_mcc_try_execute_next(void)
{
    while (true) {
        if (!s_mcc || !s_mcc->op_lock) {
            return;
        }

        bt_audio_le_mcc_op_node_t *node = NULL;

        if (xSemaphoreTake(s_mcc->op_lock, portMAX_DELAY) != pdTRUE) {
            ESP_LOGE(TAG, "Take MCC operation lock failed");
            return;
        }

        if (s_mcc->stopped || s_mcc->op_busy || s_mcc->op_head == NULL) {
            xSemaphoreGive(s_mcc->op_lock);
            return;
        }

        node = s_mcc->op_head;
        s_mcc->op_head = node->next;
        if (s_mcc->op_head == NULL) {
            s_mcc->op_tail = NULL;
        }
        s_mcc->op_busy = true;
        s_mcc->active_op_type = node->type;
        s_mcc->active_op_conn_handle = node->conn_handle;
        s_mcc->active_op_opcode = node->opcode;
        xSemaphoreGive(s_mcc->op_lock);

        bt_audio_le_mcc_op_type_t type = node->type;
        uint16_t conn_handle = node->conn_handle;
        uint8_t opcode = node->opcode;
        esp_err_t ret = bt_audio_le_mcc_execute_op(node);
        heap_caps_free(node);
        if (ret == ESP_OK) {
            bt_audio_le_mcc_start_op_timer(type, conn_handle, opcode);
            return;
        }

        if (xSemaphoreTake(s_mcc->op_lock, portMAX_DELAY) != pdTRUE) {
            ESP_LOGE(TAG, "Take MCC operation lock failed");
            return;
        }
        bt_audio_le_mcc_reset_active_op();
        xSemaphoreGive(s_mcc->op_lock);
    }
}

static void bt_audio_le_mcc_complete_op(bt_audio_le_mcc_op_type_t type)
{
    if (!s_mcc || !s_mcc->op_lock) {
        return;
    }

    if (xSemaphoreTake(s_mcc->op_lock, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "Take MCC operation lock failed");
        return;
    }
    if (s_mcc->stopped || !s_mcc->op_busy || s_mcc->active_op_type != type) {
        xSemaphoreGive(s_mcc->op_lock);
        return;
    }
    bt_audio_le_mcc_reset_active_op();
    xSemaphoreGive(s_mcc->op_lock);

    bt_audio_le_mcc_stop_op_timer();
    bt_audio_le_mcc_schedule_next();
}

static void bt_audio_le_mcc_op_timer_cb(void *arg)
{
    if (!s_mcc || !s_mcc->op_lock) {
        return;
    }

    if (xSemaphoreTake(s_mcc->op_lock, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "Take MCC operation lock failed");
        return;
    }

    bool module_stopped = s_mcc->stopped;
    if (!module_stopped && s_mcc->op_busy &&
        s_mcc->active_op_started_us > 0 &&
        esp_timer_get_time() - s_mcc->active_op_started_us >= BT_AUDIO_LE_MCC_OP_TIMEOUT_US) {
        ESP_LOGW(TAG, "MCC operation timeout: type %d, conn_handle %u, opcode %u",
                 s_mcc->active_op_type, s_mcc->active_op_conn_handle, s_mcc->active_op_opcode);
        bt_audio_le_mcc_reset_active_op();
    }
    xSemaphoreGive(s_mcc->op_lock);

    if (!module_stopped) {
        bt_audio_le_mcc_schedule_next();
    }
}

static void bt_audio_le_mcc_kick_timer_cb(void *arg)
{
    bt_audio_le_mcc_try_execute_next();
}

static esp_err_t bt_audio_le_mcc_queue_op(bt_audio_le_mcc_op_type_t type, uint16_t conn_handle, uint8_t opcode)
{
    ESP_RETURN_ON_FALSE(s_mcc && conn_handle != BT_AUDIO_LE_MCC_CONN_HANDLE_NONE,
                        ESP_ERR_INVALID_STATE, TAG, "MCC not discovered");
    ESP_RETURN_ON_FALSE(s_mcc->op_lock, ESP_ERR_INVALID_STATE, TAG, "MCC operation lock not initialized");

    bt_audio_le_mcc_op_node_t *node = heap_caps_calloc_prefer(1, sizeof(*node), 2,
                                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                                              MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(node, ESP_ERR_NO_MEM, TAG, "No memory for pending MCC operation");
    node->type = type;
    node->conn_handle = conn_handle;
    node->opcode = opcode;

    if (xSemaphoreTake(s_mcc->op_lock, portMAX_DELAY) != pdTRUE) {
        heap_caps_free(node);
        ESP_LOGE(TAG, "Take MCC operation lock failed");
        return ESP_FAIL;
    }
    if (s_mcc->stopped) {
        heap_caps_free(node);
        xSemaphoreGive(s_mcc->op_lock);
        return ESP_ERR_INVALID_STATE;
    }

    bt_audio_le_mcc_insert_pending_op(node);
    xSemaphoreGive(s_mcc->op_lock);

    bt_audio_le_mcc_schedule_next();
    return ESP_OK;
}

static inline void bt_audio_le_mcc_queue_read_op(bt_audio_le_mcc_op_type_t type, uint16_t conn_handle)
{
    bt_audio_le_mcc_queue_op(type, conn_handle, 0);
}

static esp_err_t bt_audio_le_mcc_send_cmd(uint8_t opcode)
{
    ESP_RETURN_ON_FALSE(s_mcc && !s_mcc->stopped, ESP_ERR_INVALID_STATE, TAG, "MCC not initialized");
    return bt_audio_le_mcc_queue_op(BT_AUDIO_LE_MCC_OP_CMD, s_mcc->conn_handle, opcode);
}

static esp_err_t bt_audio_le_mcc_play(void)
{
    return bt_audio_le_mcc_send_cmd(ESP_BLE_AUDIO_MCS_OPC_PLAY);
}

static esp_err_t bt_audio_le_mcc_pause(void)
{
    return bt_audio_le_mcc_send_cmd(ESP_BLE_AUDIO_MCS_OPC_PAUSE);
}

static esp_err_t bt_audio_le_mcc_stop(void)
{
    return bt_audio_le_mcc_send_cmd(ESP_BLE_AUDIO_MCS_OPC_STOP);
}

static esp_err_t bt_audio_le_mcc_next(void)
{
    return bt_audio_le_mcc_send_cmd(ESP_BLE_AUDIO_MCS_OPC_NEXT_TRACK);
}

static esp_err_t bt_audio_le_mcc_prev(void)
{
    return bt_audio_le_mcc_send_cmd(ESP_BLE_AUDIO_MCS_OPC_PREV_TRACK);
}

static inline esp_err_t bt_audio_le_mcc_request_metadata_read(esp_err_t ret, uint32_t mask,
                                                              uint32_t metadata, bt_audio_le_mcc_op_type_t type,
                                                              bool *requested)
{
    if (!(mask & metadata)) {
        return ret;
    }
    return bt_audio_le_mcc_merge_read_result(ret,
                                             bt_audio_le_mcc_queue_op(type, s_mcc->conn_handle, 0),
                                             requested);
}

static esp_err_t bt_audio_le_mcc_request_metadata(uint32_t mask)
{
    ESP_RETURN_ON_FALSE(s_mcc && s_mcc->conn_handle != BT_AUDIO_LE_MCC_CONN_HANDLE_NONE,
                        ESP_ERR_INVALID_STATE, TAG, "MCC not discovered");

    esp_err_t ret = ESP_OK;
    bool requested = false;

    ret = bt_audio_le_mcc_request_metadata_read(ret, mask, ESP_BT_AUDIO_PLAYBACK_METADATA_TITLE,
                                                BT_AUDIO_LE_MCC_OP_READ_TRACK_TITLE, &requested);
    ret = bt_audio_le_mcc_request_metadata_read(ret, mask, ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYING_TIME,
                                                BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION, &requested);
    ret = bt_audio_le_mcc_request_metadata_read(ret, mask, ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYER_NAME,
                                                BT_AUDIO_LE_MCC_OP_READ_PLAYER_NAME, &requested);
#if CONFIG_BT_MCC_OTS
    if (!s_mcc->no_track_obj_id) {
        ret = bt_audio_le_mcc_request_metadata_read(ret, mask, ESP_BT_AUDIO_PLAYBACK_METADATA_COVER_ART,
                                                    BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT_ID, &requested);
    }
#endif  /* CONFIG_BT_MCC_OTS */

    uint32_t unsupported = mask & ~BT_AUDIO_LE_MCC_METADATA_SUPPORTED_MASK;
    if (unsupported) {
        ESP_LOGD(TAG, "MCC metadata mask 0x%08lx is not supported by current MCS mapping", unsupported);
    }

    if (requested) {
        return ESP_OK;
    }
    if (ret == ESP_OK) {
        ESP_LOGW(TAG, "Request MCC metadata: no supported metadata in mask 0x%08lx", mask);
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_LOGE(TAG, "Request MCC metadata failed: %s", esp_err_to_name(ret));
    return ret;
}

static esp_err_t bt_audio_le_mcc_reg_notifications(uint32_t mask)
{
    ESP_RETURN_ON_FALSE(s_mcc && !s_mcc->stopped, ESP_ERR_INVALID_STATE, TAG, "MCC not initialized");

    s_mcc->notify_mask = mask;

    if (s_mcc->conn_handle == BT_AUDIO_LE_MCC_CONN_HANDLE_NONE) {
        return ESP_OK;
    }

    if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE) {
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_MEDIA_STATE, s_mcc->conn_handle);
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED) {
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_POSITION, s_mcc->conn_handle);
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE) {
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_TITLE, s_mcc->conn_handle);
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION, s_mcc->conn_handle);
    }
    return ESP_OK;
}

static void bt_audio_le_mcc_discover_mcs_cb(esp_ble_conn_t *conn, int err)
{
    if (!conn) {
        ESP_LOGE(TAG, "MCS discovery complete: conn is NULL");
        return;
    }
    if (!s_mcc || s_mcc->stopped) {
        return;
    }

    if (err == 0) {
        s_mcc->conn_handle = conn->handle;
        s_mcc->no_track_obj_id = false;
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_OPCODES_SUPPORTED, conn->handle);
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_TITLE, conn->handle);
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION, conn->handle);
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_PLAYER_NAME, conn->handle);
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_CONTENT_CONTROL_ID, conn->handle);
    }
    bool unavailable = err == -ENOENT || err == -ENODATA;
    bt_audio_le_remote_capability_update(
        conn->handle, ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_MCS_SERVER,
        unavailable ? ESP_BT_AUDIO_LE_CAPABILITY_STATE_UNAVAILABLE :
        err ? ESP_BT_AUDIO_LE_CAPABILITY_STATE_FAILED :
            ESP_BT_AUDIO_LE_CAPABILITY_STATE_AVAILABLE,
        unavailable ? 0 : err);
    bt_audio_le_profile_discovery_complete(
        conn->handle, ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_MCS_SERVER, ESP_OK);
}

static void bt_audio_le_mcc_send_cmd_cb(esp_ble_conn_t *conn, int err, const esp_ble_audio_mpl_cmd_t *cmd)
{
    if (err) {
        ESP_LOGW(TAG, "MCC command complete: err %d, opcode %u", err, cmd ? cmd->opcode : 0);
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_CMD);
}

static void bt_audio_le_mcc_cmd_ntf(esp_ble_conn_t *conn, int err, const esp_ble_audio_mpl_cmd_ntf_t *ntf)
{
    if (err) {
        ESP_LOGW(TAG, "MCC command notify: err %d", err);
        return;
    }
    if (!s_mcc || s_mcc->stopped) {
        return;
    }
    if (s_mcc->notify_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE) {
        bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_MEDIA_STATE, s_mcc->conn_handle);
    }
}

static void bt_audio_le_mcc_track_changed_ntf(esp_ble_conn_t *conn, int err)
{
    if (err) {
        ESP_LOGW(TAG, "MCC track changed notification failed, err %d", err);
        return;
    }
    if (!s_mcc || s_mcc->stopped) {
        return;
    }
    if (s_mcc->notify_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE) {
        bt_audio_le_mcc_dispatch_playback_status(ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE, 0);
    }
    bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_TITLE, s_mcc->conn_handle);
    bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION, s_mcc->conn_handle);
}

static void bt_audio_le_mcc_read_media_state_cb(esp_ble_conn_t *conn, int err, uint8_t state)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_MEDIA_STATE);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC media state, err %d", err);
    } else {
        if (s_mcc->notify_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE) {
            bt_audio_le_mcc_dispatch_playback_status(ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE,
                                                     bt_audio_le_mcc_media_state_to_playback_status(state));
        }
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_MEDIA_STATE);
}

static void bt_audio_le_mcc_read_player_name_cb(esp_ble_conn_t *conn, int err, const char *name)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_PLAYER_NAME);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC player name, err %d", err);
    } else {
        bt_audio_le_mcc_dispatch_metadata(ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYER_NAME,
                                          (uint8_t *)name,
                                          name ? strlen(name) : 0);
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_PLAYER_NAME);
}

static void bt_audio_le_mcc_read_track_title_cb(esp_ble_conn_t *conn, int err, const char *title)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_TITLE);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC track title, err %d", err);
    } else {
        bt_audio_le_mcc_dispatch_metadata(ESP_BT_AUDIO_PLAYBACK_METADATA_TITLE,
                                          (uint8_t *)title,
                                          title ? strlen(title) : 0);
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_TITLE);
}

static void bt_audio_le_mcc_read_track_duration_cb(esp_ble_conn_t *conn, int err, int32_t dur)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC track duration, err %d", err);
    } else {
        int len = snprintf(s_mcc->duration_str, sizeof(s_mcc->duration_str), "%ld", (long)dur);
        if (len < 0) {
            ESP_LOGE(TAG, "Read MCC track duration failed: format error");
            bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION);
            return;
        }
        size_t value_len = (size_t)len;
        if (value_len >= sizeof(s_mcc->duration_str)) {
            value_len = sizeof(s_mcc->duration_str) - 1;
        }
        bt_audio_le_mcc_dispatch_metadata(ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYING_TIME,
                                          (uint8_t *)s_mcc->duration_str,
                                          value_len);
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_DURATION);
}

static void bt_audio_le_mcc_read_track_position_cb(esp_ble_conn_t *conn, int err, int32_t pos)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_POSITION);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC track position, err %d", err);
    } else {
        if (s_mcc->notify_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED) {
            bt_audio_le_mcc_dispatch_playback_status(ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED, pos);
        }
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_TRACK_POSITION);
}

static void bt_audio_le_mcc_read_playback_speed_cb(esp_ble_conn_t *conn, int err, int8_t speed)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_PLAYBACK_SPEED);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC playback speed, err %d", err);
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_PLAYBACK_SPEED);
}

static void bt_audio_le_mcc_read_seeking_speed_cb(esp_ble_conn_t *conn, int err, int8_t speed)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_SEEKING_SPEED);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC seeking speed, err %d", err);
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_SEEKING_SPEED);
}

static void bt_audio_le_mcc_read_playing_order_cb(esp_ble_conn_t *conn, int err, uint8_t order)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_PLAYING_ORDER);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC playing order, err %d", err);
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_PLAYING_ORDER);
}

static void bt_audio_le_mcc_read_playing_orders_supported_cb(esp_ble_conn_t *conn, int err, uint16_t orders)
{
    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_PLAYING_ORDERS_SUPPORTED);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC playing orders supported, err %d", err);
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_PLAYING_ORDERS_SUPPORTED);
}

static void bt_audio_le_mcc_opcodes_supported_cb(esp_ble_conn_t *conn, int err, uint32_t opcodes)
{
    esp_bt_audio_playback_ops_t playback_ops = {0};

    if (!s_mcc || s_mcc->stopped || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_OPCODES_SUPPORTED);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC opcodes, err %d", err);
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_OPCODES_SUPPORTED);
        return;
    }

    bt_audio_ops_get_playback(&playback_ops);

    s_mcc->opcodes = opcodes;
    playback_ops.play = (opcodes & ESP_BLE_AUDIO_MCS_OPC_SUP_PLAY) ? bt_audio_le_mcc_play : NULL;
    playback_ops.pause = (opcodes & ESP_BLE_AUDIO_MCS_OPC_SUP_PAUSE) ? bt_audio_le_mcc_pause : NULL;
    playback_ops.stop = (opcodes & ESP_BLE_AUDIO_MCS_OPC_SUP_STOP) ? bt_audio_le_mcc_stop : NULL;
    playback_ops.next = (opcodes & ESP_BLE_AUDIO_MCS_OPC_SUP_NEXT_TRACK) ? bt_audio_le_mcc_next : NULL;
    playback_ops.prev = (opcodes & ESP_BLE_AUDIO_MCS_OPC_SUP_PREV_TRACK) ? bt_audio_le_mcc_prev : NULL;
    playback_ops.request_metadata = bt_audio_le_mcc_request_metadata;
    playback_ops.reg_notifications = bt_audio_le_mcc_reg_notifications;

    bt_audio_ops_set_playback(&playback_ops);

    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_OPCODES_SUPPORTED);
}

#if CONFIG_BT_MCC_OTS
static void bt_audio_le_mcc_dispatch_cover_art_object(const char *name, bt_audio_le_mcc_op_type_t type,
                                                      int err, struct net_buf_simple *buf)
{
    if (!s_mcc || s_mcc->stopped || !buf) {
        bt_audio_le_mcc_complete_op(type);
        return;
    }
    if (err) {
        if (err == -EMSGSIZE) {
            ESP_LOGW(TAG, "MCC %s object was truncated; skip cover art dispatch", name);
        } else {
            ESP_LOGE(TAG, "Failed to read MCC %s object, err %d", name, err);
        }
        bt_audio_le_mcc_complete_op(type);
        return;
    }

    const uint8_t *pic = NULL;
    size_t pic_len = 0;
    if (bt_audio_le_mcc_dispatch_image(buf->data, buf->len) ||
        (bt_audio_le_mcc_id3_apic(buf->data, buf->len, &pic, &pic_len) &&
         bt_audio_le_mcc_dispatch_image(pic, pic_len))) {
        bt_audio_le_mcc_complete_op(type);
        return;
    }

    ESP_LOGW(TAG, "MCC %s object has no supported cover image, size %u", name, buf->len);
    bt_audio_le_mcc_complete_op(type);
}

static void bt_audio_le_mcc_read_current_track_obj_id_cb(esp_ble_conn_t *conn, int err, uint64_t id)
{
    if (!s_mcc || !conn) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT_ID);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC current track object ID, err %d", err);
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT_ID);
        return;
    }

    ESP_LOGI(TAG, "MCC current track object ID: 0x%012llx", (unsigned long long)id);
    if (!ESP_BLE_AUDIO_MCS_VALID_OBJ_ID(id)) {
        ESP_LOGW(TAG, "MCC current track object ID is invalid, skip cover art");
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT_ID);
        return;
    }
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT_ID);
    bt_audio_le_mcc_queue_read_op(BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT, conn->handle);
}

static void bt_audio_le_mcc_otc_current_track_object(esp_ble_conn_t *conn, int err, struct net_buf_simple *buf)
{
    bt_audio_le_mcc_dispatch_cover_art_object("current track", BT_AUDIO_LE_MCC_OP_READ_CURRENT_TRACK_OBJECT,
                                              err, buf);
}
#endif  /* CONFIG_BT_MCC_OTS */

static void bt_audio_le_mcc_content_control_id_cb(esp_ble_conn_t *conn, int err, uint8_t ccid)
{
    if (!s_mcc || s_mcc->stopped) {
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_CONTENT_CONTROL_ID);
        return;
    }
    if (err) {
        ESP_LOGE(TAG, "Failed to read MCC content control ID, err %d", err);
        bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_CONTENT_CONTROL_ID);
        return;
    }
    s_mcc->content_control_id = ccid;
    bt_audio_le_mcc_complete_op(BT_AUDIO_LE_MCC_OP_READ_CONTENT_CONTROL_ID);
}

static const esp_ble_audio_mcc_cb_t s_mcc_cbs = {
    .discover_mcs = bt_audio_le_mcc_discover_mcs_cb,
    .send_cmd = bt_audio_le_mcc_send_cmd_cb,
    .cmd_ntf = bt_audio_le_mcc_cmd_ntf,
    .track_changed_ntf = bt_audio_le_mcc_track_changed_ntf,
    .read_player_name = bt_audio_le_mcc_read_player_name_cb,
    .read_track_title = bt_audio_le_mcc_read_track_title_cb,
    .read_track_duration = bt_audio_le_mcc_read_track_duration_cb,
    .read_track_position = bt_audio_le_mcc_read_track_position_cb,
    .read_playback_speed = bt_audio_le_mcc_read_playback_speed_cb,
    .read_seeking_speed = bt_audio_le_mcc_read_seeking_speed_cb,
    .read_playing_order = bt_audio_le_mcc_read_playing_order_cb,
    .read_playing_orders_supported = bt_audio_le_mcc_read_playing_orders_supported_cb,
    .read_media_state = bt_audio_le_mcc_read_media_state_cb,
    .read_opcodes_supported = bt_audio_le_mcc_opcodes_supported_cb,
    .read_content_control_id = bt_audio_le_mcc_content_control_id_cb,
#if CONFIG_BT_MCC_OTS
    .read_current_track_obj_id = bt_audio_le_mcc_read_current_track_obj_id_cb,
    .otc_current_track_object = bt_audio_le_mcc_otc_current_track_object,
#endif  /* CONFIG_BT_MCC_OTS */
};

static esp_err_t bt_audio_le_mcc_discovery_start(uint16_t conn_handle,
                                                 void *user_ctx)
{
    return bt_audio_le_mcc_discover(conn_handle);
}

esp_err_t bt_audio_le_mcc_init(void)
{
    ESP_RETURN_ON_FALSE(!s_mcc, ESP_ERR_INVALID_STATE, TAG, "MCC already initialized");

    s_mcc = heap_caps_calloc_prefer(1, sizeof(*s_mcc), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(s_mcc, ESP_ERR_NO_MEM, TAG, "No memory for MCC");
    s_mcc->conn_handle = BT_AUDIO_LE_MCC_CONN_HANDLE_NONE;
    s_mcc->op_lock = xSemaphoreCreateMutex();
    if (!s_mcc->op_lock) {
        ESP_LOGE(TAG, "Create MCC operation lock failed");
        bt_audio_le_mcc_free_context(false);
        return ESP_ERR_NO_MEM;
    }

    esp_timer_create_args_t timer_args = {
        .callback = bt_audio_le_mcc_op_timer_cb,
        .name = "mcc_op_timer",
    };
    esp_err_t ret = esp_timer_create(&timer_args, &s_mcc->op_timer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Create MCC operation timer failed: %s", esp_err_to_name(ret));
        bt_audio_le_mcc_free_context(false);
        return ret;
    }

    esp_timer_create_args_t kick_timer_args = {
        .callback = bt_audio_le_mcc_kick_timer_cb,
        .name = "mcc_op_kick",
    };
    ret = esp_timer_create(&kick_timer_args, &s_mcc->op_kick_timer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Create MCC operation kick timer failed: %s", esp_err_to_name(ret));
        bt_audio_le_mcc_free_context(false);
        return ret;
    }

    ret = esp_ble_audio_mcc_init((esp_ble_audio_mcc_cb_t *)&s_mcc_cbs);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Init MCC failed: %s", esp_err_to_name(ret));
        bt_audio_le_mcc_free_context(false);
        return ret;
    }
    bt_audio_le_discovery_entry_t discovery = {
        .capabilities = ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_MCS_SERVER,
        .priority = BT_AUDIO_LE_DISCOVERY_PRIORITY_MCS,
        .start = bt_audio_le_mcc_discovery_start,
    };
    ret = bt_audio_le_profile_discovery_register(&discovery);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Init MCC failed: register discovery failed: %s",
                 esp_err_to_name(ret));
        bt_audio_le_mcc_free_context(true);
        return ret;
    }
    return ESP_OK;
}

void bt_audio_le_mcc_unload(void)
{
    if (!s_mcc) {
        return;
    }
    bt_audio_ops_set_playback(NULL);
    if (s_mcc->stopped) {
        return;
    }
    if (s_mcc->op_lock && xSemaphoreTake(s_mcc->op_lock, portMAX_DELAY) == pdTRUE) {
        s_mcc->stopped = true;
        bt_audio_le_mcc_clear_pending_ops();
        bt_audio_le_mcc_reset_active_op();
        xSemaphoreGive(s_mcc->op_lock);
    }
    if (s_mcc->op_timer) {
        esp_timer_stop_blocking(s_mcc->op_timer, portMAX_DELAY);
    }
    if (s_mcc->op_kick_timer) {
        esp_timer_stop_blocking(s_mcc->op_kick_timer, portMAX_DELAY);
    }
}

void bt_audio_le_mcc_deinit(void)
{
    bt_audio_le_mcc_unload();
    if (!s_mcc) {
        return;
    }
    if (s_mcc->op_timer) {
        esp_timer_delete(s_mcc->op_timer);
    }
    if (s_mcc->op_kick_timer) {
        esp_timer_delete(s_mcc->op_kick_timer);
    }
    if (s_mcc->op_lock) {
        vSemaphoreDelete(s_mcc->op_lock);
    }
    heap_caps_free(s_mcc);
    s_mcc = NULL;
}

void bt_audio_le_mcc_on_disconnect(uint16_t conn_handle)
{
    if (!s_mcc || s_mcc->stopped || s_mcc->conn_handle != conn_handle) {
        return;
    }

    bt_audio_ops_set_playback(NULL);
    bt_audio_le_mcc_stop_op_timer();
    if (s_mcc->op_kick_timer) {
        esp_timer_stop(s_mcc->op_kick_timer);
    }
    if (s_mcc->op_lock && xSemaphoreTake(s_mcc->op_lock, portMAX_DELAY) == pdTRUE) {
        bt_audio_le_mcc_clear_pending_ops();
        bt_audio_le_mcc_reset_active_op();
        xSemaphoreGive(s_mcc->op_lock);
    }
    s_mcc->conn_handle = BT_AUDIO_LE_MCC_CONN_HANDLE_NONE;
    s_mcc->opcodes = 0;
    s_mcc->notify_mask = 0;
    s_mcc->content_control_id = 0;
    s_mcc->duration_str[0] = '\0';
}

esp_err_t bt_audio_le_mcc_discover(uint16_t conn_handle)
{
    ESP_RETURN_ON_FALSE(s_mcc && !s_mcc->stopped, ESP_ERR_INVALID_STATE, TAG, "MCC not initialized");
    esp_err_t ret = esp_ble_audio_mcc_discover_mcs(conn_handle, true);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Discover MCC failed: conn_handle %u, err %s", conn_handle, esp_err_to_name(ret));
        bt_audio_le_remote_capability_update(conn_handle, ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_MCS_SERVER,
                                             ESP_BT_AUDIO_LE_CAPABILITY_STATE_FAILED, ret);
    }
    return ret;
}
