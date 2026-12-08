/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_check.h"

#include "esp_heap_caps.h"
#include "esp_sbc_dec.h"
#include "esp_sbc_enc.h"
#include "esp_sbc_def.h"

#include "esp_hf_client_api.h"

#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_event.h"
#include "esp_bt_audio_tel.h"
#include "esp_bt_audio_stream.h"
#include "bt_audio_event_notify.h"
#include "bt_audio_classic_stream.h"
#include "bt_audio_hfp.h"
#include "bt_audio_ops.h"
/**
 * @brief  HFP Hands-Free profile context
 */
typedef struct {
    esp_hf_sync_conn_hdl_t           hf_conn;                           /*!< HFP sync connection handle (SCO/eSCO) */
    esp_bd_addr_t                    peer_bda;                          /*!< Connected peer address */
    bool                             peer_connected;                    /*!< True while SLC is connected */
    SemaphoreHandle_t                stream_lock;                       /*!< Stream slot mutex */
    bt_audio_classic_stream_t       *snk_stream;                        /*!< Sink stream for downlink voice (AG -> HF) */
    bt_audio_classic_stream_t       *src_stream;                        /*!< Source stream for uplink voice (HF -> AG) */
    uint8_t                          call_state;                        /*!< CIND call: 0 = no call, 1 = call in progress */
    uint8_t                          call_setup;                        /*!< CIND callsetup: 0 = none, 1 = incoming, 2 = outgoing dialing, 3 = outgoing alerting */
    uint8_t                          call_held;                         /*!< CIND callheld: 0 = none, 1 = held and active, 2 = held */
    uint8_t                          call_count;                        /*!< Number of entries in calls[] (from last CLCC response) */
    esp_bt_audio_event_call_state_t  calls[ESP_BT_AUDIO_CALL_MAX_NUM];  /*!< Current call list; used to send INACTIVE per idx on NO_CALLS */
    bool                             deinit_pending;                    /*!< True while stack deinitialization is pending */
} hfp_hf_ctx_t;

#define HFP_HF_DISCONNECT_TIMEOUT_MS  (5000)
#define HFP_HF_DEINIT_TIMEOUT_MS      (5000)
#define HFP_HF_EG_DEINIT_DONE         BIT0

static const char *TAG = "BT_AUD_HFP_HF";
static hfp_hf_ctx_t *hfp_hf_ctx = NULL;
static StaticEventGroup_t s_prof_eg_storage;
static EventGroupHandle_t s_prof_eg = NULL;

static const char * const c_connection_state_str[] = {
    "DISCONNECTED",
    "CONNECTING",
    "CONNECTED",
    "SLC_CONNECTED",
    "DISCONNECTING",
};

static const char * const c_audio_state_str[] = {
    "DISCONNECTED",
    "CONNECTING",
    "CONNECTED",
    "CONNECTED_MSBC",
};

static const char * const c_vr_state_str[] = {
    "DISABLED",
    "ENABLED",
};

// esp_hf_service_availability_status_t
static const char * const c_service_availability_status_str[] = {
    "UNAVAILABLE",
    "AVAILABLE",
};

// esp_hf_roaming_status_t
static const char * const c_roaming_status_str[] = {
    "INACTIVE",
    "ACTIVE",
};

// esp_hf_client_call_state_t
static const char * const c_call_str[] = {
    "NO CALL IN PROGRESS",
    "CALL IN PROGRESS",
};

// esp_hf_client_callsetup_t
static const char * const c_call_setup_str[] = {
    "NONE",
    "INCOMING",
    "OUTGOING_DIALING",
    "OUTGOING_ALERTING",
};

// esp_hf_client_callheld_t
static const char * const c_call_held_str[] = {
    "NONE HELD",
    "HELD AND ACTIVE",
    "HELD",
};

// esp_hf_response_and_hold_status_t
static const char * const c_resp_and_hold_str[] = {
    "HELD",
    "HELD ACCEPTED",
    "HELD REJECTED",
};

// esp_hf_client_call_direction_t
static const char * const c_call_dir_str[] = {
    "OUTGOING",
    "INCOMING",
};

// esp_hf_client_call_state_t
static const char * const c_call_state_str[] = {
    "ACTIVE",
    "HELD",
    "DIALING",
    "ALERTING",
    "INCOMING",
    "WAITING",
    "HELD_BY_RESP_HOLD",
};

// esp_hf_current_call_mpty_type_t
static const char * const c_call_mpty_type_str[] = {
    "SINGLE",
    "MULTI",
};

// esp_hf_volume_control_target_t
static const char * const c_volume_control_target_str[] = {
    "SPEAKER",
    "MICROPHONE",
};

