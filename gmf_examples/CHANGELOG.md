# Changelog

## v1.2.0~1

### Changes

- Updated `basic_examples` `esp_board_manager` dependencies to `~1.0.0-beta1`
- Updated `sdkconfig.defaults.esp32p4` CPU frequency defaults to 400 MHz for ESP32-P4X

### Bug Fixes

- Fixed the ESP32-P4X chip revision check in `pipeline_record_sdcard` to use `CONFIG_ESP32P4_REV_MIN_FULL >= 300`

## v1.2.0

### Changes

- Updated all GMF dependencies to v1.2

### Bug Fixes

- After a flash tone, switch back to the saved source and resume it only when that source was playing
- Pytest waits for pipeline `FINISHED` or `STOPPED`, or for the HTTP server's saved-file response, instead of an early log
- The HTTP upload server stops on a truncated chunk, accepts G.711 and AMR-WB, and sets `Content-Length` to the response body

## v1.1.1

### Bug Fixes

- Replaced deprecated `CONFIG_BOARD_LYRAT_MINI_V1_1` macro with `CONFIG_ESP_BOARD_ESP32_LYRAT_MINI_1_1`

## v1.1.0

### Features

- Updated `pipeline_audio_effects` example to demonstrate Reverb and Delay effects

### Changes

- Updated all GMF dependencies to v1.1

## v1.0.1~1

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.1

### Bug Fixes

- Fixed `play_multi_source_music` example cache crash during the initialization stage

## v1.0.0~1

### Docs

- Updated example README files to use the latest ESP Board Manager board selection commands and board names

## v1.0.0

### Features

- Added `pipeline_record_audio_muxer` example for recording encoded audio with muxer container output to microSD card
- Added `pipeline_howl` example for acoustic feedback (howling) suppression using the GMF howl element with mixed music and microphone paths

### Changes

- Updated Advanced Examples section in README to include `av_record_live_display`, `play_music_control`, `audio_power_save`, and `music_player` from ADF examples
- Switched basic examples from local `override_path` to the standalone [espressif/esp-board-manager](https://github.com/espressif/esp-board-manager) component (pinned to `^0.5.11`).
- Removed `prebuild.sh` / `prebuild.ps1` from each basic example; the recommended entry point is now [`esp-bmgr-assist`](https://pypi.org/project/esp-bmgr-assist/) (`pip install esp-bmgr-assist` then `idf.py bmgr -b <board>`).
- Updated example READMEs accordingly.

## v0.8.0

### Features

- Added `pipeline_play_http_music` example for playing online music via HTTP
- Added `pipeline_http_download_to_sdcard` example for HTTP file downloads to SD card
- Added `pipeline_record_http` example for uploading the recorded audio to HTTP server
- Added power manage support for recording example `pipeline_record_sdcard`
- Added `pipeline_audio_effects` example demonstrating audio effects (ALC, EQ, FADE, SONIC, DRC, MBC) usage in GMF pipeline
- Added `pipeline_loop_play_no_gap` example for seamless playback of music file
- Added `pipeline_play_multi_source_music` example - multi-source music player supporting HTTP, SD card, and Flash audio sources

## v0.7.2~1

### Bug Fixes

- Removed CONFIG_AUDIO_BOARD and CODEC_I2C_BACKWARD_COMPATIBLE in sdkconfig.defaults

## v0.7.2

### Bug Fixes

- Added prebuild script to solve compilation issue

## v0.7.1

### Bug Fixes

- Fixed `pipeline_play_sdcard_music` example playback fail due to format not set
- Fixed examples codec device setting mismatch with process output

## v0.7.0

### Features

- Initial version of `gmf_examples`
