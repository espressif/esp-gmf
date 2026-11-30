/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdint.h>
#include <string.h>
#include <sys/queue.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

#ifdef CONFIG_BT_AVRCP_ENABLED
#include "esp_avrc_api.h"
#endif  /* CONFIG_BT_AVRCP_ENABLED */

#include "esp_bt_audio_playback.h"
#include "esp_bt_audio_stream.h"
#include "bt_audio_avrcp.h"
#include "bt_audio_event_notify.h"
#include "bt_audio_idf_compat.h"
#include "bt_audio_ops.h"

#define AVRCP_CT_KEY_DEFAULT_HOLD_MS  (200)
#define AVRCP_CT_DEINIT_TIMEOUT_MS    (5000)
#define AVRCP_CT_EG_DEINIT_DONE       BIT0

/* Labels 14 and 15 are reserved for stack-initiated Play/Pause commands. */
#if BT_AUDIO_IDF_CLASSIC_LEGACY_API
#define AVRCP_CT_TRANSACTION_LABEL_COUNT  (ESP_AVRC_TRANS_LABEL_MAX - 1)
#else
#define AVRCP_CT_TRANSACTION_LABEL_COUNT  (ESP_USER_AVRC_TRANS_LABEL_MAX + 1)
#endif  /* BT_AUDIO_IDF_CLASSIC_LEGACY_API */

typedef struct avrcp_ct_key_evt {
    uint8_t                         key_state;
    uint8_t                         key_code;
    esp_timer_handle_t              timer;
    STAILQ_ENTRY(avrcp_ct_key_evt)  next;
} avrcp_ct_key_evt_t;

STAILQ_HEAD(avrcp_ct_key_evt_q, avrcp_ct_key_evt);

#define COVER_ART_HANDLE_LEN         (ESP_AVRC_CA_IMAGE_HANDLE_LEN)
#define COVER_ART_MTU_MAX            (512)
#define COVER_ART_IMG_INIT_SIZE      (32 * 1024)
#define COVER_ART_IMG_INCREASE_STEP  (8 * 1024)
#define COVER_ART_IMG_MAX_BYTES      (128 * 1024)

/**
 * @brief  Cover art context
 */
typedef struct {
    esp_avrc_cover_art_conn_state_t  connected;                             /*!< Cover art connection state */
    uint8_t                          image_handle[COVER_ART_HANDLE_LEN];    /*!< Last successfully completed handle */
    uint8_t                          pending_handle[COVER_ART_HANDLE_LEN];  /*!< Handle requested for this transfer */
    bool                             transmitting;                          /*!< True while transfer is in progress */
    uint8_t                         *image_buf;                             /*!< Allocated buffer for image data */
    uint32_t                         image_buf_size;                        /*!< Allocated size of image_buf */
    uint32_t                         image_size;                            /*!< Bytes received in this transfer */
} cover_art_ctx_t;

/**
 * @brief  AVRCP Controller profile runtime context
 */
typedef struct {
    bool  is_connected;  /*!< True when AVRCP CT is connected to a remote device */
    bool  is_active;     /*!< True when AVRCP operations are active */
#if !BT_AUDIO_IDF_CLASSIC_LEGACY_API
    esp_avrc_conn_hdl_t  conn_hdl;                           /*!< AVRCP connection handle of the remote device */
#endif                                                       /* !BT_AUDIO_IDF_CLASSIC_LEGACY_API */
    esp_avrc_rn_evt_cap_mask_t  remote_capabilities;         /*!< Remote target's supported RN events */
    uint32_t                    register_notification_mask;  /*!< Bitmask of events the app registered */
    uint16_t                    remote_tg_feature_flags;     /*!< Remote TG feature flags */
    uint8_t                     transaction_label;           /*!< Transaction label for outgoing commands */
    struct avrcp_ct_key_evt_q   key_evt_q;                   /*!< Passthrough key press/release timers awaiting release */
    bool                        deinit_pending;              /*!< True while stack deinitialization is pending */
#if CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED
    cover_art_ctx_t  cover_art;  /*!< Cover art context */
#endif  /* CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED */
} avrcp_ct_ctx_t;

static const char *TAG = "BT_AUD_AVRC_CT";
static avrcp_ct_ctx_t *avrcp_ct = NULL;
static StaticEventGroup_t s_prof_eg_storage;
static EventGroupHandle_t s_prof_eg = NULL;

static SemaphoreHandle_t s_key_evt_lock;
static StaticSemaphore_t s_key_evt_lock_buf;

static uint8_t convt_mask_to_avrcp_md_attr_mask(uint32_t mask)
{
    uint8_t attr_mask = 0;

    if (mask & ESP_BT_AUDIO_PLAYBACK_METADATA_TITLE) {
        attr_mask |= ESP_AVRC_MD_ATTR_TITLE;
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_METADATA_ARTIST) {
        attr_mask |= ESP_AVRC_MD_ATTR_ARTIST;
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_METADATA_ALBUM) {
        attr_mask |= ESP_AVRC_MD_ATTR_ALBUM;
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_METADATA_TRACK_NUM) {
        attr_mask |= ESP_AVRC_MD_ATTR_TRACK_NUM;
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_METADATA_NUM_TRACKS) {
        attr_mask |= ESP_AVRC_MD_ATTR_NUM_TRACKS;
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_METADATA_GENRE) {
        attr_mask |= ESP_AVRC_MD_ATTR_GENRE;
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYING_TIME) {
        attr_mask |= ESP_AVRC_MD_ATTR_PLAYING_TIME;
    }
    if (mask & ESP_BT_AUDIO_PLAYBACK_METADATA_COVER_ART) {
        attr_mask |= ESP_AVRC_MD_ATTR_COVER_ART;
    }
    return attr_mask;
}

