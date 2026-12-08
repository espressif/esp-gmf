# SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
#
# SPDX-License-Identifier: Apache-2.0

import pytest
import os

from pytest_embedded import Dut

@pytest.mark.parametrize('target', ['esp32', 'esp32s3', 'esp32s31'], indirect=True)
def test_pipeline_play_http_music_str_detect(dut: Dut) -> None:
    try:
        # The '[ 6 ]' teardown log is printed after ERROR as well, so require the pipeline FINISHED event first
        dut.expect(r'PIPELINE_PLAY_HTTP_MUSIC\: Receive pipeline event: el: [^,]+, type: [0-9a-f]+, sub: ESP_GMF_EVENT_STATE_FINISHED', timeout=60)
        dut.expect(r'PIPELINE_PLAY_HTTP_MUSIC\: \[ 6 \] Destroy all the resources', timeout=30)
    except StopIteration as e:
        raise RuntimeError('DUT serial stream ended unexpectedly') from e
