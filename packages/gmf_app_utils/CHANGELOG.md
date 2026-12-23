# Changelog

## v1.2.0~1

### Changes

- Updated `esp_board_manager` dependency to `~1.0.0-beta1`

## v1.2.0

### Features

- Added `esp_gmf_app_cli_deinit()` to release CLI resources
- `esp_gmf_app_wifi_connect()` now returns `esp_err_t`

### Changes

- Updated all depended GMF components to v1.2

### Bug Fixes

- Closed active codec handles before reconfiguration and teardown in `esp_gmf_app_setup_peripheral`
- CLI initialization no longer aborts on failure; it returns an error and releases the resources it allocated
- CLI `io` command now checks that the given GPIO number is valid and supports output before configuring it
- `esp_gmf_app_wifi_disconnect()` is now safe to call after a failed connect, and no longer removes an event loop created by the application
- System monitor start/stop now handles repeated calls, so the task always exits cleanly

## v1.1.1

### Bug Fixes

- Replaced deprecated `CONFIG_BOARD_LYRAT_MINI_V1_1` macro with `CONFIG_ESP_BOARD_ESP32_LYRAT_MINI_1_1`
- Removed redundant manual `ESP_BOARD_DEVICE_NAME_SD_POWER` initialization in `esp_gmf_app_setup_sdcard()`

## v1.1.0

### Changes

- Updated all depended GMF components to v1.1

## v1.0.0~3

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.0~2

- Pin `ethernet_init` to `1.3.0` to avoid incompatible newer releases.

## v1.0.0~1

- Updated the `esp-board-manager` dependency version.

## v1.0.0

- Switched `esp_board_manager` integration from local `override_path` to the standalone component at [espressif/esp-board-manager](https://github.com/espressif/esp-board-manager); pinned to `^0.5.11`.

## v0.8.0

- Updated dependency components to v0.8.0.

## v0.7.8~1

### Bug Fixes

- Removed CODEC_I2C_BACKWARD_COMPATIBLE in sdkconfig.defaults

## v0.7.8

### Features

- Updated `esp_board_manager` to version v0.5.0
- Removed obsolete config `Target Board` (breaking change)

## v0.7.7

### Bug Fixes

- Fixed the esp32_lyrat_mini_v1_1 SD card mount failure issue

## v0.7.6

### Features

- Updated dependency `esp_board_manager` instead of `codec_board`

## 0.7.5

### Bug Fixes

- Fixed build issue on windows for path error

## v0.7.4

### Features

- Support C++ build

## 0.7.3

### Features

- Optimized memory usage by utilizing PSRAM for `sys_monitor` task stack

### Bug Fixes

- Fixed resource leakage in `esp_gmf_app_wifi_disconnect()`

## 0.7.2

- Updated `codec_board` dependency to v1.0.0

## 0.7.1

- Add board support for `ESP32_S3_KORVO_2L`, `ATOMS3_ECHO_BASE`

## v0.7.0

### Features

- Initial version of `gmf_app_utils`
