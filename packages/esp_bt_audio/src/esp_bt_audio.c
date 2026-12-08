/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_attr.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "esp_bt_audio.h"
#include "esp_bt_hub.h"

#ifdef CONFIG_BT_CLASSIC_ENABLED
#include "bt_audio_classic.h"
#endif  /* CONFIG_BT_CLASSIC_ENABLED */
#if CONFIG_BT_AUDIO && CONFIG_BT_ISO
#include "bt_audio_le.h"
#endif  /* CONFIG_BT_AUDIO && CONFIG_BT_ISO */

#include "bt_audio_event_notify.h"
#include "bt_audio_ops.h"

#if CONFIG_BT_NIMBLE_ENABLED && CONFIG_BT_BLUEDROID_ENABLED
#error "esp_bt_audio: enable only one of NimBLE or BlueDroid as the BT host"
#endif  /* CONFIG_BT_NIMBLE_ENABLED && CONFIG_BT_BLUEDROID_ENABLED */

#define BT_AUDIO_HOST_CLIENT_NAME      "esp_bt_audio"
#define BT_AUDIO_CALLBACK_DRAIN_TICKS  (1)

typedef enum {
    BT_AUDIO_LIFE_INITIALIZING = 0,
    BT_AUDIO_LIFE_READY,
    BT_AUDIO_LIFE_CLOSING,
} bt_audio_life_state_t;

typedef enum {
    BT_AUDIO_SEM_NONE = 0,
    BT_AUDIO_SEM_BUSY,
    BT_AUDIO_SEM_READY,
} bt_audio_sem_state_t;

/**
 * @brief  Stack record for one admitted public event callback
 */
typedef struct bt_audio_inflight {
    struct bt_audio_inflight *next;  /*!< Next admitted callback record */
    TaskHandle_t              task;  /*!< Task that entered the callback */
} bt_audio_inflight_t;

/**
 * @brief  Published runtime context for the Bluetooth audio module
 */
typedef struct {
    esp_bt_hub_client_handle_t  audio_client;    /*!< Host client handle */
    esp_bt_audio_event_cb_t     event_cb;        /*!< User event callback */
    void                       *event_user_ctx;  /*!< User context for the event callback */
    bt_audio_life_state_t       state;           /*!< Init, ready, or closing */
    TaskHandle_t                owner;           /*!< Task that owns init or deinit */
    bt_audio_inflight_t        *inflight;        /*!< Admitted public callbacks */
    uint32_t                    inflight_count;  /*!< Number of admitted public callbacks */
} bt_audio_ctx_t;

/**
 * @brief  Persistent internal-memory root for lifecycle synchronization
 *
 * @note  The mutex outlives every audio context; only the published context pointer changes.
 */
typedef struct {
    StaticSemaphore_t  buf;             /*!< Mutex storage for the process lifetime */
    atomic_int         state;           /*!< One-time mutex initialization state */
    SemaphoreHandle_t  sem;             /*!< Mutex created from buf */
    bt_audio_ctx_t    *ctx;             /*!< Published audio context, or NULL */
    bool               init_in_flight;  /*!< Init entered but has not published its context yet */
} bt_audio_root_t;

static DRAM_ATTR bt_audio_root_t s_root;
static const char *TAG = "BT_AUDIO";

static SemaphoreHandle_t bt_audio_life_sem(void)
{
    int state = atomic_load_explicit(&s_root.state, memory_order_acquire);
    if (state == BT_AUDIO_SEM_READY) {
        return s_root.sem;
    }

    int expected = BT_AUDIO_SEM_NONE;
    if (atomic_compare_exchange_strong_explicit(&s_root.state, &expected, BT_AUDIO_SEM_BUSY,
                                                memory_order_acq_rel, memory_order_acquire)) {
        s_root.sem = xSemaphoreCreateMutexStatic(&s_root.buf);
        atomic_store_explicit(&s_root.state, BT_AUDIO_SEM_READY, memory_order_release);
        return s_root.sem;
    }

    while (atomic_load_explicit(&s_root.state, memory_order_acquire) != BT_AUDIO_SEM_READY) {
        vTaskDelay(BT_AUDIO_CALLBACK_DRAIN_TICKS);
    }
    return s_root.sem;
}

static void bt_audio_life_lock(void)
{
    SemaphoreHandle_t sem = bt_audio_life_sem();
    while (xSemaphoreTake(sem, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "Take audio lifecycle lock failed");
    }
}

static void bt_audio_life_unlock(void)
{
    if (xSemaphoreGive(s_root.sem) != pdTRUE) {
        ESP_LOGE(TAG, "Release audio lifecycle lock failed");
    }
}

static bool bt_audio_inflight_has_task(const bt_audio_ctx_t *ctx, TaskHandle_t task)
{
    for (bt_audio_inflight_t *slot = ctx->inflight; slot != NULL; slot = slot->next) {
        if (slot->task == task) {
            return true;
        }
    }
    return false;
}

