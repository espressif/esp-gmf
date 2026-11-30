/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_err.h"
#include "esp_check.h"
#include "esp_pbac_api.h"
#include "esp_heap_caps.h"

#include "esp_bt_audio_event.h"
#include "esp_bt_audio_pb.h"
#include "bt_audio_pbac.h"
#include "bt_audio_event_notify.h"

#define PBAC_VCARD_BEGIN_MARKER  "BEGIN:VCARD"
#define PBAC_VCARD_END_MARKER    "END:VCARD"
#define PBAC_VCARD_BEGIN_LEN     (sizeof(PBAC_VCARD_BEGIN_MARKER) - 1)
#define PBAC_VCARD_END_LEN       (sizeof(PBAC_VCARD_END_MARKER) - 1)
#define PBAC_PENDING_MAX_BYTES   (64 * 1024)
#define PBAC_PENDING_CAP_MIN     (32)

/**
 * @brief  PBAC profile context
 */
typedef struct {
    esp_pbac_conn_hdl_t  conn_handle;   /*!< PBAC connection handle */
    bool                 pull_active;   /*!< True while a pull is in progress */
    uint32_t             pending_gen;   /*!< Incremented when pending storage is released */
    char                *pending;       /*!< Incomplete vCard or split marker suffix */
    size_t               pending_len;   /*!< Valid bytes stored in pending */
    size_t               pending_cap;   /*!< Allocated size of pending including the NUL */
    SemaphoreHandle_t    pending_lock;  /*!< Guards pending and the pull claim between profile and application tasks */
} pbac_ctx_t;

static const char *TAG = "BT_AUD_PBAC";
static pbac_ctx_t *pbac_ctx = NULL;

static inline void vcard_unfold(char *str)
{
    char *dst = str;
    while (*str) {
        if ((str[0] == '\r' && str[1] == '\n') || str[0] == '\n') {
            char *next = (str[0] == '\r') ? str + 2 : str + 1;
            if (*next == ' ' || *next == '\t') {
                *dst++ = ' ';
                str = next + 1;
                continue;
            }
        }
        *dst++ = *str++;
    }
    *dst = '\0';
}

static inline char *vcard_line_value(char *line)
{
    char *colon = strchr(line, ':');
    return colon ? colon + 1 : NULL;
}

static inline void vcard_trim_line_end(char *value)
{
    size_t len = strlen(value);
    while (len > 0 && (value[len - 1] == '\r' || value[len - 1] == '\n')) {
        value[--len] = '\0';
    }
}

static inline bool vcard_line_is_tel_property(const char *line, size_t line_len)
{
    while (line_len > 0 && line[line_len - 1] == '\r') {
        line_len--;
    }
    const char *colon = memchr(line, ':', line_len);
    if (!colon) {
        return false;
    }
    const char *value = colon + 1;
    if ((size_t)(value - line) >= line_len || *value == '\0') {
        return false;
    }
    size_t prefix_len = (size_t)(colon - line);
    const char *semi = memchr(line, ';', prefix_len);
    const char *name_end = semi ? semi : colon;
    size_t name_len = (size_t)(name_end - line);
    const char *prop_name = line;
    const char *dot = NULL;
    for (size_t i = 0; i < name_len; i++) {
        if (line[i] == '.') {
            dot = line + i;
        }
    }
    if (dot != NULL) {
        prop_name = dot + 1;
        name_len = name_len - (size_t)(prop_name - line);
    }
    return name_len == 3 && strncasecmp(prop_name, "TEL", 3) == 0;
}

static inline size_t vcard_count_tel_lines(const char *str)
{
    size_t count = 0;
    const char *p = str;
    while (*p) {
        const char *nl = strchr(p, '\n');
        const char *end = nl ? nl : p + strlen(p);
        size_t len = (size_t)(end - p);
        if (len > 0 && vcard_line_is_tel_property(p, len)) {
            count++;
        }
        if (!nl) {
            break;
        }
        p = nl + 1;
    }
    return count;
}

