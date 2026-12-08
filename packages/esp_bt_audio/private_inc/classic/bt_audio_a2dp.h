/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include "esp_err.h"
#include "esp_bt_audio_defs.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Initialize A2DP Sink
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_NO_MEM         No memory available
 *       - ESP_ERR_INVALID_STATE  If already initialized
 */
esp_err_t bt_audio_a2dp_sink_init(void);

/**
 * @brief  Deinitialize A2DP Sink
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If not initialized
 *       - ESP_ERR_TIMEOUT        If stack deinitialization does not complete in time
 *       - Others                 Stack deinitialization request failed
 */
esp_err_t bt_audio_a2dp_sink_deinit(void);

/**
 * @brief  Connect the A2DP sink to a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If bda is NULL
 *       - ESP_ERR_INVALID_STATE  If the A2DP sink is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_a2dp_sink_connect(uint8_t *bda);

/**
 * @brief  Disconnect the A2DP sink from a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If bda is NULL
 *       - ESP_ERR_INVALID_STATE  If the A2DP sink is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_a2dp_sink_disconnect(uint8_t *bda);

/**
 * @brief  Initialize A2DP Source
 *
 * @param[in]  classic_cfg  Classic Bluetooth configuration
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Invalid arguments
 *       - ESP_ERR_NO_MEM         No memory available
 *       - ESP_ERR_INVALID_STATE  Already initialized or Bluetooth is not enabled
 *       - ESP_FAIL               Callback registration or source init failed
 */
esp_err_t bt_audio_a2dp_src_init(const esp_bt_audio_classic_cfg_t *classic_cfg);

/**
 * @brief  Deinitialize A2DP Source
 *
 * @note  Not thread-safe; may block for up to 5 seconds per call. On error the source context remains valid; it is invalidated only when ESP_OK is returned.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If not initialized
 *       - ESP_ERR_TIMEOUT        Stack deinit did not complete within 5 seconds
 *       - Others                 Stack rejected the deinit request
 */
esp_err_t bt_audio_a2dp_src_deinit(void);

/**
 * @brief  Connect the A2DP source to a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If bda is NULL
 *       - ESP_ERR_INVALID_STATE  If the A2DP source is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_a2dp_src_connect(uint8_t *bda);

/**
 * @brief  Disconnect the A2DP source from a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If bda is NULL
 *       - ESP_ERR_INVALID_STATE  If the A2DP source is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_a2dp_src_disconnect(uint8_t *bda);

/**
 * @brief  Start A2DP source media
 *
 * @param[in]  config  Reserved media configuration
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If source media cannot be started
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_a2dp_src_media_start(void *config);

/**
 * @brief  Stop A2DP source media
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If source media is not started
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_a2dp_src_media_stop(void);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
