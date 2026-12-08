/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_bt_audio_le.h"
#include "esp_ble_audio_common_api.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Opaque LE Audio event dispatcher
 */
typedef struct bt_audio_le_event_dispatcher *bt_audio_le_event_dispatcher_handle_t;

/**
 * @brief  Handle one parsed advertising report
 *
 * @param[in]  report    Parsed LE Audio advertising report
 * @param[in]  raw_data  Raw advertising payload
 * @param[in]  raw_len   Raw advertising payload length
 * @param[in]  user_ctx  Subscriber context
 */
typedef void (*bt_audio_le_event_adv_cb_t)(const esp_bt_audio_le_adv_report_t *report,
                                           const uint8_t *raw_data, size_t raw_len, void *user_ctx);

/**
 * @brief  Handle one ESP-BLE-Audio GAP event
 *
 * @param[in]  event     GAP event
 * @param[in]  user_ctx  Subscriber context
 */
typedef void (*bt_audio_le_event_gap_cb_t)(const esp_ble_audio_gap_app_event_t *event, void *user_ctx);

/**
 * @brief  Advertising and GAP event callbacks
 */
typedef struct {
    bt_audio_le_event_adv_cb_t  on_adv_report;  /*!< Advertising report callback */
    bt_audio_le_event_gap_cb_t  on_gap_event;   /*!< GAP event callback */
    void                       *user_ctx;       /*!< Subscriber-owned context valid while callbacks can run */
} bt_audio_le_event_callbacks_t;

/**
 * @brief  Opaque LE Audio event subscription
 *
 * @note  The dispatcher owns the entry: it remains valid until the dispatcher is destroyed, and the caller must not free it.
 */
typedef struct bt_audio_le_event_subscription *bt_audio_le_event_subscription_t;

/**
 * @brief  Create an LE Audio event dispatcher
 *
 * @param[in]   max_subscriptions  Maximum registered callback sets
 * @param[out]  dispatcher         Created dispatcher, or NULL when creation fails
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  max_subscriptions is zero or dispatcher is NULL
 *       - ESP_ERR_NO_MEM       Allocation failed
 */
esp_err_t bt_audio_le_event_dispatcher_create(size_t max_subscriptions,
                                              bt_audio_le_event_dispatcher_handle_t *dispatcher);

/**
 * @brief  Destroy an LE Audio event dispatcher
 *
 * @note  Not safe concurrently with unsubscribe. Do not unsubscribe after destruction.
 *
 * @param[in]  dispatcher  Dispatcher, or NULL
 */
void bt_audio_le_event_dispatcher_destroy(bt_audio_le_event_dispatcher_handle_t dispatcher);

/**
 * @brief  Subscribe event callbacks before the dispatcher is sealed
 *
 * @note  Not thread-safe. Call before the dispatcher is sealed, from the thread that initializes it.
 *
 * @param[in]   dispatcher        Event dispatcher
 * @param[in]   callbacks         Callbacks copied by the dispatcher; caller retains the input
 * @param[out]  out_subscription  Optional subscription. NULL selects an untracked
 *                                entry that lives until the dispatcher is destroyed.
 *                                Otherwise the subscription on success, or NULL
 *                                when subscription fails
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    dispatcher or callbacks is invalid
 *       - ESP_ERR_INVALID_STATE  Dispatcher is sealed
 *       - ESP_ERR_NO_MEM         Dispatcher is full, or a tracked subscription mutex could not be created
 */
esp_err_t bt_audio_le_event_dispatcher_subscribe(bt_audio_le_event_dispatcher_handle_t dispatcher,
                                                 const bt_audio_le_event_callbacks_t *callbacks,
                                                 bt_audio_le_event_subscription_t *out_subscription);

/**
 * @brief  Unsubscribe one tracked event callback entry
 *
 * @note  Not safe concurrently with dispatcher destruction.
 *
 * @param[in]  subscription  Token from bt_audio_le_event_dispatcher_subscribe()
 *
 * @return
 *       - ESP_OK                 On success, including a disabled entry whose callbacks have finished
 *       - ESP_ERR_INVALID_ARG    subscription is NULL or is not tracked
 *       - ESP_ERR_INVALID_STATE  Called from this subscription's callback; retry after it returns
 */
esp_err_t bt_audio_le_event_dispatcher_unsubscribe(bt_audio_le_event_subscription_t subscription);

/**
 * @brief  Seal an LE Audio event dispatcher
 *
 * @param[in]  dispatcher  Event dispatcher
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    dispatcher is NULL
 *       - ESP_ERR_INVALID_STATE  Dispatcher is already sealed
 */
esp_err_t bt_audio_le_event_dispatcher_seal(bt_audio_le_event_dispatcher_handle_t dispatcher);

/**
 * @brief  Query whether event callbacks are being dispatched
 *
 * @param[in]  dispatcher  Event dispatcher
 *
 * @return
 *       - true  while an event callback is active
 */
bool bt_audio_le_event_dispatcher_is_dispatching(bt_audio_le_event_dispatcher_handle_t dispatcher);

/**
 * @brief  Dispatch an advertising report to subscribed callbacks
 *
 * @param[in]  dispatcher  Event dispatcher
 * @param[in]  report      Parsed advertising report
 * @param[in]  raw_data    Raw advertising payload
 * @param[in]  raw_len     Raw advertising payload length
 */
void bt_audio_le_event_dispatcher_dispatch_adv(bt_audio_le_event_dispatcher_handle_t dispatcher,
                                               const esp_bt_audio_le_adv_report_t *report,
                                               const uint8_t *raw_data, size_t raw_len);

/**
 * @brief  Dispatch a GAP event to subscribed callbacks
 *
 * @param[in]  dispatcher  Event dispatcher
 * @param[in]  event       GAP event
 */
void bt_audio_le_event_dispatcher_dispatch_gap(bt_audio_le_event_dispatcher_handle_t dispatcher,
                                               const esp_ble_audio_gap_app_event_t *event);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