static inline size_t find_vcard_marker(const char *buf, size_t len, const char *marker, size_t marker_len)
{
    for (size_t i = 0; i + marker_len <= len; i++) {
        if (strncasecmp(buf + i, marker, marker_len) == 0) {
            return i;
        }
    }
    return len;
}

static esp_err_t vcard_parse(char *str, esp_bt_audio_pb_history_t *history)
{
    ESP_RETURN_ON_FALSE(str && history, ESP_ERR_INVALID_ARG, "BT_AUD_PBAC", "null argument");

    vcard_unfold(str);

    if (strncasecmp(str, PBAC_VCARD_BEGIN_MARKER, PBAC_VCARD_BEGIN_LEN) != 0) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t n_tel = vcard_count_tel_lines(str);
    esp_bt_audio_pb_tel_t *tel_arr = NULL;
    if (n_tel > 0) {
        tel_arr = heap_caps_calloc_prefer(n_tel, sizeof(esp_bt_audio_pb_tel_t), 2,
                                          MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
        ESP_RETURN_ON_FALSE(tel_arr, ESP_ERR_NO_MEM, TAG, "tel list alloc");
    }

    memset(history, 0, sizeof(*history));
    history->entry.tel = tel_arr;
    history->entry.tel_count = n_tel;

    size_t tel_idx = 0;
    char *line = str;
    for (;;) {
        char *eol = strchr(line, '\n');
        if (eol) {
            *eol = '\0';
        }
        char *r = strchr(line, '\r');
        if (r) {
            *r = '\0';
        }

        char *value = vcard_line_value(line);
        if (value && *value) {
            char *name_end = strchr(line, ';');
            if (!name_end) {
                name_end = strchr(line, ':');
            }
            size_t name_len = name_end ? (size_t)(name_end - line) : strlen(line);
            const char *prop_name = line;
            size_t prop_len = name_len;
            char *dot = NULL;
            for (size_t i = 0; i < name_len; i++) {
                if (line[i] == '.') {
                    dot = line + i;
                }
            }
            if (dot != NULL) {
                prop_name = dot + 1;
                prop_len = name_len - (size_t)(prop_name - line);
            }

            if (prop_len == 1 && strncasecmp(prop_name, "N", 1) == 0) {
                char *n = value;
                history->entry.name.last_name = n;
                for (int i = 0; i < 5; i++) {
                    char *semi = strchr(n, ';');
                    if (semi) {
                        *semi = '\0';
                        n = semi + 1;
                        if (i == 0) {
                            history->entry.name.first_name = n;
                        } else if (i == 1) {
                            history->entry.name.middle_name = n;
                        } else if (i == 2) {
                            history->entry.name.prefix = n;
                        } else if (i == 3) {
                            history->entry.name.suffix = n;
                        }
                    } else {
                        if (i == 0) {
                            history->entry.name.first_name = n + strlen(n);
                        } else if (i == 1) {
                            history->entry.name.middle_name = n + strlen(n);
                        } else if (i == 2) {
                            history->entry.name.prefix = n + strlen(n);
                        } else if (i == 3) {
                            history->entry.name.suffix = n + strlen(n);
                        }
                        break;
                    }
                }
            } else if (prop_len == 2 && strncasecmp(prop_name, "FN", 2) == 0) {
                vcard_trim_line_end(value);
                history->entry.fullname = value;
            } else if (prop_len == 3 && strncasecmp(prop_name, "TEL", 3) == 0 && tel_idx < history->entry.tel_count) {
                vcard_trim_line_end(value);
                history->entry.tel[tel_idx].number = value;
                char *params = strchr(line, ';');
                if (params) {
                    char *type_key = strstr(params, "TYPE=");
                    if (type_key) {
                        history->entry.tel[tel_idx].type = type_key + 5;  /* after "TYPE=" */
                        char *t = history->entry.tel[tel_idx].type;
                        char *end = strchr(t, ':');
                        if (!end) {
                            end = strchr(t, ';');
                        }
                        if (end) {
                            *end = '\0';
                        }
                        size_t L = strlen(t);
                        if (L >= 2 && t[0] == '"' && t[L - 1] == '"') {
                            t[L - 1] = '\0';
                            history->entry.tel[tel_idx].type = t + 1;
                        }
                    }
                }
                tel_idx++;
            } else if (prop_len == 20 && strncasecmp(prop_name, "X-IRMC-CALL-DATETIME", 20) == 0) {
                vcard_trim_line_end(value);
                history->timestamp = value;
                char *params = strchr(line, ';');
                if (params) {
                    params++;
                    char *end = strchr(params, ';');
                    if (!end) {
                        end = strchr(params, ':');
                    }
                    if (end) {
                        *end = '\0';
                    }
                    if (strncasecmp(params, "TYPE=", 5) == 0) {
                        params += 5;
                    }
                    if (strncasecmp(params, "RECEIVED", 8) == 0 || strncasecmp(params, "DIALED", 6) == 0 || strncasecmp(params, "MISSED", 6) == 0) {
                        history->property = params;
                    }
                }
            } else if (prop_len == 15 && strncasecmp(prop_name, "X-CALL-DATETIME", 15) == 0) {
                vcard_trim_line_end(value);
                history->timestamp = value;
                char *params = strchr(line, ';');
                if (params) {
                    params++;
                    char *end = strchr(params, ';');
                    if (!end) {
                        end = strchr(params, ':');
                    }
                    if (end) {
                        *end = '\0';
                    }
                    if (strncasecmp(params, "TYPE=", 5) == 0) {
                        params += 5;
                    }
                    if (strncasecmp(params, "RECEIVED", 8) == 0 || strncasecmp(params, "DIALED", 6) == 0 || strncasecmp(params, "MISSED", 6) == 0) {
                        history->property = params;
                    }
                }
            } else if (prop_len >= 2 && strncasecmp(prop_name, "X-", 2) == 0 && !history->property) {
                if (strncasecmp(prop_name, "X-IRMC-CALL-DATETIME", 20) != 0 && strncasecmp(prop_name, "X-CALL-DATETIME", 15) != 0) {
                    vcard_trim_line_end(value);
                    history->property = value;
                }
            }
        }

        if (!eol) {
            break;
        }
        line = eol + 1;
    }

    return ESP_OK;
}

/* Caller must hold pending_lock. */
static void pbac_pending_free(pbac_ctx_t *ctx)
{
    if (ctx->pending) {
        heap_caps_free(ctx->pending);
        ctx->pending = NULL;
    }
    ctx->pending_len = 0;
    ctx->pending_cap = 0;
    ctx->pending_gen++;
}

static void pbac_pending_reset(pbac_ctx_t *ctx)
{
    if (!ctx) {
        return;
    }
    xSemaphoreTake(ctx->pending_lock, portMAX_DELAY);
    pbac_pending_free(ctx);
    xSemaphoreGive(ctx->pending_lock);
}

static size_t pbac_pending_next_cap(size_t cap, size_t need)
{
    if (cap < PBAC_PENDING_CAP_MIN) {
        cap = PBAC_PENDING_CAP_MIN;
    }
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            return need;
        }
        cap *= 2;
    }
    return cap;
}

