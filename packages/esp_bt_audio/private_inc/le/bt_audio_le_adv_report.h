/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_bt_audio_le.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Parse advertising data fields
 *
 * @param[in]  ad        Advertising payload
 * @param[in]  ad_len    Advertising payload length
 * @param[in]  callback  Callback invoked for each valid field
 * @param[in]  user_ctx  Callback context
 */
void bt_audio_le_adv_data_parse(const uint8_t *ad, size_t ad_len, bool (*callback)(uint8_t type, const uint8_t *data, uint8_t data_len, void *user_ctx), void *user_ctx);

/**
 * @brief  Fill a parsed LE Audio advertising report
 *
 * @param[out]  report       Parsed report
 * @param[in]   addr         Peer address
 * @param[in]   addr_type    Peer address type
 * @param[in]   sid          Advertising SID
 * @param[in]   rssi         Received signal strength
 * @param[in]   connectable  True for connectable advertising
 * @param[in]   ad           Advertising payload
 * @param[in]   ad_len       Advertising payload length
 */
void bt_audio_le_adv_report_fill(esp_bt_audio_le_adv_report_t *report, const uint8_t addr[6], uint8_t addr_type, uint8_t sid, int32_t rssi, bool connectable, const uint8_t *ad, size_t ad_len);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
