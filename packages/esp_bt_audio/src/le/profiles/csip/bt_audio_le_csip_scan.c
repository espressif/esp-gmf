/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "bt_audio_le.h"
#include "bt_audio_le_adv_report.h"
#include "bt_audio_le_csip_coordinator.h"
#include "bt_audio_le_csip_scan.h"
#include "bt_audio_le_event_dispatcher.h"
#include "bt_audio_le_unicast_client.h"

#define BT_AUDIO_LE_CSIP_SCAN_ON_MS       2500
#define BT_AUDIO_LE_CSIP_SCAN_OFF_MS      2500
#define BT_AUDIO_LE_CSIP_CONNECT_TIMEOUT  10000
#define BT_AUDIO_LE_ADV_TYPE_CSIS_RSI     0x2e
#define BT_AUDIO_LE_ROLE_CENTRAL          0x00

/**
 * @brief  Coordinated-set connection candidate
 */
typedef struct {
    uint8_t  addr[6];    /*!< Peer address */
    uint8_t  addr_type;  /*!< Peer address type */
} bt_audio_le_csip_scan_candidate_t;

/**
 * @brief  Coordinated-set RSI scan runtime state
 */
typedef struct {
    bt_audio_le_csip_scan_ops_t       ops;                   /*!< Coordinator host operations */
    bt_audio_le_event_subscription_t  event_subscription;    /*!< Tracked LE event subscription */
    esp_timer_handle_t                search_timer;          /*!< Delay between RSI scan bursts */
    TaskHandle_t                      connect_task;          /*!< Candidate connection task */
    uint32_t                          connect_generation;    /*!< SIRK generation captured by the candidate */
    bool                              search_active;         /*!< Coordinated-set search is enabled */
    bool                              connect_active;        /*!< A candidate connection is running */
    bool                              connect_abort;         /*!< Candidate connection task should stop */
    bool                              scan_connect_pending;  /*!< Next ACL result belongs to RSI search */
    bool                              stopped;               /*!< Teardown in progress; entry points reject new work */
} bt_audio_le_csip_scan_ctx_t;

static const char *TAG = "BT_AUD_LE_CSIP_SCAN";
static bt_audio_le_csip_scan_ctx_t *s_scan;

static void bt_audio_le_csip_scan_task_notify(void)
{
    if (s_scan && s_scan->connect_task) {
        xTaskNotifyGive(s_scan->connect_task);
    }
}

static bool bt_audio_le_csip_scan_wait(uint32_t timeout_ms)
{
    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    if (ticks == 0) {
        ticks = 1;
    }
    ulTaskNotifyTake(pdTRUE, ticks);
    return !s_scan || s_scan->connect_abort;
}

static void bt_audio_le_csip_scan_abort_stale_connect(void)
{
    if (!s_scan || !s_scan->connect_active || s_scan->connect_generation == bt_audio_le_csip_coordinator_sirk_generation()) {
        return;
    }
    ESP_LOGW(TAG, "Coordinated-set connect: aborting after SIRK change");
    s_scan->connect_abort = true;
    s_scan->connect_active = false;
    s_scan->scan_connect_pending = false;
    bt_audio_le_csip_scan_task_notify();
    s_scan->ops.connect_cancel();
}

static esp_err_t bt_audio_le_csip_scan_start(void)
{
    if (!s_scan || s_scan->stopped || !s_scan->ops.can_search()) {
        return ESP_OK;
    }
    s_scan->search_active = true;
    if (s_scan->connect_active || s_scan->ops.scan_is_running()) {
        return ESP_OK;
    }
    if (s_scan->search_timer) {
        esp_timer_stop(s_scan->search_timer);
    }
    esp_err_t ret = s_scan->ops.scan_start(BT_AUDIO_LE_CSIP_SCAN_ON_MS);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "RSI scan burst %u ms", (unsigned)BT_AUDIO_LE_CSIP_SCAN_ON_MS);
    }
    return ret;
}

void bt_audio_le_csip_coordinator_search_update(void)
{
    if (!s_scan || s_scan->stopped) {
        return;
    }
    bt_audio_le_csip_scan_abort_stale_connect();
    if (bt_audio_le_unicast_client_needs_member()) {
        esp_err_t ret = bt_audio_le_csip_scan_start();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Coordinated-set search: scan start failed: %s", esp_err_to_name(ret));
        }
        return;
    }
    bt_audio_le_csip_scan_search_stop();
}

static void bt_audio_le_csip_scan_timer_cb(void *arg)
{
    if (!s_scan || s_scan->stopped || !s_scan->search_active || s_scan->connect_active || !bt_audio_le_unicast_client_needs_member()) {
        return;
    }
    bt_audio_le_csip_scan_start();
}

