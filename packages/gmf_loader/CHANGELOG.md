# Changelog

## v1.2.0~1

### Changes

- Updated `esp_board_manager` dependency to `~1.0.0-beta1`

## v1.2.0

### Features

- Added default G726 and MS-ADPCM encoder and decoder setup

### Changes

- Updated all depended GMF components to v1.2
- Updated `esp_audio_codec` dependency to `~2.7`

### Bug Fixes

- Fixed the AAC encoder bitrate maximum (320000 bps) and the Opus encoder bitrate minimum (6000 bps)
- Fixed H263, H264, AVC1, H265, VP8, and MJPG FOURCC defaults to little-endian packing
- Fixed AI audio setup so a failed first call releases its context and a later call can retry
- Fixed audio and video codec setup so a failed registration is rolled back, and teardown is skipped when nothing is registered
- Roll back modules already set up by `gmf_loader_setup_all_defaults` when a later module fails
- Release the audio encoder if decoder setup fails, and keep an audio muxer setup count so a failed setup drops only that registration
- Continue `gmf_loader_teardown_all_defaults` after a module error, and ignore AI audio that was never initialized

## v1.1.1

### Features

- Added `GMF_AI_AUDIO_LOAD_CH_ALLOCATION_FROM_BOARD` to load AEC, WakeNet, AFE, and DOA channel allocation from the capture codec data layout label

## v1.1.0

### Features

- Added configurable audio reverb support in `gmf_loader_setup_audio_reverb`
- Added configurable audio delay support in `gmf_loader_setup_audio_delay`

### Changes

- Changed default AEC, WN and AFE channel allocation from `RMNM` to `MRMN`

## v1.0.0~2

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## 1.0.0~1

### Changes

- Updated `esp-codec-dev` dependency to v2.0.0-beta

## v1.0.0

### Features

- Added configurable audio muxer support in `gmf_loader_setup_audio_muxer`
- Added configurable audio howl support in `gmf_loader_setup_audio_howl`
- Added configurable audio asrc support in `gmf_loader_setup_audio_asrc`
- Added menuconfig and default pool registration for standalone AI audio elements: VAD (`ai_vad`), NS (`ai_ns`), and DOA (`ai_doa`)

## v0.8.3

### Features

- Added `esp32s31` target support in `Kconfigs/kconfig.ai_audio` for AEC, WN and AFE elements
- Updated `esp-dsp` to `~1.8.0` in `test_apps`

## v0.8.2

### Features

- Added `G722` encoder/decoder and `OGG` decoder configuration support in `gmf_loader_setup_audio_codec`
- Added HOWL (howling suppression) support: `CONFIG_GMF_AUDIO_EFFECT_INIT_HOWL` and related options in `kconfig.audio_effects`, plus `gmf_loader_setup_default_howl` registration in `gmf_loader_setup_audio_effects_default`

## v0.8.1

### Features

- Aligned ai audio supported target with `esp_sr`
- Update `esp-dsp` dependency to v1.7.0

## v0.8.0

### Features

- Added support to configure frame decoder usage in the audio decoder via `CONFIG_GMF_AUDIO_CODEC_DEC_USE_FRAME_DEC`
- Added configurable `DRC` (Dynamic Range Control) and `MBC` (Multi-Band Compressor) audio effects support in `gmf_loader_setup_audio_effects`
- Added `VORBIS` and `ALAC` decoder configuration support in `gmf_loader_setup_audio_codec`
- Added GMF codec type selection depending on the enabled codec support options
- Added configuration of task，data_bus and speed_monitor in `gmf_loader_setup_io_default` for io

## v0.7.3~1

### Bug Fixes

- Removed CODEC_I2C_BACKWARD_COMPATIBLE in sdkconfig.defaults
- Fixed API call order description in README

## v0.7.3

### Features

- Support C++ build

## v0.7.2

### Features

- Add `crt_bundle_attach` to use when not enable `CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY`
- Add io_file cache size configuration to improve read and write performance

## v0.7.1

### Bug Fixes

- Fixed amrnb and amrwb bitrate default value in `Kconfig.audio_codec.enc`

## v0.7.0

### Features

- Add initial implementation of `gmf_loader` with official element registration and I/O setup
