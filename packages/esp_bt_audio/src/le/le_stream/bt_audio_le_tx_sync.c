/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_ble_audio_bap_api.h"
#include "esp_ble_iso_common_api.h"
#include "esp_bit_defs.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "bt_audio_le_stream.h"
#include "bt_audio_le_tx_sync.h"

#define BT_AUDIO_LE_TX_SYNC_MAX_MEMBERS       31
#define BT_AUDIO_LE_TX_SYNC_NAME_LEN          16
#define BT_AUDIO_LE_TX_SYNC_SAMPLE_PERIOD_US  1000000

/**
 * @brief  Runtime state of one stream in a timestamp synchronization group.
 */
typedef struct {
    bt_audio_le_stream_t *stream;  /*!< Member source stream */
    bool                  active;  /*!< True while the ISO stream is started */
} bt_audio_le_tx_sync_member_t;

/**
 * @brief  Shared controller timestamp state for one CIG or BIG.
 */
struct bt_audio_le_tx_sync {
    bt_audio_le_tx_sync_member_t  members[BT_AUDIO_LE_TX_SYNC_MAX_MEMBERS];  /*!< Registered source streams */
    SemaphoreHandle_t             lock;                                      /*!< State serialization mutex */
    bt_audio_le_stream_t         *lead;                                      /*!< Bootstrap stream used for TX Sync */
    uint32_t                      active_mask;                               /*!< Bit mask of started members */
    uint32_t                      round_mask;                                /*!< Members handled in the current frame */
    uint32_t                      bootstrap_mask;                            /*!< Members owing one muted bootstrap SDU */
    uint32_t                      iso_interval_us;                           /*!< ISO interval in microseconds */
    uint32_t                      sdu_interval_us;                           /*!< SDU interval in microseconds */
    uint32_t                      timestamp;                                 /*!< Current synchronized frame timestamp */
    uint32_t                      generation;                                /*!< Synchronization reset generation */
    uint32_t                      sample_rounds;                             /*!< Rounds between controller grid re-checks */
    uint32_t                      sample_countdown;                          /*!< Rounds left before the next re-check */
    int64_t                       pending_adjust_us;                         /*!< Grid correction applied at the next round boundary */
    uint16_t                      anchor_seq;                                /*!< First sequence at the anchor timestamp */
    bool                          synced;                                    /*!< True after the controller grid is known */
    bool                          framed;                                    /*!< True when framed transport needs fallback */
    char                          name[BT_AUDIO_LE_TX_SYNC_NAME_LEN];        /*!< Name used in log messages */
};

static const char *TAG = "BT_AUD_LE_TX_SYNC";

static bt_audio_le_tx_sync_member_t *bt_audio_le_tx_sync_find(bt_audio_le_tx_sync_t *sync,
                                                              const bt_audio_le_stream_t *stream, size_t *index)
{
    for (size_t i = 0; i < BT_AUDIO_LE_TX_SYNC_MAX_MEMBERS; i++) {
        if (sync->members[i].stream == stream) {
            if (index) {
                *index = i;
            }
            return &sync->members[i];
        }
    }
    return NULL;
}

static void bt_audio_le_tx_sync_reset_locked(bt_audio_le_tx_sync_t *sync)
{
    sync->lead = NULL;
    sync->round_mask = 0;
    sync->bootstrap_mask = 0;
    sync->iso_interval_us = 0;
    sync->sdu_interval_us = 0;
    sync->timestamp = 0;
    sync->sample_rounds = 0;
    sync->sample_countdown = 0;
    sync->pending_adjust_us = 0;
    sync->anchor_seq = UINT16_MAX;
    sync->synced = false;
    sync->framed = false;
    sync->generation++;
}

static void bt_audio_le_tx_sync_flush_pending_locked(bt_audio_le_tx_sync_t *sync)
{
    if (sync->pending_adjust_us != 0) {
        sync->timestamp = (uint32_t)((int64_t)sync->timestamp + sync->pending_adjust_us);
        sync->pending_adjust_us = 0;
    }
}

static void bt_audio_le_tx_sync_advance_round_locked(bt_audio_le_tx_sync_t *sync)
{
    if (sync->synced && sync->active_mask != 0 && (sync->round_mask & sync->active_mask) == sync->active_mask) {
        sync->timestamp += sync->sdu_interval_us;
        sync->round_mask = 0;
        bt_audio_le_tx_sync_flush_pending_locked(sync);
    }
}

