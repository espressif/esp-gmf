/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <inttypes.h>
#include <limits.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "bt_audio_event_notify.h"
#include "bt_audio_le_discovery.h"

#define BT_AUDIO_LE_DISCOVERY_MAX_ENTRIES  8
#define BT_AUDIO_LE_DISCOVERY_NO_ENTRY     SIZE_MAX
#define BT_AUDIO_LE_DISCOVERY_NO_HANDLE    UINT16_MAX
#define BT_AUDIO_LE_DISCOVERY_TIMEOUT_MS   15000

/**
 * @brief  Discovery state retained for one LE peer
 */
typedef struct {
    uint16_t                                   conn_handle;      /*!< LE ACL handle */
    size_t                                     next_entry;       /*!< Next registry entry to execute */
    esp_bt_audio_le_service_discovery_state_t  service_state;    /*!< GATT service discovery state */
    uint32_t                                   attempted;        /*!< Capabilities included in the plan */
    uint32_t                                   available;        /*!< Available remote capabilities */
    uint32_t                                   unavailable;      /*!< Remote capabilities not found */
    uint32_t                                   failed;           /*!< Remote capabilities that failed */
    uint32_t                                   skipped;          /*!< Remote capabilities skipped for missing prerequisites */
    uint32_t                                   tmap_role_mask;   /*!< Remote ESP_BLE_AUDIO_TMAP_ROLE_* bits */
    int32_t                                    service_status;   /*!< Status of the failed service discovery */
    bool                                       used;             /*!< True while the peer slot is active */
    bool                                       plan_started;     /*!< True after capability discovery starts */
    bool                                       completion_sent;  /*!< True after aggregate completion is reported */
} bt_audio_le_discovery_peer_t;

/**
 * @brief  LE Audio profile discovery manager
 */
struct bt_audio_le_discovery {
    bt_audio_le_discovery_entry_t  entries[BT_AUDIO_LE_DISCOVERY_MAX_ENTRIES];  /*!< Registered discovery operations */
    bt_audio_le_discovery_peer_t  *peers;                                       /*!< Per-peer discovery states */
    SemaphoreHandle_t              mutex;                                       /*!< Protects registry and peer states */
    esp_timer_handle_t             timeout_timer;                               /*!< Active operation timeout */
    int64_t                        active_deadline_us;                          /*!< Active timeout deadline */
    size_t                         entry_count;                                 /*!< Number of registered operations */
    size_t                         max_peers;                                   /*!< Peer array capacity */
    size_t                         next_peer_index;                             /*!< First peer slot considered by the scheduler */
    size_t                         active_entry;                                /*!< Globally active registry entry */
    uint16_t                       active_conn_handle;                          /*!< Peer owning the active operation */
    bool                           sealed;                                      /*!< True after registration closes */
    bool                           scheduler_running;                           /*!< Prevents recursive scheduler execution */
    bool                           stopped;                                     /*!< No further operation may start */
};

static const char *TAG = "BT_AUD_LE_DISC";

static void bt_audio_le_discovery_schedule(bt_audio_le_discovery_handle_t handle);

static void bt_audio_le_discovery_timeout_cb(void *arg)
{
    bt_audio_le_discovery_handle_t handle = arg;
    uint16_t conn_handle = BT_AUDIO_LE_DISCOVERY_NO_HANDLE;
    uint32_t capabilities = 0;

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (handle->active_entry < handle->entry_count &&
        handle->active_deadline_us > 0 &&
        esp_timer_get_time() >= handle->active_deadline_us) {
        conn_handle = handle->active_conn_handle;
        capabilities = handle->entries[handle->active_entry].capabilities;
    }
    xSemaphoreGive(handle->mutex);

    if (capabilities) {
        ESP_LOGE(TAG, "Discovery timeout: conn_handle %u, capabilities 0x%08" PRIx32,
                 conn_handle, capabilities);
        bt_audio_le_discovery_entry_complete(handle, conn_handle,
                                             capabilities, ESP_ERR_TIMEOUT);
    }
}

static bt_audio_le_discovery_peer_t *bt_audio_le_discovery_peer_find_locked(
    bt_audio_le_discovery_handle_t handle, uint16_t conn_handle)
{
    for (size_t i = 0; i < handle->max_peers; i++) {
        if (handle->peers[i].used && handle->peers[i].conn_handle == conn_handle) {
            return &handle->peers[i];
        }
    }
    return NULL;
}