static uint32_t convt_avrcp_md_attr_to_mask(uint8_t attr_id)
{
    switch (attr_id) {
        case ESP_AVRC_MD_ATTR_TITLE:
            return ESP_BT_AUDIO_PLAYBACK_METADATA_TITLE;
        case ESP_AVRC_MD_ATTR_ARTIST:
            return ESP_BT_AUDIO_PLAYBACK_METADATA_ARTIST;
        case ESP_AVRC_MD_ATTR_ALBUM:
            return ESP_BT_AUDIO_PLAYBACK_METADATA_ALBUM;
        case ESP_AVRC_MD_ATTR_TRACK_NUM:
            return ESP_BT_AUDIO_PLAYBACK_METADATA_TRACK_NUM;
        case ESP_AVRC_MD_ATTR_NUM_TRACKS:
            return ESP_BT_AUDIO_PLAYBACK_METADATA_NUM_TRACKS;
        case ESP_AVRC_MD_ATTR_GENRE:
            return ESP_BT_AUDIO_PLAYBACK_METADATA_GENRE;
        case ESP_AVRC_MD_ATTR_PLAYING_TIME:
            return ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYING_TIME;
        case ESP_AVRC_MD_ATTR_COVER_ART:
            return ESP_BT_AUDIO_PLAYBACK_METADATA_COVER_ART;
        default:
            ESP_LOGW(TAG, "CT metadata rsp evt: unsupported attr_id %u", attr_id);
            return 0;
    }
}

static inline uint8_t vol_from_avrc(uint8_t avrcp_vol)
{
    return (uint8_t)((avrcp_vol * 100) / 127);
}

static inline uint8_t vol_to_avrc(uint8_t app_vol)
{
    return (uint8_t)((app_vol * 127) / 100);
}

static uint8_t avrcp_ct_tl_acquire(void)
{
    if (avrcp_ct != NULL) {
        uint8_t transaction_label = avrcp_ct->transaction_label;
        avrcp_ct->transaction_label = (transaction_label + 1) % AVRCP_CT_TRANSACTION_LABEL_COUNT;
        return transaction_label;
    } else {
        ESP_LOGW(TAG, "CT not initialized");
        return 0;
    }
}

static esp_err_t avrcp_ct_send_passthrough(uint8_t tl, uint8_t key_code, uint8_t key_state)
{
#if BT_AUDIO_IDF_CLASSIC_LEGACY_API
    return esp_avrc_ct_send_passthrough_cmd(tl, key_code, key_state);
#else
    if (!avrcp_ct) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_avrc_ct_send_passthrough_cmd_by_handle(avrcp_ct->conn_hdl, tl, key_code, key_state);
#endif  /* BT_AUDIO_IDF_CLASSIC_LEGACY_API */
}

static esp_err_t avrcp_ct_send_metadata(uint8_t tl, uint8_t attr_mask)
{
#if BT_AUDIO_IDF_CLASSIC_LEGACY_API
    return esp_avrc_ct_send_metadata_cmd(tl, attr_mask);
#else
    return esp_avrc_ct_send_metadata_cmd_by_handle(avrcp_ct->conn_hdl, tl, attr_mask);
#endif  /* BT_AUDIO_IDF_CLASSIC_LEGACY_API */
}

static esp_err_t avrcp_ct_send_register_notification(uint8_t tl, uint8_t event_id,
                                                     uint32_t event_parameter)
{
#if BT_AUDIO_IDF_CLASSIC_LEGACY_API
    return esp_avrc_ct_send_register_notification_cmd(tl, event_id, event_parameter);
#else
    return esp_avrc_ct_send_register_notification_cmd_by_handle(avrcp_ct->conn_hdl, tl, event_id,
                                                                event_parameter);
#endif  /* BT_AUDIO_IDF_CLASSIC_LEGACY_API */
}

static esp_err_t avrcp_ct_send_set_absolute_volume(uint8_t tl, uint8_t volume)
{
#if BT_AUDIO_IDF_CLASSIC_LEGACY_API
    return esp_avrc_ct_send_set_absolute_volume_cmd(tl, volume);
#else
    return esp_avrc_ct_send_set_absolute_volume_cmd_by_handle(avrcp_ct->conn_hdl, tl, volume);
#endif  /* BT_AUDIO_IDF_CLASSIC_LEGACY_API */
}

static esp_err_t avrcp_ct_send_get_rn_capabilities(uint8_t tl)
{
#if BT_AUDIO_IDF_CLASSIC_LEGACY_API
    return esp_avrc_ct_send_get_rn_capabilities_cmd(tl);
#else
    return esp_avrc_ct_send_get_rn_capabilities_cmd_by_handle(avrcp_ct->conn_hdl, tl);
#endif  /* BT_AUDIO_IDF_CLASSIC_LEGACY_API */
}