static void bt_audio_inflight_link(bt_audio_ctx_t *ctx, bt_audio_inflight_t *slot, TaskHandle_t task)
{
    slot->task = task;
    slot->next = ctx->inflight;
    ctx->inflight = slot;
    ctx->inflight_count++;
}

static bool bt_audio_inflight_unlink(bt_audio_ctx_t *ctx, bt_audio_inflight_t *slot)
{
    bt_audio_inflight_t **link = &ctx->inflight;

    while (*link != NULL) {
        if (*link == slot) {
            *link = slot->next;
            slot->next = NULL;
            if (ctx->inflight_count > 0) {
                ctx->inflight_count--;
            }
            return true;
        }
        link = &(*link)->next;
    }
    return false;
}

static void bt_audio_drain_callbacks(bt_audio_ctx_t *ctx)
{
    while (true) {
        bool drained;

        bt_audio_life_lock();
        drained = (ctx->inflight_count == 0);
        bt_audio_life_unlock();
        if (drained) {
            return;
        }
        vTaskDelay(BT_AUDIO_CALLBACK_DRAIN_TICKS);
    }
}

static void bt_audio_restore_ready(bt_audio_ctx_t *ctx)
{
    bt_audio_life_lock();
    if (s_root.ctx == ctx) {
        ctx->state = BT_AUDIO_LIFE_READY;
        ctx->owner = NULL;
    }
    bt_audio_life_unlock();
}

void bt_audio_event_notify(esp_bt_audio_event_t event, void *event_data)
{
    bt_audio_inflight_t slot;
    bt_audio_ctx_t *ctx;
    esp_bt_audio_event_cb_t callback;
    void *user_ctx;
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    bool tracked = false;

    bt_audio_life_lock();
    ctx = s_root.ctx;
    if (ctx == NULL || ctx->event_cb == NULL || ctx->state == BT_AUDIO_LIFE_CLOSING) {
        bt_audio_life_unlock();
        return;
    }
    callback = ctx->event_cb;
    user_ctx = ctx->event_user_ctx;
    bt_audio_inflight_link(ctx, &slot, self);
    bt_audio_life_unlock();

    callback(event, event_data, user_ctx);

    bt_audio_life_lock();
    tracked = bt_audio_inflight_unlink(ctx, &slot);
    bt_audio_life_unlock();
    if (!tracked) {
        ESP_LOGE(TAG, "Event notify failed: in-flight callback record is missing");
    }
}

esp_bt_hub_client_handle_t esp_bt_audio_host_client(void)
{
    esp_bt_hub_client_handle_t client = NULL;

    bt_audio_life_lock();
    if (s_root.ctx != NULL) {
        client = s_root.ctx->audio_client;
    }
    bt_audio_life_unlock();
    return client;
}

