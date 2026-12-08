/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "bt_audio_le_event_dispatcher.h"

/* Block so a lower-priority callback task can run and unlink its stack record. */
#define BT_AUDIO_LE_SUBSCRIPTION_DRAIN_DELAY_TICKS  1

/**
 * @brief  One in-progress tracked event callback
 */
typedef struct bt_audio_le_event_subscription_call {
    struct bt_audio_le_event_subscription_call *next;  /*!< Next active call on this entry */
    TaskHandle_t                                task;  /*!< Task executing this callback */
} bt_audio_le_event_subscription_call_t;

/**
 * @brief  One subscribed set of event callbacks
 */
typedef struct bt_audio_le_event_subscription {
    bt_audio_le_event_callbacks_t          callbacks;  /*!< Copied event callbacks */
    bt_audio_le_event_subscription_call_t *active;     /*!< Calls currently inside a callback */
    SemaphoreHandle_t                      lock;       /*!< Mutex for disable and the active list */
    bool                                   disabled;   /*!< True after unsubscribe rejects new calls */
    bool                                   tracked;    /*!< True when the caller holds a subscription */
} bt_audio_le_event_subscription_entry_t;

/**
 * @brief  LE Audio event dispatcher
 */
struct bt_audio_le_event_dispatcher {
    bt_audio_le_event_subscription_entry_t *entries;          /*!< Subscribed event callbacks */
    size_t                                  count;            /*!< Number of subscribed callback sets */
    size_t                                  capacity;         /*!< Callback array capacity */
    size_t                                  dispatch_depth;   /*!< Active nested dispatch calls */
    bool                                    sealed;           /*!< True after subscription closes */
    bool                                    destroy_pending;  /*!< Destroy after active dispatch returns */
};

static const char *TAG = "BT_AUD_LE_DISPATCHER";

static void bt_audio_le_event_dispatcher_free(bt_audio_le_event_dispatcher_handle_t dispatcher)
{
    for (size_t i = 0; i < dispatcher->count; i++) {
        if (dispatcher->entries[i].lock) {
            vSemaphoreDelete(dispatcher->entries[i].lock);
        }
    }
    heap_caps_free(dispatcher->entries);
    heap_caps_free(dispatcher);
}

static void bt_audio_le_event_dispatcher_dispatch_finish(bt_audio_le_event_dispatcher_handle_t dispatcher)
{
    dispatcher->dispatch_depth--;
    if (dispatcher->dispatch_depth == 0 && dispatcher->destroy_pending) {
        bt_audio_le_event_dispatcher_free(dispatcher);
    }
}

/* The disabled check and unsubscribe's store both run under subscription->lock, so no callback can begin after unsubscribe disables the entry. */
static bool bt_audio_le_event_dispatcher_enter(bt_audio_le_event_subscription_t subscription,
                                               bt_audio_le_event_subscription_call_t *call)
{
    xSemaphoreTake(subscription->lock, portMAX_DELAY);
    if (subscription->disabled) {
        xSemaphoreGive(subscription->lock);
        return false;
    }
    call->task = xTaskGetCurrentTaskHandle();
    call->next = subscription->active;
    subscription->active = call;
    xSemaphoreGive(subscription->lock);
    return true;
}

static void bt_audio_le_event_dispatcher_unlink(bt_audio_le_event_subscription_t subscription,
                                                bt_audio_le_event_subscription_call_t *call)
{
    bt_audio_le_event_subscription_call_t **link = &subscription->active;

    while (*link) {
        if (*link == call) {
            *link = call->next;
            return;
        }
        link = &(*link)->next;
    }
    ESP_LOGE(TAG, "Dispatch subscription failed: active call is missing");
}

static void bt_audio_le_event_dispatcher_leave(bt_audio_le_event_subscription_t subscription,
                                               bt_audio_le_event_subscription_call_t *call)
{
    xSemaphoreTake(subscription->lock, portMAX_DELAY);
    bt_audio_le_event_dispatcher_unlink(subscription, call);
    xSemaphoreGive(subscription->lock);
}

