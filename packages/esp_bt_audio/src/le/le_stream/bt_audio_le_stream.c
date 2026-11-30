/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#if CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR
#include "driver/gpio.h"
#include "esp_bit_defs.h"
#endif  /* CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR */
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lc3_dec.h"
#include "esp_lc3_enc.h"
#include "esp_log.h"

#include "esp_ble_audio_codec_api.h"
#include "esp_ble_audio_defs.h"
#include "esp_ble_audio_bap_api.h"
#include "esp_ble_iso_common_api.h"

#include "bt_audio_event_notify.h"
#include "bt_audio_le_stream.h"
#include "bt_audio_le_tx_sync.h"

#define BT_AUDIO_LE_STREAM_QUEUE_SIZE  20
#define BT_AUDIO_LE_STREAM_TX_POLL_MS  10

static const char *TAG = "BT_AUD_LE_STREAM";

extern uint16_t r_ble_ll_iso_free_buf_num_get(uint16_t conn_handle);

static void bt_audio_le_stream_finalize(bt_audio_le_stream_t *stream)
{
    bt_audio_le_stream_flush_queue(stream);
    if (stream->base.data_q) {
        vQueueDelete(stream->base.data_q);
        stream->base.data_q = NULL;
    }
    heap_caps_free(stream->base.codec_info.codec_cfg);
    stream->base.codec_info.codec_cfg = NULL;
    heap_caps_free(stream);
}