static void bt_audio_le_discovery_snapshot_fill_locked(
    const bt_audio_le_discovery_peer_t *peer,
    esp_bt_audio_le_remote_capability_snapshot_t *snapshot)
{
    snapshot->conn_handle = peer->conn_handle;
    snapshot->attempted = peer->attempted;
    snapshot->available = peer->available;
    snapshot->unavailable = peer->unavailable;
    snapshot->failed = peer->failed;
    snapshot->skipped = peer->skipped;
    snapshot->tmap_role_mask = peer->tmap_role_mask;
}

static bool bt_audio_le_discovery_complete_locked(
    bt_audio_le_discovery_peer_t *peer,
    esp_bt_audio_le_remote_capability_snapshot_t *snapshot)
{
    uint32_t terminal = peer->available | peer->unavailable | peer->failed | peer->skipped;
    bool service_terminal =
        peer->service_state == ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_RESOLVED || peer->service_state == ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_FAILED;

    bt_audio_le_discovery_snapshot_fill_locked(peer, snapshot);
    if (!peer->completion_sent && peer->plan_started &&
        service_terminal && terminal == peer->attempted) {
        peer->completion_sent = true;
        return true;
    }
    return false;
}

static void bt_audio_le_discovery_finish_mask(bt_audio_le_discovery_handle_t handle,
                                              uint16_t conn_handle,
                                              uint32_t mask,
                                              esp_bt_audio_le_capability_state_t state,
                                              int32_t status)
{
    for (uint32_t bit = 1; bit != 0; bit <<= 1) {
        if (mask & bit) {
            bt_audio_le_discovery_capability_update(
                handle, conn_handle, (esp_bt_audio_le_remote_capability_t)bit,
                state, status, NULL);
        }
    }
}

esp_err_t bt_audio_le_discovery_create(size_t max_peers,
                                       bt_audio_le_discovery_handle_t *handle)
{
    ESP_RETURN_ON_FALSE(max_peers > 0 && handle, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid discovery manager arguments");

    bt_audio_le_discovery_handle_t manager =
        heap_caps_calloc_prefer(1, sizeof(*manager), 2,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(manager, ESP_ERR_NO_MEM, TAG, "No memory for discovery manager");

    manager->peers = heap_caps_calloc_prefer(max_peers, sizeof(*manager->peers), 2,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                             MALLOC_CAP_DEFAULT);
    if (!manager->peers) {
        heap_caps_free(manager);
        return ESP_ERR_NO_MEM;
    }
    manager->mutex = xSemaphoreCreateMutex();
    if (!manager->mutex) {
        heap_caps_free(manager->peers);
        heap_caps_free(manager);
        return ESP_ERR_NO_MEM;
    }
    esp_timer_create_args_t timer_args = {
        .callback = bt_audio_le_discovery_timeout_cb,
        .arg = manager,
        .name = "le_disc",
    };
    esp_err_t ret = esp_timer_create(&timer_args, &manager->timeout_timer);
    if (ret != ESP_OK) {
        vSemaphoreDelete(manager->mutex);
        heap_caps_free(manager->peers);
        heap_caps_free(manager);
        return ret;
    }
    manager->max_peers = max_peers;
    manager->active_entry = BT_AUDIO_LE_DISCOVERY_NO_ENTRY;
    manager->active_conn_handle = BT_AUDIO_LE_DISCOVERY_NO_HANDLE;
    *handle = manager;
    return ESP_OK;
}

esp_err_t bt_audio_le_discovery_destroy(bt_audio_le_discovery_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
    if (handle->timeout_timer) {
        esp_err_t ret = esp_timer_stop_blocking(handle->timeout_timer, portMAX_DELAY);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Destroy discovery manager failed to stop timeout timer: %s", esp_err_to_name(ret));
            return ret;
        }
        ret = esp_timer_delete(handle->timeout_timer);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Destroy discovery manager failed to delete timeout timer: %s", esp_err_to_name(ret));
            return ret;
        }
        handle->timeout_timer = NULL;
    }
    if (handle->mutex) {
        vSemaphoreDelete(handle->mutex);
    }
    heap_caps_free(handle->peers);
    heap_caps_free(handle);
    return ESP_OK;
}

esp_err_t bt_audio_le_discovery_stop(bt_audio_le_discovery_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    handle->stopped = true;
    handle->active_entry = BT_AUDIO_LE_DISCOVERY_NO_ENTRY;
    handle->active_conn_handle = BT_AUDIO_LE_DISCOVERY_NO_HANDLE;
    handle->active_deadline_us = 0;
    xSemaphoreGive(handle->mutex);

    if (handle->timeout_timer) {
        esp_err_t ret = esp_timer_stop_blocking(handle->timeout_timer, portMAX_DELAY);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Stop discovery manager failed to stop timeout timer: %s", esp_err_to_name(ret));
            return ret;
        }
    }
    return ESP_OK;
}

