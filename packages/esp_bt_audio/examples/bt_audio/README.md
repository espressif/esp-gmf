# Basic Bluetooth Audio Example

- [中文版](./README_CN.md)

- Regular Example: ⭐⭐

## Example Brief

This example initializes the shared Bluetooth host with `esp_bt_hub`, then Bluetooth audio through the `esp_bt_audio` module, and uses `esp-gmf` for Bluetooth audio playback/uplink streaming. When supported by the target and Bluetooth configuration, it can also demonstrate LE Audio unicast and BIS broadcast source/receiver flows. It also provides serial commands to demonstrate Bluetooth audio playback, LE discovery/connection, and voice call control. When `CONFIG_EXAMPLE_BT_UI_ENABLE` is enabled on a board with LCD and touch support, the example additionally provides an on-device LVGL touch-screen UI with a media player, dialer, and volume bar.

### Typical Scenarios

- **Bluetooth speaker (A2DP Sink)**: Phone connects to the device to play music; supports play/pause/next/previous, volume, and metadata
- **Bluetooth source (A2DP Source)**: Device discovers and connects to Bluetooth headphones or speakers and streams local or microSD audio to the remote device
- **Bluetooth voice call (HFP HF)**: Answer/reject incoming calls, dial; call state and telephony status reporting; AEC in the GMF pipeline to improve call clarity; fetch phonebook and call history
- **LE Audio speaker/headset (TMAP)**: Device exposes LE Audio sink/source capabilities for unicast media or conversational audio, and can optionally act as a BIS broadcast media source or receiver
- **On-device UI (optional)**: LVGL touch-screen UI with splash screen, media player (cover art, track info, playback controls), dialer (numeric keypad with call button), and auto-hiding volume bar

### Prerequisites