static esp_err_t bt_audio_le_stream_retain(esp_bt_audio_stream_handle_t handle)
{
    bt_audio_le_stream_t *stream = (bt_audio_le_stream_t *)handle;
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

static esp_err_t bt_audio_le_stream_release(esp_bt_audio_stream_handle_t handle)
{
    bt_audio_le_stream_t *stream = (bt_audio_le_stream_t *)handle;
    unsigned int refs = atomic_load_explicit(&stream->refs, memory_order_relaxed);
    while (refs != 0) {
        if (atomic_compare_exchange_weak_explicit(&stream->refs, &refs, refs - 1,
                                                  memory_order_acq_rel, memory_order_relaxed)) {
            if (refs == 1) {
                atomic_thread_fence(memory_order_acquire);
                bt_audio_le_stream_finalize(stream);
            }
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "Release failed: stream has no owned references");
    return ESP_ERR_INVALID_STATE;
}

#if CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR
static bool monitor_io_initialized = false;
static bool monitor_io_level = false;
static esp_err_t bt_audio_le_stream_monitor_io_init(void)
{
    if (monitor_io_initialized) {
        return ESP_OK;
    }

    gpio_config_t io_conf = {
        .pin_bit_mask = BIT64(CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t ret = gpio_config(&io_conf);
    if (ret == ESP_OK) {
        ret = gpio_set_level(CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR_GPIO, monitor_io_level);
        monitor_io_initialized = true;
    }
    return ret;
}

static inline void bt_audio_le_stream_monitor_io_toggle(void)
{
    if (!monitor_io_initialized) {
        return;
    }

    monitor_io_level = !monitor_io_level;
    gpio_set_level(CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR_GPIO, monitor_io_level);
}

static inline void bt_audio_le_stream_monitor_io_low(void)
{
    if (!monitor_io_initialized) {
        return;
    }

    monitor_io_level = false;
    gpio_set_level(CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR_GPIO, monitor_io_level);
}
#endif  /* CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR */

void bt_audio_le_stream_release_packet(esp_bt_audio_stream_packet_t *packet)
{
    if (packet->data_owner) {
        heap_caps_free(packet->data_owner);
        packet->data_owner = NULL;
    }
    packet->data = NULL;
    packet->size = 0;
    packet->bad_frame = false;
    packet->is_done = false;
}

static void bt_audio_le_stream_tx_stop(bt_audio_le_stream_t *stream)
{
    if (!stream) {
        return;
    }
    bt_audio_le_stream_flush_queue(stream);
}

static inline bool bt_audio_le_stream_send_packet(QueueHandle_t queue, esp_bt_audio_stream_packet_t *packet)
{
    esp_bt_audio_stream_packet_t old_packet = {0};
    if (uxQueueSpacesAvailable(queue) == 0 && xQueueReceive(queue, &old_packet, 0) == pdTRUE) {
        bt_audio_le_stream_release_packet(&old_packet);
    }
    if (xQueueSend(queue, packet, 0) != pdTRUE) {
        bt_audio_le_stream_release_packet(packet);
        return false;
    }
    return true;
}

void bt_audio_le_stream_flush_queue(bt_audio_le_stream_t *stream)
{
    if (!stream || !stream->base.data_q) {
        return;
    }

    esp_bt_audio_stream_packet_t packet = {0};
    while (xQueueReceive(stream->base.data_q, &packet, 0) == pdTRUE) {
        bt_audio_le_stream_release_packet(&packet);
    }
}

#if CONFIG_SOC_MODEM_SUPPORT_ETM
static void bt_audio_le_stream_tx_sync_trigger(bt_audio_le_stream_t *stream, uint32_t time_stamp, uint32_t pd)
{
    extern int r_ble_ll_iso_i2s_start_tx(uint32_t time);
    extern int r_ble_ll_iso_i2s_tx_sync(uint32_t time);
    extern uint32_t r_ble_ll_iso_i2s_last_tx_sync_get(void);
    static uint32_t last_tx_sync = 0;
    int rc = 0;

    if (pd == 0) {
        return;
    }

    if (stream->first_packet) {
        ESP_LOGD(TAG, "TX sync trigger: time_stamp %" PRIu32 ", pd %" PRIu32, time_stamp, pd);
        uint32_t tx_start = time_stamp + pd;
        rc = r_ble_ll_iso_i2s_start_tx(tx_start);
        if (rc != 0) {
            ESP_LOGE(TAG, "Failed to start TX sync: %d, time_stamp %" PRIu32 ", pd %" PRIu32, rc, time_stamp, pd);
        } else {
            stream->first_packet = false;
        }
    } else {
        if (r_ble_ll_iso_i2s_last_tx_sync_get() != last_tx_sync) {
            ESP_LOGD(TAG, "TX sync not synced: last_tx_sync %" PRIu32 ", time_stamp %" PRIu32, last_tx_sync, time_stamp);
            return;
        }
        rc = r_ble_ll_iso_i2s_tx_sync(time_stamp);
        if (rc == 0) {
            last_tx_sync = time_stamp;
        } else {
            ESP_LOGD(TAG, "Failed to sync TX sync: %d, time_stamp %" PRIu32 ", pd %" PRIu32, rc, time_stamp, pd);
        }
    }
}
#endif  /* CONFIG_SOC_MODEM_SUPPORT_ETM */

static esp_err_t bt_audio_le_stream_acquire_read(esp_bt_audio_stream_handle_t handle,
                                                 esp_bt_audio_stream_packet_t *packet,
                                                 uint32_t wait_ms)
{
    bt_audio_le_stream_t *stream = (bt_audio_le_stream_t *)handle;
    ESP_RETURN_ON_FALSE(stream && packet, ESP_ERR_INVALID_ARG, TAG, "Invalid read args");
    ESP_RETURN_ON_FALSE(stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid read direction");
    ESP_RETURN_ON_FALSE(stream->base.data_q, ESP_ERR_INVALID_STATE, TAG, "Stream queue not initialized");

    if (xQueueReceive(stream->base.data_q, packet, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        /* Timeout is an expected polling result on this hot path; keep it quiet. */
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
}

static esp_err_t bt_audio_le_stream_release_read(esp_bt_audio_stream_handle_t handle,
                                                 esp_bt_audio_stream_packet_t *packet)
{
    bt_audio_le_stream_t *stream = (bt_audio_le_stream_t *)handle;
    ESP_RETURN_ON_FALSE(stream && packet, ESP_ERR_INVALID_ARG, TAG, "Invalid release read args");
    ESP_RETURN_ON_FALSE(stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid read direction");

    bt_audio_le_stream_release_packet(packet);
    return ESP_OK;
}

static esp_err_t bt_audio_le_stream_acquire_write(esp_bt_audio_stream_handle_t handle,
                                                  esp_bt_audio_stream_packet_t *packet,
                                                  uint32_t wanted_size)
{
    bt_audio_le_stream_t *stream = (bt_audio_le_stream_t *)handle;
    ESP_RETURN_ON_FALSE(stream && packet && wanted_size, ESP_ERR_INVALID_ARG, TAG, "Invalid write args");
    ESP_RETURN_ON_FALSE(stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid write direction");
    ESP_RETURN_ON_FALSE(!atomic_load_explicit(&stream->closing, memory_order_acquire),
                        ESP_ERR_INVALID_STATE, TAG, "Acquire write failed: stream is closing");

    uint8_t *buffer = heap_caps_malloc_prefer(wanted_size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(buffer, ESP_ERR_NO_MEM, TAG, "No memory for write packet");

    packet->data = buffer;
    packet->size = wanted_size;
    packet->bad_frame = false;
    packet->is_done = false;
    packet->data_owner = buffer;
    return ESP_OK;
}

static esp_err_t bt_audio_le_stream_release_write(esp_bt_audio_stream_handle_t handle,
                                                  esp_bt_audio_stream_packet_t *packet,
                                                  uint32_t wait_ms)
{
    bt_audio_le_stream_t *stream = (bt_audio_le_stream_t *)handle;
    ESP_RETURN_ON_FALSE(stream && packet && packet->data, ESP_ERR_INVALID_ARG, TAG, "Invalid release write args");
    ESP_RETURN_ON_FALSE(stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid write direction");
    if (atomic_load_explicit(&stream->closing, memory_order_acquire) || !stream->started) {
        bt_audio_le_stream_release_packet(packet);
        ESP_LOGW(TAG, "Release write: stream is not started");
        return ESP_OK;
    }
    if (packet->size > UINT16_MAX) {
        bt_audio_le_stream_release_packet(packet);
        ESP_LOGW(TAG, "Release write: packet is too large");
        return ESP_ERR_INVALID_SIZE;
    }
    if (packet->size == 0) {
        /* Nothing to transmit, e.g. the trailing end-of-stream payload. */
        bt_audio_le_stream_release_packet(packet);
        return ESP_OK;
    }

    const TickType_t start_tick = xTaskGetTickCount();
    const uint32_t poll_us = BT_AUDIO_LE_STREAM_TX_POLL_MS * 1000U;
    uint32_t sdu_us = stream->bap_stream.qos ? stream->bap_stream.qos->interval : 0;
    uint32_t iso_us = stream->iso_interval ? stream->iso_interval : sdu_us;
    uint32_t hold_us = 0;
    if (stream->tx_congested) {
        hold_us = sdu_us;
    } else if (iso_us) {
        hold_us = iso_us + poll_us;
    }
    TickType_t hold_ticks = (wait_ms == 0) ? 0 : pdMS_TO_TICKS(wait_ms);
    if (hold_us) {
        TickType_t cap_ticks = pdMS_TO_TICKS(hold_us / 1000);
        if (cap_ticks == 0) {
            cap_ticks = 1;
        }
        if (cap_ticks < hold_ticks) {
            hold_ticks = cap_ticks;
        }
    }
    esp_err_t ret = ESP_FAIL;
    bt_audio_le_tx_sync_tx_t tx = {0};
    ret = bt_audio_le_tx_sync_prepare(stream, &tx);
    if (ret != ESP_OK || !tx.send) {
        bt_audio_le_stream_release_packet(packet);
        return ret;
    }

    while (true) {
        if (atomic_load_explicit(&stream->closing, memory_order_acquire) ||
            !stream->started || !stream->bap_stream.iso || !stream->bap_stream.iso->iso) {
            bt_audio_le_stream_release_packet(packet);
            ESP_LOGW(TAG, "Release write: stream stopped or ISO channel unavailable");
            return ESP_OK;
        }

        uint16_t iso_handle = stream->bap_stream.iso->iso->handle;
        if (r_ble_ll_iso_free_buf_num_get(iso_handle) > 0) {
            if (tx.use_ts) {
                ret = esp_ble_audio_bap_stream_send_ts(&stream->bap_stream,
                                                       packet->data, (uint16_t)packet->size,
                                                       tx.seq_num, tx.timestamp);
            } else {
                ret = esp_ble_audio_bap_stream_send(&stream->bap_stream,
                                                    packet->data, (uint16_t)packet->size,
                                                    tx.seq_num);
            }
            if (ret == ESP_OK) {
                stream->tx_congested = false;
                bt_audio_le_tx_sync_complete(stream, &tx, true);
                bt_audio_le_stream_release_packet(packet);
                return ESP_OK;
            }
        }

        if (wait_ms == 0) {
            break;
        }
        TickType_t elapsed = xTaskGetTickCount() - start_tick;
        if (elapsed >= hold_ticks) {
            break;
        }
        TickType_t remaining = hold_ticks - elapsed;
        TickType_t delay = pdMS_TO_TICKS(BT_AUDIO_LE_STREAM_TX_POLL_MS);
        if (delay > remaining) {
            delay = remaining;
        }
        if (delay == 0) {
            break;
        }
        vTaskDelay(delay);
    }

    if (!stream->tx_congested) {
        stream->tx_congested = true;
        ESP_LOGW(TAG, "Release write: timed out sending ISO packet within the %" PRIu32 " ms hold: %s",
                 pdTICKS_TO_MS(hold_ticks), esp_err_to_name(ret));
    } else {
        ESP_LOGD(TAG, "Release write: timed out sending ISO packet: %s", esp_err_to_name(ret));
    }
    bt_audio_le_stream_release_packet(packet);
    return ESP_ERR_TIMEOUT;
}

static void bt_audio_le_stream_fill_codec_info(bt_audio_le_stream_t *stream,
                                               const esp_ble_audio_bap_stream_t *bap_stream)
{
    esp_ble_audio_codec_cfg_freq_t freq_type = 0;
    esp_ble_audio_codec_cfg_frame_dur_t frame_dur_type = 0;
    uint32_t freq = 0;
    uint32_t frame_dur = 0;
    uint8_t blocks = 1;
    uint16_t octets = 0;
    esp_ble_audio_context_t context = ESP_BLE_AUDIO_CONTEXT_TYPE_MEDIA;
    esp_ble_audio_location_t locations = 0;

    if (esp_ble_audio_codec_cfg_get_freq(bap_stream->codec_cfg, &freq_type) == ESP_OK) {
        esp_ble_audio_codec_cfg_freq_to_freq_hz(freq_type, &freq);
    }
    if (esp_ble_audio_codec_cfg_get_frame_dur(bap_stream->codec_cfg, &frame_dur_type) == ESP_OK) {
        esp_ble_audio_codec_cfg_frame_dur_to_frame_dur_us(frame_dur_type, &frame_dur);
    }
    esp_ble_audio_codec_cfg_get_frame_blocks_per_sdu(bap_stream->codec_cfg, &blocks, true);
    esp_ble_audio_codec_cfg_get_octets_per_frame(bap_stream->codec_cfg, &octets);
    esp_ble_audio_codec_cfg_meta_get_stream_context(bap_stream->codec_cfg, &context);
    esp_ble_audio_codec_cfg_get_chan_allocation(bap_stream->codec_cfg, &locations, true);

    stream->base.context = (context == ESP_BLE_AUDIO_CONTEXT_TYPE_CONVERSATIONAL) ? ESP_BT_AUDIO_STREAM_CONTEXT_CONVERSATIONAL : ESP_BT_AUDIO_STREAM_CONTEXT_MEDIA;
    stream->base.codec_info.codec_type = ESP_BT_AUDIO_STREAM_CODEC_LC3;
    stream->base.codec_info.sample_rate = freq > 0 ? freq : 0;
    stream->base.codec_info.channels =
        locations ? locations : ESP_BT_AUDIO_AUDIO_LOC_FRONT_LEFT;
    stream->base.codec_info.bits = 16;
    stream->base.codec_info.frame_size = (octets > 0 && blocks > 0) ? (uint32_t)(octets * blocks) : 0;

    size_t want = 0;
    if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK) {
        want = sizeof(esp_lc3_dec_cfg_t);
    } else if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
        want = sizeof(esp_lc3_enc_config_t);
    }
    if (want == 0) {
        return;
    }
    if (stream->base.codec_info.codec_cfg == NULL || stream->base.codec_info.cfg_size != want) {
        heap_caps_free(stream->base.codec_info.codec_cfg);
        stream->base.codec_info.codec_cfg = heap_caps_calloc_prefer(1, want, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
        if (!stream->base.codec_info.codec_cfg) {
            stream->base.codec_info.cfg_size = 0;
            ESP_LOGW(TAG, "No memory for LC3 codec config");
            return;
        }
        stream->base.codec_info.cfg_size = want;
    }
    memset(stream->base.codec_info.codec_cfg, 0, want);

    if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK) {
        esp_lc3_dec_cfg_t *dec_cfg = stream->base.codec_info.codec_cfg;
        dec_cfg->nbyte = stream->base.codec_info.frame_size;
        dec_cfg->sample_rate = stream->base.codec_info.sample_rate;
        dec_cfg->channel =
            __builtin_popcount((unsigned int)stream->base.codec_info.channels);
        dec_cfg->bits_per_sample = 16;
        dec_cfg->frame_dms = (uint8_t)(frame_dur / 100);
        dec_cfg->len_prefixed = false;
        dec_cfg->is_cbr = true;
        dec_cfg->enable_plc = true;
    } else if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
        esp_lc3_enc_config_t *enc_cfg = stream->base.codec_info.codec_cfg;
        enc_cfg->nbyte = stream->base.codec_info.frame_size;
        enc_cfg->sample_rate = stream->base.codec_info.sample_rate;
        enc_cfg->channel =
            __builtin_popcount((unsigned int)stream->base.codec_info.channels);
        enc_cfg->bits_per_sample = 16;
        enc_cfg->frame_dms = (uint8_t)(frame_dur / 100);
        enc_cfg->len_prefixed = false;
    }
}

static void bt_audio_le_stream_enabled(esp_ble_audio_bap_stream_t *bap_stream)
{
    bt_audio_le_stream_t *stream = NULL;
    if (bt_audio_le_stream_find_by_bap_stream(bap_stream, &stream) != ESP_OK) {
        return;
    }
    if (esp_bt_audio_stream_retain(stream) != ESP_OK) {
        return;
    }
    if (atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        esp_bt_audio_stream_release(stream);
        return;
    }

    bt_audio_le_stream_dispatch_allocated(stream);

#if CONFIG_BT_BAP_UNICAST
    if (!atomic_load_explicit(&stream->closing, memory_order_acquire) &&
        stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK) {
        esp_err_t err = esp_ble_audio_bap_stream_start(bap_stream);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Failed to start sink stream: %s", esp_err_to_name(err));
        }
    }
#endif  /* CONFIG_BT_BAP_UNICAST */
    esp_bt_audio_stream_release(stream);
}

static void bt_audio_le_stream_disabled(esp_ble_audio_bap_stream_t *bap_stream)
{
    bt_audio_le_stream_t *stream = NULL;
    bt_audio_le_stream_find_by_bap_stream(bap_stream, &stream);
    if (stream && !atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
            bt_audio_le_stream_tx_stop(stream);
            bt_audio_le_tx_sync_stop(stream);
            stream->started = false;
        }
        bt_audio_le_stream_dispatch_state(stream, ESP_BT_AUDIO_STREAM_STATE_STOPPED);
    }
}

static void bt_audio_le_stream_started(esp_ble_audio_bap_stream_t *bap_stream)
{
    bt_audio_le_stream_t *stream = NULL;
    bt_audio_le_stream_find_by_bap_stream(bap_stream, &stream);
    if (stream && !atomic_load_explicit(&stream->closing, memory_order_acquire)) {
#if CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR
        if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK) {
            esp_err_t ret = bt_audio_le_stream_monitor_io_init();
            if (ret != ESP_OK) {
                ESP_LOGW(TAG, "Failed to initialize sink stream monitor GPIO: %s", esp_err_to_name(ret));
            }
        }
#endif  /* CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR */
        stream->iso_interval = 0;
        stream->tx_congested = false;
        if (stream->bap_stream.iso) {
            esp_ble_iso_info_t info = {0};
            if (esp_ble_iso_chan_get_info(stream->bap_stream.iso, &info) == ESP_OK) {
                stream->iso_interval = info.iso_interval * 1250U;
                ESP_LOGI(TAG, "ISO interval: raw=%u, us=%" PRIu32, info.iso_interval, stream->iso_interval);
            } else {
                ESP_LOGW(TAG, "Failed to get ISO channel info");
            }
        }
        bt_audio_le_stream_flush_queue(stream);
        stream->first_packet = true;
        stream->seq = 1;
        if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
            stream->started = true;
            esp_err_t ret = bt_audio_le_tx_sync_start(stream);
            if (ret != ESP_OK) {
                stream->started = false;
                ESP_LOGE(TAG, "Failed to start LE source timestamp synchronization: %s", esp_err_to_name(ret));
                bt_audio_le_stream_dispatch_state(stream, ESP_BT_AUDIO_STREAM_STATE_STOPPED);
                return;
            }
        }
        bt_audio_le_stream_dispatch_state(stream, ESP_BT_AUDIO_STREAM_STATE_STARTED);
    }
}

static void bt_audio_le_stream_stopped(esp_ble_audio_bap_stream_t *bap_stream, uint8_t reason)
{
    bt_audio_le_stream_t *stream = NULL;
    bt_audio_le_stream_find_by_bap_stream(bap_stream, &stream);
    if (!stream || atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        return;
    }
#if CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR
    if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK) {
        bt_audio_le_stream_monitor_io_low();
    }
#endif  /* CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR */
    if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
        bt_audio_le_stream_tx_stop(stream);
        bt_audio_le_tx_sync_stop(stream);
        stream->started = false;
    }
    stream->iso_interval = 0;
    stream->tx_congested = false;

    if (!stream->base.data_q) {
        return;
    }

    if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK) {
        esp_bt_audio_stream_packet_t packet = {
            .is_done = true,
        };
        if (!bt_audio_le_stream_send_packet(stream->base.data_q, &packet)) {
            ESP_LOGW(TAG, "LE stream queue full");
        }
    }

    bt_audio_le_stream_dispatch_state(stream, ESP_BT_AUDIO_STREAM_STATE_STOPPED);
}

static void bt_audio_le_stream_released(esp_ble_audio_bap_stream_t *bap_stream)
{
    bt_audio_le_stream_t *stream = NULL;
    bt_audio_le_stream_find_by_bap_stream(bap_stream, &stream);
    if (!stream || esp_bt_audio_stream_retain(stream) != ESP_OK) {
        return;
    }
    if (atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        esp_bt_audio_stream_release(stream);
        return;
    }
    if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
        bt_audio_le_stream_tx_stop(stream);
        bt_audio_le_tx_sync_stop(stream);
        stream->started = false;
    }
    stream->iso_interval = 0;
    stream->tx_congested = false;
    if (stream->released_cb) {
        stream->released_cb(stream, stream->released_ctx);
    }
    if (!atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        atomic_store_explicit(&stream->release_notified, true, memory_order_release);
        bt_audio_le_stream_dispatch_state(stream, ESP_BT_AUDIO_STREAM_STATE_RELEASED);
    }
    esp_bt_audio_stream_release(stream);
}

