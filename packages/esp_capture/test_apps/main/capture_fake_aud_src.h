/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_capture_audio_src_if.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  This API provide a fake implementation for capture audio source
 *         Specially used for unit test cases
 *
 * @return
 *       - NULL    Not enough memory for audio fake source
 *       - Others  Fake audio source interface
 */
esp_capture_audio_src_if_t *esp_capture_new_audio_fake_src(void);

/**
 * @brief  Create a fake non-PCM audio source that outputs custom PTS timestamps
 *         starting at `start_pts` and advancing by `step_ms` per frame.
 *
 * @param[in]  codec_id   Encoded format ID (e.g. ESP_CAPTURE_FMT_ID_G711A)
 * @param[in]  start_pts  PTS (ms) for the first frame after start
 * @param[in]  step_ms    PTS increment (ms) per frame
 *
 * @return
 *       - NULL    Not enough memory
 *       - Others  Fake audio source interface
 */
esp_capture_audio_src_if_t *esp_capture_new_audio_fake_src_non_pcm(esp_capture_format_id_t codec_id,
                                                                   uint32_t start_pts, uint32_t step_ms);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
