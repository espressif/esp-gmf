/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_sbc_dec.h"
#include "esp_sbc_enc.h"
#include "esp_sbc_def.h"
#include "esp_hf_ag_api.h"

#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_event.h"
#include "esp_bt_audio_tel.h"
#include "esp_bt_audio_stream.h"
#include "bt_audio_event_notify.h"
#include "bt_audio_classic_stream.h"
#include "bt_audio_hfp.h"
#include "bt_audio_idf_compat.h"
#include "bt_audio_ops.h"

/**
 * @brief  HFP Audio Gateway profile context
 */
typedef struct {
    esp_hf_sync_conn_hdl_t           ag_conn;                           /*!< HFP synchronous connection handle */
    esp_bd_addr_t                    peer_bda;                          /*!< Connected peer address */
    bool                             peer_connected;                    /*!< True while SLC is connected */
    SemaphoreHandle_t                stream_lock;                       /*!< Stream slot mutex */
    bt_audio_classic_stream_t       *src_stream;                        /*!< Profile-owned uplink stream */
    bt_audio_classic_stream_t       *snk_stream;                        /*!< Profile-owned downlink stream */
    uint8_t                          call_count;                        /*!< Number of current calls */
    esp_bt_audio_event_call_state_t  calls[ESP_BT_AUDIO_CALL_MAX_NUM];  /*!< Current call states */
} hfp_ag_ctx_t;

#define HFP_AG_DISCONNECT_TIMEOUT_MS  (5000)

static const char *TAG = "BT_AUD_HFP_AG";
static hfp_ag_ctx_t *hfp_ag_ctx = NULL;
static char c_unknown_call_number[] = "";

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

static void bt_audio_hfp_ag_dispatch_call_state(uint8_t idx, esp_bt_audio_call_dir_t dir,
                                                esp_bt_audio_call_state_t state, const char *uri)
{
    esp_bt_audio_event_call_state_t event_data = {0};
    event_data.tech = ESP_BT_AUDIO_TECH_CLASSIC;
    event_data.idx = idx;
    event_data.dir = dir;
    event_data.state = state;
    if (uri) {
        strncpy(event_data.uri, uri, sizeof(event_data.uri) - 1);
        event_data.uri[sizeof(event_data.uri) - 1] = '\0';
    }
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_CALL_STATE_CHG, &event_data);
}

#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
static void *bt_audio_hfp_ag_buff_alloc(uint32_t size)
{
    return esp_hf_ag_audio_buff_alloc(size);
}

static void bt_audio_hfp_ag_buff_free(void *audio_buf)
{
    esp_hf_ag_audio_buff_free(audio_buf);
}

static esp_err_t bt_audio_hfp_ag_data_send(uint32_t conn_handle, void *audio_buf)
{
    return esp_hf_ag_audio_data_send(conn_handle, audio_buf);
}

static const bt_audio_classic_stream_data_ops_t bt_audio_hfp_ag_stream_data_ops = {
    .audio_buff_alloc        = bt_audio_hfp_ag_buff_alloc,
    .audio_buff_free         = bt_audio_hfp_ag_buff_free,
    .audio_buff_get_data     = bt_audio_hfp_buff_get_data,
    .audio_buff_set_data_len = bt_audio_hfp_buff_set_data_len,
    .audio_data_send         = bt_audio_hfp_ag_data_send,
};

static bt_audio_classic_stream_t *bt_audio_hfp_ag_retain_stream(bt_audio_classic_stream_t **slot)
{
    bt_audio_classic_stream_t *stream = NULL;
    xSemaphoreTake(hfp_ag_ctx->stream_lock, portMAX_DELAY);
    if (*slot && esp_bt_audio_stream_retain(*slot) == ESP_OK) {
        stream = *slot;
    }
    xSemaphoreGive(hfp_ag_ctx->stream_lock);
    return stream;
}

static bt_audio_classic_stream_t *bt_audio_hfp_ag_detach_stream(bt_audio_classic_stream_t **slot)
{
    xSemaphoreTake(hfp_ag_ctx->stream_lock, portMAX_DELAY);
    bt_audio_classic_stream_t *stream = *slot;
    *slot = NULL;
    xSemaphoreGive(hfp_ag_ctx->stream_lock);
    return stream;
}