esp_err_t bt_audio_le_discovery_register(bt_audio_le_discovery_handle_t handle,
                                         const bt_audio_le_discovery_entry_t *entry)
{
    ESP_RETURN_ON_FALSE(handle && entry && entry->capabilities && entry->start,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid discovery registration");

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (handle->sealed) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_INVALID_STATE;
    }
    if (handle->entry_count >= BT_AUDIO_LE_DISCOVERY_MAX_ENTRIES) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_NO_MEM;
    }
    uint32_t registered = 0;
    for (size_t i = 0; i < handle->entry_count; i++) {
        registered |= handle->entries[i].capabilities;
    }
    if ((registered & entry->capabilities) != 0 ||
        (entry->required_capabilities & entry->capabilities) != 0 ||
        (entry->required_tmap_roles != 0 &&
         (entry->required_capabilities &
          ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP)
             == 0)) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_INVALID_ARG;
    }

    size_t index = handle->entry_count;
    while (index > 0 && handle->entries[index - 1].priority > entry->priority) {
        handle->entries[index] = handle->entries[index - 1];
        index--;
    }
    handle->entries[index] = *entry;
    handle->entry_count++;
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}

esp_err_t bt_audio_le_discovery_seal(bt_audio_le_discovery_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "Discovery manager is NULL");

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (handle->sealed) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t preceding = 0;
    for (size_t i = 0; i < handle->entry_count; i++) {
        if ((handle->entries[i].required_capabilities & ~preceding) != 0) {
            xSemaphoreGive(handle->mutex);
            ESP_LOGE(TAG, "Discovery entry 0x%08" PRIx32
                          " has an unavailable or later dependency",
                     handle->entries[i].capabilities);
            return ESP_ERR_INVALID_STATE;
        }
        preceding |= handle->entries[i].capabilities;
    }
    handle->sealed = true;
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}

esp_err_t bt_audio_le_discovery_peer_add(bt_audio_le_discovery_handle_t handle,
                                         uint16_t conn_handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "Discovery manager is NULL");

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (!handle->sealed) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_INVALID_STATE;
    }
    if (bt_audio_le_discovery_peer_find_locked(handle, conn_handle)) {
        xSemaphoreGive(handle->mutex);
        return ESP_OK;
    }
    bt_audio_le_discovery_peer_t *peer = NULL;
    for (size_t i = 0; i < handle->max_peers; i++) {
        if (!handle->peers[i].used) {
            peer = &handle->peers[i];
            break;
        }
    }
    if (!peer) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_NO_MEM;
    }
    memset(peer, 0, sizeof(*peer));
    peer->used = true;
    peer->conn_handle = conn_handle;
    peer->service_state = ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_IDLE;
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}

esp_err_t bt_audio_le_discovery_peer_start(bt_audio_le_discovery_handle_t handle,
                                           uint16_t conn_handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "Discovery manager is NULL");

    uint32_t attempted = 0;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    bt_audio_le_discovery_peer_t *peer =
        bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (!peer) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_NOT_FOUND;
    }
    if (peer->plan_started) {
        xSemaphoreGive(handle->mutex);
        return ESP_OK;
    }
    for (size_t i = 0; i < handle->entry_count; i++) {
        attempted |= handle->entries[i].capabilities;
    }
    peer->attempted = attempted;
    peer->plan_started = true;
    bool service_failed = peer->service_state == ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_FAILED;
    int32_t service_status = peer->service_status;
    xSemaphoreGive(handle->mutex);

    if (service_failed) {
        bt_audio_le_discovery_finish_mask(handle, conn_handle, attempted,
                                          ESP_BT_AUDIO_LE_CAPABILITY_STATE_FAILED,
                                          service_status);
        return ESP_OK;
    }

    for (uint32_t bit = 1; bit != 0; bit <<= 1) {
        if (attempted & bit) {
            esp_bt_audio_event_le_remote_capability_st_t event = {
                .conn_handle = conn_handle,
                .capability = (esp_bt_audio_le_remote_capability_t)bit,
                .state = ESP_BT_AUDIO_LE_CAPABILITY_STATE_DISCOVERING,
            };
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITY_STATE_CHG, &event);
        }
    }
    bt_audio_le_discovery_schedule(handle);
    return ESP_OK;
}

