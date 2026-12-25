/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "settings.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

void capture_set_skip_storage_test(bool skip_storage);

int auto_customized_audio_capture_test(int timeout, bool dual);

int demo_capture_one_shot(int timeout, bool dual_path);

int demo_capture_to_storage(int timeout, bool dual_path);

int demo_video_capture_with_overlay(int timeout, bool dual);

#if defined(TEST_WITH_VIDEO) && (VIDEO_WIDTH > 0)
int demo_video_capture_multi_overlay_regions(int timeout, bool dual);
#endif  /* defined(TEST_WITH_VIDEO) && (VIDEO_WIDTH > 0) */

int auto_audio_only_path_test(int timeout, bool dual);

int auto_audio_only_bypass_test(int timeout, bool dual);

int manual_audio_only_path_test(int timeout, bool dual);

int advance_audio_only_path_test(int timeout, bool dual);

int auto_video_only_path_test(int timeout, bool dual);

int manual_video_only_path_test(int timeout, bool dual);

int advance_video_only_path_test(int timeout, bool dual);

int auto_av_path_test(int timeout, bool dual);

int auto_av_path_dynamic_enable_test(int timeout, bool dual);

int auto_av_sync_dynamic_enable_test(int timeout, bool dual);

int rapid_start_stop_race_test(int iterations);

int msg_q_multi_consumer_test(int timeout_ms);

int non_pcm_fake_aud_pts_test(int timeout_ms);

int sink_cache_pending_test(int pending_ms, bool dual);

int manual_av_path_test(int timeout, bool dual);

int advance_av_path_test(int timeout, bool dual);

int auto_av_muxer_path_test(int timeout, bool dual);

int advance_av_muxer_path_test(int timeout, bool dual);

int dynamic_enable_muxer_after_start(int timeout, bool dual_path);

int dynamic_setup_after_start(int timeout, bool dual_path);

int test_capture_with_decode_all(void);

int test_full_speed_decode_perf(void);

int audio_src_sync_read_path_test(int timeout, bool dual);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