- This example involves Bluetooth concepts and protocols; see the official [Bluetooth Specifications](https://www.bluetooth.com/specifications/specs/)
- This example uses `esp_board_manager` for board-level resources; see [ESP Board Manager](https://github.com/espressif/esp-board-manager) for setup

### Resources

- An audio development board with Audio DAC/ADC, I2S, and microSD (e.g. esp32_lyrat_mini_1_1); for A2DP Source or BIS Source, prepare a microSD card and test audio files

## Environment Setup

### Hardware Required

- **Board**: Default Classic Bluetooth setup is `esp32_lyrat_mini_1_1`; for LE Audio, use an ESP target and controller configuration that support BLE ISO/Bluetooth Audio, plus an audio board with I2S codec resources
- **Peripherals**: Audio DAC, Audio ADC, I2S, microSD card (for A2DP Source or BIS Source, store `media0.mp3`, `media1.mp3`, `media2.mp3`), LCD and touch panel (required for the optional UI)
- **Bluetooth**: Classic Bluetooth (BR/EDR) for A2DP, AVRCP, and HFP; LE Audio requires a supported NimBLE or Bluedroid host configuration, Bluetooth Audio, and ISO support

### Default IDF Branch

This example supports IDF release/v5.5 (>= v5.5.2); enabling `CONFIG_EXAMPLE_BT_UI_ENABLE` requires IDF >= v5.5.5.

### Software Requirements

- For A2DP Source or BIS Source, place three test audio files on the microSD root: `media0.mp3`, `media1.mp3`, `media2.mp3`
- For A2DP Sink, a phone or other A2DP Source device is needed; for A2DP Source, Bluetooth headphones or a speaker are needed
- For LE Audio, enable a supported NimBLE or Bluedroid host configuration, `CONFIG_BT_AUDIO`, `CONFIG_BT_ISO`, and the required ESP-IDF LE Audio profile options; use an LE Audio peer or broadcast receiver/source that matches the selected role

## Build and Flash

### Build Preparation

Before building this example, ensure the ESP-IDF environment is set up. If it is already set up, skip to the project directory and run the board setup steps below. If not, run the following in the ESP-IDF root directory to complete the environment setup. For full steps, see the [ESP-IDF Programming Guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/index.html).

```
./install.sh
. ./export.sh
```

Short steps:

- Go to this example's project directory (example path below; replace with your actual path):

```
cd $YOUR_GMF_PATH/packages/esp_bt_audio/examples/bt_audio
```

- This example uses `esp_board_manager` for board-level resources; add board support first.

> ESP-IDF supports adding a specific sdkconfig defaults file through `SDKCONFIG_DEFAULTS`. On S31, select the Classic or LE Audio defaults before running `idf.py set-target` / build commands:
>
> ```text
> export SDKCONFIG_DEFAULTS=sdkconfig.defaults.esp32s31.classic
> # or:
> export SDKCONFIG_DEFAULTS=sdkconfig.defaults.esp32s31.nimble
> # or:
> export SDKCONFIG_DEFAULTS=sdkconfig.defaults.esp32s31.bluedroid
> # PowerShell:
> $env:SDKCONFIG_DEFAULTS = "sdkconfig.defaults.esp32s31.classic"
> ```

The three S31 defaults files differ as follows:

- `sdkconfig.defaults.esp32s31.classic`: enables the BlueDroid host and Classic BT only, for Classic Bluetooth audio features such as A2DP, AVRCP, HFP, and PBAP.
- `sdkconfig.defaults.esp32s31.nimble`: enables the NimBLE host and BLE controller for LE Audio features, without Classic BT profiles.
- `sdkconfig.defaults.esp32s31.bluedroid`: enables the BlueDroid host with both Classic BT and BLE/LE Audio configurations, for cases that need both feature sets with BlueDroid.

This example uses [ESP Board Manager](https://github.com/espressif/esp-board-manager) to manage board-level resources. The [`esp-bmgr-assist`](https://pypi.org/project/esp-bmgr-assist/) helper tool is recommended as the default entry point.

Install once in your activated ESP-IDF Python environment:

```bash
pip install esp-bmgr-assist
pip install --upgrade esp-bmgr-assist  # run this command when an update is requested
```

- List supported boards:

```bash
idf.py bmgr -l
```

Example output:

```text
ℹ️  Board Components:
  espressif/esp_boards:
    [1] esp32_c3_lyra
    [2] esp32_lyrat_4_3
    [3] esp32_lyrat_mini_1_1
    [4] esp32_p4_eye
    [5] esp32_p4_function_ev_board
    [6] esp32_s31_function_coreboard_1
    [7] esp32_s31_korvo_1
    [8] esp32_s3_box_3
    [9] esp32_s3_box_lite
    [10] esp32_s3_korvo_2_3
    [11] esp32_s3_lcd_ev_board
    [12] esp_vocat_1_0
    [13] esp_vocat_1_2
```

The example output above is based on the board list and ordering from `esp_boards` 0.5.2. Different `esp_boards` versions or custom board dependencies may change the list and indexes. Use the actual output of `idf.py bmgr -l` when selecting a board.

- Select a board:

```bash
idf.py bmgr -b <board_index|board_name>
```

For example, to select `esp32_s3_korvo_2_3`:

```bash
idf.py bmgr -b 10
# or
idf.py bmgr -b esp32_s3_korvo_2_3
```

On first invocation, the component is downloaded automatically based on the `espressif/esp_board_manager` dependency declared in `main/idf_component.yml`.

> [!NOTE]
> To switch to a different board supported by `esp_board_manager`, repeat the same steps with the new board name or index.
> For a custom board, see [Creating a Board Guide](https://docs.espressif.com/projects/esp-board-manager/en/latest/create-board/index.html).
> For more information about `esp_board_manager`, see the [ESP Board Manager Getting Started Guide](https://github.com/espressif/esp-board-manager/blob/main/esp_board_manager/README.md).

### Project Configuration

Select the Bluetooth role and options in menuconfig:

```bash
idf.py menuconfig
```

Configure the following in menuconfig (example):

- `BT Audio Basic Example (GMF)` → `Classic Audio Roles Configuration` → Select A2DP role (None / A2DP Sink / A2DP Source)
- `BT Audio Basic Example (GMF)` → `Classic Audio Roles Configuration` → Select HFP role (None / HFP Handsfree / HFP Audio Gateway)
- `BT Audio Basic Example (GMF)` → `Enable LE Audio` → enable the LE Audio example flow when the target supports it
- Optional: `BT UI Configuration` → `Enable LVGL UI` → enable the on-device touch-screen UI (requires LCD and touch panel)
- Optional: `LE Audio Configuration` → select the LE Audio user case and TMAP roles, then configure LE audio location, source capability, coordinated set size, and BIS source name/code/stream count/sample rate
- `Automatically reconnect bonded unicast peers` is enabled by default. At startup, the example scans for a bonded peer advertising PACS and reconnects it; CSIP discovery then connects the other coordinated-set member.
- For A2DP Source or BIS Source, ensure microSD is configured and the card contains `media0.mp3`, `media1.mp3`, `media2.mp3`

> Press `s` to save and `Esc` to exit after configuration.

### Build and Flash Commands

- Build the example:

```
idf.py build
```

- Flash the firmware and run the serial monitor (replace PORT with your port name):

```
idf.py -p PORT flash monitor
```

Exit the monitor with `Ctrl-]`.

## How to Use the Example

### Functionality and Usage

- **Host and roles**: Startup calls `esp_bt_hub_init()` with automatic pairing and Classic PIN `1234`, opens a named host client, then calls `esp_bt_audio_init()`. Classic connectable and discoverable mode is voted with `esp_bt_hub_classic_scan_mode_set()`. Roles cover Classic Bluetooth (A2DP Sink, A2DP Source, HFP HF/AG, AVRCP Controller/Target) and LE Audio TMAP presets selectable via menuconfig; after building and flashing, type `help` in the serial console to see the command list
- **A2DP Sink**: The device waits for a phone or other source to connect; after connection, use serial commands to control playback: `play`, `pause`, `stop`, `next`, `prev`, and `vol_set <0-100>` for volume
- **A2DP Source**: Use `disc_start` and `classic_connect <mac>` to discover and connect to a Bluetooth speaker or headphones, and `start_media` and `stop_media` to control streaming
- **HFP HF**: Supports answer/reject incoming call, dial, and call/telephony status reporting; the AEC element in the GMF pipeline is used for echo cancellation during calls
- **HFP AG**: Use `disc_start` and `ag_connect <mac>` to connect to a Bluetooth HF device such as a headset; use `call_dial [number]`, `call_answer`, and `call_reject` to simulate call state changes and open/close the HFP audio stream; use `ag_disconnect` to disconnect
- **PBAP Client**: Use the `pb_fetch` command to retrieve the phonebook and call history
- **LE Audio**: Use `disc_start [-t <timeout_ms>]` and `disc_stop` to discover LE Audio devices, `le_connect <addr_type> <mac_address> [timeout_ms]` to connect to a peer, and `le_disconnect` to disconnect the current LE ACL link. Media, volume, call, and stream events are reported through the same `esp_bt_audio` event path
- **TMAP UMS / coordinated earbuds**: Connect a LE Audio sink with `le_connect`, then `ums_start` to stream and `ums_stop` to stop. For coordinated earbuds, either member can be connected first; CSIP finds the other, and stereo follows the peers' reported audio locations. Volume commands apply to the whole set.
- **BIS Source**: Build with an LE Audio defaults file such as `sdkconfig.defaults.esp32s31.nimble` or `sdkconfig.defaults.esp32s31.bluedroid`, then enable `GMF_EXAMPLE_LE_TMAP_ROLE_BMS`. On startup, the example advertises a BIS broadcast using `GMF_EXAMPLE_LE_BSRC_NAME`; run `bms_start` to start the broadcast source stream and `bms_stop` to stop it. `GMF_EXAMPLE_LE_BSRC_STREAM_NUM` selects the broadcast topology: `1` broadcasts one BIG carrying a single mono BIS, while `2` broadcasts one BIG carrying two BIS streams. `GMF_EXAMPLE_LE_BSRC_SAMPLE_RATE` selects the LC3 sample rate used by both topologies: 16 kHz, 44.1 kHz, or 48 kHz. The media file is decoded and resampled once on a common stereo timeline. `dual_lc3_enc` then either downmixes stereo to mono for one BIS or extracts front left/right and encodes two mono LC3 streams for two BIS outputs. While the stream is started, local media files `media0.mp3`, `media1.mp3`, and `media2.mp3` from the microSD card are encoded to LC3 and sent in a loop. Use another board running the BMR role, or a compatible LE Audio broadcast receiver, to synchronize to the advertised broadcast
- **LVGL UI** (when `CONFIG_EXAMPLE_BT_UI_ENABLE=y`): The on-device touch-screen UI shows a splash screen before Bluetooth connection and switches to a tab-based main screen on connection with a **media player** (cover art display, track title/artist, play/pause/prev/next controls, stream-type indicator for CIS/BIS) and a **dialer** (numeric keypad, call start/end, incoming/active call display). An auto-hiding **volume bar** appears on volume-change events
- **Companion devices**: A2DP Sink needs a phone or other A2DP Source; A2DP Source needs Bluetooth headphones or a speaker; HFP HF needs a phone that supports HFP AG; HFP AG needs a headset or other HFP HF device; LE Audio unicast needs a compatible LE Audio peer; BIS Source/BMR needs a compatible LE Audio broadcast receiver/source

### Log Output

The following is a sample of key log lines during startup (board and GMF init, Bluetooth and pipeline ready). Shared-host bring-up prints `ESP_BT_HUB: Init 'host': success` and either `ESP_BT_HUB_BDROID: Init 'bluedroid': success` or `ESP_BT_HUB_NIMBLE: Init 'nimble': success`.

```c
I (1398) main_task: Calling app_main()
I (1423) PERIPH_I2C: I2C master bus initialized successfully
W (1425) PERIPH_I2S: I2S[0] STD already enabled, tx:0x3f800dd8, rx:0x3f800f94
I (1425) PERIPH_I2S: I2S[0] STD,  TX, ws: 25, bclk: 5, dout: 26, din: 35
I (1431) PERIPH_I2S: I2S[0] initialize success: 0x3f800dd8
I (1437) PERIPH_I2S: I2S[1] STD, RX, ws: 33, bclk: 32, dout: -1, din: 36
I (1443) PERIPH_I2S: I2S[1] initialize success: 0x3f80136c
I (1448) PERIPH_GPIO: Initialize success, pin: 13, set the default level: 1
I (1455) PERIPH_GPIO: Initialize success, pin: 19, default_level: 0
I (1461) PERIPH_GPIO: Initialize success, pin: 21, set the default level: 0
I (1467) PERIPH_GPIO: Initialize success, pin: 22, set the default level: 0
I (1474) PERIPH_GPIO: Initialize success, pin: 27, set the default level: 0
I (1481) PERIPH_GPIO: Initialize success, pin: 34, default_level: 0
I (1490) PERIPH_ADC: Create adc oneshot unit success
I (1491) BOARD_MANAGER: All peripherals initialized
I (1496) DEV_POWER_CTRL_SUB_GPIO: Initializing GPIO power control: gpio_sd_power
I (1503) BOARD_PERIPH: Reuse periph: gpio_sd_power, ref_count=2
I (1509) DEV_POWER_CTRL_SUB_GPIO: GPIO power control initialized successfully
I (1516) DEV_POWER_CTRL: Power control device initialized successfully, sub_type: gpio
I (1523) BOARD_PERIPH: Reuse periph: i2s_audio_out, ref_count=2
I (1529) DEV_AUDIO_CODEC: DAC is ENABLED
I (1533) DEV_AUDIO_CODEC: Init audio_dac, i2s_name: i2s_audio_out, i2s_rx_handle:0x0, i2s_tx_handle:0x3f800dd8, data_if: 0x3ffd66c4
I (1544) BOARD_PERIPH: Reuse periph: i2c_master, ref_count=2
I (1558) ES8311: Work in Slave mode
I (1561) DEV_AUDIO_CODEC: Successfully initialized codec: audio_dac
I (1562) DEV_AUDIO_CODEC: Create esp_codec_dev success, dev:0x3ffd6844, chip:es8311
I (1570) DEV_AUDIO_CODEC: ADC is ENABLED
I (1573) BOARD_PERIPH: Reuse periph: i2s_audio_in, ref_count=2
I (1579) DEV_AUDIO_CODEC: Init audio_adc, i2s_name: i2s_audio_in, i2s_rx_handle:0x3f80136c, i2s_tx_handle:0x3f8011b0, data_if: 0x3ffd688c
I (1591) BOARD_PERIPH: Reuse periph: i2c_master, ref_count=3
I (1613) DEV_AUDIO_CODEC: Successfully initialized codec: audio_adc
I (1613) DEV_AUDIO_CODEC: Create esp_codec_dev success, dev:0x3ffd69c0, chip:es7243e
I (1615) BOARD_DEVICE: Device sdcard_power_ctrl config found: 0x3f433fb8 (size: 20)
I (1623) DEV_POWER_CTRL_SUB_GPIO: GPIO power control: ON, level: 0 for device: fs_sdcard
I (1630) DEV_FS_FAT_SUB_SDMMC: slot_config: cd=-1, wp=-1, clk=14, cmd=15, d0=2, d1=-1, d2=-1, d3=-1, d4=-1, d5=-1, d6=-1, d7=-1, width=1, flags=0x1
Name: BB1QT
Type: SDHC
Speed: 40.00 MHz (limit: 40.00 MHz)
Size: 30528MB
CSD: ver=2, sector_size=512, capacity=62521344 read_bl_len=9
SSR: bus_width=1
I (1851) DEV_FS_FAT: Filesystem mounted, base path: /sdcard
I (1857) BOARD_PERIPH: Reuse periph: adc_button, ref_count=2
I (1862) BOARD_PERIPH: Peripheral adc_button config found: 0x3f43410c (size: 52)
I (1869) DEV_BUTTON_SUB_ADC: Initializing 6 ADC buttons on unit 0, channel 3
I (1876) adc_button: ADC1 has been initialized
I (1880) adc_button: calibration scheme version is Line Fitting
I (1886) adc_button: Calibration Success
I (1889) button: IoT Button Version: 4.1.6
I (1893) DEV_BUTTON: Successfully initialized button: adc_button_group, sub_type: adc_multi
I (1901) BOARD_MANAGER: Board manager initialized
I (1906) BOARD_DEVICE: Device handle audio_dac found, Handle: 0x3ffd669c TO: 0x3ffd669c
I (1914) I2S_IF: channel mode 0 bits:16/16 channel:2 mask:3
I (1919) I2S_IF: STD Mode 1 bits:16/16 channel:2 sample_rate:48000 mask:3
I (1942) Adev_Codec: Open codec device OK
I (1942) BOARD_DEVICE: Device handle audio_adc found, Handle: 0x3ffd6874 TO: 0x3ffd6874
I (1943) I2S_IF: channel mode 0 bits:16/16 channel:2 mask:3
I (1948) I2S_IF: STD Mode 0 bits:16/16 channel:2 sample_rate:48000 mask:3
I (1954) I2S_IF: channel mode 0 bits:16/16 channel:2 mask:3
I (1959) I2S_IF: STD Mode 1 bits:16/16 channel:2 sample_rate:48000 mask:3
I (1967) Adev_Codec: Open codec device OK
I (1970) POOL_INIT: Registering GMF pool
I (1975) POOL_INIT: Registered: aud_aec
I (1977) BOARD_DEVICE: Device handle audio_dac found, Handle: 0x3ffd669c TO: 0x3ffd669c
I (1985) BOARD_DEVICE: Device handle audio_adc found, Handle: 0x3ffd6874 TO: 0x3ffd6874
I (1993) POOL_INIT: GMF pool initialization completed successfully
W (1999) ESP_GMF_THREAD: Make sure selected the `CONFIG_SPIRAM_BOOT_INIT` and `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY` by `make menuconfig`
I (2011) ESP_GMF_TASK: Waiting to run... [tsk:bt2codec_task-0x3ffd79bc, wk:0x0, run:0]
W (2019) ESP_GMF_THREAD: Make sure selected the `CONFIG_SPIRAM_BOOT_INIT` and `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY` by `make menuconfig`
I (2031) ESP_GMF_TASK: Waiting to run... [tsk:codec2bt_task-0x3ffd92c4, wk:0x0, run:0]
W (2032) ESP_GMF_THREAD: Make sure selected the `CONFIG_SPIRAM_BOOT_INIT` and `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY` by `make menuconfig`
I (2051) ESP_GMF_TASK: Waiting to run... [tsk:local2bt_task-0x3ffdab74, wk:0x0, run:0]
I (2051) BTDM_INIT: BT controller compile version [045a658]
I (2064) BTDM_INIT: Using main XTAL as clock source
I (2069) BTDM_INIT: Bluetooth MAC: a8:42:e3:66:1f:da
I (2075) phy_init: phy_version 4863,a3a4459,Oct 28 2025,14:30:06
I (2564) ESP_BT_HUB: Init 'host': success
I (2565) ESP_BT_HUB_BDROID: Init 'bluedroid': success
I (2566) BT_AUD_AVRC_CT: CT init success
I (2568) BT_AUD_AVRC_TG: TG init success
W (2571) BT_BTC: A2DP Enable with AVRC
I (2581) BT_AUD_A2D_SINK: bt_a2d_event_cb unhandled event: 5
I (2586) BT_AUD_A2D_SINK: A2DP sink: initialized
I (2596) BT_AUD_HFP_HF: HF client init success
I (2606) BT_AUD_AVRC_CT: CT: Register notifications mask 0xff

Type 'help' to get the list of commands.
Use UP/DOWN arrows to navigate through command history.
Press TAB when typing command name to auto-complete.
I (2677) main_task: Returned from app_main()
BTAudio >
```

Connection and media control output may vary. To reduce log noise, use `esp_log_level_set()` in code.

### References

- [ESP Board Manager](https://github.com/espressif/esp-board-manager)
- [esp-bmgr-assist](https://github.com/espressif/esp-board-manager/blob/main/esp_board_manager/docs/esp_bmgr_assist.md)
- [ESP-IDF Programming Guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/index.html)

## Troubleshooting

### microSD or Audio File Not Found (A2DP Source / BIS Source)

If the log shows file open or path errors, ensure the microSD card is mounted and the root directory contains `media0.mp3`, `media1.mp3`, and `media2.mp3` (or the filenames configured in code).

### Bluetooth Won't Connect or No Sound

- Confirm the Bluetooth role in menuconfig matches the other device (Sink with Source, Source with Sink)
- Confirm the devices are paired/connected and there are no connection or A2DP/AVRCP errors in the log
- For HFP, confirm the phone has granted phone and audio access
- For LE Audio, confirm the target supports BLE ISO/Bluetooth Audio, NimBLE and the required ESP-IDF LE Audio profile options are enabled, and the peer role matches the selected TMAP preset

### Build or Board-Related Errors

- Confirm you have installed `esp-bmgr-assist` (`pip install esp-bmgr-assist`), run `idf.py set-target esp32`, and run `idf.py bmgr -b <board>`
- For a custom board, see [Creating a Board Guide](https://docs.espressif.com/projects/esp-board-manager/en/latest/create-board/index.html)

### Cannot Retrieve Phonebook or Call History

- For Classic Bluetooth pairing, some phones require allowing the device to access the phonebook; check in Bluetooth settings whether this is authorized.

## Technical Support

For technical support, use the links below:

- Technical support: [esp32.com](https://esp32.com/viewforum.php?f=20) forum
- Issue reports and feature requests: [GitHub issue](https://github.com/espressif/esp-gmf/issues)

We will reply as soon as possible.