static bt_audio_classic_stream_t *bt_audio_hfp_ag_publish_stream(bt_audio_classic_stream_t **slot,
                                                                 bt_audio_classic_stream_t *candidate)
{
    bt_audio_classic_stream_t *stream = NULL;
    bool published = false;
    xSemaphoreTake(hfp_ag_ctx->stream_lock, portMAX_DELAY);
    if (!*slot) {
        *slot = candidate;
        published = true;
    }
    if (*slot && esp_bt_audio_stream_retain(*slot) == ESP_OK) {
        stream = *slot;
    }
    xSemaphoreGive(hfp_ag_ctx->stream_lock);
    if (!published) {
        bt_audio_classic_stream_destroy(candidate);
    }
    return stream;
}

static void bt_audio_hfp_ag_release_stream(bt_audio_classic_stream_t **slot)
{
    bt_audio_classic_stream_notify_release(bt_audio_hfp_ag_detach_stream(slot));
}

static esp_err_t bt_audio_hfp_ag_create_src_stream(void)
{
    bt_audio_classic_stream_t *stream = bt_audio_hfp_ag_retain_stream(&hfp_ag_ctx->src_stream);
    if (stream) {
        esp_bt_audio_stream_release(stream);
        return ESP_OK;
    }

    bt_audio_classic_stream_t *candidate = NULL;
    esp_err_t ret = bt_audio_classic_stream_create(&candidate);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create HFP source stream: %s", esp_err_to_name(ret));
        return ret;
    }
    candidate->conn_handle = hfp_ag_ctx->ag_conn;
    candidate->data_ops = &bt_audio_hfp_ag_stream_data_ops;
    candidate->base.context = ESP_BT_AUDIO_STREAM_CONTEXT_CONVERSATIONAL;

    esp_sbc_enc_config_t *sbc_enc_cfg = heap_caps_calloc_prefer(1, sizeof(esp_sbc_enc_config_t), 2,
                                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_GOTO_ON_FALSE(sbc_enc_cfg, ESP_ERR_NO_MEM, fail, TAG, "Failed to allocate sbc_enc_cfg");

    sbc_enc_cfg->sample_rate = 16000;
    sbc_enc_cfg->ch_mode = ESP_SBC_CH_MODE_MONO;
    sbc_enc_cfg->block_length = 15;
    sbc_enc_cfg->sub_bands_num = 8;
    sbc_enc_cfg->allocation_method = ESP_SBC_ALLOC_LOUDNESS;
    sbc_enc_cfg->bitpool = 26;
    sbc_enc_cfg->sbc_mode = ESP_SBC_MODE_MSBC;

    candidate->base.direction = ESP_BT_AUDIO_STREAM_DIR_SOURCE;
    candidate->base.profile = ESP_BT_AUDIO_STREAM_PROFILE_CLASSIC_HFP;
    candidate->base.codec_info.bits = 16;
    candidate->base.codec_info.channels = ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT;
    candidate->base.codec_info.sample_rate = 16000;
    candidate->base.codec_info.codec_type = ESP_BT_AUDIO_STREAM_CODEC_SBC;
    candidate->base.codec_info.codec_cfg = sbc_enc_cfg;
    candidate->base.codec_info.cfg_size = sizeof(esp_sbc_enc_config_t);

    stream = bt_audio_hfp_ag_publish_stream(&hfp_ag_ctx->src_stream, candidate);
    ESP_GOTO_ON_FALSE(stream, ESP_ERR_INVALID_STATE, fail_published, TAG,
                      "Failed to publish HFP source stream");
    esp_bt_audio_event_stream_st_t event_data = {
        .stream_handle = stream,
        .state = ESP_BT_AUDIO_STREAM_STATE_ALLOCATED,
    };
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    event_data.state = ESP_BT_AUDIO_STREAM_STATE_STARTED;
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    esp_bt_audio_stream_release(stream);
    return ESP_OK;

fail:
    bt_audio_classic_stream_destroy(candidate);
    return ret;

fail_published:
    bt_audio_hfp_ag_release_stream(&hfp_ag_ctx->src_stream);
    return ret;
}

