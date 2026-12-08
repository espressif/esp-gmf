/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#include "bt_audio_le_stream.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

typedef struct bt_audio_le_tx_sync bt_audio_le_tx_sync_t;

/**
 * @brief  Parameters selected for one source-stream transmission attempt.
 */
typedef struct {
    uint32_t  timestamp;   /*!< Controller timestamp in microseconds */
    uint32_t  generation;  /*!< Synchronization generation used by this attempt */
    uint16_t  seq_num;     /*!< Per-stream SDU sequence number */
    bool      use_ts;      /*!< True when timestamped transmission is ready */
    bool      send;        /*!< True when this stream should submit the SDU */
    bool      probe;       /*!< True when TX Sync should be sampled after submission */
    bool      sample;      /*!< True when the controller grid should be re-checked after submission */
} bt_audio_le_tx_sync_tx_t;

/**
 * @brief  Create synchronization state for the source streams of one CIG or BIG.
 *
 * @param[in]   name      Name used in synchronization logs (may be NULL)
 * @param[out]  out_sync  Receives the new synchronization state; set to NULL on error
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  If out_sync is NULL
 *       - ESP_ERR_NO_MEM       If allocation fails
 */
esp_err_t bt_audio_le_tx_sync_create(const char *name, bt_audio_le_tx_sync_t **out_sync);

/**
 * @brief  Destroy synchronization state and detach all member streams.
 *
 * @param[in]  sync  Synchronization state to destroy (may be NULL)
 */
void bt_audio_le_tx_sync_destroy(bt_audio_le_tx_sync_t *sync);

/**
 * @brief  Add a source stream to a CIG or BIG synchronization group.
 *
 * @param[in]  sync    Target synchronization state
 * @param[in]  stream  Source stream to add
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If sync or stream is NULL
 *       - ESP_ERR_INVALID_STATE  If stream already belongs to a group
 *       - ESP_ERR_NO_MEM         If the group is full
 */
esp_err_t bt_audio_le_tx_sync_add(bt_audio_le_tx_sync_t *sync, bt_audio_le_stream_t *stream);

/**
 * @brief  Detach a source stream from its synchronization group.
 *
 * @param[in]  stream  Source stream to detach (may be NULL)
 */
void bt_audio_le_tx_sync_detach(bt_audio_le_stream_t *stream);

/**
 * @brief  Activate a stream and initialize its group timing.
 *
 * @param[in]  stream  Started source stream
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If stream is NULL
 *       - ESP_ERR_INVALID_STATE  If ISO or QoS information is unavailable or inconsistent
 *       - ESP_ERR_NOT_SUPPORTED  If the ISO role does not support timestamped transmission
 *       - Others                 Failure codes from esp_ble_iso_chan_get_info
 */
esp_err_t bt_audio_le_tx_sync_start(bt_audio_le_stream_t *stream);

/**
 * @brief  Deactivate a stream and reset group timing when the last member stops.
 *
 * @param[in]  stream  Stopped source stream (may be NULL)
 */
void bt_audio_le_tx_sync_stop(bt_audio_le_stream_t *stream);

/**
 * @brief  Select sequence and timestamp parameters for one SDU interval.
 *
 * @param[in]   stream  Source stream submitting an SDU
 * @param[out]  tx      Receives parameters for the BAP send call
 *
 * @return
 *       - ESP_OK                 On success, including a deliberately skipped bootstrap SDU
 *       - ESP_ERR_INVALID_ARG    If stream or tx is NULL
 *       - ESP_ERR_INVALID_STATE  If the stream is not active
 */
esp_err_t bt_audio_le_tx_sync_prepare(bt_audio_le_stream_t *stream, bt_audio_le_tx_sync_tx_t *tx);

/**
 * @brief  Complete a send attempt and update the controller timestamp anchor.
 *
 * @param[in]  stream     Source stream used for the attempt
 * @param[in]  tx         Parameters returned by bt_audio_le_tx_sync_prepare()
 * @param[in]  submitted  True if the BAP send call succeeded
 */
void bt_audio_le_tx_sync_complete(bt_audio_le_stream_t *stream, const bt_audio_le_tx_sync_tx_t *tx, bool submitted);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