static esp_err_t pbac_pending_append(pbac_ctx_t *ctx, const uint8_t *data, size_t len)
{
    esp_err_t ret = ESP_OK;
    size_t need;
    size_t cap;
    char *grown;

    if (len == 0) {
        return ESP_OK;
    }
    if (data == NULL || len > SIZE_MAX - 1) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(ctx->pending_lock, portMAX_DELAY);
    if (ctx->pending_len > SIZE_MAX - 1 - len) {
        ret = ESP_ERR_NO_MEM;
        goto out;
    }
    need = ctx->pending_len + len + 1;
    if (ctx->pending_len + len > PBAC_PENDING_MAX_BYTES) {
        ret = ESP_ERR_INVALID_SIZE;
        goto out;
    }
    if (need > ctx->pending_cap) {
        cap = pbac_pending_next_cap(ctx->pending_cap, need);
        grown = heap_caps_malloc_prefer(cap, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
        if (!grown) {
            ret = ESP_ERR_NO_MEM;
            goto out;
        }
        if (ctx->pending_len > 0) {
            memcpy(grown, ctx->pending, ctx->pending_len);
        }
        heap_caps_free(ctx->pending);
        ctx->pending = grown;
        ctx->pending_cap = cap;
    }
    memcpy(ctx->pending + ctx->pending_len, data, len);
    ctx->pending_len += len;
    ctx->pending[ctx->pending_len] = '\0';
out:
    xSemaphoreGive(ctx->pending_lock);
    return ret;
}

/* Caller must hold pending_lock. */
static void pbac_pending_discard_front(pbac_ctx_t *ctx, size_t drop)
{
    size_t keep;

    if (drop == 0 || ctx->pending == NULL) {
        return;
    }
    if (drop >= ctx->pending_len) {
        heap_caps_free(ctx->pending);
        ctx->pending = NULL;
        ctx->pending_len = 0;
        ctx->pending_cap = 0;
        return;
    }
    keep = ctx->pending_len - drop;
    memmove(ctx->pending, ctx->pending + drop, keep);
    ctx->pending_len = keep;
    ctx->pending[ctx->pending_len] = '\0';
}

static size_t pbac_begin_prefix_len(const char *buf, size_t len)
{
    size_t max_len = PBAC_VCARD_BEGIN_LEN - 1;

    if (len < max_len) {
        max_len = len;
    }
    for (size_t n = max_len; n > 0; n--) {
        if (strncasecmp(buf + len - n, PBAC_VCARD_BEGIN_MARKER, n) == 0) {
            return n;
        }
    }
    return 0;
}

static bool pbac_notify_card(pbac_ctx_t *ctx, char *card)
{
    uint32_t gen = ctx->pending_gen;
    esp_bt_audio_pb_history_t history = {0};

    if (vcard_parse(card, &history) == ESP_OK) {
        if (history.timestamp) {
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PHONEBOOK_HISTORY, &history);
        } else {
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PHONEBOOK_ENTRY, &history.entry);
        }
    }
    if (history.entry.tel) {
        heap_caps_free(history.entry.tel);
    }
    heap_caps_free(card);
    if (pbac_ctx != ctx || ctx->pending_gen != gen) {
        return false;
    }
    return true;
}