static esp_err_t bt_audio_hfp_ag_create_snk_stream(void)
{
    bt_audio_classic_stream_t *stream = bt_audio_hfp_ag_retain_stream(&hfp_ag_ctx->snk_stream);
    if (stream) {
        esp_bt_audio_stream_release(stream);
        return ESP_OK;
    }

    bt_audio_classic_stream_t *candidate = NULL;
    esp_err_t ret = bt_audio_classic_stream_create(&candidate);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create HFP sink stream: %s", esp_err_to_name(ret));
        return ret;
    }
    candidate->conn_handle = hfp_ag_ctx->ag_conn;
    candidate->data_ops = &bt_audio_hfp_ag_stream_data_ops;
    candidate->base.context = ESP_BT_AUDIO_STREAM_CONTEXT_CONVERSATIONAL;

    esp_sbc_dec_cfg_t *sbc_dec_cfg = heap_caps_calloc_prefer(1, sizeof(esp_sbc_dec_cfg_t), 2,
                                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_GOTO_ON_FALSE(sbc_dec_cfg, ESP_ERR_NO_MEM, fail, TAG, "Failed to allocate sbc_dec_cfg");

    sbc_dec_cfg->sbc_mode = ESP_SBC_MODE_MSBC;
    sbc_dec_cfg->ch_num = 1;
    sbc_dec_cfg->enable_plc = true;

    candidate->base.direction = ESP_BT_AUDIO_STREAM_DIR_SINK;
    candidate->base.profile = ESP_BT_AUDIO_STREAM_PROFILE_CLASSIC_HFP;
    candidate->base.codec_info.bits = 16;
    candidate->base.codec_info.channels = ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT;
    candidate->base.codec_info.sample_rate = 16000;
    candidate->base.codec_info.frame_size = 240;
    candidate->base.codec_info.codec_type = ESP_BT_AUDIO_STREAM_CODEC_SBC;
    candidate->base.codec_info.codec_cfg = sbc_dec_cfg;
    candidate->base.codec_info.cfg_size = sizeof(esp_sbc_dec_cfg_t);

    stream = bt_audio_hfp_ag_publish_stream(&hfp_ag_ctx->snk_stream, candidate);
    ESP_GOTO_ON_FALSE(stream, ESP_ERR_INVALID_STATE, fail_published, TAG,
                      "Failed to publish HFP sink stream");
    esp_bt_audio_event_stream_st_t event_data = {
        .stream_handle = stream,
        .state = ESP_BT_AUDIO_STREAM_STATE_ALLOCATED,
    };
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    event_data.state = ESP_BT_AUDIO_STREAM_STATE_STARTED;
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    esp_bt_audio_stream_release(stream);
    return ESP_OK;

fail:
    bt_audio_classic_stream_destroy(candidate);
    return ret;

fail_published:
    bt_audio_hfp_ag_release_stream(&hfp_ag_ctx->snk_stream);
    return ret;
}

static void bt_audio_hfp_ag_msbc_stream_start(void)
{
    if (bt_audio_hfp_ag_create_src_stream() != ESP_OK) {
        return;
    }
    if (bt_audio_hfp_ag_create_snk_stream() != ESP_OK) {
        bt_audio_hfp_ag_release_stream(&hfp_ag_ctx->src_stream);
        bt_audio_hfp_ag_release_stream(&hfp_ag_ctx->snk_stream);
    }
}

static void bt_audio_hfp_ag_msbc_stream_stop(void)
{
    bt_audio_hfp_ag_release_stream(&hfp_ag_ctx->src_stream);
    bt_audio_hfp_ag_release_stream(&hfp_ag_ctx->snk_stream);
}
#endif  /* CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */

static void bt_audio_hfp_ag_cb(esp_hf_cb_event_t event, esp_hf_cb_param_t *param)
{
    if (!hfp_ag_ctx || !param) {
        return;
    }

    switch (event) {
        case ESP_HF_CONNECTION_STATE_EVT: {
            const char *state_str = (param->conn_stat.state < sizeof(c_connection_state_str) / sizeof(c_connection_state_str[0]))
                                        ? c_connection_state_str[param->conn_stat.state]
                                        : "UNKNOWN";
            ESP_LOGI(TAG, "Connection state: %s, peer %02x:%02x:%02x:%02x:%02x:%02x",
                     state_str,
                     param->conn_stat.remote_bda[0], param->conn_stat.remote_bda[1], param->conn_stat.remote_bda[2],
                     param->conn_stat.remote_bda[3], param->conn_stat.remote_bda[4], param->conn_stat.remote_bda[5]);
            esp_bt_audio_event_classic_profile_st_t conn_event = {
                .role = ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG,
            };
            memcpy(conn_event.addr, param->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
            if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_SLC_CONNECTED) {
                memcpy(hfp_ag_ctx->peer_bda, param->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
                hfp_ag_ctx->peer_connected = true;
                conn_event.state = ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_CONNECTED;
            } else if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_DISCONNECTED) {
                conn_event.state = ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_DISCONNECTED;
                hfp_ag_ctx->peer_connected = false;
                memset(hfp_ag_ctx->peer_bda, 0, ESP_BD_ADDR_LEN);
            } else if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_CONNECTING) {
                conn_event.state = ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_CONNECTING;
            } else if (param->conn_stat.state == ESP_HF_CONNECTION_STATE_DISCONNECTING) {
                conn_event.state = ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_DISCONNECTING;
            } else {
                break;
            }
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG, &conn_event);
            break;
        }

