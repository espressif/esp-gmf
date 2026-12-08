# SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
#
# SPDX-License-Identifier: Apache-2.0

import pytest
import os

from pytest_embedded import Dut

@pytest.mark.parametrize('target', ['esp32', 'esp32s3', 'esp32p4', 'esp32s31'], indirect=True)
def test_pipeline_play_music_without_gap_str_detect(dut: Dut)-> None:
    # 'Play file' is only printed by the FINISH strategy after the next file is opened and the task is reset,
    # so seeing both playlist entries in order proves the in-task loop switched files without stopping the pipeline
    dut.expect(r'PLAY_MUSIC_NO_GAP: Play file: /sdcard/test_short.mp3', timeout=60)
    dut.expect(r'PLAY_MUSIC_NO_GAP: Play file: /sdcard/test.mp3', timeout=60)
    # FINISHED must come from the stop strategy set after the playback duration, not from an early end of the loop
    dut.expect(r'PLAY_MUSIC_NO_GAP: \[ 5 \] Wait stop event to the pipeline and stop all the pipeline', timeout=70)
    dut.expect(r'PLAY_MUSIC_NO_GAP: CB: RECV Pipeline EVT: .*sub: ESP_GMF_EVENT_STATE_FINISHED', timeout=60)
