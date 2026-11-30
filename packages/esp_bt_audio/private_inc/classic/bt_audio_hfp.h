/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdint.h>

#include "esp_err.h"
#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
#include "esp_hf_defs.h"
#endif  /* CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

#if CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI
/**
 * @brief  Get the payload pointer from an HFP audio buffer
 *
 * @param[in]  audio_buf  HFP audio buffer allocated by the role buffer allocator
 *
 * @return
 *       - Payload  pointer stored in the buffer
 */
static inline uint8_t *bt_audio_hfp_buff_get_data(void *audio_buf)
{
    return ((esp_hf_audio_buff_t *)audio_buf)->data;
}

/**
 * @brief  Set the payload length of an HFP audio buffer
 *
 * @param[in]  audio_buf  HFP audio buffer allocated by the role buffer allocator
 * @param[in]  data_len   Payload length in bytes
 */
static inline void bt_audio_hfp_buff_set_data_len(void *audio_buf, uint32_t data_len)
{
    ((esp_hf_audio_buff_t *)audio_buf)->data_len = data_len;
}
#endif  /* CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI */

/**
 * @brief  Initialize HFP Hands-Free unit
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_NO_MEM         No memory available
 *       - ESP_ERR_INVALID_STATE  If already initialized
 */
esp_err_t bt_audio_hfp_hf_init(void);

/**
 * @brief  Deinitialize HFP Hands-Free unit
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If not initialized
 */
esp_err_t bt_audio_hfp_hf_deinit(void);

/**
 * @brief  Connect the HFP Hands-Free unit to a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If the HFP Hands-Free unit is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_hfp_hf_connect(uint8_t *bda);

/**
 * @brief  Disconnect the HFP Hands-Free unit from a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If the HFP Hands-Free unit is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_hfp_hf_disconnect(uint8_t *bda);

/**
 * @brief  Initialize HFP Audio Gateway
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_NO_MEM         No memory available
 *       - ESP_ERR_INVALID_STATE  If already initialized
 */
esp_err_t bt_audio_hfp_ag_init(void);

/**
 * @brief  Deinitialize HFP Audio Gateway
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If not initialized
 */
esp_err_t bt_audio_hfp_ag_deinit(void);

/**
 * @brief  Connect the HFP Audio Gateway to a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If the HFP Audio Gateway is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_hfp_ag_connect(uint8_t *bda);

/**
 * @brief  Disconnect the HFP Audio Gateway from a peer
 *
 * @param[in]  bda  Peer Bluetooth address
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If the HFP Audio Gateway is not initialized
 *       - Others                 Stack call failed
 */
esp_err_t bt_audio_hfp_ag_disconnect(uint8_t *bda);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