static void pbac_pending_consume(pbac_ctx_t *ctx, bool final)
{
    for (;;) {
        size_t begin_off;
        size_t end_rel;
        size_t card_len;
        size_t drop;
        char *card = NULL;

        /* The card is consumed under the lock; the user is notified outside it since a callback may re-enter. */
        xSemaphoreTake(ctx->pending_lock, portMAX_DELAY);
        if (pbac_ctx != ctx || ctx->pending == NULL || ctx->pending_len == 0) {
            xSemaphoreGive(ctx->pending_lock);
            return;
        }
        begin_off = find_vcard_marker(ctx->pending, ctx->pending_len,
                                      PBAC_VCARD_BEGIN_MARKER, PBAC_VCARD_BEGIN_LEN);
        if (begin_off >= ctx->pending_len) {
            if (!final) {
                size_t keep = pbac_begin_prefix_len(ctx->pending, ctx->pending_len);
                pbac_pending_discard_front(ctx, ctx->pending_len - keep);
            }
            xSemaphoreGive(ctx->pending_lock);
            return;
        }
        if (begin_off > 0) {
            pbac_pending_discard_front(ctx, begin_off);
            xSemaphoreGive(ctx->pending_lock);
            continue;
        }
        end_rel = find_vcard_marker(ctx->pending + PBAC_VCARD_BEGIN_LEN,
                                    ctx->pending_len - PBAC_VCARD_BEGIN_LEN,
                                    PBAC_VCARD_END_MARKER, PBAC_VCARD_END_LEN);
        if (end_rel >= ctx->pending_len - PBAC_VCARD_BEGIN_LEN) {
            xSemaphoreGive(ctx->pending_lock);
            return;
        }
        card_len = PBAC_VCARD_BEGIN_LEN + end_rel + PBAC_VCARD_END_LEN;
        drop = card_len;
        while (drop < ctx->pending_len) {
            char c = ctx->pending[drop];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                break;
            }
            drop++;
        }
        card = heap_caps_malloc_prefer(card_len + 1, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
        if (card) {
            memcpy(card, ctx->pending, card_len);
            card[card_len] = '\0';
        } else {
            ESP_LOGW(TAG, "Phonebook entry dropped: no memory");
        }
        pbac_pending_discard_front(ctx, drop);
        xSemaphoreGive(ctx->pending_lock);
        if (!card) {
            continue;
        }
        if (!pbac_notify_card(ctx, card)) {
            return;
        }
    }
}

