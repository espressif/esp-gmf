/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <limits.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

#include "bt_audio_classic_stream.h"
#include "bt_audio_event_notify.h"

#define CLASSIC_STREAM_QUEUE_SIZE  (20)

static const char *TAG = "BT_AUD_CLASSIC_STREAM";

static void bt_audio_classic_stream_free_data(bt_audio_classic_stream_t *stream, void *data_owner);

static void bt_audio_classic_stream_finalize(bt_audio_classic_stream_t *stream)
{
    esp_bt_audio_stream_packet_t msg = {0};
    if (stream->base.data_q) {
        while (xQueueReceive(stream->base.data_q, &msg, 0) == pdTRUE) {
            bt_audio_classic_stream_free_data(stream, msg.data_owner);
        }
        vQueueDelete(stream->base.data_q);
        stream->base.data_q = NULL;
    }
    free(stream->base.codec_info.codec_cfg);
    stream->base.codec_info.codec_cfg = NULL;
    free(stream);
}

static void bt_audio_classic_stream_free_data(bt_audio_classic_stream_t *stream, void *data_owner)
{
    if (!stream || !data_owner) {
        return;
    }
    if (stream->data_ops && stream->data_ops->audio_buff_free) {
        stream->data_ops->audio_buff_free(data_owner);
    }
}

static esp_err_t bt_audio_classic_stream_retain(esp_bt_audio_stream_handle_t handle)
{
    bt_audio_classic_stream_t *stream = (bt_audio_classic_stream_t *)handle;
    unsigned int refs = atomic_load_explicit(&stream->refs, memory_order_relaxed);
    while (refs != 0) {
        if (refs == UINT_MAX) {
            ESP_LOGE(TAG, "Retain failed: reference count overflow");
            return ESP_ERR_INVALID_STATE;
        }
        if (atomic_compare_exchange_weak_explicit(&stream->refs, &refs, refs + 1,
                                                  memory_order_acquire, memory_order_relaxed)) {
            return ESP_OK;
        }
    }
    ESP_LOGW(TAG, "Retain failed: stream has no live references");
    return ESP_ERR_INVALID_STATE;
}