#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
        case ESP_HF_AUDIO_STATE_EVT: {
            const char *audio_str = (param->audio_stat.state < sizeof(c_audio_state_str) / sizeof(c_audio_state_str[0]))
                                    ? c_audio_state_str[param->audio_stat.state] : "UNKNOWN";
            ESP_LOGI(TAG, "Audio state: %s", audio_str);
            if (param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED_MSBC) {
                hfp_ag_ctx->ag_conn = param->audio_stat.sync_conn_handle;
                bt_audio_hfp_ag_msbc_stream_start();
            } else if (param->audio_stat.state == ESP_HF_AUDIO_STATE_DISCONNECTED) {
                hfp_ag_ctx->ag_conn = 0;
                bt_audio_hfp_ag_msbc_stream_stop();
            } else if (param->audio_stat.state == ESP_HF_AUDIO_STATE_CONNECTED) {
                ESP_LOGW(TAG, "CVSD is not supported");
            }
            break;
        }
#endif  /* CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */

        case ESP_HF_CIND_RESPONSE_EVT:
            esp_hf_ag_cind_response(param->cind_rep.remote_addr, 0, 0, 1, 4, 0, 3, 0);
            break;

        case ESP_HF_COPS_RESPONSE_EVT:
            esp_hf_ag_cops_response(param->cops_rep.remote_addr, "ESP_HFP_AG");
            break;

        case ESP_HF_CLCC_RESPONSE_EVT: {
            esp_hf_ag_clcc_response(param->clcc_rep.remote_addr, 1, 1, ESP_HF_CURRENT_CALL_STATUS_ACTIVE,
                                    0, 0, c_unknown_call_number, ESP_HF_CALL_ADDR_TYPE_UNKNOWN);
            esp_hf_ag_clcc_response(param->clcc_rep.remote_addr, 0, 0, 0, 0, 0, NULL, 0);
            break;
        }

        case ESP_HF_CNUM_RESPONSE_EVT:
            esp_hf_ag_cnum_response(param->cnum_rep.remote_addr, c_unknown_call_number, 129,
                                    ESP_HF_SUBSCRIBER_SERVICE_TYPE_VOICE);
            break;

        case ESP_HF_ATA_RESPONSE_EVT:
            esp_hf_ag_answer_call(param->ata_rep.remote_addr, 1, 0, 1, 0, c_unknown_call_number, 0);
            bt_audio_hfp_ag_dispatch_call_state(1, ESP_BT_AUDIO_CALL_DIR_INCOMING,
                                                ESP_BT_AUDIO_CALL_STATE_ACTIVE, c_unknown_call_number);
            break;

        case ESP_HF_CHUP_RESPONSE_EVT:
            esp_hf_ag_reject_call(param->chup_rep.remote_addr, 0, 0, 0, 0, c_unknown_call_number, 0);
            bt_audio_hfp_ag_dispatch_call_state(1, ESP_BT_AUDIO_CALL_DIR_INCOMING,
                                                ESP_BT_AUDIO_CALL_STATE_INACTIVE, NULL);
            break;

        case ESP_HF_DIAL_EVT:
            if (param->out_call.num_or_loc) {
                esp_hf_ag_cmee_send(param->out_call.remote_addr, ESP_HF_AT_RESPONSE_CODE_OK, 0);
                esp_hf_ag_out_call(param->out_call.remote_addr, 1, 0, 1, 0,
                                   param->out_call.num_or_loc, 0);
                bt_audio_hfp_ag_dispatch_call_state(1, ESP_BT_AUDIO_CALL_DIR_OUTGOING,
                                                    ESP_BT_AUDIO_CALL_STATE_DIALING, param->out_call.num_or_loc);
            }
            break;

        case ESP_HF_VOLUME_CONTROL_EVT: {
            uint8_t app_vol = (uint8_t)((param->volume_control.volume * 100) / 15);
            esp_bt_audio_event_vol_absolute_t vol_event = {0};
            vol_event.context = ESP_BT_AUDIO_STREAM_CONTEXT_CONVERSATIONAL;
            vol_event.vol = app_vol;
            vol_event.mute = false;
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE, &vol_event);
            break;
        }

        case ESP_HF_PROF_STATE_EVT:
            ESP_LOGI(TAG, "AG profile state: %d", param->prof_stat.state);
            break;

        default:
            ESP_LOGD(TAG, "Unhandled AG event: %d", event);
            break;
    }
}