void bt_audio_le_discovery_service_update(bt_audio_le_discovery_handle_t handle,
                                          uint16_t conn_handle,
                                          esp_bt_audio_le_service_discovery_state_t state,
                                          int32_t status)
{
    if (!handle) {
        return;
    }

    uint32_t pending = 0;
    bool discovery_complete = false;
    esp_bt_audio_le_remote_capability_snapshot_t snapshot = {0};

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    bt_audio_le_discovery_peer_t *peer =
        bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (!peer) {
        xSemaphoreGive(handle->mutex);
        return;
    }
    peer->service_state = state;
    if (state == ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_FAILED) {
        peer->service_status = status;
        uint32_t terminal = peer->available | peer->unavailable | peer->failed | peer->skipped;
        pending = peer->attempted & ~terminal;
    }
    discovery_complete = bt_audio_le_discovery_complete_locked(peer, &snapshot);
    xSemaphoreGive(handle->mutex);

    esp_bt_audio_event_le_service_discovery_st_t event = {
        .conn_handle = conn_handle,
        .state = state,
        .status = status,
    };
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_SERVICE_DISCOVERY_STATE_CHG, &event);

    if (pending) {
        bt_audio_le_discovery_finish_mask(handle, conn_handle, pending,
                                          ESP_BT_AUDIO_LE_CAPABILITY_STATE_FAILED,
                                          status);
    } else if (discovery_complete) {
        bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITIES_COMPLETE, &snapshot);
    }
    if (state == ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_RESOLVED) {
        bt_audio_le_discovery_schedule(handle);
    }
}

void bt_audio_le_discovery_capability_update(
    bt_audio_le_discovery_handle_t handle, uint16_t conn_handle,
    esp_bt_audio_le_remote_capability_t capability,
    esp_bt_audio_le_capability_state_t state, int32_t status,
    const esp_bt_audio_le_remote_capability_data_t *data)
{
    if (!handle) {
        return;
    }

    bool discovery_complete = false;
    esp_bt_audio_le_remote_capability_snapshot_t snapshot = {0};
    uint32_t bit = (uint32_t)capability;

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    bt_audio_le_discovery_peer_t *peer =
        bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (!peer || bit == 0 || (bit & (bit - 1)) != 0 ||
        (peer->attempted & bit) == 0 ||
        state < ESP_BT_AUDIO_LE_CAPABILITY_STATE_AVAILABLE ||
        state > ESP_BT_AUDIO_LE_CAPABILITY_STATE_SKIPPED) {
        xSemaphoreGive(handle->mutex);
        return;
    }
    uint32_t terminal = peer->available | peer->unavailable | peer->failed | peer->skipped;
    if (terminal & bit) {
        xSemaphoreGive(handle->mutex);
        return;
    }
    if (state == ESP_BT_AUDIO_LE_CAPABILITY_STATE_AVAILABLE) {
        peer->available |= bit;
    } else if (state == ESP_BT_AUDIO_LE_CAPABILITY_STATE_UNAVAILABLE) {
        peer->unavailable |= bit;
    } else if (state == ESP_BT_AUDIO_LE_CAPABILITY_STATE_SKIPPED) {
        peer->skipped |= bit;
    } else {
        peer->failed |= bit;
    }
    if (capability == ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP &&
        state == ESP_BT_AUDIO_LE_CAPABILITY_STATE_AVAILABLE && data) {
        peer->tmap_role_mask = data->tmap.roles;
    }
    discovery_complete = bt_audio_le_discovery_complete_locked(peer, &snapshot);
    xSemaphoreGive(handle->mutex);

    esp_bt_audio_event_le_remote_capability_st_t event = {
        .conn_handle = conn_handle,
        .capability = capability,
        .state = state,
        .status = status,
    };
    if (capability == ESP_BT_AUDIO_LE_REMOTE_CAPABILITY_TMAP &&
        state == ESP_BT_AUDIO_LE_CAPABILITY_STATE_AVAILABLE && data) {
        event.data = *data;
    }
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITY_STATE_CHG, &event);
    if (discovery_complete) {
        bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITIES_COMPLETE, &snapshot);
    }
}