static void bt_audio_le_stream_qos_set(esp_ble_audio_bap_stream_t *bap_stream)
{
    bt_audio_le_stream_t *stream = NULL;
    bt_audio_le_stream_find_by_bap_stream(bap_stream, &stream);
    if (stream && !atomic_load_explicit(&stream->closing, memory_order_acquire) && bap_stream->qos) {
        ESP_LOGD(TAG, "QoS set");
        stream->presentation_delay = bap_stream->qos->pd;
    }
}

static void bt_audio_le_stream_recv(esp_ble_audio_bap_stream_t *bap_stream,
                                    const esp_ble_iso_recv_info_t *info,
                                    const uint8_t *data,
                                    uint16_t len)
{
    bt_audio_le_stream_t *stream = NULL;
    bt_audio_le_stream_find_by_bap_stream(bap_stream, &stream);
    if (!stream) {
        ESP_LOGD(TAG, "Invalid LE stream");
        return;
    }
    if (atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        return;
    }

#if CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR
    if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK) {
        bt_audio_le_stream_monitor_io_toggle();
    }
#endif  /* CONFIG_ESP_BT_AUDIO_LE_STREAM_MONITOR */

#if CONFIG_SOC_MODEM_SUPPORT_ETM
    if (info) {
        bt_audio_le_stream_tx_sync_trigger(stream, info->ts, stream->presentation_delay);
    }
