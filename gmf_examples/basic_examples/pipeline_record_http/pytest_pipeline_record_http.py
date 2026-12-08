# SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
#
# SPDX-License-Identifier: Apache-2.0

import pytest
import os

from pytest_embedded import Dut

@pytest.mark.parametrize('target', ['esp32', 'esp32s3', 'esp32p4', 'esp32s31'], indirect=True)
@pytest.mark.temp_skip_ci(targets=['esp32', 'esp32s3', 'esp32p4', 'esp32s31'], reason='No running in CI')
def test_pipeline_record_http_str_detect(dut: Dut)-> None:
    # The device logs any response body; server.py returns this body only after it saved the upload (HTTP 200)
    dut.expect(r'REC_HTTP: Got HTTP Response = File \S+ was written, size \d+', timeout=30)
