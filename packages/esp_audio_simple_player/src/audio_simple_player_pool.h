/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Register an IO (Input/Output) to the Audio Simple Player (ASP) pool
 *
 * @param  handle  The handle to the Audio Simple Player instance
 *
 * @return
 *       - ESP_GMF_ERR_OK  On success
 *       - Others          Failed to create or register an IO, the IOs registered before the failure stay in the pool
 */
esp_gmf_err_t asp_pool_register_io(esp_asp_handle_t handle);

/**
 * @brief  Register an audio processing to the Audio Simple Player (ASP) pool
 *
 * @param  handle  The handle to the Audio Simple Player instance
 *
 * @return
 *       - ESP_GMF_ERR_OK  On success
 *       - Others          Failed to create or register an element, the elements registered before the failure stay in the pool
 */
esp_gmf_err_t asp_pool_register_audio(esp_asp_handle_t handle);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
