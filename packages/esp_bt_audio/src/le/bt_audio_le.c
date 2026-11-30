/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdatomic.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_bt_hub_le.h"
#if CONFIG_BT_BLE_ENABLED
#include "esp_gap_ble_api.h"
#elif CONFIG_BT_NIMBLE_ENABLED
#include "host/ble_gap.h"
#endif  /* CONFIG_BT_BLE_ENABLED */

#include "esp_ble_audio_bap_api.h"
#include "esp_ble_audio_common_api.h"
#include "esp_ble_audio_defs.h"
#if CONFIG_BT_NIMBLE_ENABLED
#include "host/ble_gatt.h"
#endif  /* CONFIG_BT_NIMBLE_ENABLED */

#include "esp_bt_audio_le.h"
#include "bt_audio_le_adv_builder.h"
#include "bt_audio_le_adv_report.h"
#include "bt_audio_le_cap.h"
#include "bt_audio_event_notify.h"
#include "bt_audio_le.h"
#if CONFIG_BT_BAP_BROADCAST_SINK
#include "bt_audio_le_broadcast_sink.h"
#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */
#if CONFIG_BT_BAP_BROADCAST_SOURCE
#include "bt_audio_le_broadcast_source.h"
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
#include "bt_audio_le_csip_coordinator.h"
#include "bt_audio_le_csip_scan.h"
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
#include "bt_audio_le_event_dispatcher.h"
#if CONFIG_BT_TBS_CLIENT
#include "bt_audio_le_ccp.h"
#endif  /* CONFIG_BT_TBS_CLIENT */
#if CONFIG_BT_MCC
#include "bt_audio_le_mcc.h"
#endif  /* CONFIG_BT_MCC */
#include "bt_audio_le_tmap.h"

extern esp_bt_hub_client_handle_t esp_bt_audio_host_client(void);

#define BT_AUDIO_LE_ADV_BUFFER_SIZE          128
#define BT_AUDIO_LE_SCAN_TIMEOUT_MS          10000
#define BT_AUDIO_LE_MAX_CONNECTIONS          2
#define BT_AUDIO_LE_MAX_EVENT_SUBSCRIPTIONS  8
#define BT_AUDIO_LE_ADV_PROP_CONNECTABLE     0x0001U
#define BT_AUDIO_LE_PHY_1M                   1
#define BT_AUDIO_LE_PHY_2M                   2
#define BT_AUDIO_LE_ROLE_CENTRAL             0x00
#define BT_AUDIO_LE_ROLE_PERIPHERAL          0x01
#define BT_AUDIO_OWN_ADDR_PUBLIC             0x00
#define BT_AUDIO_ERR_REM_USER_CONN_TERM      0x13
#define BT_AUDIO_ADV_ITVL_MS(t)              ((t) * 1000 / 625)
#define BT_AUDIO_LE_DISCONNECT_WAIT_MS       100
#define BT_AUDIO_LE_DISCONNECT_WAIT_LOOPS    10

/**
 * @brief  State of one connected LE Audio peer.
 */
typedef struct {
    uint8_t   addr[6];                   /*!< Peer identity address */
    uint16_t  conn_handle;               /*!< LE ACL connection handle */
    bool      used                 : 1;  /*!< True while the slot is in use */
    bool      security_established : 1;  /*!< Security has been established */
    bool      mtu_exchanged        : 1;  /*!< ATT MTU exchange has completed */
    bool      gatt_disc_started    : 1;  /*!< GATT discovery has been started */
    bool      gatt_ready           : 1;  /*!< GATT discovery has completed */
    bool      discovery_failed     : 1;  /*!< Service discovery failed and is not retried on this connection */
} bt_audio_le_peer_t;

typedef _Atomic(bt_audio_le_event_dispatcher_handle_t) bt_audio_le_event_dispatcher_atomic_t;

/**
 * @brief  Runtime context for the LE Audio coordinator.
 */
typedef struct {
    esp_ble_audio_start_info_t             start_info;                             /*!< Common BLE Audio start parameters */
    bt_audio_le_adv_builder_t              adv_builder;                            /*!< Extended advertising data builder */
    uint8_t                                adv_data[BT_AUDIO_LE_ADV_BUFFER_SIZE];  /*!< Extended advertising data buffer */
    uint8_t                                connect_target[6];                      /*!< Pending connection target address */
    esp_bt_hub_gap_sub_handle_t            gap_sub;                                /*!< BLE GAP subscription for LE Audio */
    esp_bt_hub_le_scan_handle_t            scan_lease;                             /*!< Owned external LE scan lease */
    esp_bt_hub_le_ext_adv_handle_t         ext_adv;                                /*!< Owned extended-advertising instance */
    bt_audio_le_discovery_handle_t         discovery;                              /*!< Registered profile discovery manager */
    bt_audio_le_event_dispatcher_atomic_t  event_dispatcher;                       /*!< LE event dispatcher */
    atomic_size_t                          event_dispatcher_readers;               /*!< Tasks holding the dispatcher */
    bt_audio_le_cap_handle_t               cap;                                    /*!< Loaded CAP role lifecycle */
    bt_audio_le_tmap_handle_t              tmap;                                   /*!< Loaded TMAP lifecycle context */
    bt_audio_le_peer_t                     peers[BT_AUDIO_LE_MAX_CONNECTIONS];     /*!< Connected LE peers */
    uint16_t                               primary_conn_handle;                    /*!< Primary LE ACL connection handle */
    bool                                   scan_running;                           /*!< True when GAP discovery is active */
    bool                                   scan_user_visible;                      /*!< Scan was started by the application */
    bool                                   started;                                /*!< Common BLE Audio layer started */
    bool                                   common_inited;                          /*!< esp_ble_audio_common_init succeeded */
    bool                                   adv_configured;                         /*!< Extended advertising set configured */
    bool                                   adv_enabled;                            /*!< Extended advertising may run */
    bool                                   adv_running;                            /*!< Extended advertising is running */
    bool                                   periodic_adv_running;                   /*!< Periodic advertising is running */
    bool                                   connect_pending;                        /*!< LE ACL connection attempt is pending */
    bool                                   closing;                                /*!< Deinit in progress; suppress internal scan restarts */
    SemaphoreHandle_t                      connect_mutex;                          /*!< Protects the pending connection state */
    SemaphoreHandle_t                      peer_mutex;                             /*!< Protects connected peer slots */
    esp_bt_audio_le_cfg_t                  cfg;                                    /*!< Cached user configuration */
} bt_audio_le_ctx_t;

static const char *TAG = "BT_AUD_LE";
static bt_audio_le_ctx_t *s_le;
static esp_err_t bt_audio_le_stop_scan_ex(bool resume_csip);

static bool bt_audio_le_cap_module_loaded(bt_audio_le_cap_module_t module)
{
    return s_le && bt_audio_le_cap_has_module(s_le->cap, module);
}

static bool bt_audio_le_connect_pending_claim(void)
{
    bool claimed = false;

    xSemaphoreTake(s_le->connect_mutex, portMAX_DELAY);
    if (!s_le->connect_pending) {
        s_le->connect_pending = true;
        claimed = true;
    }
    xSemaphoreGive(s_le->connect_mutex);
    return claimed;
}

static void bt_audio_le_connect_pending_release(void)
{
    xSemaphoreTake(s_le->connect_mutex, portMAX_DELAY);
    s_le->connect_pending = false;
    xSemaphoreGive(s_le->connect_mutex);
}

static void bt_audio_le_start_gatt_disc(bt_audio_le_peer_t *peer, uint16_t conn_handle);

static bt_audio_le_peer_t *bt_audio_le_peer_find(uint16_t conn_handle)
{
    if (!s_le) {
        return NULL;
    }
    for (size_t i = 0; i < BT_AUDIO_LE_MAX_CONNECTIONS; i++) {
        if (s_le->peers[i].used && s_le->peers[i].conn_handle == conn_handle) {
            return &s_le->peers[i];
        }
    }
    return NULL;
}

static bt_audio_le_peer_t *bt_audio_le_peer_find_addr(const uint8_t addr[6])
{
    if (!s_le || !addr) {
        return NULL;
    }
    for (size_t i = 0; i < BT_AUDIO_LE_MAX_CONNECTIONS; i++) {
        if (s_le->peers[i].used && memcmp(s_le->peers[i].addr, addr, sizeof(s_le->peers[i].addr)) == 0) {
            return &s_le->peers[i];
        }
    }
    return NULL;
}