static bool bt_audio_le_event_dispatcher_call_is_self(const bt_audio_le_event_subscription_t subscription)
{
    TaskHandle_t self = xTaskGetCurrentTaskHandle();

    for (const bt_audio_le_event_subscription_call_t *call = subscription->active; call; call = call->next) {
        if (call->task == self) {
            return true;
        }
    }
    return false;
}

static esp_err_t bt_audio_le_event_dispatcher_subscribe_entry(bt_audio_le_event_dispatcher_handle_t dispatcher,
                                                              const bt_audio_le_event_callbacks_t *callbacks,
                                                              bt_audio_le_event_subscription_t *out_subscription)
{
    if (out_subscription) {
        *out_subscription = NULL;
    }
    ESP_RETURN_ON_FALSE(dispatcher && callbacks && (callbacks->on_adv_report || callbacks->on_gap_event),
                        ESP_ERR_INVALID_ARG, TAG, "Subscribe failed: invalid callbacks");
    ESP_RETURN_ON_FALSE(!dispatcher->sealed, ESP_ERR_INVALID_STATE, TAG, "Subscribe failed: dispatcher is sealed");
    ESP_RETURN_ON_FALSE(dispatcher->count < dispatcher->capacity, ESP_ERR_NO_MEM, TAG,
                        "Subscribe failed: dispatcher is full");

    SemaphoreHandle_t lock = NULL;
    if (out_subscription) {
        lock = xSemaphoreCreateMutex();
        if (!lock) {
            ESP_LOGE(TAG, "Subscribe failed: no memory for mutex");
            return ESP_ERR_NO_MEM;
        }
    }

    bt_audio_le_event_subscription_t subscription = &dispatcher->entries[dispatcher->count];
    subscription->callbacks = *callbacks;
    subscription->active = NULL;
    subscription->lock = lock;
    subscription->disabled = false;
    subscription->tracked = out_subscription != NULL;
    dispatcher->count++;
    if (out_subscription) {
        *out_subscription = subscription;
    }
    return ESP_OK;
}