void bt_audio_le_csip_scan_resume(void)
{
    if (!s_scan || s_scan->stopped || !s_scan->search_active || s_scan->connect_active) {
        return;
    }
    if (!bt_audio_le_unicast_client_needs_member()) {
        bt_audio_le_csip_scan_search_stop();
        return;
    }
    if (s_scan->search_timer) {
        esp_timer_stop(s_scan->search_timer);
        esp_timer_start_once(s_scan->search_timer, (uint64_t)BT_AUDIO_LE_CSIP_SCAN_OFF_MS * 1000ULL);
    }
}

void bt_audio_le_csip_scan_search_stop(void)
{
    if (!s_scan || s_scan->stopped) {
        return;
    }
    bt_audio_le_csip_scan_abort_stale_connect();
    s_scan->search_active = false;
    if (s_scan->search_timer) {
        esp_timer_stop(s_scan->search_timer);
    }
    s_scan->ops.scan_stop();
}

static void bt_audio_le_csip_scan_connect_task(void *arg)
{
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    bt_audio_le_csip_scan_candidate_t *candidate = arg;

    if (s_scan && candidate && !s_scan->connect_abort) {
        s_scan->search_active = true;
        esp_err_t ret = s_scan->ops.connect(candidate->addr_type, candidate->addr, BT_AUDIO_LE_CSIP_CONNECT_TIMEOUT);
        if (ret != ESP_OK) {
            s_scan->connect_active = false;
            s_scan->scan_connect_pending = false;
            bt_audio_le_csip_coordinator_search_update();
        } else if (!bt_audio_le_csip_scan_wait(BT_AUDIO_LE_CSIP_CONNECT_TIMEOUT) && s_scan && s_scan->connect_active) {
            ESP_LOGW(TAG, "Coordinated-set connect: timed out");
            if (!s_scan->ops.peer_exists(candidate->addr)) {
                s_scan->ops.connect_cancel();
            }
            s_scan->connect_active = false;
            s_scan->scan_connect_pending = false;
            bt_audio_le_csip_coordinator_search_update();
        }
    } else if (s_scan) {
        s_scan->connect_active = false;
        s_scan->scan_connect_pending = false;
    }
    if (s_scan && s_scan->connect_abort && s_scan->connect_active && !s_scan->ops.peer_exists(candidate->addr)) {
        s_scan->ops.connect_cancel();
    }
    if (s_scan) {
        s_scan->connect_active = false;
        s_scan->scan_connect_pending = false;
        if (s_scan->connect_task == self) {
            s_scan->connect_task = NULL;
        }
    }
    heap_caps_free(candidate);
    vTaskDelete(NULL);
}

static bool bt_audio_le_csip_scan_match_rsi(uint8_t type, const uint8_t *data, uint8_t data_len, void *user_ctx)
{
    bool *matched = user_ctx;
    if (type == BT_AUDIO_LE_ADV_TYPE_CSIS_RSI && bt_audio_le_unicast_client_match_rsi(type, data, data_len)) {
        *matched = true;
        return false;
    }
    return true;
}

static void bt_audio_le_csip_scan_on_adv(const esp_bt_audio_le_adv_report_t *report, const uint8_t *raw_data, size_t raw_len, void *user_ctx)
{
    if (!s_scan || s_scan->stopped || !s_scan->search_active || s_scan->connect_active || s_scan->connect_task || !bt_audio_le_unicast_client_needs_member() || s_scan->ops.peer_exists(report->addr)) {
        return;
    }

    bool matched = false;
    bt_audio_le_adv_data_parse(raw_data, raw_len, bt_audio_le_csip_scan_match_rsi, &matched);
    if (!matched) {
        return;
    }

    bt_audio_le_csip_scan_candidate_t *candidate = heap_caps_malloc(sizeof(*candidate), MALLOC_CAP_DEFAULT);
    if (!candidate) {
        ESP_LOGE(TAG, "Coordinated-set connect: no memory for candidate");
        return;
    }
    memcpy(candidate->addr, report->addr, sizeof(candidate->addr));
    candidate->addr_type = report->addr_type;
    s_scan->connect_generation = bt_audio_le_csip_coordinator_sirk_generation();
    s_scan->scan_connect_pending = true;
    s_scan->connect_active = true;
    s_scan->connect_abort = false;
    if (xTaskCreate(bt_audio_le_csip_scan_connect_task, "csip_connect", 3072, candidate, 8, &s_scan->connect_task) != pdPASS) {
        ESP_LOGE(TAG, "Coordinated-set connect: task creation failed");
        s_scan->connect_active = false;
        s_scan->scan_connect_pending = false;
        heap_caps_free(candidate);
    }
}

