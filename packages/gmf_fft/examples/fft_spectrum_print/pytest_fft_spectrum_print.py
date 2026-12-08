# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
#
# SPDX-License-Identifier: Apache-2.0

import pytest
from pytest_embedded import Dut

# Upper bounds from the component README worst-case round-trip errors at N=512
# (peak input 10000): 183 for the N/4 path and 39 for the HP path.
ROUNDTRIP_MAX_ERR = 183
HP_ROUNDTRIP_MAX_ERR = 39


@pytest.mark.parametrize('target', ['esp32s3', 'esp32p4', 'esp32s31'], indirect=True)
@pytest.mark.parametrize(
    'config',
    [
        'default',
    ],
    indirect=True,
)
def test_fft_spectrum_print(dut: Dut) -> None:
    res = dut.expect(r'Round-trip peak error after scaling by N/4: (\d+)', timeout=120)
    err = int(res.group(1).decode())
    assert err <= ROUNDTRIP_MAX_ERR, f'N/4 round-trip peak error {err} > {ROUNDTRIP_MAX_ERR}'
    res = dut.expect(r'HP round-trip peak error \(Q15, no N/4\): (\d+)', timeout=30)
    hp_err = int(res.group(1).decode())
    assert hp_err <= HP_ROUNDTRIP_MAX_ERR, f'HP round-trip peak error {hp_err} > {HP_ROUNDTRIP_MAX_ERR}'
