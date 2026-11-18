# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
#
# SPDX-License-Identifier: Apache-2.0

import pytest
from pytest_embedded import Dut


@pytest.mark.parametrize('target', ['esp32s3', 'esp32p4', 'esp32s31'], indirect=True)
@pytest.mark.parametrize(
    'config',
    [
        'default',
    ],
    indirect=True,
)
def test_fft_spectrum_print(dut: Dut, unity_case_timeout: float) -> None:
    dut.expect_unity_test_output(timeout=unity_case_timeout)
