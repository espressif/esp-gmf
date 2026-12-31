# Changelog

## v1.2.1

### Bug Fixes

- Skip calling the sink writer in `audio_render_proc` when `load->valid_size` is 0

## v1.2.0~1

### Changes

- Updated example `esp_board_manager` dependencies to `~1.0.0-beta1`

## v1.2.0

### Changes

- Updated all depended GMF components to v1.2

### Bug Fixes

- Return `ESP_AUDIO_RENDER_ERR_NOT_SUPPORTED` when a required channel, bit, or sample-rate converter is not registered, instead of passing a NULL element tag
- Limit numeric stream ids to the input streams, so an out-of-range id no longer selects the mixed stream
- Stop the audio_render decode task when the simple player reports `ESP_ASP_STATE_ERROR`
- Return from the audio_render and simple_piano examples when the DAC device fails to initialize, instead of using a NULL codec handle
- Keep the released piano note for the release tail, and clear the song render task handle when playback finishes

### Docs

- Corrected the `esp_audio_render_sample_info_t` field name in the README examples

## v1.1.0

### Features

- Added optional GMF pipeline view publication for Audio Render stream and mixed pipelines, gated by `CONFIG_ESP_AUDIO_RENDER_PIPELINE_VIEW` (disabled by default)
- Added live pipeline handle updates when Audio Render streams are opened or closed

### Bug Fixes

- Fixed mutex cleanup when Audio Render creation fails

## v1.0.0~2

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.0~1

### Docs

- Updated example README files to use the latest ESP Board Manager board selection commands and board names

## v1.0.0

- Switched the `esp_board_manager` dependency in examples from local `override_path` to the standalone component at [espressif/esp-board-manager](https://github.com/espressif/esp-board-manager); pinned to `^0.5.11`.
- Removed the example-local `idf_ext.py` board-manager forwarders; the recommended entry point is now [`esp-bmgr-assist`](https://pypi.org/project/esp-bmgr-assist/) (`pip install esp-bmgr-assist` then `idf.py bmgr ...`).
- Updated example READMEs accordingly.
- Updated `audio_render` example `on_pre_run` to match the new `esp_asp_prev_func_t` signature in `esp_audio_simple_player`

## v0.8.1

### Bug Fixes

- Fixed wrong memory access for clear of payload buffer which not owned by audio processor

### Features

- Added `esp32s31` support for all example

## v0.8.0

### Bug Fixes

- Added missing declare of `esp_audio_render_stream_get_latency`

### Features

- Corrected document for board setup for examples

## v0.7.2~1

### Bug Fixes

- Removed CONFIG_AUDIO_BOARD and CODEC_I2C_BACKWARD_COMPATIBLE in sdkconfig.defaults

## v0.7.2

### Features

- Added API `esp_audio_render_set_solo_stream` for solo stream playback

## v0.7.1

### Features

- Added API `esp_audio_render_task_reconfigure` for reconfiguration of render task
- Added `process_buf_align` to allow use special aligned buffer for audio processor
- Added API `esp_audio_render_stream_set_mixer_gain` for changing of stream mixer gain
- Added API `esp_audio_render_stream_set_fade` to do fade in/out when stream is mixing
- Changed `ESP_AUDIO_RENDER_MIXER_THREAD_PRIORITY` default value to 20

### Bug Fixes

- Fixed double free caused by pipeline failed to create
- Fixed mixer thread can not restart when all stream close and reopen
- Warning for writing to ringfifo if timeout to prevent from resisting for further write


## v0.7.0

### Features

- Initial version of `esp_audio_render`