static bt_audio_le_peer_t *bt_audio_le_peer_alloc(uint16_t conn_handle, const uint8_t addr[6])
{
    bt_audio_le_peer_t *peer = NULL;

    xSemaphoreTake(s_le->peer_mutex, portMAX_DELAY);
    for (size_t i = 0; i < BT_AUDIO_LE_MAX_CONNECTIONS; i++) {
        if (s_le->peers[i].used && s_le->peers[i].conn_handle == conn_handle) {
            peer = &s_le->peers[i];
            break;
        }
        if (!peer && !s_le->peers[i].used) {
            peer = &s_le->peers[i];
        }
    }
    if (peer && !peer->used) {
        memset(peer, 0, sizeof(*peer));
        peer->used = true;
        peer->conn_handle = conn_handle;
        if (addr) {
            memcpy(peer->addr, addr, sizeof(peer->addr));
        }
    }
    xSemaphoreGive(s_le->peer_mutex);
    return peer;
}

static size_t bt_audio_le_peer_count(void)
{
    size_t count = 0;
    for (size_t i = 0; s_le && i < BT_AUDIO_LE_MAX_CONNECTIONS; i++) {
        count += s_le->peers[i].used;
    }
    return count;
}

static void bt_audio_le_service_discovery_update(uint16_t conn_handle,
                                                 esp_bt_audio_le_service_discovery_state_t state,
                                                 int32_t status)
{
    if (s_le && s_le->discovery) {
        bt_audio_le_discovery_service_update(s_le->discovery, conn_handle,
                                             state, status);
    }
}

static void bt_audio_le_service_discovery_fail(uint16_t conn_handle, int32_t status)
{
    bt_audio_le_peer_t *peer = bt_audio_le_peer_find(conn_handle);
    if (peer) {
        peer->discovery_failed = true;
    }
    bt_audio_le_service_discovery_update(conn_handle, ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_FAILED, status);
}

void bt_audio_le_remote_capability_update_with_data(
    uint16_t conn_handle, esp_bt_audio_le_remote_capability_t capability, esp_bt_audio_le_capability_state_t state, int32_t status, const esp_bt_audio_le_remote_capability_data_t *data)
{
    if (!s_le || !s_le->discovery) {
        return;
    }
    bt_audio_le_discovery_capability_update(s_le->discovery, conn_handle, capability, state, status, data);
}

void bt_audio_le_remote_capability_update(uint16_t conn_handle, esp_bt_audio_le_remote_capability_t capability,
                                          esp_bt_audio_le_capability_state_t state, int32_t status)
{
    bt_audio_le_remote_capability_update_with_data(conn_handle, capability, state, status, NULL);
}

esp_err_t bt_audio_le_profile_discovery_register(const bt_audio_le_discovery_entry_t *entry)
{
    ESP_RETURN_ON_FALSE(s_le && s_le->discovery, ESP_ERR_INVALID_STATE,
                        TAG, "LE discovery manager is not initialized");
    return bt_audio_le_discovery_register(s_le->discovery, entry);
}

void bt_audio_le_profile_discovery_complete(uint16_t conn_handle,
                                            uint32_t capabilities,
                                            esp_err_t status)
{
    if (s_le && s_le->discovery) {
        bt_audio_le_discovery_entry_complete(s_le->discovery, conn_handle,
                                             capabilities, status);
    }
}

static void bt_audio_le_event_dispatcher_dispatch_adv_safe(const esp_bt_audio_le_adv_report_t *report,
                                                           const uint8_t *raw_data, size_t raw_len)
{
    bt_audio_le_ctx_t *ctx = s_le;
    if (!ctx) {
        return;
    }
    atomic_fetch_add(&ctx->event_dispatcher_readers, 1);
    bt_audio_le_event_dispatcher_handle_t dispatcher = atomic_load(&ctx->event_dispatcher);
    if (dispatcher) {
        bt_audio_le_event_dispatcher_dispatch_adv(dispatcher, report, raw_data, raw_len);
    }
    atomic_fetch_sub(&ctx->event_dispatcher_readers, 1);
}

static void bt_audio_le_event_dispatcher_dispatch_gap_safe(const esp_ble_audio_gap_app_event_t *event)
{
    bt_audio_le_ctx_t *ctx = s_le;
    if (!ctx) {
        return;
    }
    atomic_fetch_add(&ctx->event_dispatcher_readers, 1);
    bt_audio_le_event_dispatcher_handle_t dispatcher = atomic_load(&ctx->event_dispatcher);
    if (dispatcher) {
        bt_audio_le_event_dispatcher_dispatch_gap(dispatcher, event);
    }
    atomic_fetch_sub(&ctx->event_dispatcher_readers, 1);
}

esp_err_t bt_audio_le_event_subscribe(const bt_audio_le_event_callbacks_t *callbacks,
                                      bt_audio_le_event_subscription_t *out_subscription)
{
    if (out_subscription) {
        *out_subscription = NULL;
    }
    bt_audio_le_event_dispatcher_handle_t dispatcher = s_le ? atomic_load(&s_le->event_dispatcher) : NULL;
    ESP_RETURN_ON_FALSE(dispatcher, ESP_ERR_INVALID_STATE, TAG,
                        "Subscribe events failed: LE Audio is not initialized");
    return bt_audio_le_event_dispatcher_subscribe(dispatcher, callbacks, out_subscription);
}

esp_err_t bt_audio_le_event_unsubscribe(bt_audio_le_event_subscription_t subscription)
{
    return bt_audio_le_event_dispatcher_unsubscribe(subscription);
}

static esp_err_t bt_audio_le_start_periodic_adv(void)
{
#if CONFIG_BT_BAP_BROADCAST_SOURCE
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    if (!bt_audio_le_cap_module_loaded(BT_AUDIO_LE_CAP_MODULE_BROADCAST_SOURCE) || s_le->periodic_adv_running) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(bt_audio_le_broadcast_source_start_advertising(s_le->ext_adv),
                        TAG, "Failed to start broadcast source periodic advertising");
    s_le->periodic_adv_running = true;
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */
    return ESP_OK;
}

static esp_err_t bt_audio_le_stop_periodic_adv(void)
{
#if CONFIG_BT_BAP_BROADCAST_SOURCE
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    if (!bt_audio_le_cap_module_loaded(BT_AUDIO_LE_CAP_MODULE_BROADCAST_SOURCE) || !s_le->periodic_adv_running) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(
        bt_audio_le_broadcast_source_stop_advertising(s_le->ext_adv),
        TAG, "Failed to stop broadcast source periodic advertising");
    s_le->periodic_adv_running = false;
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */
    return ESP_OK;
}

static esp_err_t bt_audio_le_stop_ext_adv(void)
{
    if (!s_le->adv_running) {
        return ESP_OK;
    }

    esp_err_t err = esp_bt_hub_le_ext_adv_stop(s_le->ext_adv);
    if (err == ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Extended advertising is already stopped");
        s_le->adv_running = false;
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to stop extended advertising: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }
    s_le->adv_running = false;
    return ESP_OK;
}

static esp_err_t bt_audio_le_start_ext_adv(void)
{
    esp_bt_hub_le_ext_adv_params_t params = {0};
    size_t adv_len = 0;
    esp_err_t err;

    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    if (s_le->adv_running) {
        return ESP_OK;
    }

#if CONFIG_BT_BAP_BROADCAST_SOURCE
    params.connectable =
        !bt_audio_le_broadcast_source_uses_nonconnectable_advertising();
#else
    params.connectable = true;
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */
    params.scannable = false;
    params.legacy_pdu = false;
    params.own_addr_type = BT_AUDIO_OWN_ADDR_PUBLIC;
    params.primary_phy = BT_AUDIO_LE_PHY_1M;
    params.secondary_phy = BT_AUDIO_LE_PHY_2M;
    params.tx_power = ESP_BT_HUB_LE_EXT_ADV_TX_POWER_NO_PREFERENCE;
    params.sid = 0;
    params.itvl_min = BT_AUDIO_ADV_ITVL_MS(200);
    params.itvl_max = BT_AUDIO_ADV_ITVL_MS(200);

    if (!s_le->adv_configured) {
        err = esp_bt_hub_le_ext_adv_configure(s_le->ext_adv, &params);
        ESP_RETURN_ON_FALSE(err == ESP_OK, ESP_FAIL, TAG, "Failed to configure extended advertising");

        ESP_RETURN_ON_ERROR(bt_audio_le_adv_builder_get_buffer(s_le->adv_builder, s_le->adv_data,
                                                               sizeof(s_le->adv_data), &adv_len),
                            TAG, "Failed to build extended advertising data");

        err = esp_bt_hub_le_ext_adv_set_data(s_le->ext_adv, s_le->adv_data, adv_len);
        ESP_RETURN_ON_FALSE(err == ESP_OK, ESP_FAIL, TAG, "Failed to set extended advertising data");
        s_le->adv_configured = true;
    }

    err = esp_bt_hub_le_ext_adv_start(s_le->ext_adv, 0, 0);
    ESP_RETURN_ON_FALSE(err == ESP_OK, ESP_FAIL, TAG, "Failed to start extended advertising");
    s_le->adv_running = true;
    return ESP_OK;
}