void bt_audio_le_discovery_entry_complete(bt_audio_le_discovery_handle_t handle,
                                          uint16_t conn_handle,
                                          uint32_t capabilities,
                                          esp_err_t status)
{
    if (!handle) {
        return;
    }

    uint32_t pending;
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (handle->active_conn_handle != conn_handle ||
        handle->active_entry >= handle->entry_count ||
        handle->entries[handle->active_entry].capabilities != capabilities) {
        xSemaphoreGive(handle->mutex);
        return;
    }
    bt_audio_le_discovery_peer_t *peer =
        bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (!peer) {
        xSemaphoreGive(handle->mutex);
        return;
    }
    uint32_t terminal = peer->available | peer->unavailable | peer->failed | peer->skipped;
    pending = capabilities & ~terminal;
    handle->active_deadline_us = 0;
    xSemaphoreGive(handle->mutex);
    esp_timer_stop(handle->timeout_timer);

    if (pending) {
        esp_bt_audio_le_capability_state_t state;
        int32_t capability_status;
        if (status == ESP_ERR_NOT_SUPPORTED) {
            state = ESP_BT_AUDIO_LE_CAPABILITY_STATE_UNAVAILABLE;
            capability_status = 0;
        } else {
            state = ESP_BT_AUDIO_LE_CAPABILITY_STATE_FAILED;
            capability_status = status == ESP_OK ? ESP_ERR_INVALID_STATE : status;
        }
        bt_audio_le_discovery_finish_mask(handle, conn_handle, pending,
                                          state, capability_status);
    }

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    peer = bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (peer && handle->active_conn_handle == conn_handle &&
        handle->active_entry < handle->entry_count &&
        handle->entries[handle->active_entry].capabilities == capabilities) {
        peer->next_entry = handle->active_entry + 1;
        handle->active_entry = BT_AUDIO_LE_DISCOVERY_NO_ENTRY;
        handle->active_conn_handle = BT_AUDIO_LE_DISCOVERY_NO_HANDLE;
        handle->active_deadline_us = 0;
    }
    xSemaphoreGive(handle->mutex);
    bt_audio_le_discovery_schedule(handle);
}

static void bt_audio_le_discovery_entry_skip(bt_audio_le_discovery_handle_t handle,
                                             uint16_t conn_handle,
                                             uint32_t capabilities)
{
    bt_audio_le_discovery_finish_mask(handle, conn_handle, capabilities,
                                      ESP_BT_AUDIO_LE_CAPABILITY_STATE_SKIPPED, 0);

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    bt_audio_le_discovery_peer_t *peer =
        bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (peer && handle->active_conn_handle == conn_handle &&
        handle->active_entry < handle->entry_count &&
        handle->entries[handle->active_entry].capabilities == capabilities) {
        peer->next_entry = handle->active_entry + 1;
        handle->active_entry = BT_AUDIO_LE_DISCOVERY_NO_ENTRY;
        handle->active_conn_handle = BT_AUDIO_LE_DISCOVERY_NO_HANDLE;
        handle->active_deadline_us = 0;
    }
    xSemaphoreGive(handle->mutex);
}

