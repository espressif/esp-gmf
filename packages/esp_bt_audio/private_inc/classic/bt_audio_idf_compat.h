/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include "esp_idf_version.h"

/* The by-handle Classic APIs need v6.2; for AVRCP that means esp_avrc_conn_hdl_t, which release/v6.2
 * carries only once the AVRCP session handle change lands (earlier v6.2 snapshots pass the A2DP handle). */
#define BT_AUDIO_IDF_CLASSIC_LEGACY_API  \
    (ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 2, 0))
