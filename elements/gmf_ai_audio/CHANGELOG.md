# Changelog

## v1.2.0

### Changes

- Updated all depended GMF components to v1.2

### Bug Fixes

- Fixed race between `esp_gmf_afe_close` and an active wakeup timer callback by keeping `wake_st_lock` for the element lifetime
- Avoided deleting the element inside `esp_gmf_afe_open` on failure and checked ringbuffer/port return codes in `esp_gmf_afe`
- Checked output port acquisition before dereferencing payload in `esp_gmf_wn`
- Cleaned up allocated configurations when initialization fails in `esp_gmf_aec`, `esp_gmf_doa`, `esp_gmf_ns`, and `esp_gmf_vad`
- Guarded empty task wait bits in `esp_gmf_afe_manager_destroy` and synchronized CLI teardown in the `wwe` example

### Docs

- Documented standalone `esp_gmf_vad`, `esp_gmf_ns`, and `esp_gmf_doa` elements and updated `aec_rec` and `wwe` example guides

## v1.1.2

### Features

- Upgrade `esp-sr` to version v2.6.*

## v1.1.1

### Features

- Added optional internal RAM allocation for AFE manager feed and fetch task stacks
- Added `esp_gmf_ai_audio_ch_layout_to_sr_format()` to convert an ADC channel label list into the esp-sr `M`/`R`/`N` input format

### Bug Fixes

- Fixed `esp_gmf_afe_close` blocking on the `in_db` read until timeout

## v1.1.0

### Changes

- Relaxed `esp-sr` dependency version from `2.5.3` to `2.5.*`

## v1.0.2

### Features

- Upgrade `esp-sr` to version v2.5.3

## v1.0.1~1

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.1

### Bug Fixes

- Adapted `aec_rec` and `wwe` examples to esp_codec_dev 2.x channel config

## v1.0.0~1

### Docs

- Updated example README files to use the latest ESP Board Manager board selection commands and board names

## v1.0.0

### Features

- Added **VAD**, **NS**, and **DOA** elements (`ai_vad`, `ai_ns`, `ai_doa`)

### Bug Fixes

- Fixed an issue where the AFE manager did not set the result callback during initialization
- Migrated `aec_rec` and `wwe` examples to use `esp_board_manager_get_device_config()` for board-specific audio configuration, replacing hardcoded board macros

## v0.8.3

### Features

- Added support for esp32s31

## v0.8.2

### Features

- Upgrade `esp-sr` to version v2.4.4

## v0.8.1

### Features

- Upgrade `esp-sr` to version v2.4.0
- Set the AEC type based on the chip type in the `aec_rec` example
- Remove the compile-time chip restriction for AEC

## v0.8.0

### Features

- Updated dependency components to v0.8.0.

## v0.7.5

### Features

- Added 8k sample rate support for the AEC element.

## v0.7.4~1

### Bug Fixes

- Removed CONFIG_AUDIO_BOARD and CODEC_I2C_BACKWARD_COMPATIBLE in sdkconfig.defaults

## v0.7.4

### Bug Fixes

- Fixed a crash issue that occurred when the AFE manager was destroyed.

## v0.7.3

### Features

- Added default sdkconfig for esp32p4 in wwe example

### Bug Fixes

- Fixed build error for esp32p4

## v0.7.2

### Features

- Added `esp_gmf_afe_trigger_wakeup` and `esp_gmf_afe_trigger_sleep` APIs to trigger wakeup and sleep events manually

## v0.7.1

### Features

- Increased `esp-sr` dependency to version 2.1.5

## v0.7.0

### Features

- Added `esp_gmf_afe_set_event_cb` API to register AFE element event callbacks
- Replaced the interface for decoder reconfiguration
- Introduced `esp_gmf_wn` element to support wake word detection
- Corrected return value validation for *acq_write* and *acq_release* callback function implementations
- Added `esp_gmf_afe_keep_awake` API to enable/disable the keep awake feature
- Increased `esp-sr` dependency to version 2.1.4

### Bug Fixes

- Fixed an issue where the output attribute of the `esp_gmf_afe` element was not set correctly
- Fixed a build error occurring when SPIRAM is disabled
- Integrated gmf_app_utils package for peripheral and system management
- Migrated common utilities to gmf_app_utils package
- Standardize TAG identifier format across all elements with `ai` prefix
- Fixed examples TAGs issue because of updating TAGs gmf_audio gmf_io

## v0.6.2

### Features

- Limit the version of `esp_audio_codec` and `esp_codec_dev` in `aec_rec` example

## v0.6.1

### Bug Fixes

- Fixed a build issue caused by a variable type mismatch

## v0.6.0

### Features

- Initial version of GMF AI Audio Elements