esp_err_t esp_bt_audio_init(esp_bt_audio_config_t *bt_config)
{
    esp_err_t ret = ESP_OK;
    esp_err_t cleanup_ret;
    bool host_initialized = false;
    bt_audio_ctx_t *ctx;
    esp_bt_hub_client_handle_t client = NULL;

    if (bt_config == NULL) {
        ESP_LOGE(TAG, "Init 'audio' failed: bt_config is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    if (esp_bt_hub_is_initialized(&host_initialized) != ESP_OK || !host_initialized) {
        ESP_LOGE(TAG, "Init 'audio' failed: host is not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    bt_audio_life_lock();
    if (s_root.init_in_flight || s_root.ctx != NULL) {
        bt_audio_life_unlock();
        ESP_LOGE(TAG, "Init 'audio' failed: already initialized");
        return ESP_ERR_INVALID_STATE;
    }
    s_root.init_in_flight = true;
    bt_audio_life_unlock();

    ctx = heap_caps_calloc_prefer(1, sizeof(*ctx), 2,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                  MALLOC_CAP_DEFAULT);
    if (ctx == NULL) {
        ESP_LOGE(TAG, "Init 'audio' failed: no mem");
        bt_audio_life_lock();
        s_root.init_in_flight = false;
        bt_audio_life_unlock();
        return ESP_ERR_NO_MEM;
    }
    ctx->event_cb = bt_config->event_cb;
    ctx->event_user_ctx = bt_config->event_user_ctx;
    ctx->state = BT_AUDIO_LIFE_INITIALIZING;
    ctx->owner = xTaskGetCurrentTaskHandle();

    bt_audio_life_lock();
    if (s_root.ctx != NULL) {
        s_root.init_in_flight = false;
        bt_audio_life_unlock();
        free(ctx);
        ESP_LOGE(TAG, "Init 'audio' failed: already initialized");
        return ESP_ERR_INVALID_STATE;
    }
    s_root.ctx = ctx;
    s_root.init_in_flight = false;
    bt_audio_life_unlock();

    ESP_GOTO_ON_ERROR(bt_audio_ops_init(), error, TAG, "Init 'audio' failed: bt ops");
    ESP_GOTO_ON_ERROR(esp_bt_hub_client_open(BT_AUDIO_HOST_CLIENT_NAME, &client), error, TAG,
                      "Init 'audio' failed: open client");
    bt_audio_life_lock();
    ctx->audio_client = client;
    bt_audio_life_unlock();

#if CONFIG_BT_CLASSIC_ENABLED
    if (bt_config->classic.roles) {
        ESP_GOTO_ON_ERROR(bt_audio_classic_init(&bt_config->classic), error, TAG, "Classic Audio init failed");
    }
#endif  /* CONFIG_BT_CLASSIC_ENABLED */
#if CONFIG_BT_AUDIO && CONFIG_BT_ISO
    if (bt_config->le.roles) {
        ESP_GOTO_ON_ERROR(bt_audio_le_init(&bt_config->le), error, TAG, "LE Audio init failed");
    }
#endif  /* CONFIG_BT_AUDIO && CONFIG_BT_ISO */

    bt_audio_life_lock();
    ctx->state = BT_AUDIO_LIFE_READY;
    ctx->owner = NULL;
    bt_audio_life_unlock();
    return ESP_OK;

error:
    cleanup_ret = esp_bt_audio_deinit();
    if (cleanup_ret != ESP_OK) {
        ESP_LOGE(TAG, "Init 'audio' rollback failed: %s", esp_err_to_name(cleanup_ret));
    }
    return ret;
}

esp_err_t esp_bt_audio_deinit(void)
{
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    const char *reject_reason = NULL;
    bt_audio_ctx_t *ctx;
    esp_bt_hub_client_handle_t client = NULL;
    esp_err_t close_ret = ESP_OK;
#if CONFIG_BT_AUDIO && CONFIG_BT_ISO
    esp_err_t le_ret;
#endif  /* CONFIG_BT_AUDIO && CONFIG_BT_ISO */
#ifdef CONFIG_BT_CLASSIC_ENABLED
    esp_err_t classic_ret;
#endif  /* CONFIG_BT_CLASSIC_ENABLED */

    bt_audio_life_lock();
    ctx = s_root.ctx;
    if (ctx == NULL) {
        bool init_busy = s_root.init_in_flight;
        bt_audio_life_unlock();
        if (init_busy) {
            ESP_LOGE(TAG, "Deinit 'audio' failed: initialization in progress");
            return ESP_ERR_INVALID_STATE;
        }
        return ESP_OK;
    }
    if (bt_audio_inflight_has_task(ctx, self)) {
        reject_reason = "called from the event callback";
    } else if (ctx->state == BT_AUDIO_LIFE_CLOSING) {
        reject_reason = "deinit already in progress";
    } else if (ctx->state == BT_AUDIO_LIFE_INITIALIZING && ctx->owner != self) {
        reject_reason = "initialization in progress";
    } else {
        ctx->state = BT_AUDIO_LIFE_CLOSING;
        ctx->owner = self;
    }
    bt_audio_life_unlock();

    if (reject_reason != NULL) {
        ESP_LOGE(TAG, "Deinit 'audio' failed: %s", reject_reason);
        return ESP_ERR_INVALID_STATE;
    }

    bt_audio_drain_callbacks(ctx);

#if CONFIG_BT_AUDIO && CONFIG_BT_ISO
    le_ret = bt_audio_le_deinit();
    if (le_ret != ESP_OK) {
        ESP_LOGE(TAG, "Deinit LE Audio failed: %s", esp_err_to_name(le_ret));
        bt_audio_restore_ready(ctx);
        return le_ret;
    }
#endif  /* CONFIG_BT_AUDIO && CONFIG_BT_ISO */
#ifdef CONFIG_BT_CLASSIC_ENABLED
    classic_ret = bt_audio_classic_deinit();
    if (classic_ret != ESP_OK) {
        bt_audio_restore_ready(ctx);
        return classic_ret;
    }
#endif  /* CONFIG_BT_CLASSIC_ENABLED */

    bt_audio_life_lock();
    if (s_root.ctx == ctx) {
        client = ctx->audio_client;
    }
    bt_audio_life_unlock();
    if (client != NULL) {
        close_ret = esp_bt_hub_client_close(client);
        if (close_ret != ESP_OK) {
            ESP_LOGE(TAG, "Close host client failed: %s", esp_err_to_name(close_ret));
            bt_audio_restore_ready(ctx);
            return close_ret;
        }
        bt_audio_life_lock();
        if (s_root.ctx == ctx) {
            ctx->audio_client = NULL;
        }
        bt_audio_life_unlock();
    }

    bt_audio_ops_deinit();
    bt_audio_life_lock();
    if (s_root.ctx == ctx) {
        s_root.ctx = NULL;
    }
    bt_audio_life_unlock();
    free(ctx);
    return ESP_OK;
}