esp_err_t bt_audio_le_tx_sync_create(const char *name, bt_audio_le_tx_sync_t **out_sync)
{
    ESP_RETURN_ON_FALSE(out_sync, ESP_ERR_INVALID_ARG, TAG, "Create failed: output is NULL");
    *out_sync = NULL;

    bt_audio_le_tx_sync_t *sync =
        heap_caps_calloc_prefer(1, sizeof(*sync), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(sync, ESP_ERR_NO_MEM, TAG, "Create failed: no memory for synchronization state");

    sync->lock = xSemaphoreCreateMutex();
    if (!sync->lock) {
        ESP_LOGE(TAG, "Create failed: no memory for synchronization mutex");
        heap_caps_free(sync);
        return ESP_ERR_NO_MEM;
    }
    strlcpy(sync->name, name ? name : "le_tx", sizeof(sync->name));
    sync->anchor_seq = UINT16_MAX;
    *out_sync = sync;
    return ESP_OK;
}

void bt_audio_le_tx_sync_destroy(bt_audio_le_tx_sync_t *sync)
{
    if (!sync) {
        return;
    }

    xSemaphoreTake(sync->lock, portMAX_DELAY);
    for (size_t i = 0; i < BT_AUDIO_LE_TX_SYNC_MAX_MEMBERS; i++) {
        if (sync->members[i].stream) {
            sync->members[i].stream->tx_sync = NULL;
            sync->members[i].stream = NULL;
            sync->members[i].active = false;
        }
    }
    xSemaphoreGive(sync->lock);
    vSemaphoreDelete(sync->lock);
    heap_caps_free(sync);
}

esp_err_t bt_audio_le_tx_sync_add(bt_audio_le_tx_sync_t *sync, bt_audio_le_stream_t *stream)
{
    ESP_RETURN_ON_FALSE(sync && stream, ESP_ERR_INVALID_ARG, TAG, "Add failed: sync or stream is NULL");
    ESP_RETURN_ON_FALSE(!stream->tx_sync, ESP_ERR_INVALID_STATE, TAG, "Add failed: stream already belongs to a group");

    xSemaphoreTake(sync->lock, portMAX_DELAY);
    bt_audio_le_tx_sync_member_t *member = bt_audio_le_tx_sync_find(sync, NULL, NULL);
    if (!member) {
        xSemaphoreGive(sync->lock);
        ESP_LOGE(TAG, "Add failed: synchronization group is full");
        return ESP_ERR_NO_MEM;
    }
    member->stream = stream;
    member->active = false;
    stream->tx_sync = sync;
    xSemaphoreGive(sync->lock);
    return ESP_OK;
}

void bt_audio_le_tx_sync_detach(bt_audio_le_stream_t *stream)
{
    if (!stream || !stream->tx_sync) {
        return;
    }

    bt_audio_le_tx_sync_t *sync = stream->tx_sync;
    xSemaphoreTake(sync->lock, portMAX_DELAY);
    size_t index = 0;
    bt_audio_le_tx_sync_member_t *member = bt_audio_le_tx_sync_find(sync, stream, &index);
    if (member) {
        uint32_t bit = BIT(index);
        sync->active_mask &= ~bit;
        sync->round_mask &= ~bit;
        sync->bootstrap_mask &= ~bit;
        member->stream = NULL;
        member->active = false;
        stream->tx_sync = NULL;
        if (sync->lead == stream) {
            sync->lead = NULL;
        }
        if (sync->active_mask == 0) {
            bt_audio_le_tx_sync_reset_locked(sync);
        } else {
            bt_audio_le_tx_sync_advance_round_locked(sync);
        }
    }
    xSemaphoreGive(sync->lock);
}

esp_err_t bt_audio_le_tx_sync_start(bt_audio_le_stream_t *stream)
{
    ESP_RETURN_ON_FALSE(stream, ESP_ERR_INVALID_ARG, TAG, "Start failed: stream is NULL");
    if (!stream->tx_sync) {
        return ESP_OK;
    }
    ESP_RETURN_ON_FALSE(stream->bap_stream.iso && stream->bap_stream.qos && stream->bap_stream.qos->interval,
                        ESP_ERR_INVALID_STATE, TAG, "Start failed: ISO or QoS timing is unavailable");

    esp_ble_iso_info_t info = {0};
    ESP_RETURN_ON_ERROR(esp_ble_iso_chan_get_info(stream->bap_stream.iso, &info), TAG,
                        "Start failed: cannot read ISO channel information");
    ESP_RETURN_ON_FALSE(info.type == BT_ISO_CHAN_TYPE_BROADCASTER || info.type == BT_ISO_CHAN_TYPE_CENTRAL,
                        ESP_ERR_NOT_SUPPORTED, TAG, "Start failed: ISO role does not support timestamped TX");

    uint32_t iso_interval_us = (uint32_t)info.iso_interval * 1250U;
    uint32_t sdu_interval_us = stream->bap_stream.qos->interval;
    /* A whole-number ISO/SDU interval ratio (e.g. one ISO burst per two 10 ms SDUs) still carries an exact SDU-interval timestamp grid; only an incommensurable or short ISO interval cannot. */
    bool framed = stream->bap_stream.qos->framing == ESP_BLE_AUDIO_BAP_QOS_CFG_FRAMING_FRAMED || iso_interval_us < sdu_interval_us || iso_interval_us % sdu_interval_us != 0;

    bt_audio_le_tx_sync_t *sync = stream->tx_sync;
    xSemaphoreTake(sync->lock, portMAX_DELAY);
    size_t index = 0;
    bt_audio_le_tx_sync_member_t *member = bt_audio_le_tx_sync_find(sync, stream, &index);
    if (!member) {
        xSemaphoreGive(sync->lock);
        ESP_LOGE(TAG, "Start failed: stream is not registered");
        return ESP_ERR_INVALID_STATE;
    }
    if (sync->active_mask == 0) {
        bt_audio_le_tx_sync_reset_locked(sync);
        sync->iso_interval_us = iso_interval_us;
        sync->sdu_interval_us = sdu_interval_us;
        sync->framed = framed;
        if (framed) {
            ESP_LOGW(TAG, "[%s] Framed transport uses untimestamped transmission", sync->name);
        } else if (iso_interval_us != sdu_interval_us) {
            ESP_LOGI(TAG, "[%s] Grid re-check disabled: ISO interval is not the SDU interval",
                     sync->name);
        }
    } else if (sync->iso_interval_us != iso_interval_us || sync->sdu_interval_us != sdu_interval_us) {
        xSemaphoreGive(sync->lock);
        ESP_LOGE(TAG, "Start failed: group timing differs (%" PRIu32 "/%" PRIu32 " us)", iso_interval_us,
                 sdu_interval_us);
        return ESP_ERR_INVALID_STATE;
    }

    uint32_t bit = BIT(index);
    member->active = true;
    sync->active_mask |= bit;
    if (sync->round_mask != 0) {
        sync->round_mask |= bit;
    }
    xSemaphoreGive(sync->lock);
    return ESP_OK;
}

void bt_audio_le_tx_sync_stop(bt_audio_le_stream_t *stream)
{
    if (!stream || !stream->tx_sync) {
        return;
    }

    bt_audio_le_tx_sync_t *sync = stream->tx_sync;
    xSemaphoreTake(sync->lock, portMAX_DELAY);
    size_t index = 0;
    bt_audio_le_tx_sync_member_t *member = bt_audio_le_tx_sync_find(sync, stream, &index);
    if (member) {
        uint32_t bit = BIT(index);
        member->active = false;
        sync->active_mask &= ~bit;
        sync->round_mask &= ~bit;
        sync->bootstrap_mask &= ~bit;
        if (sync->lead == stream) {
            sync->lead = NULL;
        }
        if (sync->active_mask == 0) {
            bt_audio_le_tx_sync_reset_locked(sync);
        } else {
            bt_audio_le_tx_sync_advance_round_locked(sync);
        }
    }
    xSemaphoreGive(sync->lock);
}

esp_err_t bt_audio_le_tx_sync_prepare(bt_audio_le_stream_t *stream, bt_audio_le_tx_sync_tx_t *tx)
{
    ESP_RETURN_ON_FALSE(stream && tx, ESP_ERR_INVALID_ARG, TAG, "Prepare failed: stream or output is NULL");
    memset(tx, 0, sizeof(*tx));

    if (!stream->tx_sync) {
        tx->seq_num = stream->seq++;
        tx->send = true;
        return ESP_OK;
    }

    bt_audio_le_tx_sync_t *sync = stream->tx_sync;
    xSemaphoreTake(sync->lock, portMAX_DELAY);
    size_t index = 0;
    bt_audio_le_tx_sync_member_t *member = bt_audio_le_tx_sync_find(sync, stream, &index);
    if (!member || !member->active) {
        xSemaphoreGive(sync->lock);
        ESP_LOGW(TAG, "Prepare: stream is not active");
        return ESP_ERR_INVALID_STATE;
    }

    tx->generation = sync->generation;
    if (sync->framed) {
        tx->seq_num = stream->seq++;
        tx->send = true;
        xSemaphoreGive(sync->lock);
        return ESP_OK;
    }
    if (!sync->synced) {
        if (!sync->lead) {
            sync->lead = stream;
            sync->anchor_seq = UINT16_MAX;
        }
        if (sync->lead != stream) {
            xSemaphoreGive(sync->lock);
            return ESP_OK;
        }
        tx->seq_num = stream->seq++;
        tx->send = true;
        tx->probe = true;
        xSemaphoreGive(sync->lock);
        return ESP_OK;
    }

    uint32_t bit = BIT(index);
    if (sync->bootstrap_mask & bit) {
        sync->bootstrap_mask &= ~bit;
        ESP_LOGD(TAG, "[%s] Stream %p muted for bootstrap", sync->name, stream);
        xSemaphoreGive(sync->lock);
        return ESP_OK;
    }

    if (sync->synced && !sync->lead) {
        sync->lead = stream;
    }

    if (sync->round_mask & bit) {
        sync->timestamp += sync->sdu_interval_us;
        sync->round_mask = 0;
        bt_audio_le_tx_sync_flush_pending_locked(sync);
    }
    tx->timestamp = sync->timestamp;
    tx->seq_num = stream->seq++;
    tx->use_ts = true;
    tx->send = true;
    sync->round_mask |= bit;
    if (stream == sync->lead && sync->iso_interval_us == sync->sdu_interval_us &&
        --sync->sample_countdown == 0) {
        tx->sample = true;
        sync->sample_countdown = sync->sample_rounds;
    }
    bt_audio_le_tx_sync_advance_round_locked(sync);
    xSemaphoreGive(sync->lock);
    return ESP_OK;
}

void bt_audio_le_tx_sync_complete(bt_audio_le_stream_t *stream, const bt_audio_le_tx_sync_tx_t *tx, bool submitted)
{
    if (!stream || !tx || !submitted || (!tx->probe && !tx->sample) || !stream->tx_sync) {
        return;
    }

    esp_ble_iso_tx_info_t info = {0};
    if (esp_ble_audio_bap_stream_get_tx_sync(&stream->bap_stream, &info) != ESP_OK) {
        return;
    }

    bt_audio_le_tx_sync_t *sync = stream->tx_sync;
    xSemaphoreTake(sync->lock, portMAX_DELAY);
    if (tx->sample && !tx->probe) {
        if (tx->generation == sync->generation && sync->synced && sync->lead == stream) {
            uint32_t actual = info.ts +
                              (uint32_t)(uint16_t)(tx->seq_num - info.seq_num) * sync->sdu_interval_us;
            int32_t delta = (int32_t)(actual - tx->timestamp);
            if (delta >= (int32_t)sync->sdu_interval_us ||
                delta <= -(int32_t)sync->sdu_interval_us) {
                int32_t adjust = (delta / (int32_t)sync->sdu_interval_us) * (int32_t)sync->sdu_interval_us;
                sync->pending_adjust_us += adjust;
                ESP_LOGI(TAG, "[%s] TX grid re-anchored by %" PRId32 " us", sync->name, adjust);
            }
        }
        xSemaphoreGive(sync->lock);
        return;
    }
    if (tx->generation != sync->generation || sync->lead != stream || sync->synced) {
        xSemaphoreGive(sync->lock);
        return;
    }
    if (info.offset != 0) {
        sync->framed = true;
        ESP_LOGW(TAG, "[%s] Framed transport detected, falling back to untimestamped transmission", sync->name);
        xSemaphoreGive(sync->lock);
        return;
    }

    if (sync->anchor_seq == UINT16_MAX || info.ts != sync->timestamp) {
        sync->timestamp = info.ts;
        sync->anchor_seq = info.seq_num;
    }
    uint16_t uspi = sync->iso_interval_us / sync->sdu_interval_us;
    if ((uint16_t)(info.seq_num - sync->anchor_seq + 1) >= uspi) {
        sync->timestamp += (uint16_t)(stream->seq - sync->anchor_seq) * sync->sdu_interval_us;
        sync->synced = true;
        sync->round_mask = 0;
        size_t lead_index = 0;
        if (bt_audio_le_tx_sync_find(sync, stream, &lead_index)) {
            sync->bootstrap_mask = sync->active_mask & ~BIT(lead_index);
        }
        sync->sample_rounds = BT_AUDIO_LE_TX_SYNC_SAMPLE_PERIOD_US / sync->sdu_interval_us;
        if (sync->sample_rounds == 0) {
            sync->sample_rounds = 1;
        }
        sync->sample_countdown = sync->sample_rounds;
        ESP_LOGI(TAG, "[%s] Timestamp TX synchronized at seq %u, ts %" PRIu32, sync->name, stream->seq,
                 sync->timestamp);
    }
    xSemaphoreGive(sync->lock);
}