// esp_hf_at_response_code_t
__attribute__((unused)) static const char * const c_at_response_code_str[] = {
    "OK",
    "ERROR",
    "ERR_NO_CARRIER",
    "ERR_BUSY",
    "ERR_NO_ANSWER",
    "ERR_DELAYED",
    "ERR_BLACKLILSTED",
    "ERR_CME",
};

// esp_hf_subscriber_service_type_t
static const char * const c_subscriber_service_type_str[] = {
    "UNKNOWN",
    "VOICE",
    "FAX",
};

// esp_hf_client_in_band_ring_state_t
static const char * const c_inband_ring_state_str[] = {
    "NOT PROVIDED",
    "PROVIDED",
};

#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
static void *bt_audio_hfp_client_buff_alloc(uint32_t size)
{
    return esp_hf_client_audio_buff_alloc(size);
}

static void bt_audio_hfp_client_buff_free(void *audio_buf)
{
    esp_hf_client_audio_buff_free(audio_buf);
}

static esp_err_t bt_audio_hfp_client_data_send(uint32_t conn_handle, void *audio_buf)
{
    return esp_hf_client_audio_data_send(conn_handle, audio_buf);
}

static const bt_audio_classic_stream_data_ops_t bt_audio_hfp_client_stream_data_ops = {
    .audio_buff_alloc        = bt_audio_hfp_client_buff_alloc,
    .audio_buff_free         = bt_audio_hfp_client_buff_free,
    .audio_buff_get_data     = bt_audio_hfp_buff_get_data,
    .audio_buff_set_data_len = bt_audio_hfp_buff_set_data_len,
    .audio_data_send         = bt_audio_hfp_client_data_send,
};

static bt_audio_classic_stream_t *bt_audio_hfp_hf_retain_stream(bt_audio_classic_stream_t **slot)
{
    bt_audio_classic_stream_t *stream = NULL;
    xSemaphoreTake(hfp_hf_ctx->stream_lock, portMAX_DELAY);
    if (*slot && esp_bt_audio_stream_retain(*slot) == ESP_OK) {
        stream = *slot;
    }
    xSemaphoreGive(hfp_hf_ctx->stream_lock);
    return stream;
}

static bt_audio_classic_stream_t *bt_audio_hfp_hf_detach_stream(bt_audio_classic_stream_t **slot)
{
    xSemaphoreTake(hfp_hf_ctx->stream_lock, portMAX_DELAY);
    bt_audio_classic_stream_t *stream = *slot;
    *slot = NULL;
    xSemaphoreGive(hfp_hf_ctx->stream_lock);
    return stream;
}

static bt_audio_classic_stream_t *bt_audio_hfp_hf_publish_stream(bt_audio_classic_stream_t **slot,
                                                                 bt_audio_classic_stream_t *candidate)
{
    bt_audio_classic_stream_t *stream = NULL;
    bool published = false;
    xSemaphoreTake(hfp_hf_ctx->stream_lock, portMAX_DELAY);
    if (!*slot) {
        *slot = candidate;
        published = true;
    }
    if (*slot && esp_bt_audio_stream_retain(*slot) == ESP_OK) {
        stream = *slot;
    }
    xSemaphoreGive(hfp_hf_ctx->stream_lock);
    if (!published) {
        bt_audio_classic_stream_destroy(candidate);
    }
    return stream;
}

static void bt_audio_hfp_hf_release_stream(bt_audio_classic_stream_t **slot)
{
    bt_audio_classic_stream_notify_release(bt_audio_hfp_hf_detach_stream(slot));
}