#endif  /* CONFIG_SOC_MODEM_SUPPORT_ETM */

    esp_bt_audio_stream_packet_t packet = {0};
    if (len != 0) {
        packet.data = heap_caps_malloc_prefer(len, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
        if (!packet.data) {
            ESP_LOGW(TAG, "No memory for received ISO packet");
            return;
        }
        memcpy(packet.data, data, len);
    }
    packet.size = len;
    packet.bad_frame = (info && !(info->flags & BT_ISO_FLAGS_VALID)) || len == 0;
    packet.is_done = false;
    packet.data_owner = packet.data;
    if (packet.bad_frame) {
        ESP_LOGD(TAG, "RX bad frame, len %u", len);
    }
    if (!bt_audio_le_stream_send_packet(stream->base.data_q, &packet)) {
        ESP_LOGW(TAG, "LE stream queue full");
    }
}

static const esp_ble_audio_bap_stream_ops_t s_bt_audio_le_stream_ops = {
    .enabled = bt_audio_le_stream_enabled,
    .qos_set = bt_audio_le_stream_qos_set,
    .disabled = bt_audio_le_stream_disabled,
    .released = bt_audio_le_stream_released,
    .started = bt_audio_le_stream_started,
    .stopped = bt_audio_le_stream_stopped,
    .recv = bt_audio_le_stream_recv,
};