static esp_err_t bt_audio_le_start_adv(void)
{
    ESP_RETURN_ON_ERROR(bt_audio_le_start_ext_adv(), TAG, "Failed to start LE advertising");

    esp_err_t err = bt_audio_le_start_periodic_adv();
    if (err != ESP_OK) {
        bt_audio_le_stop_ext_adv();
        ESP_LOGE(TAG, "Failed to start LE periodic advertising: %s", esp_err_to_name(err));
        return err;
    }
    return ESP_OK;
}

static void bt_audio_le_start_adv_if_enabled(void)
{
    if (!s_le || !s_le->started || !s_le->adv_enabled) {
        return;
    }

    esp_err_t ret = bt_audio_le_start_adv();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Failed to restart LE advertising: %s", esp_err_to_name(ret));
    }
}

esp_err_t esp_bt_audio_le_set_advertising(bool enable)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    ESP_RETURN_ON_FALSE(s_le->started, ESP_ERR_INVALID_STATE, TAG, "LE Audio not started");

    s_le->adv_enabled = enable;
    if (enable) {
        return bt_audio_le_start_adv();
    }

    ESP_RETURN_ON_ERROR(bt_audio_le_stop_periodic_adv(), TAG, "Failed to stop LE periodic advertising");
    return bt_audio_le_stop_ext_adv();
}

esp_err_t esp_bt_audio_le_is_advertising(bool *is_advertising)
{
    ESP_RETURN_ON_FALSE(is_advertising != NULL, ESP_ERR_INVALID_ARG, TAG, "Invalid argument: is_advertising is NULL");
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    ESP_RETURN_ON_FALSE(s_le->started, ESP_ERR_INVALID_STATE, TAG, "LE Audio not started");

    *is_advertising = s_le->adv_running;
    return ESP_OK;
}

static esp_err_t bt_audio_le_scan_lease_release(void)
{
    esp_err_t ret;

    if (!s_le || !s_le->scan_lease) {
        return ESP_OK;
    }
    ret = esp_bt_hub_le_external_scan_release(s_le->scan_lease);
    if (ret == ESP_OK) {
        s_le->scan_lease = NULL;
        return ESP_OK;
    }
    if (ret == ESP_ERR_INVALID_ARG) {
        ESP_LOGW(TAG, "LE scan lease is stale; dropping local handle");
        s_le->scan_lease = NULL;
        return ESP_OK;
    }
    return ret;
}

static void bt_audio_le_scan_lease_release_logged(void)
{
    esp_err_t ret = bt_audio_le_scan_lease_release();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to release LE scan lease: %s", esp_err_to_name(ret));
    }
}

static esp_err_t bt_audio_le_scan_lease_acquire(void)
{
    if (!s_le) {
        ESP_LOGE(TAG, "Acquire LE scan lease failed: LE Audio not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_le->scan_lease) {
        ESP_LOGE(TAG, "Acquire LE scan lease failed: lease is already held");
        return ESP_ERR_INVALID_STATE;
    }
    return esp_bt_hub_le_external_scan_acquire(esp_bt_audio_host_client(), &s_le->scan_lease);
}

static esp_err_t bt_audio_le_scan_state_clear(void)
{
    ESP_RETURN_ON_ERROR(bt_audio_le_scan_lease_release(), TAG, "Failed to release LE scan lease");
    s_le->scan_running = false;
    s_le->scan_user_visible = false;
    return ESP_OK;
}

static esp_err_t bt_audio_le_ext_scan_start(uint8_t own_addr_type, bool filter_duplicates, uint32_t timeout_ms)
{
    esp_bt_hub_le_ext_scan_params_t scan = {
        .passive = true,
        .filter_duplicates = filter_duplicates,
        .interval = 160,
        .window = 160,
        .duration_ms = timeout_ms,
        .own_addr_type = own_addr_type,
        .phy_mask = ESP_BT_HUB_LE_PHY_1M_MASK,
    };
    return esp_bt_hub_le_ext_scan_start(s_le->scan_lease, &scan);
}

esp_err_t esp_bt_audio_le_scan_start(uint32_t timeout_ms)
{
    uint8_t own_addr_type = 0;

    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    ESP_RETURN_ON_FALSE(!s_le->scan_running, ESP_ERR_INVALID_STATE, TAG, "Scan already running");

    if (timeout_ms == 0) {
        timeout_ms = BT_AUDIO_LE_SCAN_TIMEOUT_MS;
    }

    esp_err_t ret = bt_audio_le_scan_lease_acquire();
    if (ret != ESP_OK) {
        return ret;
    }

    ret = esp_bt_hub_le_id_infer_auto(1, &own_addr_type);
    if (ret != ESP_OK) {
        bt_audio_le_scan_lease_release_logged();
        ESP_LOGE(TAG, "Failed to infer own addr type");
        return ESP_FAIL;
    }

    ret = bt_audio_le_ext_scan_start(own_addr_type, true, timeout_ms);
    if (ret != ESP_OK) {
        bt_audio_le_scan_lease_release_logged();
        ESP_LOGE(TAG, "Failed to start scan");
        return ESP_FAIL;
    }

    s_le->scan_running = true;
    s_le->scan_user_visible = true;
    return ESP_OK;
}

esp_err_t esp_bt_audio_le_connect(uint8_t addr_type, const uint8_t *bt_dev_addr, uint32_t timeout_ms)
{
    esp_bt_hub_le_conn_params_t conn_params = {0};
    esp_bt_hub_le_connect_params_t params = {0};
    uint8_t own_addr_type = 0;

    ESP_RETURN_ON_FALSE(s_le && bt_dev_addr, ESP_ERR_INVALID_ARG, TAG, "Invalid connect args");

    int local_privacy = (addr_type == 1);
    esp_err_t ret = esp_bt_hub_le_id_infer_auto(local_privacy, &own_addr_type);
    ESP_RETURN_ON_FALSE(ret == ESP_OK, ESP_FAIL, TAG, "Failed to infer own addr type");

    conn_params.scan_itvl = 0x0010;
    conn_params.scan_window = 0x0010;
    conn_params.itvl_min = 0x0018;
    conn_params.itvl_max = 0x0018;
    conn_params.latency = 0;
    conn_params.supervision_timeout = 400;
    conn_params.min_ce_len = 0;
    conn_params.max_ce_len = 0;

    if (s_le->scan_running || s_le->scan_lease) {
        ret = bt_audio_le_stop_scan_ex(false);
        ESP_RETURN_ON_ERROR(ret, TAG, "Failed to stop LE scan before connect");
    }
    bt_audio_le_stop_ext_adv();

    params.own_addr_type = own_addr_type;
    params.peer_addr_type = addr_type;
    memcpy(params.peer, bt_dev_addr, sizeof(params.peer));
    params.timeout_ms = timeout_ms ? timeout_ms : BT_AUDIO_LE_SCAN_TIMEOUT_MS;
#if CONFIG_BT_BLUEDROID_ENABLED
    params.gattc_if = esp_ble_audio_bluedroid_get_gattc_if();
#endif  /* CONFIG_BT_BLUEDROID_ENABLED */
    params.conn_params = &conn_params;
    params.phy_mask = ESP_BT_HUB_LE_PHY_1M_MASK;
    ESP_RETURN_ON_FALSE(bt_audio_le_connect_pending_claim(), ESP_ERR_INVALID_STATE, TAG,
                        "LE connect already pending");
    memcpy(s_le->connect_target, bt_dev_addr, sizeof(s_le->connect_target));
    ret = esp_bt_hub_le_connect(&params);
    if (ret != ESP_OK) {
        bt_audio_le_connect_pending_release();
        ESP_LOGE(TAG, "Connect failed: %s", esp_err_to_name(ret));
        bt_audio_le_start_adv_if_enabled();
        return ESP_FAIL;
    }
    esp_bt_audio_event_le_peer_st_t event = {
        .state = ESP_BT_AUDIO_LE_PEER_STATE_CONNECTING,
        .conn_handle = UINT16_MAX,
    };
    memcpy(event.addr, bt_dev_addr, sizeof(event.addr));
    bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG, &event);
    return ESP_OK;
}