static void bt_hf_client_msbc_stream_start()
{
    bt_audio_classic_stream_t *stream = bt_audio_hfp_hf_retain_stream(&hfp_hf_ctx->snk_stream);
    if (stream) {
        esp_bt_audio_stream_release(stream);
        return;
    }

    bt_audio_classic_stream_t *snk_candidate = NULL;
    esp_err_t ret = bt_audio_classic_stream_create(&snk_candidate);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create HFP sink stream: %s", esp_err_to_name(ret));
        return;
    }
    snk_candidate->conn_handle = hfp_hf_ctx->hf_conn;
    snk_candidate->data_ops = &bt_audio_hfp_client_stream_data_ops;
    snk_candidate->base.context = ESP_BT_AUDIO_STREAM_CONTEXT_CONVERSATIONAL;
    esp_sbc_dec_cfg_t *sbc_dec_cfg = heap_caps_calloc_prefer(1, sizeof(esp_sbc_dec_cfg_t), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    if (sbc_dec_cfg) {
        sbc_dec_cfg->sbc_mode = ESP_SBC_MODE_MSBC;
        sbc_dec_cfg->ch_num = 1;
        sbc_dec_cfg->enable_plc = true;
    } else {
        ESP_LOGE(TAG, "Failed to allocate sbc_dec_cfg");
        bt_audio_classic_stream_destroy(snk_candidate);
        return;
    }
    snk_candidate->base.direction = ESP_BT_AUDIO_STREAM_DIR_SINK;
    snk_candidate->base.profile = ESP_BT_AUDIO_STREAM_PROFILE_CLASSIC_HFP;
    snk_candidate->base.codec_info.bits = 16;
    snk_candidate->base.codec_info.channels = ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT;
    snk_candidate->base.codec_info.sample_rate = 16000;
    snk_candidate->base.codec_info.frame_size = 240;
    snk_candidate->base.codec_info.codec_type = ESP_BT_AUDIO_STREAM_CODEC_SBC;
    snk_candidate->base.codec_info.codec_cfg = sbc_dec_cfg;
    snk_candidate->base.codec_info.cfg_size = sizeof(esp_sbc_dec_cfg_t);
    stream = bt_audio_hfp_hf_publish_stream(&hfp_hf_ctx->snk_stream, snk_candidate);
    if (!stream) {
        ESP_LOGE(TAG, "Failed to publish HFP sink stream");
        bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->snk_stream);
        return;
    }
    esp_bt_audio_event_stream_st_t event_data = {
        .stream_handle = stream,
        .state = ESP_BT_AUDIO_STREAM_STATE_ALLOCATED,
    };
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    event_data.state = ESP_BT_AUDIO_STREAM_STATE_STARTED;
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    esp_bt_audio_stream_release(stream);

    bt_audio_classic_stream_t *src_candidate = NULL;
    ret = bt_audio_classic_stream_create(&src_candidate);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create HFP source stream: %s", esp_err_to_name(ret));
        bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->snk_stream);
        return;
    }
    src_candidate->conn_handle = hfp_hf_ctx->hf_conn;
    src_candidate->data_ops = &bt_audio_hfp_client_stream_data_ops;
    src_candidate->base.context = ESP_BT_AUDIO_STREAM_CONTEXT_CONVERSATIONAL;

    esp_sbc_enc_config_t *sbc_enc_cfg = heap_caps_calloc_prefer(1, sizeof(esp_sbc_enc_config_t), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    if (sbc_enc_cfg) {
        sbc_enc_cfg->sample_rate = 16000;
        sbc_enc_cfg->ch_mode = ESP_SBC_CH_MODE_MONO;
        sbc_enc_cfg->block_length = 15;
        sbc_enc_cfg->sub_bands_num = 8;
        sbc_enc_cfg->allocation_method = ESP_SBC_ALLOC_LOUDNESS;
        sbc_enc_cfg->bitpool = 26;
        sbc_enc_cfg->sbc_mode = ESP_SBC_MODE_MSBC;
    } else {
        ESP_LOGE(TAG, "Failed to allocate sbc_enc_cfg");
        bt_audio_classic_stream_destroy(src_candidate);
        bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->snk_stream);
        return;
    }
    src_candidate->base.direction = ESP_BT_AUDIO_STREAM_DIR_SOURCE;
    src_candidate->base.profile = ESP_BT_AUDIO_STREAM_PROFILE_CLASSIC_HFP;
    src_candidate->base.codec_info.bits = 16;
    src_candidate->base.codec_info.channels = ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT;
    src_candidate->base.codec_info.sample_rate = 16000;
    src_candidate->base.codec_info.codec_type = ESP_BT_AUDIO_STREAM_CODEC_SBC;
    src_candidate->base.codec_info.codec_cfg = sbc_enc_cfg;
    src_candidate->base.codec_info.cfg_size = sizeof(esp_sbc_enc_config_t);
    stream = bt_audio_hfp_hf_publish_stream(&hfp_hf_ctx->src_stream, src_candidate);
    if (!stream) {
        ESP_LOGE(TAG, "Failed to publish HFP source stream");
        bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->src_stream);
        bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->snk_stream);
        return;
    }
    event_data.stream_handle = stream;
    event_data.state = ESP_BT_AUDIO_STREAM_STATE_ALLOCATED;
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    event_data.state = ESP_BT_AUDIO_STREAM_STATE_STARTED;
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    esp_bt_audio_stream_release(stream);
}
#endif  /* CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */

static inline uint8_t bt_audio_hfp_hf_battery_to_percent(int value)
{
    if (value <= 0) {
        return 0;
    }
    if (value <= 5) {
        return (uint8_t)(value * 20);
    }
    if (value >= 100) {
        return 100;
    }
    return (uint8_t)value;
}