static void pbac_pull_finish(pbac_ctx_t *ctx)
{
    size_t dropped;

    xSemaphoreTake(ctx->pending_lock, portMAX_DELAY);
    dropped = ctx->pending_len;
    pbac_pending_free(ctx);
    xSemaphoreGive(ctx->pending_lock);
    if (dropped > 0) {
        ESP_LOGW(TAG, "Phonebook data discarded: incomplete vCard, %u bytes", (unsigned)dropped);
    }
    ctx->pull_active = false;
}

static esp_err_t pbac_pull_begin(const char *name, esp_pbac_pull_phone_book_app_param_t *app_param)
{
    esp_err_t ret;

    /* Claim under the lock: a losing fetch cannot touch the pull it lost to. The post waits for the BTC queue. */
    xSemaphoreTake(pbac_ctx->pending_lock, portMAX_DELAY);
    if (pbac_ctx->pull_active) {
        xSemaphoreGive(pbac_ctx->pending_lock);
        ESP_LOGE(TAG, "Fetch failed: phonebook request in progress");
        return ESP_ERR_INVALID_STATE;
    }
    pbac_pending_free(pbac_ctx);
    pbac_ctx->pull_active = true;
    xSemaphoreGive(pbac_ctx->pending_lock);

    ret = esp_pbac_pull_phone_book(pbac_ctx->conn_handle, name, app_param);
    if (ret != ESP_OK) {
        pbac_ctx->pull_active = false;
        ESP_LOGE(TAG, "Phonebook pull failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

static void bt_app_pbac_cb(esp_pbac_event_t event, esp_pbac_param_t *param)
{
    if (!pbac_ctx || !param) {
        ESP_LOGW(TAG, "PBAC callback ignored: %s", !pbac_ctx ? "not initialized" : "param is NULL");
        return;
    }
    switch (event) {
        case ESP_PBAC_CONNECTION_STATE_EVT: {
            ESP_LOGI(TAG, "PBAC connection state evt: state %d", param->conn_stat.connected);
            if (param->conn_stat.connected) {
                pbac_ctx->conn_handle = param->conn_stat.handle;
                if (!pbac_ctx->pull_active) {
                    esp_pbac_pull_phone_book_app_param_t app_param = {0};
                    app_param.include_max_list_count = 1;
                    app_param.max_list_count = 0;
                    pbac_pull_begin("telecom/pb.vcf", &app_param);
                }
            } else {
                pbac_ctx->conn_handle = ESP_PBAC_INVALID_HANDLE;
                pbac_pending_reset(pbac_ctx);
                pbac_ctx->pull_active = false;
            }
            esp_bt_audio_event_classic_profile_st_t conn_event = {
                .role = ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE,
                .state = param->conn_stat.connected ? ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_CONNECTED
                                                    : ESP_BT_AUDIO_CLASSIC_PROFILE_STATE_DISCONNECTED,
                .reason = param->conn_stat.reason,
            };
            memcpy(conn_event.addr, param->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
            bt_audio_event_notify(ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG, &conn_event);
            break;
        }
        case ESP_PBAC_SET_PHONE_BOOK_RESPONSE_EVT: {
            ESP_LOGD(TAG, "PBAC set phone book response evt: result %d", param->set_phone_book_rsp.result);
            break;
        }
        case ESP_PBAC_PULL_PHONE_BOOK_RESPONSE_EVT: {
            bool final = param->pull_phone_book_rsp.final;
            esp_pbac_status_t result = param->pull_phone_book_rsp.result;
            uint16_t data_len = param->pull_phone_book_rsp.data_len;
            uint8_t *data = param->pull_phone_book_rsp.data;
            bool include_size = param->pull_phone_book_rsp.include_phone_book_size;
            uint16_t phone_book_size = param->pull_phone_book_rsp.phone_book_size;
            bool body_ok = true;

            if (!pbac_ctx->pull_active) {
                break;
            }
            if (result != ESP_PBAC_SUCCESS) {
                ESP_LOGW(TAG, "Phonebook pull failed: result %d, %u bytes discarded",
                         (int)result, (unsigned)pbac_ctx->pending_len);
                pbac_pending_reset(pbac_ctx);
                pbac_ctx->pull_active = false;
                break;
            }
            if (data_len > 0) {
                if (data == NULL) {
                    ESP_LOGW(TAG, "Phonebook chunk ignored: data is NULL, %u pending bytes discarded",
                             (unsigned)pbac_ctx->pending_len);
                    pbac_pending_reset(pbac_ctx);
                    body_ok = false;
                } else {
                    esp_err_t append_ret = pbac_pending_append(pbac_ctx, data, data_len);
                    if (append_ret == ESP_ERR_INVALID_SIZE) {
                        ESP_LOGW(TAG, "Phonebook pull discarded: pending vCard exceeds %d bytes",
                                 PBAC_PENDING_MAX_BYTES);
                        pbac_pending_reset(pbac_ctx);
                        pbac_ctx->pull_active = false;
                        break;
                    } else if (append_ret != ESP_OK) {
                        ESP_LOGW(TAG, "Phonebook chunk append failed: no memory, %u pending bytes discarded",
                                 (unsigned)pbac_ctx->pending_len);
                        pbac_pending_reset(pbac_ctx);
                        body_ok = false;
                    }
                }
            }
            if (final && include_size && pbac_ctx->pull_active) {
                bt_audio_event_notify(ESP_BT_AUDIO_EVENT_PHONEBOOK_COUNT, &phone_book_size);
                if (!pbac_ctx) {
                    return;
                }
            }
            if (!pbac_ctx->pull_active) {
                break;
            }
            if (!body_ok) {
                if (final) {
                    pbac_ctx->pull_active = false;
                }
                break;
            }
            pbac_pending_consume(pbac_ctx, final);
            if (!pbac_ctx) {
                return;
            }
            if (final && pbac_ctx->pull_active) {
                pbac_pull_finish(pbac_ctx);
            }
            break;
        }
        default:
            break;
    }
}

esp_err_t bt_audio_pbac_connect(uint8_t *bda)
{
    if (!pbac_ctx) {
        ESP_LOGE(TAG, "PBAC not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (pbac_ctx->conn_handle != ESP_PBAC_INVALID_HANDLE) {
        ESP_LOGE(TAG, "PBAC already connected");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = esp_pbac_connect(bda);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to connect PBAC: %d", ret);
        return ret;
    }
    ESP_LOGI(TAG, "PBAC connect");
    return ESP_OK;
}

esp_err_t bt_audio_pbac_disconnect(uint8_t *bda)
{
    if (!pbac_ctx) {
        ESP_LOGE(TAG, "PBAC not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (pbac_ctx->conn_handle == ESP_PBAC_INVALID_HANDLE) {
        ESP_LOGE(TAG, "PBAC not connected");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = esp_pbac_disconnect(pbac_ctx->conn_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to disconnect PBAC: %d", ret);
        return ret;
    }
    pbac_ctx->conn_handle = ESP_PBAC_INVALID_HANDLE;
    pbac_pending_reset(pbac_ctx);
    pbac_ctx->pull_active = false;
    ESP_LOGI(TAG, "PBAC disconnect");
    return ESP_OK;
}

esp_err_t bt_audio_pbac_fetch(uint8_t target, uint16_t start_idx, uint16_t count)
{
    if (!pbac_ctx) {
        ESP_LOGE(TAG, "PBAC not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (pbac_ctx->conn_handle == ESP_PBAC_INVALID_HANDLE) {
        ESP_LOGE(TAG, "PBAC not connected");
        return ESP_ERR_INVALID_STATE;
    }
    if (pbac_ctx->pull_active) {
        ESP_LOGE(TAG, "Fetch failed: phonebook request in progress");
        return ESP_ERR_INVALID_STATE;
    }
    esp_pbac_pull_phone_book_app_param_t app_param = {0};
    const char *name = NULL;
    if (start_idx > 0) {
        app_param.include_list_start_offset = 1;
        app_param.list_start_offset = start_idx;
    }
    if (count > 0) {
        app_param.include_max_list_count = 1;
        app_param.max_list_count = count;
    }
    if (target == ESP_BT_AUDIO_PB_FETCH_TARGET_MAIN_PB) {
        name = "telecom/pb.vcf";
    } else if (target == ESP_BT_AUDIO_PB_FETCH_TARGET_INCOMING_HISTORY) {
        name = "telecom/ich.vcf";
    } else if (target == ESP_BT_AUDIO_PB_FETCH_TARGET_OUTGOING_HISTORY) {
        name = "telecom/och.vcf";
    } else if (target == ESP_BT_AUDIO_PB_FETCH_TARGET_MISSED_HISTORY) {
        name = "telecom/mch.vcf";
    } else if (target == ESP_BT_AUDIO_PB_FETCH_TARGET_COMBINED_HISTORY) {
        name = "telecom/cch.vcf";
    } else {
        ESP_LOGE(TAG, "Invalid target: %d", target);
        return ESP_ERR_INVALID_ARG;
    }
    return pbac_pull_begin(name, &app_param);
}

esp_err_t bt_audio_pbac_init(void)
{
    esp_err_t ret = ESP_OK;
    if (pbac_ctx) {
        ESP_LOGI(TAG, "PBAC already initialized");
        return ESP_ERR_INVALID_STATE;
    }
    pbac_ctx = heap_caps_calloc_prefer(1, sizeof(pbac_ctx_t), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT);
    ESP_RETURN_ON_FALSE(pbac_ctx, ESP_ERR_NO_MEM, TAG, "Failed to malloc space for pbac_ctx");
    pbac_ctx->pending_lock = xSemaphoreCreateMutex();
    if (!pbac_ctx->pending_lock) {
        ESP_LOGE(TAG, "PBAC init failed: no memory for pending lock");
        free(pbac_ctx);
        pbac_ctx = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_GOTO_ON_ERROR(esp_pbac_register_callback(bt_app_pbac_cb), fail, TAG, "esp_pbac_register_callback failed");
    ESP_GOTO_ON_ERROR(esp_pbac_init(), fail, TAG, "esp_pbac_init failed");
    ESP_LOGI(TAG, "PBAC init success");
    return ESP_OK;

fail:
    vSemaphoreDelete(pbac_ctx->pending_lock);
    heap_caps_free(pbac_ctx);
    pbac_ctx = NULL;
    return ret;
}

esp_err_t bt_audio_pbac_deinit(void)
{
    if (!pbac_ctx) {
        ESP_LOGI(TAG, "PBAC not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    if (pbac_ctx->conn_handle != ESP_PBAC_INVALID_HANDLE) {
        esp_err_t disc_ret = bt_audio_pbac_disconnect(NULL);
        if (disc_ret != ESP_OK && disc_ret != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "PBAC disconnect before deinit failed: %s", esp_err_to_name(disc_ret));
        }
    }
    pbac_pending_reset(pbac_ctx);
    pbac_ctx->pull_active = false;
    ESP_ERROR_CHECK(esp_pbac_deinit());
    vSemaphoreDelete(pbac_ctx->pending_lock);
    heap_caps_free(pbac_ctx);
    pbac_ctx = NULL;
    ESP_LOGI(TAG, "PBAC deinit success");
    return ESP_OK;
}