static void bt_audio_le_try_start_gatt_disc(uint16_t conn_handle)
{
    bt_audio_le_peer_t *peer = bt_audio_le_peer_find(conn_handle);
    if (!s_le || !peer || peer->discovery_failed || !peer->security_established || !peer->mtu_exchanged) {
        return;
    }
    bt_audio_le_start_gatt_disc(peer, conn_handle);
}

#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
esp_err_t esp_bt_audio_le_unicast_start(void)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    return bt_audio_le_cap_initiator_unicast_start(s_le->cap, s_le->primary_conn_handle);
}

esp_err_t esp_bt_audio_le_unicast_stop(void)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    return bt_audio_le_cap_initiator_unicast_stop(s_le->cap);
}
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */

static esp_err_t bt_audio_le_scan_stopped(void)
{
    ESP_RETURN_ON_ERROR(bt_audio_le_scan_state_clear(), TAG, "Failed to clear stopped LE scan");
    bt_audio_le_cap_initiator_on_scan_stopped(s_le ? s_le->cap : NULL);
    return ESP_OK;
}

static void bt_audio_le_scan_finished(void)
{
    if (!s_le || !s_le->scan_running) {
        return;
    }
    esp_err_t ret = bt_audio_le_scan_stopped();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Handle LE scan completion failed: %s", esp_err_to_name(ret));
    }
}

static esp_err_t bt_audio_le_stop_scan_ex(bool resume_csip)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");

    if (!s_le->scan_running && !s_le->scan_lease) {
        return ESP_OK;
    }
    if (s_le->scan_running) {
        if (!s_le->scan_lease) {
            ESP_LOGE(TAG, "Stop scan failed: LE scan lease is missing");
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t err = esp_bt_hub_le_ext_scan_stop(s_le->scan_lease);
        if (err == ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "LE scan lease is not held by the host");
            s_le->scan_lease = NULL;
        } else if (err != ESP_OK) {
            ESP_LOGE(TAG, "Stop scan failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    if (resume_csip) {
        return bt_audio_le_scan_stopped();
    }
    return bt_audio_le_scan_state_clear();
}

esp_err_t esp_bt_audio_le_scan_stop(void)
{
    return bt_audio_le_stop_scan_ex(true);
}

#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
static esp_err_t bt_audio_le_internal_scan_start(uint32_t timeout_ms)
{
    uint8_t own_addr_type = 0;

    ESP_RETURN_ON_FALSE(s_le && !s_le->scan_running && !s_le->closing, ESP_ERR_INVALID_STATE,
                        TAG, "Start internal scan failed: scan is active or closing");
    bt_audio_le_stop_ext_adv();
    esp_err_t ret = bt_audio_le_scan_lease_acquire();
    if (ret != ESP_OK) {
        return ret;
    }
    ret = esp_bt_hub_le_id_infer_auto(1, &own_addr_type);
    if (ret != ESP_OK) {
        bt_audio_le_scan_lease_release_logged();
        ESP_LOGE(TAG, "Start internal scan failed: infer own address type");
        return ESP_FAIL;
    }
    ret = bt_audio_le_ext_scan_start(own_addr_type, false, timeout_ms);
    if (ret != ESP_OK) {
        bt_audio_le_scan_lease_release_logged();
        ESP_LOGE(TAG, "Start internal scan failed: host scan start");
        return ESP_FAIL;
    }
    s_le->scan_running = true;
    s_le->scan_user_visible = false;
    return ESP_OK;
}

static esp_err_t bt_audio_le_internal_scan_stop(void)
{
    if (!s_le || !s_le->scan_running || s_le->scan_user_visible) {
        return ESP_OK;
    }
    return bt_audio_le_stop_scan_ex(false);
}

static bool bt_audio_le_scan_is_running(void)
{
    return s_le && s_le->scan_running;
}

static bool bt_audio_le_csip_can_search(void)
{
    size_t peer_count = bt_audio_le_peer_count();
    return s_le && peer_count > 0 &&
           peer_count < BT_AUDIO_LE_MAX_CONNECTIONS;
}

static bool bt_audio_le_peer_addr_exists(const uint8_t addr[6])
{
    return bt_audio_le_peer_find_addr(addr) != NULL;
}

static bool bt_audio_le_peer_gatt_ready(uint16_t conn_handle)
{
    bt_audio_le_peer_t *peer = bt_audio_le_peer_find(conn_handle);
    return peer && peer->gatt_ready;
}
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */

static void bt_audio_le_start_gatt_disc(bt_audio_le_peer_t *peer, uint16_t conn_handle)
{
    if (peer && (peer->gatt_disc_started || peer->gatt_ready)) {
        return;
    }

    esp_err_t ret = esp_ble_audio_gattc_disc_start(conn_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start GATT discovery: %s", esp_err_to_name(ret));
        if (peer) {
            bt_audio_le_service_discovery_fail(conn_handle, ret);
        }
        return;
    }

    if (peer) {
        peer->gatt_disc_started = true;
        bt_audio_le_service_discovery_update(conn_handle,
                                             ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_DISCOVERING, 0);
    }
    ESP_LOGI(TAG, "Start discovering GATT services on conn_handle %u", conn_handle);
}

static void bt_audio_le_iso_gap_cb(esp_ble_audio_gap_app_event_t *event)
{
    if (!s_le || !event) {
        return;
    }
    bool event_dispatcher_dispatched = false;

    switch (event->type) {
        case ESP_BLE_AUDIO_GAP_EVENT_EXT_SCAN_RECV: {
            esp_bt_audio_le_adv_report_t report;
            bt_audio_le_adv_report_fill(
                &report, event->ext_scan_recv.addr.val,
                event->ext_scan_recv.addr.type, event->ext_scan_recv.sid,
                event->ext_scan_recv.rssi,
                (event->ext_scan_recv.event_type &
                 BT_AUDIO_LE_ADV_PROP_CONNECTABLE) != 0,
                event->ext_scan_recv.data, event->ext_scan_recv.data_len);
            bt_audio_le_event_dispatcher_dispatch_adv_safe(&report, event->ext_scan_recv.data,
                                                           event->ext_scan_recv.data_len);
            event_dispatcher_dispatched = true;
            break;
        }
        case ESP_BLE_AUDIO_GAP_EVENT_PA_SYNC:
            if (event->pa_sync.status == 0 && s_le->scan_running) {
                esp_bt_audio_le_scan_stop();
            }
            break;
        case ESP_BLE_AUDIO_GAP_EVENT_ACL_CONNECT: {
            if (event->acl_connect.role == BT_AUDIO_LE_ROLE_CENTRAL) {
#if CONFIG_BT_BLUEDROID_ENABLED && ESP_BT_HUB_LE_EXT_SUPPORTED
                esp_err_t complete_err = esp_bt_hub_le_connect_complete(event->acl_connect.dst.val);

                if (complete_err != ESP_OK) {
                    ESP_LOGW(TAG, "Failed to complete pending LE connect: %s", esp_err_to_name(complete_err));
                }
#endif  /* CONFIG_BT_BLUEDROID_ENABLED && ESP_BT_HUB_LE_EXT_SUPPORTED */
                bt_audio_le_connect_pending_release();
            }
            if (event->acl_connect.status == 0) {
#if CONFIG_BT_BLUEDROID_ENABLED
                uint8_t peer_bda[6];
                esp_bt_hub_le_addr_swap_if_need(peer_bda, event->acl_connect.dst.val);
                esp_bt_hub_le_peer_set(event->acl_connect.conn_handle, peer_bda);
#endif  /* CONFIG_BT_BLUEDROID_ENABLED */
                if (s_le->scan_running) {
                    esp_bt_audio_le_scan_stop();
                }
                bt_audio_le_peer_t *slot = bt_audio_le_peer_alloc(event->acl_connect.conn_handle,
                                                                  event->acl_connect.dst.val);
                if (slot) {
                    esp_err_t discovery_err =
                        bt_audio_le_discovery_peer_add(s_le->discovery,
                                                       event->acl_connect.conn_handle);
                    if (discovery_err != ESP_OK) {
                        ESP_LOGE(TAG, "Failed to track LE peer discovery: %s",
                                 esp_err_to_name(discovery_err));
                        xSemaphoreTake(s_le->peer_mutex, portMAX_DELAY);
                        memset(slot, 0, sizeof(*slot));
                        xSemaphoreGive(s_le->peer_mutex);
                        esp_bt_hub_le_disconnect(event->acl_connect.conn_handle,
                                                 BT_AUDIO_ERR_REM_USER_CONN_TERM);
                        break;
                    }
                    if (s_le->primary_conn_handle == UINT16_MAX) {
                        s_le->primary_conn_handle = event->acl_connect.conn_handle;
                    }
                    if (event->acl_connect.role == BT_AUDIO_LE_ROLE_PERIPHERAL) {
                        s_le->adv_running = false;
                    }
                    memcpy(s_le->connect_target, event->acl_connect.dst.val, sizeof(s_le->connect_target));
                } else {
                    ESP_LOGE(TAG, "No free LE peer slot");
                    esp_bt_hub_le_disconnect(event->acl_connect.conn_handle,
                                             BT_AUDIO_ERR_REM_USER_CONN_TERM);
                    break;
                }
                ESP_LOGI(TAG, "LE connected, conn_handle %u (%u/%u)",
                         event->acl_connect.conn_handle, (unsigned)bt_audio_le_peer_count(),
                         BT_AUDIO_LE_MAX_CONNECTIONS);
                esp_bt_audio_event_le_peer_st_t peer_event = {
                    .state = ESP_BT_AUDIO_LE_PEER_STATE_ACL_CONNECTED,
                    .conn_handle = event->acl_connect.conn_handle,
                };
                memcpy(peer_event.addr, event->acl_connect.dst.val, sizeof(peer_event.addr));
                bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG, &peer_event);
                bool bonded = false;
                /* A peripheral link sends the Security Request only to a bonded peer (MCP/CCP/MICP) */
                esp_bt_hub_le_bond_exists(event->acl_connect.dst.type, event->acl_connect.dst.val, &bonded);
                if (event->acl_connect.role == BT_AUDIO_LE_ROLE_CENTRAL || bonded) {
                    esp_bt_hub_le_security_initiate(event->acl_connect.conn_handle);
                }
            } else {
                ESP_LOGW(TAG, "LE connect failed, status 0x%02x",
                         (unsigned)(event->acl_connect.status & 0xff));
                esp_bt_audio_event_le_peer_st_t peer_event = {
                    .state = ESP_BT_AUDIO_LE_PEER_STATE_FAILED,
                    .conn_handle = UINT16_MAX,
                    .reason = event->acl_connect.status,
                };
                memcpy(peer_event.addr, event->acl_connect.dst.val, sizeof(peer_event.addr));
                bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG, &peer_event);
                bt_audio_le_start_adv_if_enabled();
            }
            break;
        }
        case ESP_BLE_AUDIO_GAP_EVENT_SECURITY_CHANGE: {
            bt_audio_le_peer_t *peer = bt_audio_le_peer_find(event->security_change.conn_handle);
            if (event->security_change.status != 0) {
                ESP_LOGW(TAG, "LE security failed, conn_handle %u, status %u",
                         event->security_change.conn_handle, event->security_change.status);
                esp_bt_audio_event_le_peer_st_t peer_event = {
                    .state = ESP_BT_AUDIO_LE_PEER_STATE_FAILED,
                    .conn_handle = event->security_change.conn_handle,
                    .reason = event->security_change.status,
                };
                if (peer) {
                    memcpy(peer_event.addr, peer->addr, sizeof(peer_event.addr));
                }
                bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG, &peer_event);
                break;
            }
            esp_bt_audio_event_le_peer_st_t peer_event = {
                .state = ESP_BT_AUDIO_LE_PEER_STATE_SECURED,
                .conn_handle = event->security_change.conn_handle,
            };
            if (peer) {
                memcpy(peer_event.addr, peer->addr, sizeof(peer_event.addr));
                peer->security_established = true;
            }
            ESP_LOGI(TAG, "LE security established, conn_handle %u", event->security_change.conn_handle);
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG, &peer_event);
            if (peer) {
                bt_audio_le_discovery_peer_start(s_le->discovery,
                                                 event->security_change.conn_handle);
            }
