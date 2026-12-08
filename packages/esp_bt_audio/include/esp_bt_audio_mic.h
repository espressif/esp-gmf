/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#include "esp_bt_audio_defs.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Mute or unmute the local microphone
 *
 * @note  Available when the MICP Microphone Device is registered. The host
 *         reports the resulting state with ESP_BT_AUDIO_EVENT_MIC_MUTE.
 *         Not ISR-safe.
 *
 * @param[in]  mute  true to mute, false to unmute
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Microphone device is not registered
 *       - Others                 Host mute or unmute failed
 */
esp_err_t esp_bt_audio_mic_set_mute(bool mute);

/**
 * @brief  Read the last reported microphone mute state
 *
 * @note  Returns the value cached from ESP_BT_AUDIO_EVENT_MIC_MUTE. This does
 *         not start a GATT read. Not ISR-safe.
 *
 * @param[out]  mute  Last mute state. Unchanged when the call fails
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    `mute` is NULL
 *       - ESP_ERR_INVALID_STATE  No mute state has been reported
 */
esp_err_t esp_bt_audio_mic_get_mute(esp_bt_audio_mic_mute_state_t *mute);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
