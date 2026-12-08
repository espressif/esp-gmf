/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_bt_audio_stream.h"
#include "esp_gmf_element.h"
#include "esp_gmf_err.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Initialize a stereo-PCM-to-dual-mono-LC3 element
 *
 * @param[out]  handle  Element handle populated on success
 *
 * @return
 *       - ESP_GMF_ERR_OK           On success
 *       - ESP_GMF_ERR_INVALID_ARG  If handle is NULL
 *       - ESP_GMF_ERR_MEMORY_LACK  If memory allocation fails
 *       - ESP_GMF_ERR_FAIL         If element or Bluetooth IO initialization fails
 */
esp_gmf_err_t dual_lc3_enc_init(esp_gmf_element_handle_t *handle);

/**
 * @brief  Bind or unbind a Bluetooth LC3 stream
 *
 * @note  The stream is retained, not owned.
 *
 * @param[in]  handle   Element handle returned by dual_lc3_enc_init()
 * @param[in]  channel  Output channel index: 0 for left and 1 for right
 * @param[in]  stream   Bluetooth LC3 stream handle, or NULL to unbind
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If handle is NULL or channel is out of range
 *       - ESP_ERR_INVALID_STATE  If the stream codec configuration is invalid or incompatible
 *       - ESP_FAIL               If the LC3 encoder cannot be opened
 */
esp_err_t dual_lc3_enc_set_stream(esp_gmf_element_handle_t handle, uint8_t channel,
                                  esp_bt_audio_stream_handle_t stream);

/**
 * @brief  Start or stop LC3 output for one channel
 *
 * @param[in]  handle   Element handle returned by dual_lc3_enc_init()
 * @param[in]  channel  Output channel index: 0 for left and 1 for right
 * @param[in]  active   True to enable output, false to discard output
 *
 * @return
 *       - ESP_OK                     On success
 *       - ESP_ERR_INVALID_ARG        If handle is NULL or channel is out of range
 *       - ESP_GMF_ERR_INVALID_STATE  If no Bluetooth stream is bound to this channel
 */
esp_err_t dual_lc3_enc_set_channel_active(esp_gmf_element_handle_t handle, uint8_t channel,
                                          bool active);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