#if CONFIG_BT_NIMBLE_ENABLED
            int rc = ble_gattc_exchange_mtu(event->security_change.conn_handle, NULL, NULL);
            if (rc != 0) {
                ESP_LOGW(TAG, "MTU exchange failed (%d), start GATT discovery directly", rc);
                if (peer) {
                    peer->mtu_exchanged = true;
                }
                bt_audio_le_try_start_gatt_disc(event->security_change.conn_handle);
            }
#else
            bt_audio_le_try_start_gatt_disc(event->security_change.conn_handle);
#endif  /* CONFIG_BT_NIMBLE_ENABLED */
            break;
        }
        case ESP_BLE_AUDIO_GAP_EVENT_ACL_DISCONNECT: {
#if CONFIG_BT_BLUEDROID_ENABLED
            esp_bt_hub_le_peer_clear(event->acl_disconnect.conn_handle);
#endif  /* CONFIG_BT_BLUEDROID_ENABLED */
            bt_audio_le_peer_t *peer = bt_audio_le_peer_find(event->acl_disconnect.conn_handle);
            esp_bt_audio_event_le_peer_st_t peer_event = {
                .state = ESP_BT_AUDIO_LE_PEER_STATE_DISCONNECTED,
                .conn_handle = event->acl_disconnect.conn_handle,
                .reason = event->acl_disconnect.reason,
            };
            if (s_le) {
                if (peer) {
                    memcpy(peer_event.addr, peer->addr, sizeof(peer_event.addr));
                } else {
                    memcpy(peer_event.addr, s_le->connect_target, sizeof(peer_event.addr));
                }
                bt_audio_le_event_dispatcher_dispatch_gap_safe(event);
                event_dispatcher_dispatched = true;
                if (!s_le) {
                    return;
                }
                bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG, &peer_event);
                if (peer) {
                    bt_audio_le_discovery_peer_remove(s_le->discovery,
                                                      event->acl_disconnect.conn_handle,
                                                      event->acl_disconnect.reason);
                    xSemaphoreTake(s_le->peer_mutex, portMAX_DELAY);
                    memset(peer, 0, sizeof(*peer));
                    xSemaphoreGive(s_le->peer_mutex);
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
                    /* The set-member search already ran inside the dispatch above while this peer still held its slot and saw a full table; re-evaluate with the slot freed. */
                    bt_audio_le_csip_coordinator_search_update();
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
                }
                if (s_le->primary_conn_handle == event->acl_disconnect.conn_handle) {
                    s_le->primary_conn_handle = UINT16_MAX;
                    for (size_t i = 0; i < BT_AUDIO_LE_MAX_CONNECTIONS; i++) {
                        if (s_le->peers[i].used) {
                            s_le->primary_conn_handle = s_le->peers[i].conn_handle;
                            break;
                        }
                    }
                }
            } else {
                bt_audio_event_notify(ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG, &peer_event);
            }
            ESP_LOGI(TAG, "LE disconnected, reason 0x%02x", event->acl_disconnect.reason);
            bt_audio_le_start_adv_if_enabled();
            break;
        }
        default:
            break;
    }
    if (!event_dispatcher_dispatched && s_le) {
        bt_audio_le_event_dispatcher_dispatch_gap_safe(event);
    }
}

