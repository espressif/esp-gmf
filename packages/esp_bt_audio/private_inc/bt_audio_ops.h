/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Playback operations
 */
typedef struct {
    esp_err_t (*play)(void);                        /*!< Play */
    esp_err_t (*pause)(void);                       /*!< Pause */
    esp_err_t (*stop)(void);                        /*!< Stop */
    esp_err_t (*next)(void);                        /*!< Next track */
    esp_err_t (*prev)(void);                        /*!< Previous track */
    esp_err_t (*request_metadata)(uint32_t mask);   /*!< Request metadata */
    esp_err_t (*reg_notifications)(uint32_t mask);  /*!< Register remote notifications */
} esp_bt_audio_playback_ops_t;

/**
 * @brief  Volume operations
 */
typedef struct {
    esp_err_t (*set_absolute)(uint32_t vol);  /*!< Set absolute volume */
    esp_err_t (*set_relative)(bool up_down);  /*!< Set relative volume, true: up, false: down */
    esp_err_t (*notify)(uint32_t vol);        /*!< Volume changed notification */
} esp_bt_audio_vol_ops_t;

/**
 * @brief  Call control operations
 */
typedef struct {
    esp_err_t (*answer_call)(uint8_t idx);  /*!< Answer an incoming call */
    esp_err_t (*reject_call)(uint8_t idx);  /*!< Reject an incoming call or hang up current call */
    esp_err_t (*dial)(const char *number);  /*!< Dial a number; NULL or empty redials the last number */
} esp_bt_audio_call_ops_t;

/**
 * @brief  Initialize Bluetooth operations
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_NO_MEM         No memory available
 *       - ESP_ERR_INVALID_STATE  If already initialized
 */
esp_err_t bt_audio_ops_init(void);

/**
 * @brief  Deinitialize Bluetooth operations
 */
void bt_audio_ops_deinit(void);

/**
 * @brief  Get playback operations
 *
 * @param[out]  playback_ops  Pointer to store playback operations
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid argument
 *       - ESP_ERR_INVALID_STATE  If not initialized
 */
esp_err_t bt_audio_ops_get_playback(esp_bt_audio_playback_ops_t *playback_ops);

/**
 * @brief  Set playback operations
 *
 * @param[in]  playback_ops  Pointer to playback operations
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid argument
 *       - ESP_ERR_INVALID_STATE  If not initialized
 */
esp_err_t bt_audio_ops_set_playback(esp_bt_audio_playback_ops_t *playback_ops);

/**
 * @brief  Get volume operations
 *
 * @param[out]  vol_ops  Pointer to store volume operations
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid argument
 *       - ESP_ERR_INVALID_STATE  If not initialized
 */
esp_err_t bt_audio_ops_get_vol(esp_bt_audio_vol_ops_t *vol_ops);

/**
 * @brief  Set volume operations
 *
 * @param[in]  vol_ops  Pointer to volume operations
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid argument
 *       - ESP_ERR_INVALID_STATE  If not initialized
 */
esp_err_t bt_audio_ops_set_vol(esp_bt_audio_vol_ops_t *vol_ops);

/**
 * @brief  Get call control operations
 *
 * @param[out]  call_ops  Pointer to store call operations
 */
esp_err_t bt_audio_ops_get_call(esp_bt_audio_call_ops_t *call_ops);

/**
 * @brief  Set call control operations
 *
 * @param[in]  call_ops  Pointer to call operations
 */
esp_err_t bt_audio_ops_set_call(esp_bt_audio_call_ops_t *call_ops);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
