/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "esp_bt_audio_defs.h"

/**
 * @brief  Initialize the console
 */
void cli_init(void);

/**
 * @brief  Check whether a discovered device matches disc_start -n
 *
 * @param[in]  tech  Technology that reported the device
 * @param[in]  name  Device name
 *
 * @return
 *       - true   Device should be connected
 *       - false  Device should not be connected
 */
bool cli_bt_device_found(esp_bt_audio_tech_t tech, const char *name);

/**
 * @brief  Consume the target name configured by disc_start -n
 *
 * @note  Call only after the auto-connect request has been queued successfully.
 */
void cli_bt_target_consume(void);

/**
 * @brief  Stop the active Classic and LE discovery session
 */
void cli_bt_discovery_stop(void);

/**
 * @brief  Callback function for connection state changed
 *
 * @param[in]  bda        Device address
 * @param[in]  connected  Connection state
 *
 * @return
 *       - void
 */
void cli_bt_device_conn_st_chg(const uint8_t *bda, bool connected);