static void bt_audio_le_iso_gatt_cb(esp_ble_audio_gatt_app_event_t *event)
{
    if (!event) {
        return;
    }

    switch (event->type) {
        case ESP_BLE_AUDIO_GATT_EVENT_GATT_MTU_CHANGE: {
            bt_audio_le_peer_t *peer = bt_audio_le_peer_find(event->gatt_mtu_change.conn_handle);
            ESP_LOGI(TAG, "GATT MTU change, conn_handle %u, mtu %u",
                     event->gatt_mtu_change.conn_handle,
                     event->gatt_mtu_change.mtu);
            if (event->gatt_mtu_change.mtu < ESP_BLE_AUDIO_ATT_MTU_MIN) {
                ESP_LOGW(TAG, "Invalid new MTU %u, shall be at least %u",
                         event->gatt_mtu_change.mtu,
                         ESP_BLE_AUDIO_ATT_MTU_MIN);
                if (peer) {
                    bt_audio_le_service_discovery_fail(event->gatt_mtu_change.conn_handle,
                                                       ESP_ERR_INVALID_SIZE);
                }
                break;
            }
            if (peer) {
                peer->mtu_exchanged = true;
            }
            bt_audio_le_try_start_gatt_disc(event->gatt_mtu_change.conn_handle);
            break;
        }
        case ESP_BLE_AUDIO_GATT_EVENT_GATTC_DISC_CMPL: {
            bt_audio_le_peer_t *peer = bt_audio_le_peer_find(event->gattc_disc_cmpl.conn_handle);
            ESP_LOGI(TAG, "GATT discovery complete, status %u, conn_handle %u",
                     event->gattc_disc_cmpl.status,
                     event->gattc_disc_cmpl.conn_handle);
            if (event->gattc_disc_cmpl.status) {
                ESP_LOGE(TAG, "GATT discovery failed, status %u", event->gattc_disc_cmpl.status);
                if (peer) {
                    peer->gatt_ready = false;
                }
                bt_audio_le_service_discovery_fail(event->gattc_disc_cmpl.conn_handle,
                                                   event->gattc_disc_cmpl.status);
                break;
            }
            if (peer) {
                peer->gatt_ready = true;
            }
            bt_audio_le_service_discovery_update(event->gattc_disc_cmpl.conn_handle,
                                                 ESP_BT_AUDIO_LE_SERVICE_DISCOVERY_RESOLVED, 0);
            break;
        }
        default:
            break;
    }
}

static esp_err_t bt_audio_le_host_connect_cancel(void)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    if (bt_audio_le_peer_find_addr(s_le->connect_target)) {
        bt_audio_le_connect_pending_release();
        return ESP_OK;
    }
    esp_err_t ret = esp_bt_hub_le_connect_cancel();
    bt_audio_le_connect_pending_release();
    bt_audio_le_start_adv_if_enabled();
    return ret;
}

esp_err_t esp_bt_audio_le_connect_cancel(void)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    bt_audio_le_cap_initiator_on_connect_cancel(s_le->cap);
    return bt_audio_le_host_connect_cancel();
}

esp_err_t esp_bt_audio_le_disconnect(void)
{
    return esp_bt_audio_le_disconnect_peer(NULL);
}

esp_err_t esp_bt_audio_le_disconnect_peer(const uint8_t *bt_dev_addr)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    bt_audio_le_peer_t *peer = bt_dev_addr ? bt_audio_le_peer_find_addr(bt_dev_addr) : bt_audio_le_peer_find(s_le->primary_conn_handle);
    ESP_RETURN_ON_FALSE(peer, ESP_ERR_INVALID_STATE, TAG, "No matching LE ACL connection");
    return esp_bt_hub_le_disconnect(peer->conn_handle, BT_AUDIO_ERR_REM_USER_CONN_TERM);
}

esp_err_t esp_bt_audio_le_get_remote_capabilities(
    uint16_t conn_handle, esp_bt_audio_le_remote_capability_snapshot_t *snapshot)
{
    ESP_RETURN_ON_FALSE(snapshot, ESP_ERR_INVALID_ARG, TAG, "Capability snapshot is NULL");
    ESP_RETURN_ON_FALSE(s_le && s_le->discovery, ESP_ERR_INVALID_STATE, TAG,
                        "LE Audio not initialized");

    esp_err_t ret = bt_audio_le_discovery_get_snapshot(s_le->discovery,
                                                       conn_handle, snapshot);
    if (ret == ESP_ERR_NOT_FOUND) {
        ESP_LOGE(TAG, "Capability query failed: connection handle %u not found", conn_handle);
    }
    return ret;
}

#if CONFIG_BT_BAP_BROADCAST_SOURCE
esp_err_t esp_bt_audio_le_broadcast_source_start(void)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    ESP_RETURN_ON_FALSE(s_le->started, ESP_ERR_INVALID_STATE, TAG, "LE Audio not started");
    return bt_audio_le_cap_initiator_broadcast_source_start(s_le->cap, s_le->ext_adv);
}

esp_err_t esp_bt_audio_le_broadcast_source_stop(void)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    return bt_audio_le_cap_initiator_broadcast_source_stop(s_le->cap);
}
#endif  /* CONFIG_BT_BAP_BROADCAST_SOURCE */

#if CONFIG_BT_BAP_BROADCAST_SINK
esp_err_t esp_bt_audio_le_broadcast_sync(const uint8_t *broadcast_name,
                                         const uint8_t *broadcast_code,
                                         uint32_t bit_field,
                                         uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    ESP_RETURN_ON_ERROR(bt_audio_le_cap_acceptor_broadcast_sync(s_le->cap, broadcast_name, broadcast_code, bit_field, timeout_ms), TAG, "Failed to prepare broadcast sync");
    return esp_bt_audio_le_scan_start(timeout_ms);
}

esp_err_t esp_bt_audio_le_pa_sync_terminate(void)
{
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio not initialized");
    return bt_audio_le_cap_acceptor_broadcast_sync_terminate(s_le->cap);
}
#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */

static esp_err_t bt_audio_le_prepare_adv_builder(const esp_bt_audio_le_cfg_t *cfg)
{
    ESP_RETURN_ON_ERROR(bt_audio_le_adv_builder_init(BT_AUDIO_LE_ADV_BUFFER_SIZE, &s_le->adv_builder),
                        TAG, "Failed to create advertising builder");

    bt_audio_le_adv_builder_add_flags(s_le->adv_builder, 0x06);
    bt_audio_le_adv_builder_add_appearance(s_le->adv_builder, ESP_BLE_AUDIO_APPEARANCE_WEARABLE_AUDIO_DEVICE_EARBUD);

    if (cfg->user_case == ESP_BT_AUDIO_LE_USER_CASE_TMAP) {
#if CONFIG_BT_TMAP
        ESP_RETURN_ON_ERROR(bt_audio_le_tmap_add_adv_data(s_le->adv_builder, cfg->roles), TAG, "Prepare TMAP advertising failed");
#else
        ESP_LOGE(TAG, "Prepare advertising failed: TMAP is not supported");
        return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_TMAP */
    }

    char name[ESP_BT_HUB_MAX_DEV_NAME_LEN];
    if (esp_bt_hub_device_name_get(name, sizeof(name)) == ESP_OK && name[0] != '\0') {
        bt_audio_le_adv_builder_add_name(s_le->adv_builder, name);
    }
    return ESP_OK;
}

static esp_err_t bt_audio_le_load_user_case(const esp_bt_audio_le_cfg_t *cfg)
{
    const bt_audio_le_cap_initiator_ops_t *initiator_ops_ptr = NULL;
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    bt_audio_le_cap_initiator_ops_t initiator_ops = {
        .scan_start = bt_audio_le_internal_scan_start,
        .scan_stop = bt_audio_le_internal_scan_stop,
        .scan_is_running = bt_audio_le_scan_is_running,
        .can_search = bt_audio_le_csip_can_search,
        .peer_exists = bt_audio_le_peer_addr_exists,
        .peer_gatt_ready = bt_audio_le_peer_gatt_ready,
        .connect = esp_bt_audio_le_connect,
        .connect_cancel = bt_audio_le_host_connect_cancel,
    };
    initiator_ops_ptr = &initiator_ops;
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */

    switch (cfg->user_case) {
        case ESP_BT_AUDIO_LE_USER_CASE_TMAP: {
#if CONFIG_BT_TMAP
            esp_err_t ret = bt_audio_le_tmap_load(cfg, s_le->adv_builder, initiator_ops_ptr, &s_le->start_info, &s_le->tmap);
            if (ret == ESP_OK) {
                s_le->cap = bt_audio_le_tmap_get_cap(s_le->tmap);
            }
            return ret;
#else
            ESP_LOGE(TAG, "Load TMAP failed: TMAP is not supported");
            return ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_BT_TMAP */
        }
        case ESP_BT_AUDIO_LE_USER_CASE_UNKNOWN:
            ESP_LOGW(TAG, "LE user case is unknown, falling back to explicit LE role flags");
            break;
        default:
            ESP_LOGW(TAG, "LE user case %u is not implemented, falling back to explicit LE role flags", cfg->user_case);
            break;
    }

    bt_audio_le_cap_requirements_t requirements;
    ESP_RETURN_ON_ERROR(
        bt_audio_le_cap_requirements_from_roles(cfg, &requirements), TAG,
        "Failed to resolve CAP requirements");
    if (!requirements.acceptor && !requirements.initiator && !requirements.commander) {
        return ESP_OK;
    }
    return bt_audio_le_cap_load(cfg, s_le->adv_builder, &requirements, initiator_ops_ptr, &s_le->start_info, &s_le->cap);
}