static esp_bt_audio_call_state_t bt_audio_hfp_hf_clcc_state_to_call_state(esp_hf_current_call_status_t status)
{
    switch (status) {
        case ESP_HF_CURRENT_CALL_STATUS_ACTIVE:
            return ESP_BT_AUDIO_CALL_STATE_ACTIVE;
        case ESP_HF_CURRENT_CALL_STATUS_HELD:
        case ESP_HF_CURRENT_CALL_STATUS_HELD_BY_RESP_HOLD:
            return ESP_BT_AUDIO_CALL_STATE_LOCALLY_HELD;
        case ESP_HF_CURRENT_CALL_STATUS_DIALING:
            return ESP_BT_AUDIO_CALL_STATE_DIALING;
        case ESP_HF_CURRENT_CALL_STATUS_ALERTING:
            return ESP_BT_AUDIO_CALL_STATE_ALERTING;
        case ESP_HF_CURRENT_CALL_STATUS_INCOMING:
            return ESP_BT_AUDIO_CALL_STATE_INCOMING;
        case ESP_HF_CURRENT_CALL_STATUS_WAITING:
            return ESP_BT_AUDIO_CALL_STATE_INCOMING;
        default:
            return ESP_BT_AUDIO_CALL_STATE_INACTIVE;
    }
}

static void bt_audio_hfp_hf_dispatch_tel_status(esp_bt_audio_tel_event_t type, esp_bt_audio_tel_status_event_t *status_data)
{
    esp_bt_audio_event_tel_status_chg_t event_data = {0};
    event_data.tech = ESP_BT_AUDIO_TECH_CLASSIC;
    event_data.type = type;
    if (status_data) {
        event_data.data = *status_data;
    }
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_TEL_STATUS_CHG, &event_data);
}

static void bt_audio_hfp_hf_dispatch_clcc_call(const esp_hf_client_cb_param_t *param)
{
    esp_bt_audio_event_call_state_t event_data = {0};

    event_data.tech = ESP_BT_AUDIO_TECH_CLASSIC;
    event_data.idx = (uint8_t)param->clcc.idx;
    event_data.dir = (param->clcc.dir == 1) ? ESP_BT_AUDIO_CALL_DIR_INCOMING : ESP_BT_AUDIO_CALL_DIR_OUTGOING;
    event_data.state = bt_audio_hfp_hf_clcc_state_to_call_state(param->clcc.status);
    if (param->clcc.number) {
        strncpy(event_data.uri, param->clcc.number, sizeof(event_data.uri) - 1);
        event_data.uri[sizeof(event_data.uri) - 1] = '\0';
    }

    if (hfp_hf_ctx) {
        uint8_t i;
        for (i = 0; i < hfp_hf_ctx->call_count; i++) {
            if (hfp_hf_ctx->calls[i].idx == event_data.idx) {
                hfp_hf_ctx->calls[i] = event_data;
                break;
            }
        }
        if (i >= hfp_hf_ctx->call_count && hfp_hf_ctx->call_count < ESP_BT_AUDIO_CALL_MAX_NUM) {
            hfp_hf_ctx->calls[hfp_hf_ctx->call_count] = event_data;
            hfp_hf_ctx->call_count++;
        }
    }
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_CALL_STATE_CHG, &event_data);
}

static bool bt_audio_hfp_hf_has_call(void)
{
    if (!hfp_hf_ctx) {
        return false;
    }
    return (hfp_hf_ctx->call_state != 0) ||
           (hfp_hf_ctx->call_setup != 0) ||
           (hfp_hf_ctx->call_held != 0);
}

static void bt_audio_hfp_hf_dispatch_call_ended(void)
{
    if (!hfp_hf_ctx) {
        return;
    }
    for (uint8_t i = 0; i < hfp_hf_ctx->call_count; i++) {
        esp_bt_audio_event_call_state_t event_data = {0};
        event_data.tech = ESP_BT_AUDIO_TECH_CLASSIC;
        event_data.idx = hfp_hf_ctx->calls[i].idx;
        event_data.dir = hfp_hf_ctx->calls[i].dir;
        event_data.state = ESP_BT_AUDIO_CALL_STATE_INACTIVE;
        event_data.uri[0] = '\0';
        bt_audio_event_notify(ESP_BT_AUDIO_EVENT_CALL_STATE_CHG, &event_data);
    }
    hfp_hf_ctx->call_count = 0;
}

static void bt_audio_hfp_hf_sync_call_state(void)
{
    if (!bt_audio_hfp_hf_has_call()) {
        bt_audio_hfp_hf_dispatch_call_ended();
    } else {
        esp_hf_client_query_current_calls();
    }
}