#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
static void bt_audio_hfp_ag_audio_data_cb(esp_hf_sync_conn_hdl_t sync_conn_hdl, esp_hf_audio_buff_t *audio_buf, bool is_bad_frame)
{
    bt_audio_classic_stream_t *stream =
        hfp_ag_ctx ? bt_audio_hfp_ag_retain_stream(&hfp_ag_ctx->snk_stream) : NULL;
    if (!stream || atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        if (stream) {
            esp_bt_audio_stream_release(stream);
        }
        esp_hf_ag_audio_buff_free(audio_buf);
        return;
    }

    esp_bt_audio_stream_packet_t msg = {0};
    if (uxQueueSpacesAvailable(stream->base.data_q) == 0) {
        if (xQueueReceive(stream->base.data_q, &msg, 0) == pdTRUE) {
            if (msg.data_owner) {
                esp_hf_ag_audio_buff_free((esp_hf_audio_buff_t *)msg.data_owner);
            }
        }
    }
    msg.data = audio_buf->data;
    msg.size = 57;
    msg.bad_frame = is_bad_frame;
    msg.data_owner = audio_buf;
    msg.is_done = false;
    if (xQueueSend(stream->base.data_q, &msg, 0) != pdTRUE) {
        esp_hf_ag_audio_buff_free(audio_buf);
    }
    esp_bt_audio_stream_release(stream);
}
#endif  /* CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */

