/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */
#pragma once

#include "esp_err.h"

#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_event.h"
#include "esp_bt_audio_le.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Structure for Bluetooth configuration
 */
typedef struct {
    esp_bt_audio_event_cb_t     event_cb;        /*!< Event callback function */
    void                       *event_user_ctx;  /*!< User context for the event callback */
    esp_bt_audio_classic_cfg_t  classic;         /*!< Classic Bluetooth configuration */
    esp_bt_audio_le_cfg_t       le;              /*!< LE Audio configuration */
} esp_bt_audio_config_t;

/**
 * @brief  Initialize Bluetooth module
 *
 *         Call `esp_bt_hub_init()` before this function. Profiles are initialized
 *         when the corresponding role is enabled. Events reported while a profile
 *         initializes are delivered to `event_cb`. A NULL `bt_config`, or a host
 *         that is not initialized, is rejected before the lifecycle changes.
 *         Concurrent init or deinit is rejected. Failures after initialization
 *         starts roll back through `esp_bt_audio_deinit()`. If that rollback
 *         cannot finish, the module stays allocated so deinit can be retried.
 *
 * @note  Not ISR-safe. Do not call from the event callback. May block on the
 *         host lock and on profile initialization.
 *
 * @param[in]  bt_config  Pointer to Bluetooth configuration
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Host is not initialized, audio is already initialized, or init/deinit is in progress
 *       - ESP_ERR_INVALID_ARG    `bt_config` is NULL, or Classic roles are invalid or incompatible
 *       - Others                 On failure
 */
esp_err_t esp_bt_audio_init(esp_bt_audio_config_t *bt_config);

/**
 * @brief  Deinitialize Bluetooth module
 *
 *         Stops admitting public event callbacks, then waits until every
 *         callback that already entered has returned. The wait finishes before
 *         profile teardown, operations teardown, host-client close, and context
 *         free. No new public callback starts after closing begins. A successful
 *         call removes and frees the context only after that wait.
 *
 *         Idempotent when audio is not initialized. Do not call it from the
 *         event callback: it returns ESP_ERR_INVALID_STATE and does not change
 *         lifecycle state. A concurrent deinit, or deinit while init is running
 *         on another task, returns ESP_ERR_INVALID_STATE and does not wait.
 *         May block while an admitted callback returns, while profiles stop
 *         streams, and while the host releases leases.
 *
 *         On failure the published context stays allocated, public callbacks
 *         may be delivered again, and deinit can be retried. This covers the
 *         public event callback only. It does not quiesce profile-owned
 *         callbacks or profile context.
 *
 * @note  Not ISR-safe.
 *
 * @return
 *       - ESP_OK                 On success, or if audio is not initialized
 *       - ESP_ERR_INVALID_STATE  Callback reentry, busy init/deinit, or a profile or host lease is still active
 *       - ESP_ERR_TIMEOUT        A host lock or profile teardown timed out; the module stays initialized
 *       - ESP_FAIL               Profile or advertising teardown failed; the module stays initialized
 *       - Others                 Another profile or host error; the module stays initialized for retry
 */
esp_err_t esp_bt_audio_deinit(void);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
