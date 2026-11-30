/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"

#include "esp_gmf_err.h"
#include "esp_gmf_oal_mem.h"
#include "esp_gmf_io_bt.h"

#include "esp_bt_audio_stream.h"

/**
 * @brief  Bluetooth GMF I/O instance state
 */
typedef struct {
    esp_gmf_io_t                  base;           /*!< GMF Bluetooth I/O base */
    SemaphoreHandle_t             lock;           /*!< Binding and packet state mutex */
    esp_bt_audio_stream_handle_t  binding;        /*!< Retained stream binding */
    esp_bt_audio_stream_handle_t  packet_stream;  /*!< Retained stream that supplied packet */
    esp_bt_audio_stream_packet_t  packet;         /*!< Active stream packet or discard scratch */
    bool                          discard;        /*!< Discard writes instead of sending to stream */
    bool                          closing;        /*!< True while the I/O is closed or deleting */
} bt_io_stream_t;

static const char *TAG = "ESP_GMF_IO_BT";

static bool _bt_owns_packet_data(const bt_io_stream_t *bt_io)
{
    return bt_io->packet.data != NULL && bt_io->packet.data_owner == (void *)bt_io;
}

static esp_bt_audio_stream_handle_t _bt_retain_binding(bt_io_stream_t *bt_io)
{
    esp_bt_audio_stream_handle_t stream = NULL;
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    if (!bt_io->closing && bt_io->binding &&
        esp_bt_audio_stream_retain(bt_io->binding) == ESP_OK) {
        stream = bt_io->binding;
    }
    xSemaphoreGive(bt_io->lock);
    return stream;
}

static void _bt_release_active_packet(bt_io_stream_t *bt_io, bool abandon_write)
{
    esp_bt_audio_stream_handle_t stream = NULL;
    esp_bt_audio_stream_packet_t packet = {0};

    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    stream = bt_io->packet_stream;
    packet = bt_io->packet;
    bt_io->packet_stream = NULL;
    memset(&bt_io->packet, 0, sizeof(bt_io->packet));
    xSemaphoreGive(bt_io->lock);

    if (stream) {
        if (bt_io->base.dir == ESP_GMF_IO_DIR_READER) {
            esp_bt_audio_stream_release_read(stream, &packet);
        } else {
            if (abandon_write) {
                packet.size = 0;
            }
            esp_bt_audio_stream_release_write(stream, &packet, 0);
        }
        esp_bt_audio_stream_release(stream);
    } else if (packet.data && packet.data_owner == (void *)bt_io) {
        esp_gmf_oal_free(packet.data);
    }
}

static void _bt_clear_payload(esp_gmf_payload_t *pload)
{
    pload->buf = NULL;
    pload->buf_length = 0;
    pload->valid_size = 0;
}