static void bt_audio_le_csip_scan_on_gap(const esp_ble_audio_gap_app_event_t *event, void *user_ctx)
{
    if (!s_scan || s_scan->stopped) {
        return;
    }
    switch (event->type) {
        case ESP_BLE_AUDIO_GAP_EVENT_ACL_CONNECT: {
            if (event->acl_connect.role != BT_AUDIO_LE_ROLE_CENTRAL) {
                break;
            }
            bool from_scan = s_scan->scan_connect_pending;
            uint32_t generation = s_scan->connect_generation;
            s_scan->scan_connect_pending = false;
            s_scan->connect_active = false;
            bt_audio_le_csip_scan_task_notify();
            if (event->acl_connect.status == 0 && from_scan && s_scan->ops.peer_exists(event->acl_connect.dst.val)) {
                bt_audio_le_csip_coordinator_note_scan_connect(event->acl_connect.conn_handle, generation);
            } else if (event->acl_connect.status != 0) {
                bt_audio_le_csip_coordinator_search_update();
            }
            break;
        }
        case ESP_BLE_AUDIO_GAP_EVENT_ACL_DISCONNECT:
            bt_audio_le_csip_coordinator_forget_scan_connect(event->acl_disconnect.conn_handle);
            break;
        default:
            break;
    }
}

esp_err_t bt_audio_le_csip_scan_init(const bt_audio_le_csip_scan_ops_t *ops)
{
    ESP_RETURN_ON_FALSE(ops && ops->scan_start && ops->scan_stop && ops->scan_is_running && ops->can_search && ops->peer_exists && ops->connect && ops->connect_cancel,
                        ESP_ERR_INVALID_ARG,
                        TAG,
                        "Initialize coordinated-set scan failed: invalid host operations");
    ESP_RETURN_ON_FALSE(!s_scan, ESP_ERR_INVALID_STATE, TAG, "Initialize coordinated-set scan failed: already initialized");

    s_scan = heap_caps_calloc_prefer(1, sizeof(*s_scan), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(s_scan, ESP_ERR_NO_MEM, TAG, "Initialize coordinated-set scan failed: no memory");
    s_scan->ops = *ops;

    esp_timer_create_args_t timer_args = {
        .callback = bt_audio_le_csip_scan_timer_cb,
        .name = "csip_search",
    };
    esp_err_t ret = esp_timer_create(&timer_args, &s_scan->search_timer);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Initialize coordinated-set scan failed: timer: %s", esp_err_to_name(ret));
        bt_audio_le_csip_scan_deinit();
        return ret;
    }

    bt_audio_le_event_callbacks_t callbacks = {
        .on_adv_report = bt_audio_le_csip_scan_on_adv,
        .on_gap_event = bt_audio_le_csip_scan_on_gap,
    };
    ret = bt_audio_le_event_subscribe(&callbacks, &s_scan->event_subscription);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Initialize coordinated-set scan failed: subscription: %s", esp_err_to_name(ret));
        bt_audio_le_csip_scan_deinit();
        return ret;
    }
    return ESP_OK;
}

void bt_audio_le_csip_scan_cancel_connect(void)
{
    if (!s_scan || s_scan->stopped || !s_scan->connect_active) {
        return;
    }
    s_scan->connect_abort = true;
    s_scan->connect_active = false;
    s_scan->scan_connect_pending = false;
    bt_audio_le_csip_scan_task_notify();
}

esp_err_t bt_audio_le_csip_scan_unload(void)
{
    if (!s_scan) {
        return ESP_OK;
    }
    if (s_scan->connect_task == xTaskGetCurrentTaskHandle()) {
        s_scan->connect_abort = true;
        xTaskNotifyGive(s_scan->connect_task);
        ESP_LOGW(TAG, "Deinitialize coordinated-set scan: called from connection task; retry required");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_scan->stopped) {
        return ESP_OK;
    }
    s_scan->stopped = true;
    if (s_scan->event_subscription) {
        esp_err_t subscription_ret = bt_audio_le_event_unsubscribe(s_scan->event_subscription);
        if (subscription_ret != ESP_OK) {
            return subscription_ret;
        }
        s_scan->event_subscription = NULL;
    }
    bool cancel_connect = s_scan->connect_active;
    if (s_scan->connect_task) {
        s_scan->connect_abort = true;
        xTaskNotifyGive(s_scan->connect_task);
        while (s_scan->connect_task) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (cancel_connect) {
        s_scan->ops.connect_cancel();
    }
    if (s_scan->search_timer) {
        esp_timer_stop_blocking(s_scan->search_timer, portMAX_DELAY);
        esp_timer_delete(s_scan->search_timer);
        s_scan->search_timer = NULL;
    }
    return ESP_OK;
}

esp_err_t bt_audio_le_csip_scan_deinit(void)
{
    esp_err_t ret = bt_audio_le_csip_scan_unload();
    if (ret != ESP_OK || !s_scan) {
        return ret;
    }
    heap_caps_free(s_scan);
    s_scan = NULL;
    return ESP_OK;
}