esp_err_t bt_audio_le_event_dispatcher_create(size_t max_subscriptions,
                                              bt_audio_le_event_dispatcher_handle_t *dispatcher)
{
    ESP_RETURN_ON_FALSE(max_subscriptions && dispatcher, ESP_ERR_INVALID_ARG, TAG,
                        "Create dispatcher failed: invalid argument");
    *dispatcher = NULL;

    bt_audio_le_event_dispatcher_handle_t created =
        heap_caps_calloc_prefer(1, sizeof(*created), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(created, ESP_ERR_NO_MEM, TAG, "Create dispatcher failed: no memory for dispatcher");
    created->entries = heap_caps_calloc_prefer(max_subscriptions, sizeof(*created->entries), 2,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    if (!created->entries) {
        ESP_LOGE(TAG, "Create dispatcher failed: no memory for entries");
        heap_caps_free(created);
        return ESP_ERR_NO_MEM;
    }
    created->capacity = max_subscriptions;
    *dispatcher = created;
    return ESP_OK;
}

void bt_audio_le_event_dispatcher_destroy(bt_audio_le_event_dispatcher_handle_t dispatcher)
{
    if (!dispatcher) {
        return;
    }
    if (dispatcher->dispatch_depth > 0) {
        dispatcher->destroy_pending = true;
        return;
    }
    bt_audio_le_event_dispatcher_free(dispatcher);
}

esp_err_t bt_audio_le_event_dispatcher_subscribe(bt_audio_le_event_dispatcher_handle_t dispatcher,
                                                 const bt_audio_le_event_callbacks_t *callbacks,
                                                 bt_audio_le_event_subscription_t *out_subscription)
{
    return bt_audio_le_event_dispatcher_subscribe_entry(dispatcher, callbacks, out_subscription);
}

esp_err_t bt_audio_le_event_dispatcher_unsubscribe(bt_audio_le_event_subscription_t subscription)
{
    ESP_RETURN_ON_FALSE(subscription && subscription->tracked && subscription->lock, ESP_ERR_INVALID_ARG, TAG,
                        "Unsubscribe failed: invalid subscription");
    xSemaphoreTake(subscription->lock, portMAX_DELAY);
    subscription->disabled = true;
    if (bt_audio_le_event_dispatcher_call_is_self(subscription)) {
        xSemaphoreGive(subscription->lock);
        ESP_LOGW(TAG, "Unsubscribe: called from the subscription dispatch task; retry required");
        return ESP_ERR_INVALID_STATE;
    }
    while (subscription->active) {
        xSemaphoreGive(subscription->lock);
        vTaskDelay(BT_AUDIO_LE_SUBSCRIPTION_DRAIN_DELAY_TICKS);
        xSemaphoreTake(subscription->lock, portMAX_DELAY);
    }
    xSemaphoreGive(subscription->lock);
    return ESP_OK;
}

esp_err_t bt_audio_le_event_dispatcher_seal(bt_audio_le_event_dispatcher_handle_t dispatcher)
{
    ESP_RETURN_ON_FALSE(dispatcher, ESP_ERR_INVALID_ARG, TAG, "Seal dispatcher failed: dispatcher is NULL");
    ESP_RETURN_ON_FALSE(!dispatcher->sealed, ESP_ERR_INVALID_STATE, TAG,
                        "Seal dispatcher failed: dispatcher is already sealed");
    dispatcher->sealed = true;
    return ESP_OK;
}

bool bt_audio_le_event_dispatcher_is_dispatching(bt_audio_le_event_dispatcher_handle_t dispatcher)
{
    return dispatcher && dispatcher->dispatch_depth > 0;
}

static void bt_audio_le_event_dispatcher_invoke_adv(bt_audio_le_event_subscription_t subscription,
                                                    const esp_bt_audio_le_adv_report_t *report,
                                                    const uint8_t *raw_data, size_t raw_len)
{
    if (!subscription->callbacks.on_adv_report) {
        return;
    }
    if (!subscription->tracked) {
        subscription->callbacks.on_adv_report(report, raw_data, raw_len, subscription->callbacks.user_ctx);
        return;
    }

    bt_audio_le_event_subscription_call_t call = {0};
    if (!bt_audio_le_event_dispatcher_enter(subscription, &call)) {
        return;
    }
    subscription->callbacks.on_adv_report(report, raw_data, raw_len, subscription->callbacks.user_ctx);
    bt_audio_le_event_dispatcher_leave(subscription, &call);
}

static void bt_audio_le_event_dispatcher_invoke_gap(bt_audio_le_event_subscription_t subscription,
                                                    const esp_ble_audio_gap_app_event_t *event)
{
    if (!subscription->callbacks.on_gap_event) {
        return;
    }
    if (!subscription->tracked) {
        subscription->callbacks.on_gap_event(event, subscription->callbacks.user_ctx);
        return;
    }

    bt_audio_le_event_subscription_call_t call = {0};
    if (!bt_audio_le_event_dispatcher_enter(subscription, &call)) {
        return;
    }
    subscription->callbacks.on_gap_event(event, subscription->callbacks.user_ctx);
    bt_audio_le_event_dispatcher_leave(subscription, &call);
}

void bt_audio_le_event_dispatcher_dispatch_adv(bt_audio_le_event_dispatcher_handle_t dispatcher,
                                               const esp_bt_audio_le_adv_report_t *report,
                                               const uint8_t *raw_data, size_t raw_len)
{
    if (!dispatcher || !dispatcher->sealed || !report) {
        return;
    }
    dispatcher->dispatch_depth++;
    for (size_t i = 0; i < dispatcher->count; i++) {
        bt_audio_le_event_dispatcher_invoke_adv(&dispatcher->entries[i], report, raw_data, raw_len);
        if (dispatcher->destroy_pending) {
            break;
        }
    }
    bt_audio_le_event_dispatcher_dispatch_finish(dispatcher);
}

void bt_audio_le_event_dispatcher_dispatch_gap(bt_audio_le_event_dispatcher_handle_t dispatcher,
                                               const esp_ble_audio_gap_app_event_t *event)
{
    if (!dispatcher || !dispatcher->sealed || !event) {
        return;
    }
    dispatcher->dispatch_depth++;
    for (size_t i = 0; i < dispatcher->count; i++) {
        bt_audio_le_event_dispatcher_invoke_gap(&dispatcher->entries[i], event);
        if (dispatcher->destroy_pending) {
            break;
        }
    }
    bt_audio_le_event_dispatcher_dispatch_finish(dispatcher);
}