static void audio_ble_gap_sub(uint32_t event, void *param, void *user_ctx)
{
#if CONFIG_BT_NIMBLE_ENABLED
    switch (event) {
        case BLE_GAP_EVENT_DISC_COMPLETE:
            bt_audio_le_scan_finished();
            break;
        case BLE_GAP_EVENT_EXT_DISC:
        case BLE_GAP_EVENT_PERIODIC_SYNC:
        case BLE_GAP_EVENT_PERIODIC_REPORT:
        case BLE_GAP_EVENT_PERIODIC_SYNC_LOST:
        case BLE_GAP_EVENT_PERIODIC_TRANSFER:
        case BLE_GAP_EVENT_PERIODIC_TRANSFER_V2:
        case BLE_GAP_EVENT_CONNECT:
        case BLE_GAP_EVENT_DISCONNECT:
        case BLE_GAP_EVENT_ENC_CHANGE:
            esp_ble_audio_gap_app_post_event((uint16_t)event, param);
            break;
        case BLE_GAP_EVENT_MTU:
        case BLE_GAP_EVENT_NOTIFY_RX:
        case BLE_GAP_EVENT_NOTIFY_TX:
        case BLE_GAP_EVENT_SUBSCRIBE:
            esp_ble_audio_gatt_app_post_event((uint8_t)event, param);
            break;
        default:
            break;
    }
#elif CONFIG_BT_BLE_ENABLED
    if ((esp_gap_ble_cb_event_t)event == ESP_GAP_BLE_SCAN_TIMEOUT_EVT) {
        bt_audio_le_scan_finished();
    }
    if ((esp_gap_ble_cb_event_t)event == ESP_GAP_BLE_AUTH_CMPL_EVT && param) {
        esp_ble_audio_gap_app_post_event((uint16_t)event, param);
    }
#endif  /* CONFIG_BT_NIMBLE_ENABLED */
}

esp_err_t bt_audio_le_init(const esp_bt_audio_le_cfg_t *cfg)
{
    esp_err_t cleanup_ret;
    esp_err_t ret = ESP_OK;

    ESP_RETURN_ON_FALSE(cfg, ESP_ERR_INVALID_ARG, TAG, "LE config is NULL");
    ESP_RETURN_ON_FALSE(!s_le, ESP_ERR_INVALID_STATE, TAG, "LE Audio already initialized");

    s_le = heap_caps_calloc_prefer(1, sizeof(*s_le), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(s_le, ESP_ERR_NO_MEM, TAG, "No memory for LE context");
    atomic_init(&s_le->event_dispatcher, NULL);
    atomic_init(&s_le->event_dispatcher_readers, 0);
    s_le->connect_mutex = xSemaphoreCreateMutex();
    ESP_GOTO_ON_FALSE(s_le->connect_mutex, ESP_ERR_NO_MEM, fail, TAG, "No memory for LE connect mutex");
    s_le->peer_mutex = xSemaphoreCreateMutex();
    ESP_GOTO_ON_FALSE(s_le->peer_mutex, ESP_ERR_NO_MEM, fail, TAG, "No memory for LE peer mutex");
    ESP_GOTO_ON_ERROR(bt_audio_le_discovery_create(BT_AUDIO_LE_MAX_CONNECTIONS,
                                                   &s_le->discovery),
                      fail, TAG, "Failed to create LE discovery manager");
    bt_audio_le_event_dispatcher_handle_t event_dispatcher = NULL;
    ESP_GOTO_ON_ERROR(bt_audio_le_event_dispatcher_create(BT_AUDIO_LE_MAX_EVENT_SUBSCRIPTIONS, &event_dispatcher),
                      fail, TAG, "Failed to create LE event dispatcher");
    atomic_store(&s_le->event_dispatcher, event_dispatcher);
    s_le->primary_conn_handle = UINT16_MAX;
    memcpy(&s_le->cfg, cfg, sizeof(s_le->cfg));

    esp_ble_audio_init_info_t init_info = {
        .gap_cb = bt_audio_le_iso_gap_cb,
        .gatt_cb = bt_audio_le_iso_gatt_cb,
    };
    ESP_GOTO_ON_ERROR(esp_ble_audio_common_init(&init_info), fail, TAG, "Failed to init BLE Audio common");
    s_le->common_inited = true;
    ESP_GOTO_ON_ERROR(esp_bt_hub_gap_subscribe(ESP_BT_HUB_GAP_DOMAIN_BLE, audio_ble_gap_sub, NULL, &s_le->gap_sub),
                      fail, TAG, "Failed to subscribe BLE GAP");
#if CONFIG_BT_BLUEDROID_ENABLED
    ESP_GOTO_ON_ERROR(esp_bt_hub_le_privacy_enable(), fail, TAG, "Failed to enable LE privacy");
#endif  /* CONFIG_BT_BLUEDROID_ENABLED */

    ESP_GOTO_ON_ERROR(bt_audio_le_prepare_adv_builder(cfg), fail, TAG, "Failed to prepare advertising data");
    ESP_GOTO_ON_ERROR(bt_audio_le_load_user_case(cfg), fail, TAG, "Failed to load LE user case");

    ESP_GOTO_ON_ERROR(bt_audio_le_discovery_seal(s_le->discovery), fail,
                      TAG, "Failed to seal LE discovery registry");
    ESP_GOTO_ON_ERROR(bt_audio_le_event_dispatcher_seal(atomic_load(&s_le->event_dispatcher)),
                      fail, TAG, "Failed to seal LE event dispatcher");
    esp_ble_audio_start_info_t *start_info = bt_audio_le_cap_module_loaded(BT_AUDIO_LE_CAP_MODULE_CSIP_SET_MEMBER) ? &s_le->start_info : NULL;
    ESP_GOTO_ON_ERROR(esp_ble_audio_common_start(start_info), fail, TAG, "Failed to start BLE Audio common");
    s_le->started = true;
    s_le->adv_enabled = true;
    ESP_GOTO_ON_ERROR(esp_bt_hub_le_ext_adv_acquire(esp_bt_audio_host_client(), &s_le->ext_adv), fail, TAG,
                      "Failed to acquire ext-adv instance");
    ESP_GOTO_ON_ERROR(bt_audio_le_start_adv(), fail, TAG, "Failed to start LE advertising");
    return ESP_OK;

fail:
    cleanup_ret = bt_audio_le_deinit();
    if (cleanup_ret != ESP_OK) {
        ESP_LOGE(TAG, "LE init rollback failed: %s", esp_err_to_name(cleanup_ret));
    }
    ESP_LOGE(TAG, "Init LE failed: %s", esp_err_to_name(ret));
    return ret;
}

static esp_err_t bt_audio_le_disconnect_peers(void)
{
    uint16_t handles[BT_AUDIO_LE_MAX_CONNECTIONS];
    size_t count = 0;
    bool disconnectable = false;

    xSemaphoreTake(s_le->peer_mutex, portMAX_DELAY);
    for (size_t i = 0; i < BT_AUDIO_LE_MAX_CONNECTIONS; i++) {
        if (s_le->peers[i].used) {
            handles[count++] = s_le->peers[i].conn_handle;
        }
    }
    xSemaphoreGive(s_le->peer_mutex);

    for (size_t i = 0; i < count; i++) {
        esp_err_t ret = esp_bt_hub_le_disconnect(handles[i], BT_AUDIO_ERR_REM_USER_CONN_TERM);
        if (ret == ESP_OK) {
            disconnectable = true;
        } else {
            ESP_LOGW(TAG, "Disconnect peer 0x%04x before deinit failed: %s", (unsigned)handles[i], esp_err_to_name(ret));
        }
    }
    if (!disconnectable) {
        return ESP_OK;
    }
    for (int wait = 0; wait < BT_AUDIO_LE_DISCONNECT_WAIT_LOOPS; wait++) {
        size_t remaining = 0;
        xSemaphoreTake(s_le->peer_mutex, portMAX_DELAY);
        for (size_t i = 0; i < BT_AUDIO_LE_MAX_CONNECTIONS; i++) {
            if (s_le->peers[i].used) {
                remaining++;
            }
        }
        xSemaphoreGive(s_le->peer_mutex);
        if (remaining == 0) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(BT_AUDIO_LE_DISCONNECT_WAIT_MS));
    }
    ESP_LOGE(TAG, "Deinit LE failed: peer disconnect did not complete");
    return ESP_ERR_TIMEOUT;
}