#if CONFIG_BT_CAP
esp_err_t bt_audio_le_stream_register_cap_ops(bt_audio_le_stream_t *stream)
{
    ESP_RETURN_ON_FALSE(stream, ESP_ERR_INVALID_ARG, TAG, "Stream is NULL");
    ESP_RETURN_ON_ERROR(esp_ble_audio_cap_stream_ops_register(&stream->cap_stream,
                                                              (esp_ble_audio_bap_stream_ops_t *)&s_bt_audio_le_stream_ops),
                        TAG, "Failed to register CAP stream ops");
    return ESP_OK;
}
#endif  /* CONFIG_BT_CAP */

void bt_audio_le_stream_set_released_cb(bt_audio_le_stream_t *stream,
                                        bt_audio_le_stream_released_cb_t callback,
                                        void *user_ctx)
{
    if (!stream) {
        return;
    }
    stream->released_cb = callback;
    stream->released_ctx = user_ctx;
}

void bt_audio_le_stream_dispatch_state(bt_audio_le_stream_t *stream, esp_bt_audio_stream_state_t state)
{
    if (!stream) {
        return;
    }

    esp_bt_audio_event_stream_st_t event = {
        .stream_handle = stream,
        .state = state,
    };

    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG, &event);
}

void bt_audio_le_stream_dispatch_allocated(bt_audio_le_stream_t *stream)
{
    if (!stream) {
        return;
    }
    atomic_store_explicit(&stream->release_notified, false, memory_order_release);
    bt_audio_le_stream_flush_queue(stream);
    if (stream->bap_stream.codec_cfg) {
        bt_audio_le_stream_fill_codec_info(stream, &stream->bap_stream);
    }
    bt_audio_le_stream_dispatch_state(stream, ESP_BT_AUDIO_STREAM_STATE_ALLOCATED);
}