static void bt_audio_le_discovery_schedule(bt_audio_le_discovery_handle_t handle)
{
    if (!handle) {
        return;
    }

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (handle->stopped || handle->scheduler_running) {
        xSemaphoreGive(handle->mutex);
        return;
    }
    handle->scheduler_running = true;
    xSemaphoreGive(handle->mutex);

    while (true) {
        bt_audio_le_discovery_entry_t entry = {0};
        uint16_t conn_handle = BT_AUDIO_LE_DISCOVERY_NO_HANDLE;
        bool skip = false;

        xSemaphoreTake(handle->mutex, portMAX_DELAY);
        if (handle->stopped || handle->active_entry != BT_AUDIO_LE_DISCOVERY_NO_ENTRY) {
            handle->scheduler_running = false;
            xSemaphoreGive(handle->mutex);
            return;
        }

        bt_audio_le_discovery_peer_t *peer = NULL;
        for (size_t offset = 0; offset < handle->max_peers; offset++) {
            size_t index = (handle->next_peer_index + offset) % handle->max_peers;
            if (handle->peers[index].used && handle->peers[index].plan_started &&
                !handle->peers[index].completion_sent &&
                handle->peers[index].service_state == ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_RESOLVED &&
                handle->peers[index].next_entry < handle->entry_count) {
                peer = &handle->peers[index];
                handle->next_peer_index = (index + 1) % handle->max_peers;
                break;
            }
        }
        if (!peer) {
            handle->scheduler_running = false;
            xSemaphoreGive(handle->mutex);
            return;
        }

        size_t entry_index = peer->next_entry;
        entry = handle->entries[entry_index];
        conn_handle = peer->conn_handle;
        skip = (peer->available & entry.required_capabilities) != entry.required_capabilities || (peer->tmap_role_mask & entry.required_tmap_roles) != entry.required_tmap_roles;
        handle->active_entry = entry_index;
        handle->active_conn_handle = conn_handle;
        xSemaphoreGive(handle->mutex);

        if (skip) {
            bt_audio_le_discovery_entry_skip(handle, conn_handle,
                                             entry.capabilities);
            continue;
        }

        esp_err_t ret = entry.start(conn_handle, entry.user_ctx);
        if (ret != ESP_OK) {
            bt_audio_le_discovery_entry_complete(handle, conn_handle,
                                                 entry.capabilities, ret);
            continue;
        }

        xSemaphoreTake(handle->mutex, portMAX_DELAY);
        bool still_active = handle->active_conn_handle == conn_handle && handle->active_entry < handle->entry_count && handle->entries[handle->active_entry].capabilities == entry.capabilities;
        if (still_active) {
            uint32_t timeout_ms = entry.timeout_ms                  ?
                                                   entry.timeout_ms :
                                                   BT_AUDIO_LE_DISCOVERY_TIMEOUT_MS;
            handle->active_deadline_us =
                esp_timer_get_time() + (int64_t)timeout_ms * 1000;
            esp_err_t timer_ret =
                esp_timer_start_once(handle->timeout_timer,
                                     (uint64_t)timeout_ms * 1000);
            handle->scheduler_running = false;
            xSemaphoreGive(handle->mutex);
            if (timer_ret != ESP_OK) {
                ESP_LOGE(TAG, "Start discovery timeout failed: %s",
                         esp_err_to_name(timer_ret));
                bt_audio_le_discovery_entry_complete(
                    handle, conn_handle, entry.capabilities, timer_ret);
            }
            return;
        }
        xSemaphoreGive(handle->mutex);
    }
}

void bt_audio_le_discovery_peer_remove(bt_audio_le_discovery_handle_t handle,
                                       uint16_t conn_handle,
                                       int32_t reason)
{
    if (!handle) {
        return;
    }

    bool plan_started;
    esp_bt_audio_le_service_discovery_state_t service_state;
    uint32_t pending;

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    bt_audio_le_discovery_peer_t *peer =
        bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (!peer) {
        xSemaphoreGive(handle->mutex);
        return;
    }
    plan_started = peer->plan_started;
    service_state = peer->service_state;
    uint32_t terminal = peer->available | peer->unavailable | peer->failed | peer->skipped;
    pending = peer->attempted & ~terminal;
    xSemaphoreGive(handle->mutex);

    if (plan_started &&
        service_state != ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_RESOLVED &&
        service_state != ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_FAILED) {
        bt_audio_le_discovery_service_update(handle, conn_handle,
                                             ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_FAILED,
                                             reason);
    } else if (pending) {
        bt_audio_le_discovery_finish_mask(handle, conn_handle, pending,
                                          ESP_BT_AUDIO_LE_CAPABILITY_STATE_FAILED,
                                          reason);
    }

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    bool stop_timeout = handle->active_conn_handle == conn_handle;
    peer = bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (peer) {
        memset(peer, 0, sizeof(*peer));
    }
    if (stop_timeout) {
        handle->active_entry = BT_AUDIO_LE_DISCOVERY_NO_ENTRY;
        handle->active_conn_handle = BT_AUDIO_LE_DISCOVERY_NO_HANDLE;
        handle->active_deadline_us = 0;
    }
    xSemaphoreGive(handle->mutex);
    if (stop_timeout) {
        esp_timer_stop(handle->timeout_timer);
    }
    bt_audio_le_discovery_schedule(handle);
}

esp_err_t bt_audio_le_discovery_get_snapshot(
    bt_audio_le_discovery_handle_t handle, uint16_t conn_handle,
    esp_bt_audio_le_remote_capability_snapshot_t *snapshot)
{
    ESP_RETURN_ON_FALSE(handle && snapshot, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid capability snapshot query");

    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    bt_audio_le_discovery_peer_t *peer =
        bt_audio_le_discovery_peer_find_locked(handle, conn_handle);
    if (!peer) {
        xSemaphoreGive(handle->mutex);
        return ESP_ERR_NOT_FOUND;
    }
    bt_audio_le_discovery_snapshot_fill_locked(peer, snapshot);
    xSemaphoreGive(handle->mutex);
    return ESP_OK;
}