static void avrcp_ct_key_timer_cb(void *arg)
{
    avrcp_ct_key_evt_t *evt = (avrcp_ct_key_evt_t *)arg;
    xSemaphoreTake(s_key_evt_lock, portMAX_DELAY);
    avrcp_ct_ctx_t *ctx = avrcp_ct;
    if (!ctx) {
        xSemaphoreGive(s_key_evt_lock);
        return;
    }
    avrcp_ct_key_evt_t *found = NULL;
    STAILQ_FOREACH (found, &ctx->key_evt_q, next) {
        if (found == evt) {
            break;
        }
    }
    if (found != evt) {
        xSemaphoreGive(s_key_evt_lock);
        return;
    }
    STAILQ_REMOVE(&ctx->key_evt_q, evt, avrcp_ct_key_evt, next);
    bool send_release = evt->key_state == ESP_AVRC_PT_CMD_STATE_PRESSED;
    uint8_t tl = avrcp_ct_tl_acquire();
    uint8_t key_code = evt->key_code;
    /* The RELEASED post may block on the BTC queue, so the node is consumed under the lock. */
    esp_timer_delete(evt->timer);
    free(evt);
    xSemaphoreGive(s_key_evt_lock);
    if (send_release) {
        avrcp_ct_send_passthrough(tl, key_code, ESP_AVRC_PT_CMD_STATE_RELEASED);
    }
}

static esp_err_t avrcp_ct_key_press(uint32_t key_code, uint32_t last_ms)
{
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        return ESP_ERR_INVALID_STATE;
    }

    avrcp_ct_key_evt_t *evt = heap_caps_calloc_prefer(1, sizeof(avrcp_ct_key_evt_t), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    if (!evt) {
        ESP_LOGW(TAG, "Failed to malloc space for avrcp_ct_key_evt_t");
        return ESP_ERR_NO_MEM;
    }
    evt->key_code = key_code;
    evt->key_state = ESP_AVRC_PT_CMD_STATE_PRESSED;
    esp_timer_create_args_t timer_args = {
        .callback = avrcp_ct_key_timer_cb,
        .arg = evt,
        .name = "avrcp_ct_key_timer"};
    esp_timer_create(&timer_args, &evt->timer);
    if (!evt->timer) {
        ESP_LOGW(TAG, "Failed to create timer");
        free(evt);
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_key_evt_lock, portMAX_DELAY);
    avrcp_ct_ctx_t *ctx = avrcp_ct;
    if (!ctx || !ctx->is_connected) {
        xSemaphoreGive(s_key_evt_lock);
        esp_timer_delete(evt->timer);
        free(evt);
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t tl = avrcp_ct_tl_acquire();
    xSemaphoreGive(s_key_evt_lock);

    /* The PRESSED post may block on the BTC queue, so the node stays private until it is sent. */
    avrcp_ct_send_passthrough(tl, evt->key_code, ESP_AVRC_PT_CMD_STATE_PRESSED);

    xSemaphoreTake(s_key_evt_lock, portMAX_DELAY);
    bool queued = false;
    if (avrcp_ct == ctx && ctx->is_connected) {
        STAILQ_INSERT_TAIL(&ctx->key_evt_q, evt, next);
        esp_timer_start_once(evt->timer, last_ms * 1000);
        queued = true;
    }
    xSemaphoreGive(s_key_evt_lock);
    if (!queued) {
        esp_timer_delete(evt->timer);
        free(evt);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t avrcp_ct_play()
{
    ESP_LOGI(TAG, "CT: Play command");
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        ESP_LOGW(TAG, "CT not connected");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = avrcp_ct_key_press(ESP_AVRC_PT_CMD_PLAY, AVRCP_CT_KEY_DEFAULT_HOLD_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to send play command");
    }
    return ret;
}

static esp_err_t avrcp_ct_pause()
{
    ESP_LOGI(TAG, "CT: Pause command");
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        ESP_LOGW(TAG, "CT not connected");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = avrcp_ct_key_press(ESP_AVRC_PT_CMD_PAUSE, AVRCP_CT_KEY_DEFAULT_HOLD_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to send pause command");
    }
    return ret;
}

static esp_err_t avrcp_ct_stop()
{
    ESP_LOGI(TAG, "CT: Stop command");
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        ESP_LOGW(TAG, "CT not connected");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = avrcp_ct_key_press(ESP_AVRC_PT_CMD_STOP, AVRCP_CT_KEY_DEFAULT_HOLD_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to send stop command");
    }
    return ret;
}

static esp_err_t avrcp_ct_next()
{
    ESP_LOGI(TAG, "CT: Next command");
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        ESP_LOGW(TAG, "CT not connected");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = avrcp_ct_key_press(ESP_AVRC_PT_CMD_FORWARD, AVRCP_CT_KEY_DEFAULT_HOLD_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to send forward command");
    }
    return ret;
}

static esp_err_t avrcp_ct_prev()
{
    ESP_LOGI(TAG, "CT: Previous command");
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        ESP_LOGW(TAG, "CT not connected");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = avrcp_ct_key_press(ESP_AVRC_PT_CMD_BACKWARD, AVRCP_CT_KEY_DEFAULT_HOLD_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to send backward command");
    }
    return ret;
}

static esp_err_t avrcp_ct_request_metadata(uint32_t mask)
{
    ESP_LOGD(TAG, "CT: Request metadata");
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        ESP_LOGW(TAG, "CT not connected");
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t attr_mask = convt_mask_to_avrcp_md_attr_mask(mask);
    return avrcp_ct_send_metadata(avrcp_ct_tl_acquire(), attr_mask);
}

static esp_err_t avrcp_ct_do_register_rn_event(esp_avrc_rn_evt_cap_mask_t *remote_capabilities, uint32_t mask)
{
    if (remote_capabilities && remote_capabilities->bits) {
        if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE) {
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, remote_capabilities, ESP_AVRC_RN_PLAY_STATUS_CHANGE)) {
                ESP_LOGD(TAG, "CT: register PLAY_STATUS_CHANGE notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_PLAY_STATUS_CHANGE, 0);
            }
        }
        if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE) {
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, remote_capabilities, ESP_AVRC_RN_TRACK_CHANGE)) {
                ESP_LOGD(TAG, "CT: register TRACK_CHANGE notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_TRACK_CHANGE, 0);
            }
        }
        if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_END) {
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, remote_capabilities, ESP_AVRC_RN_TRACK_REACHED_END)) {
                ESP_LOGD(TAG, "CT: register TRACK_REACHED_END notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_TRACK_REACHED_END, 0);
            }
        }
        if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_START) {
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, remote_capabilities, ESP_AVRC_RN_TRACK_REACHED_START)) {
                ESP_LOGD(TAG, "CT: register TRACK_REACHED_START notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_TRACK_REACHED_START, 0);
            }
        }
        if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED) {
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, remote_capabilities, ESP_AVRC_RN_PLAY_POS_CHANGED)) {
                ESP_LOGD(TAG, "CT: register PLAY_POS_CHANGED notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_PLAY_POS_CHANGED, 0);
            }
        }
        if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_NOW_PLAYING_CHANGE) {
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, remote_capabilities, ESP_AVRC_RN_NOW_PLAYING_CHANGE)) {
                ESP_LOGD(TAG, "CT: register NOW_PLAYING_CHANGE notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_NOW_PLAYING_CHANGE, 0);
            }
        }
        if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_AVAILABLE_PLAYERS_CHANGE) {
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, remote_capabilities, ESP_AVRC_RN_AVAILABLE_PLAYERS_CHANGE)) {
                ESP_LOGD(TAG, "CT: register AVAILABLE_PLAYERS_CHANGE notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_AVAILABLE_PLAYERS_CHANGE, 0);
            }
        }
        if (mask & ESP_BT_AUDIO_PLAYBACK_EVENT_ADDRESSED_PLAYER_CHANGE) {
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, remote_capabilities, ESP_AVRC_RN_ADDRESSED_PLAYER_CHANGE)) {
                ESP_LOGD(TAG, "CT: register ADDRESSED_PLAYER_CHANGE notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_ADDRESSED_PLAYER_CHANGE, 0);
            }
        }
    }
    return ESP_OK;
}

