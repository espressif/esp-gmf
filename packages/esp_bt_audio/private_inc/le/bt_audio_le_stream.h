/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_ble_audio_bap_api.h"
#if CONFIG_BT_CAP
#include "esp_ble_audio_cap_api.h"
#endif  /* CONFIG_BT_CAP */

#include "esp_bt_audio_stream.h"

#if CONFIG_BT_CAP
_Static_assert(offsetof(esp_ble_audio_cap_stream_t, bap_stream) == 0,
               "CAP stream must embed BAP stream as its first member");
_Static_assert(sizeof(esp_ble_audio_cap_stream_t) >= sizeof(esp_ble_audio_bap_stream_t),
               "CAP stream must contain a complete BAP stream");
#endif  /* CONFIG_BT_CAP */

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

typedef struct bt_audio_le_stream bt_audio_le_stream_t;
typedef struct bt_audio_le_tx_sync bt_audio_le_tx_sync_t;

/**
 * @brief  Callback when a BAP stream has completed the Release operation.
 *
 * @param[in]  stream    Released stream.
 * @param[in]  user_ctx  Context supplied when the callback was registered.
 */
typedef void (*bt_audio_le_stream_released_cb_t)(bt_audio_le_stream_t *stream, void *user_ctx);

/**
 * @brief  LE Audio stream base structure.
 */
struct bt_audio_le_stream {
    esp_bt_audio_stream_base_t  base;  /*!< Public stream base */
    union {
        esp_ble_audio_bap_stream_t  bap_stream;  /*!< BAP stream object */
#if CONFIG_BT_CAP
        esp_ble_audio_cap_stream_t  cap_stream;  /*!< CAP stream object; overlays bap_stream */
#endif                                           /* CONFIG_BT_CAP */
    };  /*!< BAP or CAP stream object */
    uint32_t                          presentation_delay;  /*!< Presentation delay in us */
    bool                              first_packet;        /*!< First RX packet flag */
    uint32_t                          iso_interval;        /*!< Controller ISO interval in us */
    volatile bool                     started;             /*!< Stream has entered the started state */
    volatile bool                     tx_congested;        /*!< True after a write found no controller ISO buffer within the bounded hold */
    uint16_t                          seq;                 /*!< TX packet sequence for this source stream */
    bt_audio_le_tx_sync_t            *tx_sync;             /*!< Shared timestamp synchronization state */
    bt_audio_le_stream_released_cb_t  released_cb;         /*!< Optional release-complete observer */
    void                             *released_ctx;        /*!< Observer context */
    atomic_uint                       refs;                /*!< Number of owned stream references */
    atomic_bool                       closing;             /*!< True after profile ownership is withdrawn */
    atomic_bool                       release_notified;    /*!< True after current allocation reported RELEASED */
};

/**
 * @brief  Allocate an LE stream object and register BAP stream callbacks.
 *
 * @param[out]  stream  Receives the new stream pointer; set to NULL on error.
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  If stream is NULL
 *       - ESP_ERR_NO_MEM       If allocation fails
 *       - Other                non-zero codes from esp_ble_audio_bap_stream_cb_register
 */
esp_err_t bt_audio_le_stream_create(bt_audio_le_stream_t **stream);

#if CONFIG_BT_CAP
/**
 * @brief  Register the common LE stream callbacks through a CAP stream.
 *
 * @param[in]  stream  Stream returned by @ref bt_audio_le_stream_create.
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  If stream is NULL
 *       - Others               Failure codes from the CAP stream registration API
 */
esp_err_t bt_audio_le_stream_register_cap_ops(bt_audio_le_stream_t *stream);
#endif  /* CONFIG_BT_CAP */

/**
 * @brief  Register an observer for completion of the BAP Release operation.
 *
 * @param[in]  stream    Target stream.
 * @param[in]  callback  Observer callback, or NULL to unregister.
 * @param[in]  user_ctx  Context passed to @p callback.
 */
void bt_audio_le_stream_set_released_cb(bt_audio_le_stream_t *stream,
                                        bt_audio_le_stream_released_cb_t callback,
                                        void *user_ctx);

/**
 * @brief  Close a stream, stop private dependencies, and release its profile-owned reference.
 *
 * @note  Memory is freed only after the last public reference is released; a RELEASED callback does not destroy the stream.
 *
 * @param[in]  stream  Stream whose profile-owned reference is held by the caller (may be NULL).
 */
void bt_audio_le_stream_destroy(bt_audio_le_stream_t *stream);

/**
 * @brief  Locate the LE stream wrapper for a BAP stream pointer.
 *
 * @param[in]   bap_stream  Registered BAP stream.
 * @param[out]  stream      Receives the LE stream wrapper.
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  If a pointer argument is NULL
 */
esp_err_t bt_audio_le_stream_find_by_bap_stream(esp_ble_audio_bap_stream_t *bap_stream, bt_audio_le_stream_t **stream);

/**
 * @brief  Notify the user pipeline that stream resources are allocated (codec filled).
 *
 * @param[in]  stream  Target stream.
 */
void bt_audio_le_stream_dispatch_allocated(bt_audio_le_stream_t *stream);

/**
 * @brief  Dispatch stream state change to the event hub.
 *
 * @param[in]  stream  Target stream.
 * @param[in]  state   New @c esp_bt_audio_stream_state_t value.
 */
void bt_audio_le_stream_dispatch_state(bt_audio_le_stream_t *stream, esp_bt_audio_stream_state_t state);

/**
 * @brief  Free the payload of a stream packet and clear its descriptor.
 *
 * @param[in,out]  packet  Packet to release.
 */
void bt_audio_le_stream_release_packet(esp_bt_audio_stream_packet_t *packet);

/**
 * @brief  Drop every packet still sitting in the stream queue.
 *
 * @param[in]  stream  Target stream (may be NULL).
 */
void bt_audio_le_stream_flush_queue(bt_audio_le_stream_t *stream);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