esp_err_t bt_audio_le_stream_create(bt_audio_le_stream_t **out_stream)
{
    ESP_RETURN_ON_FALSE(out_stream, ESP_ERR_INVALID_ARG, TAG, "out_stream is NULL");
    *out_stream = NULL;

    bt_audio_le_stream_t *stream = heap_caps_calloc_prefer(1, sizeof(bt_audio_le_stream_t), 2,
                                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                                           MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(stream, ESP_ERR_NO_MEM, TAG, "No memory for stream");

    stream->base.profile = ESP_BT_AUDIO_STREAM_PROFILE_UNKNOWN;
    stream->base.data_q = xQueueCreate(BT_AUDIO_LE_STREAM_QUEUE_SIZE, sizeof(esp_bt_audio_stream_packet_t));
    if (!stream->base.data_q) {
        ESP_LOGE(TAG, "Create stream failed: queue allocation failed");
        heap_caps_free(stream);
        stream = NULL;
        return ESP_ERR_NO_MEM;
    }

    stream->base.ops.acquire_read = bt_audio_le_stream_acquire_read;
    stream->base.ops.release_read = bt_audio_le_stream_release_read;
    stream->base.ops.acquire_write = bt_audio_le_stream_acquire_write;
    stream->base.ops.release_write = bt_audio_le_stream_release_write;
    stream->base.ops.retain = bt_audio_le_stream_retain;
    stream->base.ops.release = bt_audio_le_stream_release;
    atomic_init(&stream->refs, 1);
    atomic_init(&stream->closing, false);
    atomic_init(&stream->release_notified, true);
    stream->first_packet = true;
    stream->seq = 1;

    esp_err_t ret = esp_ble_audio_bap_stream_cb_register(&stream->bap_stream,
                                                         (esp_ble_audio_bap_stream_ops_t *)&s_bt_audio_le_stream_ops);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register stream callbacks");
        vQueueDelete(stream->base.data_q);
        heap_caps_free(stream);
        return ret;
    }

    *out_stream = stream;
    return ESP_OK;
}