static esp_err_t avrcp_ct_register_notifications(uint32_t mask)
{
    ESP_LOGI(TAG, "CT: Register notifications mask 0x%x", mask);
    if (!avrcp_ct) {
        ESP_LOGW(TAG, "CT not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    avrcp_ct->register_notification_mask = mask;
    return avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, avrcp_ct->register_notification_mask);
}

static esp_err_t avrcp_ct_set_absolute_volume(uint32_t vol)
{
    ESP_LOGI(TAG, "CT: Set volume to %d (app range 0-100)", (int)vol);
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        ESP_LOGW(TAG, "CT not connected");
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t avrcp_vol = vol_to_avrc(vol);
    ESP_LOGI(TAG, "CT: Converted volume %d -> %d (AVRCP range 0-127)", (int)vol, avrcp_vol);
    return avrcp_ct_send_set_absolute_volume(avrcp_ct_tl_acquire(), avrcp_vol);
}

static esp_err_t avrcp_ct_set_relative_volume(bool up_down)
{
    ESP_LOGI(TAG, "CT: Set relative volume to %s", up_down ? "up" : "down");
    if (!avrcp_ct || !avrcp_ct->is_connected) {
        ESP_LOGW(TAG, "CT not connected");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t ret = avrcp_ct_key_press(up_down ? ESP_AVRC_PT_CMD_VOL_UP : ESP_AVRC_PT_CMD_VOL_DOWN, AVRCP_CT_KEY_DEFAULT_HOLD_MS);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to send relative volume command");
    }
    return ret;
}

static void avrcp_ct_handle_rn_event(esp_avrc_rn_event_ids_t event, esp_avrc_rn_param_t *param)
{
    switch (event) {
        case ESP_AVRC_RN_VOLUME_CHANGE: {
            ESP_LOGD(TAG, "CT volume change notify evt: volume %d", param->volume);
            esp_bt_audio_event_vol_absolute_t event_data = {0};
            event_data.context = ESP_BT_AUDIO_STREAM_CONTEXT_MEDIA;
            event_data.vol = vol_from_avrc(param->volume);
            event_data.mute = false;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE, &event_data);
            avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_VOLUME_CHANGE, 0);
            break;
        }
        case ESP_AVRC_RN_PLAY_STATUS_CHANGE: {
            ESP_LOGD(TAG, "CT play status change notify evt: play_status %d", param->playback);
            esp_bt_audio_event_playback_st_t event_data = {0};
            event_data.event = ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE;
            event_data.evt_param.play_status = (uint32_t)param->playback;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event_data);
            if (avrcp_ct && (avrcp_ct->register_notification_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE)) {
                avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_STATUS_CHANGE);
            }
            break;
        }
        case ESP_AVRC_RN_TRACK_CHANGE: {
            ESP_LOGD(TAG, "CT track change notify evt: track");
            esp_bt_audio_event_playback_st_t event_data = {0};
            event_data.event = ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event_data);
            if (avrcp_ct && (avrcp_ct->register_notification_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE)) {
                avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_CHANGE);
            }
            break;
        }
        case ESP_AVRC_RN_TRACK_REACHED_END: {
            ESP_LOGD(TAG, "CT track reached end notify evt: track");
            esp_bt_audio_event_playback_st_t event_data = {0};
            event_data.event = ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_END;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event_data);
            if (avrcp_ct && (avrcp_ct->register_notification_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_END)) {
                avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_END);
            }
            break;
        }
        case ESP_AVRC_RN_TRACK_REACHED_START: {
            ESP_LOGD(TAG, "CT track reached start notify evt: track");
            esp_bt_audio_event_playback_st_t event_data = {0};
            event_data.event = ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_START;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event_data);
            if (avrcp_ct && (avrcp_ct->register_notification_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_START)) {
                avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, ESP_BT_AUDIO_PLAYBACK_EVENT_TRACK_REACHED_START);
            }
            break;
        }
        case ESP_AVRC_RN_PLAY_POS_CHANGED: {
            ESP_LOGD(TAG, "CT play pos changed notify evt: play_pos");
            esp_bt_audio_event_playback_st_t event_data = {0};
            event_data.event = ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED;
            event_data.evt_param.position = param->play_pos;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event_data);
            if (avrcp_ct && (avrcp_ct->register_notification_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED)) {
                avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, ESP_BT_AUDIO_PLAYBACK_EVENT_PLAY_POS_CHANGED);
            }
            break;
        }
        case ESP_AVRC_RN_NOW_PLAYING_CHANGE: {
            ESP_LOGD(TAG, "CT now playing change notify evt: now_playing");
            esp_bt_audio_event_playback_st_t event_data = {0};
            event_data.event = ESP_BT_AUDIO_PLAYBACK_EVENT_NOW_PLAYING_CHANGE;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event_data);
            if (avrcp_ct && (avrcp_ct->register_notification_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_NOW_PLAYING_CHANGE)) {
                avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, ESP_BT_AUDIO_PLAYBACK_EVENT_NOW_PLAYING_CHANGE);
            }
            break;
        }
        case ESP_AVRC_RN_AVAILABLE_PLAYERS_CHANGE: {
            ESP_LOGD(TAG, "CT available players change notify evt: available_players");
            esp_bt_audio_event_playback_st_t event_data = {0};
            event_data.event = ESP_BT_AUDIO_PLAYBACK_EVENT_AVAILABLE_PLAYERS_CHANGE;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event_data);
            if (avrcp_ct && (avrcp_ct->register_notification_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_AVAILABLE_PLAYERS_CHANGE)) {
                avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, ESP_BT_AUDIO_PLAYBACK_EVENT_AVAILABLE_PLAYERS_CHANGE);
            }
            break;
        }
        case ESP_AVRC_RN_ADDRESSED_PLAYER_CHANGE: {
            ESP_LOGD(TAG, "CT addressed player change notify evt: addressed_player");
            esp_bt_audio_event_playback_st_t event_data = {0};
            event_data.event = ESP_BT_AUDIO_PLAYBACK_EVENT_ADDRESSED_PLAYER_CHANGE;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG, &event_data);
            if (avrcp_ct && (avrcp_ct->register_notification_mask & ESP_BT_AUDIO_PLAYBACK_EVENT_ADDRESSED_PLAYER_CHANGE)) {
                avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, ESP_BT_AUDIO_PLAYBACK_EVENT_ADDRESSED_PLAYER_CHANGE);
            }
            break;
        }
        default: {
            ESP_LOGI(TAG, "CT: Unhandled remote notification event: %d", event);
            break;
        }
    }
}