static void bt_audio_hfp_hf_client_cb(esp_hf_client_cb_event_t event, esp_hf_client_cb_param_t *param)
{
    if (!hfp_hf_ctx || !param) {
        return;
    }

    switch (event) {
        case ESP_HF_CLIENT_CONNECTION_STATE_EVT: {
            ESP_LOGI(TAG, "--connection state %s, peer feats 0x%" PRIx32 ", chld_feats 0x%" PRIx32,
                     c_connection_state_str[param->conn_stat.state],
                     param->conn_stat.peer_feat,
                     param->conn_stat.chld_feat);
            esp_bt_audio_event_classic_profile_st_t conn_event = {
                .role = ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF,
            };
            memcpy(conn_event.addr, param->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
            if (param->conn_stat.state == ESP_HF_CLIENT_CONNECTION_STATE_SLC_CONNECTED) {
                memcpy(hfp_hf_ctx->peer_bda, param->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
                hfp_hf_ctx->peer_connected = true;
                conn_event.state = ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_CONNECTED;
            } else if (param->conn_stat.state == ESP_HF_CLIENT_CONNECTION_STATE_DISCONNECTED) {
                hfp_hf_ctx->peer_connected = false;
                memset(hfp_hf_ctx->peer_bda, 0, ESP_BD_ADDR_LEN);
                conn_event.state = ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_DISCONNECTED;
            } else if (param->conn_stat.state == ESP_HF_CLIENT_CONNECTION_STATE_CONNECTING) {
                conn_event.state = ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_CONNECTING;
            } else if (param->conn_stat.state == ESP_HF_CLIENT_CONNECTION_STATE_DISCONNECTING) {
                conn_event.state = ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_DISCONNECTING;
            } else {
                break;
            }
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG, &conn_event);
            break;
        }

        case ESP_HF_CLIENT_AUDIO_STATE_EVT: {
            ESP_LOGI(TAG, "--audio state %s, preferred_frame_size: %d",
                     c_audio_state_str[param->audio_stat.state], param->audio_stat.preferred_frame_size);
#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
            if (param->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_CONNECTED_MSBC) {
                hfp_hf_ctx->hf_conn = param->audio_stat.sync_conn_handle;
                bt_hf_client_msbc_stream_start();
            } else if (param->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_DISCONNECTED) {
                hfp_hf_ctx->hf_conn = 0;
                bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->src_stream);
                bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->snk_stream);
            } else if (param->audio_stat.state == ESP_HF_CLIENT_AUDIO_STATE_CONNECTED) {
                ESP_LOGW(TAG, "CVSD is not supported now");
            }
#endif  /* #if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */
            break;
        }

        case ESP_HF_CLIENT_BVRA_EVT: {
            ESP_LOGI(TAG, "--VR state %s",
                     c_vr_state_str[param->bvra.value]);
            break;
        }

        case ESP_HF_CLIENT_CIND_SERVICE_AVAILABILITY_EVT: {
            ESP_LOGI(TAG, "--NETWORK STATE %s",
                     c_service_availability_status_str[param->service_availability.status]);
            esp_bt_audio_tel_status_event_t tel_status = {0};
            tel_status.network.available = (param->service_availability.status != 0);
            bt_audio_hfp_hf_dispatch_tel_status(ESP_BT_AUDIO_TEL_STATUS_NETWORK, &tel_status);
            break;
        }

        case ESP_HF_CLIENT_CIND_ROAMING_STATUS_EVT: {
            ESP_LOGD(TAG, "--ROAMING: %s",
                     c_roaming_status_str[param->roaming.status]);
            esp_bt_audio_tel_status_event_t tel_status = {0};
            tel_status.roaming.active = (param->roaming.status != 0);
            bt_audio_hfp_hf_dispatch_tel_status(ESP_BT_AUDIO_TEL_STATUS_ROAMING, &tel_status);
            break;
        }

        case ESP_HF_CLIENT_CIND_SIGNAL_STRENGTH_EVT: {
            ESP_LOGI(TAG, "-- signal strength: %d",
                     param->signal_strength.value);
            esp_bt_audio_tel_status_event_t tel_status = {0};
            tel_status.signal_strength.value = param->signal_strength.value;
            bt_audio_hfp_hf_dispatch_tel_status(ESP_BT_AUDIO_TEL_STATUS_SIGNAL_STRENGTH, &tel_status);
            break;
        }

        case ESP_HF_CLIENT_CIND_BATTERY_LEVEL_EVT: {
            ESP_LOGI(TAG, "--battery level %d",
                     param->battery_level.value);
            esp_bt_audio_tel_status_event_t tel_status = {0};
            tel_status.battery.level = bt_audio_hfp_hf_battery_to_percent(param->battery_level.value);
            tel_status.battery.instance_id = 0;
            bt_audio_hfp_hf_dispatch_tel_status(ESP_BT_AUDIO_TEL_STATUS_BATTERY, &tel_status);
            break;
        }

        case ESP_HF_CLIENT_COPS_CURRENT_OPERATOR_EVT: {
            ESP_LOGI(TAG, "--operator name: %s",
                     param->cops.name ? param->cops.name : "");
            esp_bt_audio_tel_status_event_t tel_status = {0};
            if (param->cops.name) {
                strncpy(tel_status.operator_name.name, param->cops.name, sizeof(tel_status.operator_name.name) - 1);
                tel_status.operator_name.name[sizeof(tel_status.operator_name.name) - 1] = '\0';
            }
            bt_audio_hfp_hf_dispatch_tel_status(ESP_BT_AUDIO_TEL_STATUS_OPERATOR, &tel_status);
            break;
        }

        case ESP_HF_CLIENT_CIND_CALL_EVT: {
            ESP_LOGI(TAG, "--Call indicator %s",
                     c_call_str[param->call.status]);
            hfp_hf_ctx->call_state = param->call.status;
            bt_audio_hfp_hf_sync_call_state();
            break;
        }

        case ESP_HF_CLIENT_CIND_CALL_SETUP_EVT: {
            ESP_LOGI(TAG, "--Call setup indicator %s",
                     c_call_setup_str[param->call_setup.status]);
            hfp_hf_ctx->call_setup = param->call_setup.status;
            bt_audio_hfp_hf_sync_call_state();
            break;
        }

        case ESP_HF_CLIENT_CIND_CALL_HELD_EVT: {
            ESP_LOGI(TAG, "--Call held indicator %s",
                     c_call_held_str[param->call_held.status]);
            hfp_hf_ctx->call_held = param->call_held.status;
            bt_audio_hfp_hf_sync_call_state();
            break;
        }

        case ESP_HF_CLIENT_BTRH_EVT: {
            ESP_LOGI(TAG, "--response and hold %s",
                     c_resp_and_hold_str[param->btrh.status]);
            break;
        }

        case ESP_HF_CLIENT_CLIP_EVT: {
            ESP_LOGI(TAG, "--clip number %s",
                     (param->clip.number == NULL) ? "NULL" : (param->clip.number));
            break;
        }

        case ESP_HF_CLIENT_CCWA_EVT: {
            ESP_LOGI(TAG, "--call_waiting %s",
                     (param->ccwa.number == NULL) ? "NULL" : (param->ccwa.number));
            break;
        }

        case ESP_HF_CLIENT_CLCC_EVT: {
            ESP_LOGI(TAG, "--Current call: idx %d, dir %s, state %s, mpty %s, number %s",
                     param->clcc.idx,
                     c_call_dir_str[param->clcc.dir],
                     c_call_state_str[param->clcc.status],
                     c_call_mpty_type_str[param->clcc.mpty],
                     (param->clcc.number == NULL) ? "NULL" : (param->clcc.number));
            bt_audio_hfp_hf_dispatch_clcc_call(param);
            break;
        }

        case ESP_HF_CLIENT_VOLUME_CONTROL_EVT: {
            ESP_LOGI(TAG, "--volume_target: %s, volume %d",
                     c_volume_control_target_str[param->volume_control.type],
                     param->volume_control.volume);

            uint8_t hfp_volume = param->volume_control.volume;
            uint8_t app_vol = (uint8_t)((hfp_volume * 100) / 15);
            ESP_LOGI(TAG, "HFP: Converted %s volume %d -> %d (app range 0-100)",
                     c_volume_control_target_str[param->volume_control.type],
                     hfp_volume, app_vol);
            if (param->volume_control.type == ESP_HF_VOLUME_CONTROL_TARGET_SPK) {
                esp_bt_audio_event_vol_absolute_t event_data = {0};
                event_data.context = ESP_BT_AUDIO_STREAM_CONTEXT_CONVERSATIONAL;
                event_data.vol = app_vol;
                event_data.mute = false;
                bt_audio_event_notify(ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE, &event_data);
            }
            break;
        }

        case ESP_HF_CLIENT_AT_RESPONSE_EVT: {
            ESP_LOGD(TAG, "--AT response event, code %d, cme %d",
                     param->at_response.code, param->at_response.cme);
            break;
        }

        case ESP_HF_CLIENT_CNUM_EVT: {
            ESP_LOGI(TAG, "--subscriber type %s, number %s",
                     c_subscriber_service_type_str[param->cnum.type],
                     (param->cnum.number == NULL) ? "NULL" : param->cnum.number);
            break;
        }

        case ESP_HF_CLIENT_BSIR_EVT: {
            ESP_LOGI(TAG, "--inband ring state %s",
                     c_inband_ring_state_str[param->bsir.state]);
            break;
        }

        case ESP_HF_CLIENT_BINP_EVT: {
            ESP_LOGI(TAG, "--last voice tag number: %s",
                     (param->binp.number == NULL) ? "NULL" : param->binp.number);
            break;
        }
        case ESP_HF_CLIENT_RING_IND_EVT: {
            ESP_LOGD(TAG, "--ring indication");
            break;
        }
        case ESP_HF_CLIENT_PKT_STAT_NUMS_GET_EVT: {
            ESP_LOGE(TAG, "ESP_HF_CLIENT_PKT_STAT_NUMS_GET_EVT: %d", event);
            break;
        }
        case ESP_HF_CLIENT_PROF_STATE_EVT: {
            if (ESP_HF_INIT_SUCCESS == param->prof_stat.state) {
                ESP_LOGI(TAG, "HF PROF STATE: Init Complete");
            } else if (ESP_HF_DEINIT_SUCCESS == param->prof_stat.state) {
                ESP_LOGI(TAG, "HF PROF STATE: Deinit Complete");
                xEventGroupSetBits(s_prof_eg, HFP_HF_EG_DEINIT_DONE);
            } else if (ESP_HF_DEINIT_ALREADY == param->prof_stat.state) {
                ESP_LOGW(TAG, "HF PROF STATE: Deinit Already");
                xEventGroupSetBits(s_prof_eg, HFP_HF_EG_DEINIT_DONE);
            } else {
                ESP_LOGE(TAG, "HF PROF STATE error: %d", param->prof_stat.state);
            }
            break;
        }
        default:
            ESP_LOGE(TAG, "HF_CLIENT EVT: %d", event);
            break;
    }
}