void bt_audio_le_stream_destroy(bt_audio_le_stream_t *stream)
{
    if (!stream) {
        return;
    }
    if (atomic_exchange_explicit(&stream->closing, true, memory_order_acq_rel)) {
        return;
    }
    stream->started = false;
    bt_audio_le_tx_sync_stop(stream);
    bt_audio_le_tx_sync_detach(stream);
    stream->released_cb = NULL;
    stream->released_ctx = NULL;
    if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SOURCE) {
        bt_audio_le_stream_tx_stop(stream);
    } else if (stream->base.direction == ESP_BT_AUDIO_STREAM_DIR_SINK && stream->base.data_q) {
        esp_bt_audio_stream_packet_t packet = {
            .is_done = true,
        };
        if (!bt_audio_le_stream_send_packet(stream->base.data_q, &packet)) {
            ESP_LOGW(TAG, "Close stream: terminal packet was not queued");
        }
    }
    if (!atomic_exchange_explicit(&stream->release_notified, true, memory_order_acq_rel)) {
        bt_audio_le_stream_dispatch_state(stream, ESP_BT_AUDIO_STREAM_STATE_STOPPED);
        bt_audio_le_stream_dispatch_state(stream, ESP_BT_AUDIO_STREAM_STATE_RELEASED);
    }
    esp_bt_audio_stream_release(stream);
}