#if CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED
static void avrcp_ct_cover_art_reset_transfer(void)
{
    if (!avrcp_ct) {
        return;
    }
    avrcp_ct->cover_art.transmitting = false;
    avrcp_ct->cover_art.image_size = 0;
    memset(avrcp_ct->cover_art.pending_handle, 0, COVER_ART_HANDLE_LEN);
}

static void avrcp_ct_handle_cover_art_state(esp_avrc_cover_art_conn_state_t state)
{
    if (!avrcp_ct) {
        return;
    }
    avrcp_ct->cover_art.connected = state;
    if (avrcp_ct->cover_art.connected == ESP_AVRC_COVER_ART_DISCONNECTED) {
        avrcp_ct_cover_art_reset_transfer();
        if (avrcp_ct->cover_art.image_buf) {
            heap_caps_free(avrcp_ct->cover_art.image_buf);
            avrcp_ct->cover_art.image_buf = NULL;
            avrcp_ct->cover_art.image_size = 0;
        }
        if (avrcp_ct->remote_tg_feature_flags & ESP_AVRC_FEAT_FLAG_TG_COVER_ART) {
            esp_err_t ret = esp_avrc_ct_cover_art_connect(COVER_ART_MTU_MAX);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "CT cover art reconnect failed: %s", esp_err_to_name(ret));
            }
        }
    } else {
        avrcp_ct->cover_art.image_buf = heap_caps_calloc_prefer(1, COVER_ART_IMG_INIT_SIZE, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
        if (!avrcp_ct->cover_art.image_buf) {
            ESP_LOGW(TAG, "CT cover art: no memory to allocate buffer");
            avrcp_ct_cover_art_reset_transfer();
            return;
        }
        avrcp_ct->cover_art.image_size = 0;
        avrcp_ct->cover_art.image_buf_size = COVER_ART_IMG_INIT_SIZE;
        avrcp_ct_send_metadata(avrcp_ct_tl_acquire(), ESP_AVRC_MD_ATTR_COVER_ART);
    }
}