esp_err_t bt_audio_le_deinit(void)
{
    esp_err_t cleanup_ret = ESP_OK;

    if (!s_le) {
        return ESP_OK;
    }
    if (atomic_load(&s_le->event_dispatcher_readers) > 0) {
        ESP_LOGW(TAG, "LE deinit deferred: event dispatch is active");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t cap_prepare_ret = bt_audio_le_cap_prepare_unload(s_le->cap);
    if (cap_prepare_ret != ESP_OK) {
        ESP_LOGW(TAG, "LE deinit deferred: coordinated-set connection task is active");
        return cap_prepare_ret;
    }
    if (s_le->scan_running || s_le->scan_lease) {
        esp_err_t stop_ret = bt_audio_le_stop_scan_ex(false);
        if (stop_ret != ESP_OK) {
            ESP_LOGE(TAG, "Stop LE scan during deinit failed: %s", esp_err_to_name(stop_ret));
            cleanup_ret = stop_ret;
        }
    }
    xSemaphoreTake(s_le->connect_mutex, portMAX_DELAY);
    bool connect_was_pending = s_le->connect_pending;
    s_le->connect_pending = false;
    xSemaphoreGive(s_le->connect_mutex);
    if (connect_was_pending) {
        esp_err_t cancel_ret = esp_bt_hub_le_connect_cancel();
        if (cancel_ret != ESP_OK) {
            ESP_LOGW(TAG, "Cancel pending LE connect during deinit failed: %s", esp_err_to_name(cancel_ret));
        }
    }
    esp_err_t periodic_ret = bt_audio_le_stop_periodic_adv();
    if (periodic_ret != ESP_OK) {
        ESP_LOGE(TAG, "Stop periodic advertising during deinit failed: %s", esp_err_to_name(periodic_ret));
        cleanup_ret = periodic_ret;
    }
    esp_err_t ext_stop_ret = bt_audio_le_stop_ext_adv();
    if (ext_stop_ret != ESP_OK) {
        ESP_LOGE(TAG, "Stop extended advertising during deinit failed: %s", esp_err_to_name(ext_stop_ret));
        cleanup_ret = ext_stop_ret;
    }
    if (s_le->ext_adv && !s_le->adv_running && !s_le->periodic_adv_running) {
        esp_err_t adv_ret = esp_bt_hub_le_ext_adv_release(s_le->ext_adv);
        if (adv_ret == ESP_ERR_INVALID_ARG) {
            ESP_LOGW(TAG, "Extended advertising instance is stale; dropping local handle");
            s_le->ext_adv = NULL;
        } else if (adv_ret != ESP_OK) {
            ESP_LOGE(TAG, "Release extended advertising instance failed: %s", esp_err_to_name(adv_ret));
            cleanup_ret = adv_ret;
        } else {
            s_le->ext_adv = NULL;
        }
    } else if (s_le->ext_adv) {
        ESP_LOGE(TAG, "Extended advertising still active; instance not released");
    }
    bool host_busy = s_le->scan_lease || s_le->scan_running || s_le->ext_adv || s_le->adv_running || s_le->periodic_adv_running;
    if (host_busy || cleanup_ret != ESP_OK) {
        if (host_busy) {
            ESP_LOGE(TAG, "LE deinit left a host lease held");
        }
        return cleanup_ret != ESP_OK ? cleanup_ret : ESP_ERR_INVALID_STATE;
    }

    bt_audio_le_event_dispatcher_handle_t event_dispatcher = atomic_exchange(&s_le->event_dispatcher, NULL);
    if (event_dispatcher) {
        while (atomic_load(&s_le->event_dispatcher_readers) > 0) {
            vTaskDelay(1);
        }
        bt_audio_le_event_dispatcher_destroy(event_dispatcher);
    }
    /* Stop discovery before the TMAP/CAP unload frees the profile contexts it dispatches into. */
    esp_err_t discovery_stop_ret = bt_audio_le_discovery_stop(s_le->discovery);
    if (discovery_stop_ret != ESP_OK) {
        ESP_LOGE(TAG, "Stop LE discovery during deinit failed: %s", esp_err_to_name(discovery_stop_ret));
        return discovery_stop_ret;
    }
#if CONFIG_BT_TMAP
    if (s_le->tmap) {
        esp_err_t unload_ret = bt_audio_le_tmap_unload(s_le->tmap);
        if (unload_ret != ESP_OK) {
            ESP_LOGE(TAG, "Unload TMAP failed: %s", esp_err_to_name(unload_ret));
            return unload_ret;
        }
        s_le->tmap = NULL;
        s_le->cap = NULL;
    }
#endif  /* CONFIG_BT_TMAP */
    if (s_le->cap) {
        esp_err_t unload_ret = bt_audio_le_cap_unload(s_le->cap);
        if (unload_ret != ESP_OK) {
            ESP_LOGE(TAG, "Unload CAP failed: %s", esp_err_to_name(unload_ret));
            return unload_ret;
        }
        s_le->cap = NULL;
    }
    if (s_le->common_inited) {
        s_le->closing = true;
        s_le->adv_enabled = false;
        esp_err_t disconnect_ret = bt_audio_le_disconnect_peers();
        if (disconnect_ret != ESP_OK) {
            return disconnect_ret;
        }
        esp_ble_iso_deinit_info_t deinit_info = {
            .reset_acl_conn = true,
            .reset_ext_adv = true,
            .reset_pa_sync = true,
        };
        esp_err_t common_ret = esp_ble_audio_common_deinit(&deinit_info);
        if (common_ret == ESP_ERR_INVALID_STATE) {
            for (size_t i = 0; i < BT_AUDIO_LE_MAX_CONNECTIONS; i++) {
                if (s_le->peers[i].used) {
                    esp_bt_hub_le_disconnect(s_le->peers[i].conn_handle, BT_AUDIO_ERR_REM_USER_CONN_TERM);
                }
            }
            for (int retry = 0; retry < 10 && common_ret == ESP_ERR_INVALID_STATE; retry++) {
                vTaskDelay(pdMS_TO_TICKS(100));
                common_ret = esp_ble_audio_common_deinit(&deinit_info);
            }
        }
        if (common_ret != ESP_OK) {
            ESP_LOGE(TAG, "Deinit BLE Audio common failed: %s", esp_err_to_name(common_ret));
            return common_ret;
        }
        s_le->common_inited = false;
        s_le->started = false;
    }
    if (s_le->gap_sub) {
        esp_err_t sub_ret = esp_bt_hub_gap_unsubscribe(s_le->gap_sub);
        if (sub_ret != ESP_OK) {
            ESP_LOGE(TAG, "Unsubscribe BLE GAP failed: %s", esp_err_to_name(sub_ret));
            return sub_ret;
        }
        s_le->gap_sub = NULL;
    }
    if (s_le->discovery) {
        esp_err_t discovery_ret = bt_audio_le_discovery_destroy(s_le->discovery);
        if (discovery_ret != ESP_OK) {
            return discovery_ret;
        }
        s_le->discovery = NULL;
    }
#if CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR
    bt_audio_le_csip_scan_deinit();
#endif  /* CONFIG_BT_BAP_UNICAST_CLIENT && CONFIG_BT_CAP_INITIATOR */
#if CONFIG_BT_BAP_BROADCAST_SINK
    bt_audio_le_broadcast_sink_deinit();
#endif  /* CONFIG_BT_BAP_BROADCAST_SINK */
#if CONFIG_BT_TBS_CLIENT
    bt_audio_le_ccp_deinit();
#endif  /* CONFIG_BT_TBS_CLIENT */
#if CONFIG_BT_MCC
    bt_audio_le_mcc_deinit();
#endif  /* CONFIG_BT_MCC */
    if (s_le->adv_builder) {
        bt_audio_le_adv_builder_deinit(s_le->adv_builder);
        s_le->adv_builder = NULL;
    }
    if (s_le->connect_mutex) {
        vSemaphoreDelete(s_le->connect_mutex);
        s_le->connect_mutex = NULL;
    }
    if (s_le->peer_mutex) {
        vSemaphoreDelete(s_le->peer_mutex);
        s_le->peer_mutex = NULL;
    }
    heap_caps_free(s_le);
    s_le = NULL;
    return ESP_OK;
}
