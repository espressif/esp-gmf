# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
#
# SPDX-License-Identifier: Apache-2.0

import pytest
from pytest_embedded import Dut

@pytest.mark.parametrize('target', ['esp32', 'esp32s3', 'esp32p4', 'esp32s31'], indirect=True)
def test_cli(dut: Dut) -> None:
    dut.expect(r'Entering main application loop', timeout=30)

    dut.write('help')
    dut.expect(r'Exit the application')

    dut.write('tone')
    # Printed only after the flash pipeline was created, configured and started successfully
    dut.expect(r'AUDIO_MULTI_SRC_PLAYER: Flash tone playback started', timeout=30)
    # Printed only when the flash pipeline reports FINISHED (or STOPPED), not on ERROR
    dut.expect(r'AUDIO_MULTI_SRC_PLAYER: Flash playback finished, restoring original playback', timeout=30)

    dut.write('exit')
    dut.expect(r'Application cleanup completed', timeout=10)