static void avrcp_ct_handle_cover_art_data(esp_avrc_ct_cb_param_t *rc)
{
    if (!avrcp_ct) {
        return;
    }
    if (avrcp_ct->cover_art.transmitting == false) {
        return;
    }
    if (rc->cover_art_data.status != ESP_BT_STATUS_SUCCESS) {
        ESP_LOGW(TAG, "CT cover art data failed: status %d", rc->cover_art_data.status);
        avrcp_ct_cover_art_reset_transfer();
        return;
    }
    if (rc->cover_art_data.p_data == NULL) {
        return;
    }

    uint16_t chunk_len = rc->cover_art_data.data_len;
    if (chunk_len > 0) {
        uint32_t new_size = avrcp_ct->cover_art.image_size + chunk_len;
        if (new_size > COVER_ART_IMG_MAX_BYTES) {
            ESP_LOGW(TAG, "CT cover art: image exceeds %d bytes, transfer reset",
                     COVER_ART_IMG_MAX_BYTES);
            avrcp_ct_cover_art_reset_transfer();
            return;
        }
        if (new_size > avrcp_ct->cover_art.image_buf_size) {
            uint32_t alloc_size = avrcp_ct->cover_art.image_buf_size;
            while (alloc_size < new_size) {
                alloc_size += COVER_ART_IMG_INCREASE_STEP;
            }
            uint8_t *new_buf = heap_caps_realloc_prefer(avrcp_ct->cover_art.image_buf,
                                                        alloc_size,
                                                        2,
                                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
            if (!new_buf) {
                ESP_LOGW(TAG, "CT cover art: no memory to reallocate buffer");
                avrcp_ct_cover_art_reset_transfer();
                return;
            }
            avrcp_ct->cover_art.image_buf = new_buf;
            avrcp_ct->cover_art.image_buf_size = alloc_size;
        }
        memcpy(avrcp_ct->cover_art.image_buf + avrcp_ct->cover_art.image_size, rc->cover_art_data.p_data, chunk_len);
        avrcp_ct->cover_art.image_size += chunk_len;
    }

    if (rc->cover_art_data.final) {
        ESP_LOGI(TAG, "CT cover art final data event, image size: %lu bytes", avrcp_ct->cover_art.image_size);
        if (avrcp_ct->cover_art.image_size > 0) {
            esp_bt_audio_playback_cover_art_t cover_art = {
                .format_fourcc = ESP_BT_AUDIO_FOURCC_JPEG,
                .size = avrcp_ct->cover_art.image_size,
                .data = avrcp_ct->cover_art.image_buf,
            };
            esp_bt_audio_event_playback_metadata_t event_data = {
                .type = ESP_BT_AUDIO_PLAYBACK_METADATA_COVER_ART,
                .length = sizeof(esp_bt_audio_playback_cover_art_t),
                .value = (uint8_t *)&cover_art,
            };
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_METADATA, &event_data);
        }
        bool pending_valid = false;
        for (int i = 0; i < COVER_ART_HANDLE_LEN; i++) {
            if (avrcp_ct->cover_art.pending_handle[i] != 0) {
                pending_valid = true;
                break;
            }
        }
        if (pending_valid) {
            memcpy(avrcp_ct->cover_art.image_handle, avrcp_ct->cover_art.pending_handle, COVER_ART_HANDLE_LEN);
        }
        avrcp_ct_cover_art_reset_transfer();
    }
}
#endif  /* CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED */

static void avrcp_ct_set_active(bool active)
{
    if (avrcp_ct->is_active == active) {
        return;
    }
    esp_bt_audio_vol_ops_t vol_ops = {0};
    bt_audio_ops_get_vol(&vol_ops);
    esp_bt_audio_playback_ops_t playback_ops = {0};
    bt_audio_ops_get_playback(&playback_ops);

    playback_ops.play = active ? avrcp_ct_play : NULL;
    playback_ops.pause = active ? avrcp_ct_pause : NULL;
    playback_ops.stop = active ? avrcp_ct_stop : NULL;
    playback_ops.next = active ? avrcp_ct_next : NULL;
    playback_ops.prev = active ? avrcp_ct_prev : NULL;
    playback_ops.request_metadata = active ? avrcp_ct_request_metadata : NULL;
    playback_ops.reg_notifications = active ? avrcp_ct_register_notifications : NULL;
    vol_ops.set_absolute = active ? avrcp_ct_set_absolute_volume : NULL;
    vol_ops.set_relative = active ? avrcp_ct_set_relative_volume : NULL;

    bt_audio_ops_set_vol(&vol_ops);
    bt_audio_ops_set_playback(&playback_ops);
    avrcp_ct->is_active = active;
    if (active) {
        esp_err_t ret = avrcp_ct_send_get_rn_capabilities(avrcp_ct_tl_acquire());
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "CT get capabilities failed: %s", esp_err_to_name(ret));
        }
    }
}