static void bt_hf_client_audio_data_cb(esp_hf_sync_conn_hdl_t sync_conn_hdl, esp_hf_audio_buff_t *audio_buf, bool is_bad_frame)
{
    bt_audio_classic_stream_t *stream =
        hfp_hf_ctx ? bt_audio_hfp_hf_retain_stream(&hfp_hf_ctx->snk_stream) : NULL;
    if (!stream || atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        ESP_LOGE(TAG, "No hf stream found");
        if (stream) {
            esp_bt_audio_stream_release(stream);
        }
        esp_hf_client_audio_buff_free(audio_buf);
        return;
    }
    esp_bt_audio_stream_packet_t msg = {0};
    if (uxQueueSpacesAvailable(stream->base.data_q) == 0) {
        if (xQueueReceive(stream->base.data_q, &msg, 0) == pdTRUE) {
            if (msg.data_owner) {
                esp_hf_client_audio_buff_free((esp_hf_audio_buff_t *)msg.data_owner);
            }
        }
    }
    msg.data = audio_buf->data;
    msg.size = 57;
    msg.bad_frame = is_bad_frame;
    msg.data_owner = audio_buf;
    msg.is_done = false;
    if (xQueueSend(stream->base.data_q, &msg, 0) != pdTRUE) {
        ESP_LOGE(TAG, "Failed to send audio buffer to queue");
        esp_hf_client_audio_buff_free(audio_buf);
    }
    esp_bt_audio_stream_release(stream);
}