static esp_err_t bt_audio_classic_stream_release(esp_bt_audio_stream_handle_t handle)
{
    bt_audio_classic_stream_t *stream = (bt_audio_classic_stream_t *)handle;
    unsigned int refs = atomic_load_explicit(&stream->refs, memory_order_relaxed);
    while (refs != 0) {
        if (atomic_compare_exchange_weak_explicit(&stream->refs, &refs, refs - 1,
                                                  memory_order_acq_rel, memory_order_relaxed)) {
            if (refs == 1) {
                atomic_thread_fence(memory_order_acquire);
                bt_audio_classic_stream_finalize(stream);
            }
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "Release failed: stream has no owned references");
    return ESP_ERR_INVALID_STATE;
}

static esp_err_t bt_audio_classic_stream_acquire_read(esp_bt_audio_stream_handle_t handle, esp_bt_audio_stream_packet_t *packet, uint32_t wait_ms)
{
    bt_audio_classic_stream_t *stream = (bt_audio_classic_stream_t *)handle;
    if (!stream || !packet || stream->base.direction != ESP_BT_AUDIO_STREAM_DIR_SINK) {
        ESP_LOGE(TAG, "Invalid stream handle or direction");
        return ESP_ERR_INVALID_ARG;
    }
    if (!stream->base.data_q) {
        ESP_LOGE(TAG, "Stream data queue not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (xQueueReceive(stream->base.data_q, packet, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        ESP_LOGD(TAG, "Failed to receive audio data from queue");
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static esp_err_t bt_audio_classic_stream_release_read(esp_bt_audio_stream_handle_t handle, esp_bt_audio_stream_packet_t *packet)
{
    bt_audio_classic_stream_t *stream = (bt_audio_classic_stream_t *)handle;
    if (!stream || !packet || stream->base.direction != ESP_BT_AUDIO_STREAM_DIR_SINK) {
        ESP_LOGE(TAG, "Invalid stream handle or direction");
        return ESP_ERR_INVALID_ARG;
    }

    if (packet->data_owner) {
        bt_audio_classic_stream_free_data(stream, packet->data_owner);
        packet->data_owner = NULL;
    }
    return ESP_OK;
}

static esp_err_t bt_audio_classic_stream_acquire_write(esp_bt_audio_stream_handle_t handle, esp_bt_audio_stream_packet_t *packet, uint32_t wanted_size)
{
    bt_audio_classic_stream_t *stream = (bt_audio_classic_stream_t *)handle;
    if (!stream || !packet || wanted_size == 0) {
        ESP_LOGE(TAG, "Invalid args: stream=%p, packet=%p, wanted_size=%d", stream, packet, wanted_size);
        return ESP_ERR_INVALID_ARG;
    }
    if (atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        ESP_LOGW(TAG, "Acquire write failed: stream is closing");
        return ESP_ERR_INVALID_STATE;
    }

    if (!stream->conn_handle || stream->base.direction != ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
        ESP_LOGE(TAG, "Invalid state: conn_handle=%p, direction=%d", stream->conn_handle, stream->base.direction);
        return ESP_ERR_INVALID_STATE;
    }

    if (!stream->data_ops || !stream->data_ops->audio_buff_alloc || !stream->data_ops->audio_buff_get_data) {
        ESP_LOGE(TAG, "Invalid stream data operations for profile: %d", stream->base.profile);
        return ESP_ERR_INVALID_STATE;
    }
    void *audio_buf = stream->data_ops->audio_buff_alloc(wanted_size);
    if (!audio_buf) {
        ESP_LOGE(TAG, "Failed to allocate %d-byte buffer for profile: %d", wanted_size, stream->base.profile);
        return ESP_ERR_NO_MEM;
    }
    packet->data = stream->data_ops->audio_buff_get_data(audio_buf);
    packet->size = wanted_size;
    packet->data_owner = audio_buf;
    return ESP_OK;
}

static esp_err_t bt_audio_classic_stream_release_write(esp_bt_audio_stream_handle_t handle, esp_bt_audio_stream_packet_t *packet, uint32_t wait_ms)
{
    esp_err_t ret = ESP_OK;
    bt_audio_classic_stream_t *stream = (bt_audio_classic_stream_t *)handle;
    if (!stream || !packet || !packet->data_owner) {
        ESP_LOGE(TAG, "Invalid release write arguments");
        ret = ESP_ERR_INVALID_ARG;
        goto exit;
    }

    if (atomic_load_explicit(&stream->closing, memory_order_acquire) || packet->size == 0) {
        bt_audio_classic_stream_free_data(stream, packet->data_owner);
        packet->data_owner = NULL;
        packet->data = NULL;
        return ESP_OK;
    }

    if (!stream->conn_handle || stream->base.direction != ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
        ESP_LOGE(TAG, "Invalid state: conn_handle=%p, direction=%d", stream->conn_handle, stream->base.direction);
        ret = ESP_ERR_INVALID_STATE;
        goto exit;
    }

    if (!stream->data_ops || !stream->data_ops->audio_buff_set_data_len || !stream->data_ops->audio_data_send) {
        ESP_LOGE(TAG, "Invalid stream data operations for profile: %d", stream->base.profile);
        ret = ESP_ERR_INVALID_STATE;
        goto exit;
    }
    stream->data_ops->audio_buff_set_data_len(packet->data_owner, packet->size);
    ret = stream->data_ops->audio_data_send(stream->conn_handle, packet->data_owner);

exit:
    if (stream && packet && packet->data_owner && ret != ESP_OK) {
        bt_audio_classic_stream_free_data(stream, packet->data_owner);
        packet->data_owner = NULL;
        packet->data = NULL;
    }
    return ret;
}

esp_err_t bt_audio_classic_stream_create(bt_audio_classic_stream_t **out_stream)
{
    if (!out_stream) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_stream = NULL;

    bt_audio_classic_stream_t *stream = heap_caps_calloc_prefer(1, sizeof(bt_audio_classic_stream_t), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    if (!stream) {
        ESP_LOGE(TAG, "Stream calloc failed");
        return ESP_ERR_NO_MEM;
    }
    stream->base.profile = ESP_BT_AUDIO_STREAM_PROFILE_UNKNOWN;
    stream->base.data_q = xQueueCreate(CLASSIC_STREAM_QUEUE_SIZE, sizeof(esp_bt_audio_stream_packet_t));
    if (!stream->base.data_q) {
        ESP_LOGE(TAG, "Stream queue create failed");
        free(stream);
        return ESP_ERR_NO_MEM;
    }
    stream->base.ops.acquire_read = bt_audio_classic_stream_acquire_read;
    stream->base.ops.release_read = bt_audio_classic_stream_release_read;
    stream->base.ops.acquire_write = bt_audio_classic_stream_acquire_write;
    stream->base.ops.release_write = bt_audio_classic_stream_release_write;
    stream->base.ops.retain = bt_audio_classic_stream_retain;
    stream->base.ops.release = bt_audio_classic_stream_release;
    atomic_init(&stream->refs, 1);
    atomic_init(&stream->closing, false);
    ESP_LOGI(TAG, "stream new %p", stream);
    *out_stream = stream;
    return ESP_OK;
}

void bt_audio_classic_stream_destroy(bt_audio_classic_stream_t *stream)
{
    if (!stream) {
        return;
    }
    if (!atomic_exchange_explicit(&stream->closing, true, memory_order_acq_rel)) {
        ESP_LOGI(TAG, "Close stream %p", stream);
        esp_bt_audio_stream_release(stream);
    }
}

static void bt_audio_classic_stream_wake_sink(bt_audio_classic_stream_t *stream)
{
    if (!stream || stream->base.direction != ESP_BT_AUDIO_STREAM_DIR_SINK || !stream->base.data_q) {
        return;
    }

    esp_bt_audio_stream_packet_t msg = {0};
    if (uxQueueSpacesAvailable(stream->base.data_q) == 0 &&
        xQueueReceive(stream->base.data_q, &msg, 0) == pdTRUE) {
        bt_audio_classic_stream_free_data(stream, msg.data_owner);
    }
    memset(&msg, 0, sizeof(msg));
    msg.is_done = true;
    if (xQueueSend(stream->base.data_q, &msg, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Sink wake failed: terminal packet was not queued");
    }
}

void bt_audio_classic_stream_notify_release(bt_audio_classic_stream_t *stream)
{
    if (!stream) {
        return;
    }

    if (atomic_exchange_explicit(&stream->closing, true, memory_order_acq_rel)) {
        return;
    }
    bt_audio_classic_stream_wake_sink(stream);

    esp_bt_audio_event_stream_st_t event_data = {
        .stream_handle = stream,
    };
    event_data.state = ESP_BT_AUDIO_STREAM_STATE_STOPPED;
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);
    event_data.state = ESP_BT_AUDIO_STREAM_STATE_RELEASED;
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event_data);

    esp_bt_audio_stream_release(stream);
}