static void bt_app_rc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    if (!param) {
        return;
    }
    if (event == ESP_AVRC_CT_PROF_STATE_EVT) {
        ESP_LOGI(TAG, "CT prof state evt: prof_state %d", param->avrc_ct_init_stat.state);
        if (param->avrc_ct_init_stat.state == ESP_AVRC_DEINIT_SUCCESS || param->avrc_ct_init_stat.state == ESP_AVRC_DEINIT_ALREADY) {
            xEventGroupSetBits(s_prof_eg, AVRCP_CT_EG_DEINIT_DONE);
        }
        return;
    }
    if (!avrcp_ct) {
        return;
    }
    ESP_LOGD(TAG, "%s event: %d", __func__, event);
    esp_avrc_ct_cb_param_t *rc = (esp_avrc_ct_cb_param_t *)(param);

    switch (event) {
        case ESP_AVRC_CT_CONNECTION_STATE_EVT: {
            ESP_LOGI(TAG, "CT conn_state evt: state %d, [%02x:%02x:%02x:%02x:%02x:%02x]",
                     rc->conn_stat.connected, rc->conn_stat.remote_bda[0], rc->conn_stat.remote_bda[1], rc->conn_stat.remote_bda[2], rc->conn_stat.remote_bda[3], rc->conn_stat.remote_bda[4], rc->conn_stat.remote_bda[5]);

            if (avrcp_ct) {
                avrcp_ct->is_connected = rc->conn_stat.connected;
#if !BT_AUDIO_IDF_CLASSIC_LEGACY_API
                avrcp_ct->conn_hdl = rc->conn_stat.connected ? rc->conn_stat.conn_hdl : ESP_AVRC_INVALID_CONN_HDL;
#endif  /* !BT_AUDIO_IDF_CLASSIC_LEGACY_API */
                if (!rc->conn_stat.connected) {
                    avrcp_ct->remote_tg_feature_flags = 0;
                }
                avrcp_ct_set_active(rc->conn_stat.connected);
            }
            esp_bt_audio_event_classic_profile_st_t conn_event = {
                .role = ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_CT,
                .state = rc->conn_stat.connected ? ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_CONNECTED
                                                 : ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_DISCONNECTED,
            };
            memcpy(conn_event.addr, rc->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG, &conn_event);
            break;
        }
        case ESP_AVRC_CT_PASSTHROUGH_RSP_EVT: {
            ESP_LOGD(TAG, "CT passthrough rsp evt: key_code 0x%x, key_state %d", rc->psth_rsp.key_code, rc->psth_rsp.key_state);
            break;
        }
        case ESP_AVRC_CT_METADATA_RSP_EVT: {
            ESP_LOGD(TAG, "CT metadata rsp evt: metadata: %d, length %d, text %s",
                     rc->meta_rsp.attr_id,
                     rc->meta_rsp.attr_length,
                     rc->meta_rsp.attr_length > 0 && rc->meta_rsp.attr_text ? (const char *)rc->meta_rsp.attr_text : "");
#if CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED
            if (rc->meta_rsp.attr_id == ESP_AVRC_MD_ATTR_COVER_ART) {
                if (avrcp_ct->cover_art.connected == ESP_AVRC_COVER_ART_CONNECTED && avrcp_ct->cover_art.transmitting == false) {
                    if (rc->meta_rsp.attr_text != NULL && rc->meta_rsp.attr_length == COVER_ART_HANDLE_LEN && memcmp(avrcp_ct->cover_art.image_handle, rc->meta_rsp.attr_text, COVER_ART_HANDLE_LEN) != 0) {
                        ESP_LOGI(TAG, "CT metadata rsp evt: cover art handle changed, new handle: %.7s", rc->meta_rsp.attr_text ? (const char *)rc->meta_rsp.attr_text : "");
                        memcpy(avrcp_ct->cover_art.pending_handle, rc->meta_rsp.attr_text, COVER_ART_HANDLE_LEN);
                        esp_err_t ret = esp_avrc_ct_cover_art_get_linked_thumbnail(avrcp_ct->cover_art.pending_handle);
                        if (ret == ESP_OK) {
                            avrcp_ct->cover_art.transmitting = true;
                            avrcp_ct->cover_art.image_size = 0;
                        } else {
                            ESP_LOGW(TAG, "CT cover art get thumbnail failed: %s", esp_err_to_name(ret));
                            avrcp_ct_cover_art_reset_transfer();
                        }
                    }
                } else {
                    ESP_LOGD(TAG, "CT metadata rsp evt: cover art not connected or transmitting: connected %d, transmitting %d",
                             avrcp_ct->cover_art.connected, avrcp_ct->cover_art.transmitting);
                }
                break;
            }
#endif  /* CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED */
            esp_bt_audio_event_playback_metadata_t event_data = {0};
            event_data.type = convt_avrcp_md_attr_to_mask(rc->meta_rsp.attr_id);
            event_data.length = rc->meta_rsp.attr_length;
            event_data.value = rc->meta_rsp.attr_text;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PLAYBACK_METADATA, &event_data);
            break;
        }
        case ESP_AVRC_CT_PLAY_STATUS_RSP_EVT: {
            ESP_LOGI(TAG, "CT play status rsp evt: play_status %d", rc->play_status_rsp.play_status);
            break;
        }
        case ESP_AVRC_CT_CHANGE_NOTIFY_EVT: {
            ESP_LOGD(TAG, "CT change notify evt: change_notify %d", rc->change_ntf.event_id);
            avrcp_ct_handle_rn_event(rc->change_ntf.event_id, &rc->change_ntf.event_parameter);
            break;
        }
        case ESP_AVRC_CT_REMOTE_FEATURES_EVT: {
            ESP_LOGI(TAG, "CT remote features evt: remote_features %d", rc->rmt_feats.feat_mask);
            avrcp_ct->remote_tg_feature_flags = rc->rmt_feats.tg_feat_flag;
#if CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED
            if (rc->rmt_feats.tg_feat_flag & ESP_AVRC_FEAT_FLAG_TG_COVER_ART) {
                ESP_LOGI(TAG, "CT remote supports Cover Art, start cover art connection");
                esp_err_t ret = esp_avrc_ct_cover_art_connect(COVER_ART_MTU_MAX);
                if (ret != ESP_OK) {
                    ESP_LOGW(TAG, "CT cover art connect failed: %s", esp_err_to_name(ret));
                }
            }
#endif  /* CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED */
            break;
        }
        case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT: {
            ESP_LOGI(TAG, "CT get rn capabilities rsp evt: count %d, bitmask 0x%x", rc->get_rn_caps_rsp.cap_count, rc->get_rn_caps_rsp.evt_set.bits);
            memcpy(&avrcp_ct->remote_capabilities, &rc->get_rn_caps_rsp.evt_set, sizeof(esp_avrc_rn_evt_cap_mask_t));
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &rc->get_rn_caps_rsp.evt_set, ESP_AVRC_RN_VOLUME_CHANGE)) {
                ESP_LOGI(TAG, "CT: register volume change notification");
                avrcp_ct_send_register_notification(avrcp_ct_tl_acquire(), ESP_AVRC_RN_VOLUME_CHANGE, 0);
            }
            avrcp_ct_do_register_rn_event(&avrcp_ct->remote_capabilities, avrcp_ct->register_notification_mask);
            break;
        }
        case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT: {
            ESP_LOGI(TAG, "CT set absolute volume rsp evt: volume %d", rc->set_volume_rsp.volume);
            break;
        }
        case ESP_AVRC_CT_COVER_ART_STATE_EVT: {
            ESP_LOGI(TAG, "CT cover art state evt: cover_art_state %d", rc->cover_art_state.state);
#if CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED
            avrcp_ct_handle_cover_art_state(rc->cover_art_state.state);
#endif  /* CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED */
            break;
        }
        case ESP_AVRC_CT_COVER_ART_DATA_EVT: {
#if CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED
            avrcp_ct_handle_cover_art_data(rc);
#else
            ESP_LOGI(TAG, "CT cover art not enabled");
#endif  /* CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED */
            break;
        }
        default: {
            ESP_LOGI(TAG, "CT unhandled event: %d", event);
            break;
        }
    }
}

