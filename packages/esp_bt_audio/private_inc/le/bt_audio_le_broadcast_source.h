/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_bt_hub_le.h"
#include "esp_bt_audio_defs.h"
#include "bt_audio_le_adv_builder.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Initialize LE broadcast source (BIG + streams) for the given configuration.
 *
 * @param[in]  cfg          Global LE Audio configuration (broadcast subgroup in cfg->bsrc).
 * @param[in]  adv_builder  Builder used to append BAS broadcast announcement AD.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    If cfg or adv_builder is NULL
 *       - ESP_ERR_INVALID_STATE  If already initialized
 *       - ESP_ERR_NO_MEM         If allocation fails
 *       - Other                  non-zero codes from BAP or advertising builder APIs
 */
esp_err_t bt_audio_le_broadcast_source_init(const esp_bt_audio_le_cfg_t *cfg, bt_audio_le_adv_builder_t adv_builder);

/**
 * @brief  Configure periodic advertising payload (BASE) and start periodic adv on a handle.
 *
 * @param[in]  adv  Extended-advertising lease. NULL or stale fails in the host data call
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Broadcast source is not initialized
 *       - ESP_ERR_NO_MEM         Periodic advertising payload does not fit
 *       - ESP_FAIL               Configure or start failed
 *       - Others                 Setting periodic advertising data failed
 */
esp_err_t bt_audio_le_broadcast_source_start_periodic_adv(esp_bt_hub_le_ext_adv_handle_t adv);

/**
 * @brief  Start profile-owned periodic advertising
 *
 * @param[in]  adv  Extended-advertising lease owned by the LE coordinator
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Broadcast source is not initialized
 *       - Others                 Host periodic advertising failure
 */
esp_err_t bt_audio_le_broadcast_source_start_advertising(esp_bt_hub_le_ext_adv_handle_t adv);

/**
 * @brief  Stop profile-owned periodic advertising
 *
 * @param[in]  adv  Extended-advertising lease owned by the LE coordinator
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  Broadcast source is not initialized
 *       - ESP_FAIL               Host periodic advertising stop failed
 */
esp_err_t bt_audio_le_broadcast_source_stop_advertising(esp_bt_hub_le_ext_adv_handle_t adv);

/**
 * @brief  Query whether the broadcast source requires non-connectable advertising
 *
 * @return
 *       - true  when the broadcast source is initialized
 */
bool bt_audio_le_broadcast_source_uses_nonconnectable_advertising(void);

/**
 * @brief  Add BIG extended advertising and start the broadcast source audio path.
 *
 * @param[in]  adv  Extended-advertising lease carrying the BIG
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    `adv` is NULL or stale
 *       - ESP_ERR_INVALID_STATE  Broadcast source is not initialized
 *       - ESP_ERR_NOT_SUPPORTED  Extended advertising is unavailable
 *       - Others                 ISO or BAP broadcast start failed
 */
esp_err_t bt_audio_le_broadcast_source_start(esp_bt_hub_le_ext_adv_handle_t adv);

/**
 * @brief  Stop the broadcast source audio path.
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  If not initialized
 *       - Other                  non-zero codes from BAP broadcast stop APIs
 */
esp_err_t bt_audio_le_broadcast_source_stop(void);

/**
 * @brief  Stop and destroy broadcast source, streams, and ISO state.
 */
void bt_audio_le_broadcast_source_deinit(void);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
