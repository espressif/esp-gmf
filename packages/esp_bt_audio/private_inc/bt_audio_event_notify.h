/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include "esp_bt_audio_event.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Notify the user event callback registered in `esp_bt_audio_init()`
 *
 * @note  The callback runs with the lifecycle gate released; do not call `esp_bt_audio_deinit()` from it (returns ESP_ERR_INVALID_STATE).
 *
 * @param[in]  event       Event type
 * @param[in]  event_data  Pointer to event data; valid only until the callback returns
 */
void bt_audio_event_notify(esp_bt_audio_event_t event, void *event_data);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