esp_err_t bt_audio_hfp_ag_connect(uint8_t *bda)
{
    if (!hfp_ag_ctx) {
        ESP_LOGE(TAG, "Connect failed: HFP Audio Gateway is not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    return esp_hf_ag_slc_connect(bda);
}

esp_err_t bt_audio_hfp_ag_disconnect(uint8_t *bda)
{
    if (!hfp_ag_ctx) {
        ESP_LOGE(TAG, "Disconnect failed: HFP Audio Gateway is not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    return esp_hf_ag_slc_disconnect(bda);
}

static esp_err_t hfp_ag_answer_call(uint8_t idx)
{
    if (!hfp_ag_ctx || !hfp_ag_ctx->peer_connected) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = esp_hf_ag_answer_call(hfp_ag_ctx->peer_bda, 1, 0, 1, 0, c_unknown_call_number, 0);
    if (ret == ESP_OK) {
        bt_audio_hfp_ag_dispatch_call_state(idx, ESP_BT_AUDIO_CALL_DIR_INCOMING,
                                            ESP_BT_AUDIO_CALL_STATE_ACTIVE, c_unknown_call_number);
    } else {
        ESP_LOGW(TAG, "Failed to answer call: %s", esp_err_to_name(ret));
    }
    return ret;
}

static esp_err_t hfp_ag_reject_call(uint8_t idx)
{
    if (!hfp_ag_ctx || !hfp_ag_ctx->peer_connected) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = esp_hf_ag_reject_call(hfp_ag_ctx->peer_bda, 0, 0, 0, 0, c_unknown_call_number, 0);
    if (ret == ESP_OK) {
        bt_audio_hfp_ag_dispatch_call_state(idx, ESP_BT_AUDIO_CALL_DIR_INCOMING,
                                            ESP_BT_AUDIO_CALL_STATE_INACTIVE, NULL);
    } else {
        ESP_LOGW(TAG, "Failed to reject call: %s", esp_err_to_name(ret));
    }
    return ret;
}

static esp_err_t hfp_ag_dial(const char *number)
{
    if (!hfp_ag_ctx || !hfp_ag_ctx->peer_connected) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!number || number[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    const char *dial_number = number;
    esp_err_t ret = esp_hf_ag_out_call(hfp_ag_ctx->peer_bda, 1, 0, 1, 0, (char *)dial_number, 0);
    if (ret == ESP_OK) {
        bt_audio_hfp_ag_dispatch_call_state(1, ESP_BT_AUDIO_CALL_DIR_OUTGOING,
                                            ESP_BT_AUDIO_CALL_STATE_DIALING, dial_number);
    } else {
        ESP_LOGW(TAG, "Failed to dial %s: %s", dial_number, esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t bt_audio_hfp_ag_init(void)
{
    esp_err_t ret = ESP_OK;
    bool stack_inited = false;
    if (hfp_ag_ctx) {
        return ESP_ERR_INVALID_STATE;
    }

    hfp_ag_ctx = heap_caps_calloc_prefer(1, sizeof(hfp_ag_ctx_t), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(hfp_ag_ctx, ESP_ERR_NO_MEM, TAG, "Failed to allocate hfp_ag_ctx");
    hfp_ag_ctx->stream_lock = xSemaphoreCreateMutex();
    if (!hfp_ag_ctx->stream_lock) {
        ESP_LOGE(TAG, "HFP AG initialization failed: no memory for stream mutex");
        free(hfp_ag_ctx);
        hfp_ag_ctx = NULL;
        return ESP_ERR_NO_MEM;
    }

#if BT_AUDIO_IDF_CLASSIC_LEGACY_API
    ESP_GOTO_ON_ERROR(esp_hf_ag_init(), fail, TAG, "esp_hf_ag_init failed");
    stack_inited = true;
#else
    esp_hf_ag_cfg_t init_cfg = ESP_HF_AG_INIT_CONFIG_DEFAULT();
    ESP_GOTO_ON_ERROR(esp_hf_ag_init_with_cfg(&init_cfg), fail, TAG, "esp_hf_ag_init_with_cfg failed");
    stack_inited = true;
#endif  /* BT_AUDIO_IDF_CLASSIC_LEGACY_API */
    ESP_GOTO_ON_ERROR(esp_hf_ag_register_callback(bt_audio_hfp_ag_cb), fail, TAG, "esp_hf_ag_register_callback failed");
#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
    ESP_GOTO_ON_ERROR(esp_hf_ag_register_audio_data_callback(bt_audio_hfp_ag_audio_data_cb), fail, TAG,
                      "esp_hf_ag_register_audio_data_callback failed");
#endif  /* CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */

    esp_bt_audio_call_ops_t call_ops = {0};
    bt_audio_ops_get_call(&call_ops);
    call_ops.answer_call = hfp_ag_answer_call;
    call_ops.reject_call = hfp_ag_reject_call;
    call_ops.dial = hfp_ag_dial;
    ESP_GOTO_ON_ERROR(bt_audio_ops_set_call(&call_ops), fail, TAG, "bt_audio_ops_set_call failed");

    ESP_LOGI(TAG, "AG init success");
    return ESP_OK;

fail:
    if (stack_inited) {
        esp_hf_ag_deinit();
    }
    vSemaphoreDelete(hfp_ag_ctx->stream_lock);
    free(hfp_ag_ctx);
    hfp_ag_ctx = NULL;
    return ret;
}

static void hfp_ag_disconnect_active(void)
{
    if (!hfp_ag_ctx || !hfp_ag_ctx->peer_connected) {
        return;
    }

    esp_err_t ret = bt_audio_hfp_ag_disconnect(hfp_ag_ctx->peer_bda);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "HFP AG disconnect before deinit failed: %s", esp_err_to_name(ret));
    }

    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(HFP_AG_DISCONNECT_TIMEOUT_MS);
    while (hfp_ag_ctx && hfp_ag_ctx->peer_connected) {
        if ((int32_t)(xTaskGetTickCount() - deadline) >= 0) {
            ESP_LOGW(TAG, "HFP AG disconnect: peer still connected after %d ms",
                     HFP_AG_DISCONNECT_TIMEOUT_MS);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

esp_err_t bt_audio_hfp_ag_deinit(void)
{
    if (!hfp_ag_ctx) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_bt_audio_call_ops_t call_ops = {0};
    bt_audio_ops_get_call(&call_ops);
    call_ops.answer_call = NULL;
    call_ops.reject_call = NULL;
    call_ops.dial = NULL;
    ESP_ERROR_CHECK(bt_audio_ops_set_call(&call_ops));

    hfp_ag_disconnect_active();
#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
    bt_audio_hfp_ag_msbc_stream_stop();
#endif  /* CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */

    vSemaphoreDelete(hfp_ag_ctx->stream_lock);
    free(hfp_ag_ctx);
    hfp_ag_ctx = NULL;
    esp_hf_ag_deinit();
    ESP_LOGI(TAG, "AG deinit success");
    return ESP_OK;
}