esp_err_t bt_audio_le_stream_find_by_bap_stream(esp_ble_audio_bap_stream_t *bap_stream,
                                                bt_audio_le_stream_t **out_stream)
{
    ESP_RETURN_ON_FALSE(out_stream, ESP_ERR_INVALID_ARG, TAG, "Stream output is NULL");
    *out_stream = NULL;
    ESP_RETURN_ON_FALSE(bap_stream, ESP_ERR_INVALID_ARG, TAG, "BAP stream is NULL");
    *out_stream = __containerof(bap_stream, bt_audio_le_stream_t, bap_stream);
    return ESP_OK;
}

esp_err_t esp_bt_audio_stream_get_iso_interval(esp_bt_audio_stream_handle_t handle, uint32_t *iso_interval)
{
    bt_audio_le_stream_t *stream = (bt_audio_le_stream_t *)handle;
    ESP_RETURN_ON_FALSE(stream && iso_interval, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid arguments: handle=%p, iso_interval=%p", stream, iso_interval);
    ESP_RETURN_ON_FALSE(stream->base.profile == ESP_BT_AUDIO_STREAM_PROFILE_LE_UNICAST ||
                            stream->base.profile == ESP_BT_AUDIO_STREAM_PROFILE_LE_BROADCAST,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid profile");
    ESP_RETURN_ON_FALSE(stream->base.data_q, ESP_ERR_INVALID_STATE, TAG, "Stream queue not initialized");
    *iso_interval = stream->iso_interval;
    return ESP_OK;
}