esp_err_t bt_audio_hfp_hf_connect(uint8_t *bda)
{
    if (!hfp_hf_ctx) {
        ESP_LOGE(TAG, "Connect failed: HFP Hands-Free unit is not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    return esp_hf_client_connect(bda);
}

esp_err_t bt_audio_hfp_hf_disconnect(uint8_t *bda)
{
    if (!hfp_hf_ctx) {
        ESP_LOGE(TAG, "Disconnect failed: HFP Hands-Free unit is not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    return esp_hf_client_disconnect(bda);
}

static esp_err_t hfp_hf_answer_call(uint8_t idx)
{
    return esp_hf_client_answer_call();
}

static esp_err_t hfp_hf_reject_call(uint8_t idx)
{
    return esp_hf_client_reject_call();
}

static esp_err_t hfp_hf_dial(const char *number)
{
    return esp_hf_client_dial(number);
}

static esp_err_t hfp_hf_request_stack_deinit(void)
{
    if (!hfp_hf_ctx->deinit_pending) {
        xEventGroupClearBits(s_prof_eg, HFP_HF_EG_DEINIT_DONE);
        hfp_hf_ctx->deinit_pending = true;

        esp_err_t ret = esp_hf_client_deinit();
        if (ret != ESP_OK) {
            hfp_hf_ctx->deinit_pending = false;
            ESP_LOGW(TAG, "HFP HF deinit request rejected: %s", esp_err_to_name(ret));
            return ret;
        }
    }

    EventBits_t bits = xEventGroupWaitBits(s_prof_eg, HFP_HF_EG_DEINIT_DONE, pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(HFP_HF_DEINIT_TIMEOUT_MS));
    if ((bits & HFP_HF_EG_DEINIT_DONE) == 0) {
        ESP_LOGW(TAG, "HFP HF deinit: completion not reported within %d ms", HFP_HF_DEINIT_TIMEOUT_MS);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t bt_audio_hfp_hf_init()
{
    esp_err_t ret = ESP_OK;
    bool stack_inited = false;
    if (hfp_hf_ctx) {
        ESP_LOGI(TAG, "HF client already initialized");
        return ESP_ERR_INVALID_STATE;
    }
    hfp_hf_ctx = heap_caps_calloc_prefer(1, sizeof(hfp_hf_ctx_t), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(hfp_hf_ctx, ESP_ERR_NO_MEM, TAG, "Failed to malloc space for hfp_hf_ctx");
    hfp_hf_ctx->stream_lock = xSemaphoreCreateMutex();
    if (!hfp_hf_ctx->stream_lock) {
        ESP_LOGE(TAG, "HFP HF initialization failed: no memory for stream mutex");
        free(hfp_hf_ctx);
        hfp_hf_ctx = NULL;
        return ESP_ERR_NO_MEM;
    }

    if (!s_prof_eg) {
        s_prof_eg = xEventGroupCreateStatic(&s_prof_eg_storage);
    }
    xEventGroupClearBits(s_prof_eg, HFP_HF_EG_DEINIT_DONE);

    ESP_GOTO_ON_ERROR(esp_hf_client_init(), fail, TAG, "esp_hf_client_init failed");
    stack_inited = true;
    ESP_GOTO_ON_ERROR(esp_hf_client_register_callback(bt_audio_hfp_hf_client_cb), fail, TAG,
                      "esp_hf_client_register_callback failed");
    ESP_GOTO_ON_ERROR(esp_hf_client_register_audio_data_callback(bt_hf_client_audio_data_cb), fail, TAG,
                      "esp_hf_client_register_audio_data_callback failed");
    esp_bt_audio_call_ops_t call_ops = {0};
    bt_audio_ops_get_call(&call_ops);
    call_ops.answer_call = hfp_hf_answer_call;
    call_ops.reject_call = hfp_hf_reject_call;
    call_ops.dial = hfp_hf_dial;
    ESP_GOTO_ON_ERROR(bt_audio_ops_set_call(&call_ops), fail, TAG, "bt_audio_ops_set_call failed");
    ESP_LOGI(TAG, "HF client init success");
    return ESP_OK;

fail:
    if (stack_inited) {
        esp_hf_client_deinit();
    }
    vSemaphoreDelete(hfp_hf_ctx->stream_lock);
    free(hfp_hf_ctx);
    hfp_hf_ctx = NULL;
    return ret;
}

static void hfp_hf_disconnect_active(void)
{
    if (!hfp_hf_ctx || !hfp_hf_ctx->peer_connected) {
        return;
    }

    esp_err_t ret = bt_audio_hfp_hf_disconnect(hfp_hf_ctx->peer_bda);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "HFP HF disconnect before deinit failed: %s", esp_err_to_name(ret));
    }

    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(HFP_HF_DISCONNECT_TIMEOUT_MS);
    while (hfp_hf_ctx && hfp_hf_ctx->peer_connected) {
        if ((int32_t)(xTaskGetTickCount() - deadline) >= 0) {
            ESP_LOGW(TAG, "HFP HF disconnect: peer still connected after %d ms",
                     HFP_HF_DISCONNECT_TIMEOUT_MS);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

esp_err_t bt_audio_hfp_hf_deinit()
{
    if (!hfp_hf_ctx) {
        ESP_LOGI(TAG, "HF client not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    esp_bt_audio_call_ops_t call_ops = {0};
    bt_audio_ops_get_call(&call_ops);
    call_ops.answer_call = NULL;
    call_ops.reject_call = NULL;
    call_ops.dial = NULL;
    ESP_ERROR_CHECK(bt_audio_ops_set_call(&call_ops));

    hfp_hf_disconnect_active();
    bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->snk_stream);
    bt_audio_hfp_hf_release_stream(&hfp_hf_ctx->src_stream);

    esp_err_t ret = hfp_hf_request_stack_deinit();
    if (ret != ESP_OK) {
        return ret;
    }

    hfp_hf_ctx_t *ctx = hfp_hf_ctx;
    hfp_hf_ctx = NULL;
    vSemaphoreDelete(ctx->stream_lock);
    free(ctx);

    ESP_LOGI(TAG, "HF client deinit success");
    return ESP_OK;
}