esp_err_t bt_audio_avrcp_ct_init()
{
    esp_err_t ret = ESP_OK;
    bool stack_inited = false;
    if (avrcp_ct) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_key_evt_lock) {
        s_key_evt_lock = xSemaphoreCreateMutexStatic(&s_key_evt_lock_buf);
    }
    ESP_RETURN_ON_FALSE(s_key_evt_lock, ESP_ERR_NO_MEM, TAG, "Failed to create key event lock");
    if (!s_prof_eg) {
        s_prof_eg = xEventGroupCreateStatic(&s_prof_eg_storage);
    }
    xEventGroupClearBits(s_prof_eg, AVRCP_CT_EG_DEINIT_DONE);
    avrcp_ct = heap_caps_calloc_prefer(1, sizeof(avrcp_ct_ctx_t), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(avrcp_ct, ESP_ERR_NO_MEM, TAG, "Failed to malloc space for avrcp_ct_ctx");
    STAILQ_INIT(&avrcp_ct->key_evt_q);
    ESP_GOTO_ON_ERROR(esp_avrc_ct_init(), fail, TAG, "esp_avrc_ct_init failed");
    stack_inited = true;
    ESP_GOTO_ON_ERROR(esp_avrc_ct_register_callback(bt_app_rc_ct_cb), fail, TAG, "esp_avrc_ct_register_callback failed");
    ESP_LOGI(TAG, "CT init success");
    return ESP_OK;

fail:
    if (stack_inited) {
        esp_avrc_ct_deinit();
    }
    free(avrcp_ct);
    avrcp_ct = NULL;
    return ret;
}

static esp_err_t avrcp_ct_request_stack_deinit(void)
{
    if (!avrcp_ct->deinit_pending) {
        xEventGroupClearBits(s_prof_eg, AVRCP_CT_EG_DEINIT_DONE);
        avrcp_ct->deinit_pending = true;

        esp_err_t ret = esp_avrc_ct_deinit();
        if (ret != ESP_OK) {
            avrcp_ct->deinit_pending = false;
            ESP_LOGW(TAG, "AVRCP CT deinit request rejected: %s", esp_err_to_name(ret));
            return ret;
        }
    }

    EventBits_t bits = xEventGroupWaitBits(s_prof_eg, AVRCP_CT_EG_DEINIT_DONE, pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(AVRCP_CT_DEINIT_TIMEOUT_MS));
    if ((bits & AVRCP_CT_EG_DEINIT_DONE) == 0) {
        ESP_LOGW(TAG, "AVRCP CT deinit: completion not reported within %d ms", AVRCP_CT_DEINIT_TIMEOUT_MS);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t bt_audio_avrcp_ct_deinit()
{
    if (!avrcp_ct) {
        return ESP_ERR_INVALID_STATE;
    }
#if CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED
    if (avrcp_ct->cover_art.image_buf) {
        free(avrcp_ct->cover_art.image_buf);
        avrcp_ct->cover_art.image_buf = NULL;
    }
    avrcp_ct->cover_art.image_size = 0;
    avrcp_ct->cover_art.image_buf_size = 0;
#endif  /* CONFIG_BT_AVRCP_CT_COVER_ART_ENABLED */
    esp_err_t ret = avrcp_ct_request_stack_deinit();
    if (ret != ESP_OK) {
        return ret;
    }
    xSemaphoreTake(s_key_evt_lock, portMAX_DELAY);
    avrcp_ct_ctx_t *ctx = avrcp_ct;
    avrcp_ct = NULL;
    xSemaphoreGive(s_key_evt_lock);
    avrcp_ct_key_evt_t *evt;
    while ((evt = STAILQ_FIRST(&ctx->key_evt_q)) != NULL) {
        if (evt->timer) {
            esp_err_t ret = esp_timer_stop(evt->timer);
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "CT deinit failed to stop key timer: %s", esp_err_to_name(ret));
            }
            esp_timer_delete(evt->timer);
        }
        STAILQ_REMOVE_HEAD(&ctx->key_evt_q, next);
        free(evt);
        evt = NULL;
    }
    free(ctx);
    ESP_LOGI(TAG, "CT deinit success");
    return ESP_OK;
}
