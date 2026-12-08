/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Mount an in-RAM VFS at `/sdcard`
 *
 *         Allocate a source cache and a destination cache, trying 2 MiB first and halving until both fit.
 *         `gmf_ut_test.mp3` and `gmf_ut_test2.mp3` share the source cache. Any other path uses the
 *         destination cache. A write that does not fit is the end of the file
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Not enough memory for the source and destination caches
 *       - Others          Failed to register the RAM VFS
 */
esp_err_t esp_gmf_ut_prepare_fs(void);

/**
 * @brief  Unregister the RAM VFS and free both caches
 */
void esp_gmf_ut_release_fs(void);

int verify_two_files(const char *src_path, const char *dest_path);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
