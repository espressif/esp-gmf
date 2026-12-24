# Changelog

## v1.2.1

### Features

- Added `esp_player_set_seek_timeout()` and `esp_player_set_seek_mode()` (`ACCURATE` / `FAST`), with non-terminal `ESP_PLAYER_ERROR_SOURCE_SEEK_TIMEOUT`

### Bug Fixes

- Fixed per-track EOS handling, zero-length frame rejection, and in-flight submit draining in `FILL`/`BLOCK` modes
- Fixed AUDIO-master PCM rendering on backward/unset PTS and seek-to-EOS extractor handling
- Fixed seek and resume hangs when playback ends before command handling
- Reported persistent audio render write failures in invalid state instead of silently dropping PCM

## v1.2.0~1

### Changes

- Updated example and test app `esp_board_manager` dependencies to `~1.0.0-beta1`
- Updated `examples/{audio_player,video_player}/sdkconfig.defaults.esp32p4` CPU frequency defaults to 400 MHz for ESP32-P4X

## v1.2.0

### Breaking Changes

- Inserted `audio_render_frame_ms` into `esp_player_buffer_config_t` (default 20 ms) and kept player in `ESP_PLAYER_STATE_ERROR` on terminal playback failure

### Features

- Supported calling `esp_player_seek()` while in `PREPARING` state
- Added `esp_player_set_loop()` (`ESP_PLAYER_LOOP_NONE`, `N > 0`, `ESP_PLAYER_LOOP_INFINITE`) for player-managed repeat playback
- Added `audio_render_frame_ms` in `esp_player_buffer_config_t` (default 20 ms) and scaled the audio decode-to-render ringbuffer to at least `2x` the render frame size

### Changes

- Updated all depended GMF components to v1.2

### Bug Fixes

- Fixed `esp_player_stop()` blocking until read timeout when stopping an opening or stalled network stream, and reset input IO position on close so the same URL can be replayed from the beginning
- Fixed player state resetting to `IDLE` instead of staying in `ERROR` on playback failure, and made `esp_player_run_to_end()` return `ESP_PLAYER_ERR_FAIL` on terminal error
- Fixed state races when `stop`, `seek`, or pipeline errors occur during `PREPARING`, and prevented premature `FINISHED` before all expected pipelines start
- Fixed A/V sync play-time jumps after seek/resume and cleared render flush state when a seek times out
- Fixed video playback pacing and speed scaling by delegating frame rate control solely to player sync, skipping FPS wait on dropped late frames, and restoring video FPS pacing after mid-stream seek
- Fixed `esp_player_submit_frame()` hanging or racing with queue teardown when `stop`, `FINISHED`, `ERROR`, or URL switch occurs concurrently in `FILL`/`BLOCK` mode
- Fixed `esp_player_get_play_time()` staying at 0 (or seek target) under `ESP_PLAYER_MASK_AV` when the media contains only one track or survives a single-track error

## v1.1.1

### Bug Fixes

- Fixed audio render frame size may not align with whole samples at certain sample rates, e.g., 11025 Hz

## v1.1.0

### Features

- Added `disable_network_buffering` in `esp_player_buffer_config_t` to skip the network buffering gate

### Changes

- Updated all depended GMF components to v1.1

## v1.0.7

### Features

- Deferred video decode-output block allocation until the decoder reports the real frame size
- Selected JPEG decode output format from the display instead of always RGB888
- Updated MJPEG maximum-performance figures in README after aligning JPEG decode output with the LCD pixel format

### Bug Fixes

- Fixed audio render reusing stale sample rate, bit depth, and channel count across stop/play on the same URL
- Compiled the HLS path helper only when HLS IO is enabled
- Fixed the network buffering gate stalling live HTTP/TS AV playback
- Fixed `ESP_PLAYER_EVENT_FINISHED` not firing at the end of HTTP streams when the gate held the EOS frame

## v1.0.6

### Bug Fixes

- Fixed Vorbis playback failing when the same source is run again
- Fixed fill/block AV dropping early frames while the other decoder pipeline was still starting

## v1.0.5

### Breaking Changes

- Prepended `esp_player_frame_t::track_type` for fill/block AV routing;
  Omitting it (or `{0}`) yields `NONE` and still works for single-track `av_mask`;
  for `MASK_AV`, set AUDIO or VIDEO on every frame
- Changed `esp_player_track_type_t` values to `NONE=0`, `AUDIO=1`, `VIDEO=2`, `MAX=3`

### Features

- Unified `data_queue` as the decoder front-end input buffer
- Added `esp_player_submit_frame()` support for `ESP_PLAYER_MASK_AV` to push audio and video streams
- Allowed `esp_player_seek()` in `IDLE` after a source is set to bookmark the next-run start position

### Bug Fixes

- Fixed `esp_player_run_to_end()` returning before the player entered the `FINISHED` state
- Fixed `esp_player_run_to_end()` blocking when playback failed after it had already started

## v1.0.4~1

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.4

### Features

- Added `esp_player_get_state()` and public `esp_player_state_t` for authoritative playback state queries

### Bug Fixes

- Fixed crash and seek stall from incorrect extractor frame release
- Fixed video decoder reopen with wrong decoded pixel format
- Fixed `player_cmd` task abort on deinit
- Fixed stale input IO after stop/finish when the same URI is replayed
- Fixed brief leftover audio from the previous track after pause, stop, and play a new URI

## v1.0.3

### Changes

- Moved default player task stacks to external memory
- Updated audio and video performance data

### Bug Fixes

- Fixed playback time after seeking when no frame is output
- Fixed fill-mode frame submission timeout handling
- Fixed extractor busy loops while waiting for output

## v1.0.2

### Features

- Added `esp_player_enable_id3_parse()` to make ID3 parsing optional
- Added `esp_player_get_id3_info()` for bare MP3 sources
- Added tests for config/sync/ID3 APIs, seek and event paths, error recovery, and concurrency

### Bug Fixes

- Fixed `esp_player_frame_t.pts` unit documentation to milliseconds
- Fixed redundant `esp_codec_dev` codec chip options restriction from audio/video player example `sdkconfig.defaults`

## v1.0.1~1

### Docs

- Updated example README files to use the latest ESP Board Manager board selection commands and board names

## v1.0.1

### Changes

- Updated GMF component dependencies from `^0.8` to `^1.0` for the ESP-GMF 1.0 release

### Bug Fixes

- Removed extra done_write in audio decoder stop
- Added input state enum to avoid io retry open when failed
- Fixed video decoder pause timeout on seek

## v1.0.0

### Features

- Initial version of `esp_player`