static esp_gmf_err_io_t _bt_acquire_discard_packet(bt_io_stream_t *bt_io,
                                                   esp_gmf_payload_t *pload,
                                                   uint32_t wanted_size)
{
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    if (bt_io->closing) {
        _bt_clear_payload(pload);
        xSemaphoreGive(bt_io->lock);
        return ESP_GMF_IO_OK;
    }
    uint32_t n = wanted_size ? wanted_size : 1;
    if (n > bt_io->packet.size || bt_io->packet.data == NULL) {
        uint8_t *p = (uint8_t *)esp_gmf_oal_realloc(bt_io->packet.data, n);
        if (p == NULL) {
            ESP_LOGE(TAG, "Error acquire discard write, realloc %lu failed", (unsigned long)n);
            _bt_clear_payload(pload);
            xSemaphoreGive(bt_io->lock);
            return ESP_GMF_IO_FAIL;
        }
        bt_io->packet.data = p;
        bt_io->packet.size = n;
        bt_io->packet.data_owner = bt_io;
    }
    pload->buf = bt_io->packet.data;
    pload->buf_length = bt_io->packet.size;
    pload->valid_size = 0;
    xSemaphoreGive(bt_io->lock);
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_t _bt_writer_io(esp_gmf_io_handle_t io, const char *action,
                                   bt_io_stream_t **out)
{
    *out = NULL;
    if (io == NULL || strcmp(OBJ_GET_TAG(io), "io_bt") != 0) {
        ESP_LOGE(TAG, "%s failed: not a Bluetooth writer I/O", action);
        return ESP_GMF_ERR_INVALID_ARG;
    }

    bt_io_cfg_t *cfg = (bt_io_cfg_t *)OBJ_GET_CFG(io);
    if (cfg == NULL) {
        ESP_LOGE(TAG, "%s failed: Bluetooth I/O configuration is missing", action);
        return ESP_GMF_ERR_INVALID_STATE;
    }
    if (cfg->dir != ESP_GMF_IO_DIR_WRITER) {
        ESP_LOGE(TAG, "%s failed: not a Bluetooth writer I/O", action);
        return ESP_GMF_ERR_INVALID_ARG;
    }
    *out = (bt_io_stream_t *)io;
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _bt_new(void *cfg, esp_gmf_obj_handle_t *io)
{
    return esp_gmf_io_bt_init(cfg, io);
}

static esp_gmf_err_t _bt_delete(esp_gmf_obj_handle_t io)
{
    bt_io_stream_t *bt_io = (bt_io_stream_t *)io;
    ESP_LOGD(TAG, "Delete, %s-%p", OBJ_GET_TAG(bt_io), bt_io);
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    bt_io->closing = true;
    esp_bt_audio_stream_handle_t binding = bt_io->binding;
    bt_io->binding = NULL;
    xSemaphoreGive(bt_io->lock);
    _bt_release_active_packet(bt_io, true);
    if (binding) {
        esp_bt_audio_stream_release(binding);
    }
    esp_gmf_io_deinit(io);
    void *cfg = OBJ_GET_CFG(io);
    if (cfg) {
        esp_gmf_oal_free(cfg);
    }
    vSemaphoreDelete(bt_io->lock);
    esp_gmf_oal_free(bt_io);
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _bt_open(esp_gmf_io_handle_t io)
{
    ESP_LOGD(TAG, "Open, %s-%p", OBJ_GET_TAG(io), io);
    bt_io_stream_t *bt_io = (bt_io_stream_t *)io;
    bt_io_cfg_t *cfg = (bt_io_cfg_t *)OBJ_GET_CFG(io);
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    bool missing_reader = bt_io->binding == NULL && cfg->dir != ESP_GMF_IO_DIR_WRITER;
    if (!missing_reader) {
        bt_io->closing = false;
    }
    xSemaphoreGive(bt_io->lock);
    if (missing_reader) {
        ESP_LOGE(TAG, "Error open Bluetooth reader I/O, stream = NULL");
        return ESP_GMF_ERR_FAIL;
    }
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _bt_close(esp_gmf_io_handle_t io)
{
    bt_io_stream_t *bt_io = (bt_io_stream_t *)io;
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    bt_io->closing = true;
    xSemaphoreGive(bt_io->lock);
    _bt_release_active_packet(bt_io, true);
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_io_t _bt_acquire_read(esp_gmf_io_handle_t handle, void *payload, uint32_t wanted_size, int block_ticks)
{
    esp_gmf_payload_t *pload = (esp_gmf_payload_t *)payload;
    bt_io_stream_t *bt_io = (bt_io_stream_t *)handle;
    esp_bt_audio_stream_handle_t stream = _bt_retain_binding(bt_io);

    if (stream == NULL) {
        _bt_clear_payload(pload);
        pload->meta_flag = 0;
        pload->is_done = 1;
        return ESP_GMF_IO_OK;
    }

    esp_bt_audio_stream_packet_t packet = {0};
    esp_err_t ret = esp_bt_audio_stream_acquire_read(stream, &packet, pdTICKS_TO_MS(block_ticks));
    if (ret == ESP_OK) {
        xSemaphoreTake(bt_io->lock, portMAX_DELAY);
        bool closing = bt_io->closing;
        if (!closing) {
            bt_io->packet = packet;
            bt_io->packet_stream = stream;
        }
        xSemaphoreGive(bt_io->lock);
        if (closing) {
            esp_bt_audio_stream_release_read(stream, &packet);
            esp_bt_audio_stream_release(stream);
            _bt_clear_payload(pload);
            pload->meta_flag = 0;
            pload->is_done = 1;
            return ESP_GMF_IO_OK;
        }
        pload->buf = packet.data;
        pload->valid_size = packet.size;
        pload->buf_length = packet.size;
        pload->meta_flag = packet.bad_frame ? ESP_GMF_META_FLAG_AUD_RECOVERY_PLC : 0;
        pload->is_done = packet.is_done;
    } else {
        esp_bt_audio_stream_release(stream);
        _bt_clear_payload(pload);
        pload->meta_flag = 0;
        pload->is_done = 0;
    }
    if (ret == ESP_OK || ret == ESP_ERR_TIMEOUT) {
        // If read timeout, return OK to continue waiting for next read
        return ESP_GMF_IO_OK;
    } else {
        return ESP_GMF_IO_FAIL;
    }
}

static esp_gmf_err_io_t _bt_release_read(esp_gmf_io_handle_t handle, void *payload, int block_ticks)
{
    esp_gmf_payload_t *pload = (esp_gmf_payload_t *)payload;
    bt_io_stream_t *bt_io = (bt_io_stream_t *)handle;
    _bt_release_active_packet(bt_io, false);
    pload->buf = NULL;
    pload->buf_length = 0;
    pload->meta_flag = 0;
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t _bt_acquire_write(esp_gmf_io_handle_t handle, void *payload, uint32_t wanted_size, int block_ticks)
{
    esp_gmf_payload_t *pload = (esp_gmf_payload_t *)payload;
    bt_io_stream_t *bt_io = (bt_io_stream_t *)handle;
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    bool discard = bt_io->discard || bt_io->closing || bt_io->binding == NULL;
    xSemaphoreGive(bt_io->lock);
    if (discard) {
        return _bt_acquire_discard_packet(bt_io, pload, wanted_size);
    }
    uint8_t *discard_data = NULL;
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    if (_bt_owns_packet_data(bt_io)) {
        discard_data = bt_io->packet.data;
        memset(&bt_io->packet, 0, sizeof(bt_io->packet));
    }
    xSemaphoreGive(bt_io->lock);
    if (discard_data) {
        esp_gmf_oal_free(discard_data);
    }
    esp_bt_audio_stream_handle_t stream = _bt_retain_binding(bt_io);
    if (!stream) {
        return _bt_acquire_discard_packet(bt_io, pload, wanted_size);
    }
    esp_bt_audio_stream_packet_t packet = {0};
    esp_err_t ret = esp_bt_audio_stream_acquire_write(stream, &packet, wanted_size);
    if (ret != ESP_OK) {
        ESP_LOGD(TAG, "Stream %p refused a write (ret=%d)", stream, ret);
        esp_bt_audio_stream_release(stream);
        return _bt_acquire_discard_packet(bt_io, pload, wanted_size);
    }
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    bool closing = bt_io->closing || bt_io->discard;
    if (!closing) {
        bt_io->packet = packet;
        bt_io->packet_stream = stream;
    }
    xSemaphoreGive(bt_io->lock);
    if (closing) {
        packet.size = 0;
        esp_bt_audio_stream_release_write(stream, &packet, 0);
        esp_bt_audio_stream_release(stream);
        return _bt_acquire_discard_packet(bt_io, pload, wanted_size);
    }
    pload->buf = packet.data;
    pload->buf_length = packet.size;
    pload->valid_size = packet.size;
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t _bt_release_write(esp_gmf_io_handle_t handle, void *payload, int block_ticks)
{
    esp_gmf_payload_t *pload = (esp_gmf_payload_t *)payload;
    bt_io_stream_t *bt_io = (bt_io_stream_t *)handle;
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    esp_bt_audio_stream_handle_t stream = bt_io->packet_stream;
    bool owned = _bt_owns_packet_data(bt_io);
    bool closing = bt_io->closing;
    if (stream) {
        bt_io->packet.size = closing ? 0 : pload->valid_size;
        bt_io->packet.bad_frame = pload->meta_flag & ESP_GMF_META_FLAG_AUD_RECOVERY_PLC;
        bt_io->packet.is_done = pload->is_done;
    }
    esp_bt_audio_stream_packet_t packet = bt_io->packet;
    bt_io->packet_stream = NULL;
    memset(&bt_io->packet, 0, sizeof(bt_io->packet));
    xSemaphoreGive(bt_io->lock);

    if (owned || !stream) {
        if (owned) {
            esp_gmf_oal_free(packet.data);
        }
        pload->buf = NULL;
        pload->buf_length = 0;
        return ESP_GMF_IO_OK;
    }
    esp_err_t ret = esp_bt_audio_stream_release_write(stream, &packet,
                                                      closing ? 0 : pdTICKS_TO_MS(block_ticks));
    if (ret != ESP_OK) {
        ESP_LOGD(TAG, "Stream %p dropped a payload (ret=%d)", stream, ret);
        pload->valid_size = 0;
    }
    esp_bt_audio_stream_release(stream);
    pload->buf = NULL;
    pload->buf_length = 0;
    return ESP_GMF_IO_OK;
}

esp_gmf_err_t esp_gmf_io_bt_init(bt_io_cfg_t *config, esp_gmf_io_handle_t *io)
{
    ESP_GMF_NULL_CHECK(TAG, config, {return ESP_GMF_ERR_INVALID_ARG;});
    ESP_GMF_NULL_CHECK(TAG, io, {return ESP_GMF_ERR_INVALID_ARG;});
    *io = NULL;
    if (config->dir != ESP_GMF_IO_DIR_WRITER && config->dir != ESP_GMF_IO_DIR_READER) {
        ESP_LOGW(TAG, "Does not set read or write function");
        return ESP_GMF_ERR_NOT_SUPPORT;
    }
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    bt_io_stream_t *bt_io = esp_gmf_oal_calloc(1, sizeof(bt_io_stream_t));
    ESP_GMF_MEM_VERIFY(TAG, bt_io, return ESP_GMF_ERR_MEMORY_LACK,
                       "bt stream", sizeof(bt_io_stream_t));
    bt_io->lock = xSemaphoreCreateMutex();
    if (!bt_io->lock) {
        ESP_LOGE(TAG, "Initialize Bluetooth I/O failed: no memory for mutex");
        esp_gmf_oal_free(bt_io);
        return ESP_GMF_ERR_MEMORY_LACK;
    }
    bt_io->closing = true;
    bt_io->base.dir = config->dir;
    bt_io->base.type = ESP_GMF_IO_TYPE_BLOCK;
    esp_gmf_obj_t *obj = (esp_gmf_obj_t *)bt_io;
    obj->new_obj = _bt_new;
    obj->del_obj = _bt_delete;
    bt_io_cfg_t *cfg = esp_gmf_oal_calloc(1, sizeof(*config));
    ESP_GMF_MEM_VERIFY(TAG, cfg, {ret = ESP_GMF_ERR_MEMORY_LACK; goto _bt_init_fail;},
                       "bt stream configuration", sizeof(*config));
    memcpy(cfg, config, sizeof(*config));
    cfg->stream = NULL;
    esp_gmf_obj_set_config(obj, cfg, sizeof(*config));
    ret = esp_gmf_obj_set_tag(obj, "io_bt");
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, goto _bt_init_fail, "Failed to set obj tag");
    bt_io->base.close = _bt_close;
    bt_io->base.open = _bt_open;
    bt_io->base.seek = NULL;
    bt_io->base.reset = NULL;
    if (config->dir == ESP_GMF_IO_DIR_WRITER) {
        bt_io->base.acquire_write = _bt_acquire_write;
        bt_io->base.release_write = _bt_release_write;
    } else if (config->dir == ESP_GMF_IO_DIR_READER) {
        bt_io->base.acquire_read = _bt_acquire_read;
        bt_io->base.release_read = _bt_release_read;
    }
    ret = esp_gmf_io_init(obj, NULL);
    if (ret != ESP_GMF_ERR_OK) {
        goto _bt_parent_fail;
    }
    if (config->stream) {
        ret = esp_gmf_io_bt_set_stream(obj, config->stream);
        if (ret != ESP_GMF_ERR_OK) {
            ESP_LOGE(TAG, "Initialize Bluetooth I/O failed: stream binding failed");
            goto _bt_parent_fail;
        }
    }
    *io = obj;
    ESP_LOGD(TAG, "Initialization, %s-%p", OBJ_GET_TAG(obj), bt_io);

    return ESP_GMF_ERR_OK;
_bt_parent_fail:
    esp_gmf_obj_delete(obj);
    return ret;
_bt_init_fail:
    if (cfg) {
        esp_gmf_oal_free(cfg);
    }
    vSemaphoreDelete(bt_io->lock);
    esp_gmf_oal_free(bt_io);
    return ret;
}

esp_gmf_err_t esp_gmf_io_bt_set_stream(esp_gmf_io_handle_t io, esp_bt_audio_stream_handle_t stream)
{
    ESP_GMF_NULL_CHECK(TAG, io, {return ESP_GMF_ERR_INVALID_ARG;});
    bt_io_cfg_t *cfg = (bt_io_cfg_t *)OBJ_GET_CFG(io);
    ESP_GMF_NULL_CHECK(TAG, cfg, {return ESP_GMF_ERR_INVALID_STATE;});

    esp_bt_audio_stream_handle_t new_stream = NULL;
    if (stream) {
        if (esp_bt_audio_stream_retain(stream) != ESP_OK) {
            ESP_LOGE(TAG, "Set Bluetooth I/O stream failed: retain failed");
            return ESP_GMF_ERR_INVALID_STATE;
        }
        esp_bt_audio_stream_dir_t dir = ESP_BT_AUDIO_STREAM_DIR_UNKNOWN;
        if (esp_bt_audio_stream_get_dir(stream, &dir) != ESP_OK) {
            ESP_LOGE(TAG, "Set Bluetooth I/O stream failed: get direction failed");
            esp_bt_audio_stream_release(stream);
            return ESP_GMF_ERR_FAIL;
        }
        if (!((dir == ESP_BT_AUDIO_STREAM_DIR_SINK && cfg->dir == ESP_GMF_IO_DIR_READER) ||
              (dir == ESP_BT_AUDIO_STREAM_DIR_SOURCE && cfg->dir == ESP_GMF_IO_DIR_WRITER))) {
            ESP_LOGE(TAG, "Set Bluetooth I/O stream failed: incompatible direction %d", dir);
            esp_bt_audio_stream_release(stream);
            return ESP_GMF_ERR_FAIL;
        }
        new_stream = stream;
    }

    bt_io_stream_t *bt_io = (bt_io_stream_t *)io;
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    esp_bt_audio_stream_handle_t old_stream = bt_io->binding;
    bt_io->binding = new_stream;
    cfg->stream = new_stream;
    xSemaphoreGive(bt_io->lock);
    if (old_stream) {
        esp_bt_audio_stream_release(old_stream);
    }
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t esp_gmf_io_bt_set_discard(esp_gmf_io_handle_t io, bool enable)
{
    bt_io_stream_t *bt_io = NULL;
    esp_gmf_err_t ret = _bt_writer_io(io, "Set discard", &bt_io);
    if (ret != ESP_GMF_ERR_OK) {
        return ret;
    }
    xSemaphoreTake(bt_io->lock, portMAX_DELAY);
    if (!enable && bt_io->binding == NULL) {
        xSemaphoreGive(bt_io->lock);
        ESP_LOGE(TAG, "Set discard failed: no bound stream");
        return ESP_GMF_ERR_INVALID_STATE;
    }

    bt_io->discard = enable;
    xSemaphoreGive(bt_io->lock);
    return ESP_GMF_ERR_OK;
}
