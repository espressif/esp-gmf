# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
#
# SPDX-License-Identifier: Apache-2.0

import pytest
import os

from pytest_embedded import Dut


@pytest.mark.parametrize('target', ['esp32', 'esp32s3', 'esp32p4', 'esp32s31'], indirect=True)
def test_pipeline_record_muxer_str_detect(dut: Dut)-> None:
    # The URL pattern callback runs only when the muxer starts the first output slice
    dut.expect(r'REC_MUXER: Muxer file pattern: /sdcard/esp_gmf_muxer_000\.mp4', timeout=20)
    # STOPPED is reported only when the requested stop ends a run without a failed job (e.g. adding packets);
    # a muxer open or write failure ends in ERROR instead
    dut.expect(r'REC_MUXER: CB: RECV Pipeline EVT: .*sub:ESP_GMF_EVENT_STATE_STOPPED', timeout=30)
    dut.expect(r'REC_MUXER: \[ 6 \] Destroy all the resources', timeout=10)
