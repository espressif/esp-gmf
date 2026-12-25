# Changelog

## v1.2.1

### Features

- Added `esp_capture_sink_set_cache()` to configure per-sink audio/video queue depths and audio/video/muxer cache sizes before `esp_capture_start()` (muxer queue depth uses `audio_q_num + video_q_num`)

### Bug Fixes

- Fixed an async fast start/stop race and deadlock in `esp_capture_start()` / `esp_capture_stop()`: stopping while the audio source was opening could lose the abort flag, and closing could hold the element lock while waiting for the fetch thread to exit. Preserved abort state across `open()`/`start()`, used persistent `msg_q_set_abort()`, and released the lock while waiting for thread exit
- Fixed a `msg_q` livelock with multiple blocking consumers: `dec_user()` previously broadcast on every wake-up, causing high-priority consumers to ping-pong and starve `IDLE` (`task_wdt`). Now broadcasts only when the last user leaves during quit/reset/abort
- Fixed a `share_q` disable/receive race by applying persistent abort state in `share_q_enable()`
- Fixed A/V sync PTS continuity on dynamic sink enable/disable and stop/restart: cleared stale sync state in `esp_capture_sync_off()`, guarded sync fields with a critical section, fixed timer wraparound math, reset audio `base_pts` on open/close while keeping non-PCM source PTS intact, and initialized video frame count from current sync time on open

## v1.2.0~1

### Changes

- Updated example and test app `esp_board_manager` dependencies to `~1.0.0-beta1`

## v1.2.0

### Changes

- Updated all depended GMF components to v1.2

### Bug Fixes

- `esp_capture_start` succeeds when either the audio or the video path starts
- `esp_capture_sink_enable` clears the enable flag when start fails, so the next enable can retry
- PCM file source returns `ESP_CAPTURE_ERR_NOT_FOUND` at end of file
- A path that fails to start is stopped and released
- DVP source rejects an unsupported resolution instead of falling back to QVGA
- H.264 file source stops parsing a truncated SPS instead of reading past the buffer
- Fixed capture source element start fail not report out in time

## v1.1.2~1

### Changes

- Updated `esp-sr` to version v2.6

## v1.1.2

### Changes

- Enhanced the V4L2 video source with sensor-aware format and resolution negotiation for CSI, DVP, SPI, and UVC devices
- Added V4L2 format and frame-size query APIs
- Added a video capture example test that validates normal and fixed-capability negotiation across all reported formats and resolutions

### Bug Fixes

- Fixed V4L2 dequeue timeout handling to use the `errno` returned by `ioctl`
- Fixed a race between audio source queue release and teardown

## v1.1.1

### Changes

- Updated `esp-sr` to version v2.5

### Bug Fixes

- Fixed racing condition of `codec_dev_src` status

## v1.1.0

### Changes

- Updated `esp_video` to version v2.5
- Added "YUV422 UYVY" format support for v4l2

## v1.0.5

### Bug Fixes

- Fixed video FB is not released if share queue release not in order

### Features

- Added multiple sink capture example for streaming, JPEG snapshot and display
- Added hardware H264 dual-encode example on ESP32-P4 (`vid_ppa` + `vid_enc` per sink)
- Added optional `get_default_format` on video source interface, implemented for V4L2 (initial format, resolution and fps)

## v1.0.4

### Bug Fixes

- Fixed audio source negotiate with encoded format, PTS calculation error
- Fixed audio restart fail to read data due abort flag not cleared

### Changes

- Add configurable `ESP_CAPTURE_MAX_SINK_NUM` to support more sinks
- Added `ESP_CAPTURE_PATH_SET_TYPE_AUDIO_SRC_SYNC_READ` to control whether create extra task to read audio source data
- Updated `esp_video` to version v2.4
- Enhanced to treat `v4l2` DQBUF timeout as a normal case, continue to capture without stopping pipeline

## v1.0.3~1

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.3

### Bug Fixes

- Fixed decoder or resize/rotate element not added if source and sink w*h same
- Fixed negotiate error if source and sink w*h same
- Fixed dual-sink decode then re-encode negotiate fail when decoder and encoder share pixel format (no CLR_CVT)
- Fixed audio path stop hang when abort woke src pipeline into task-level ABORT before sink stop
- Fixed scale-only raw sink (e.g. RGB565 1920x1080 -> 960x540) not setting encoder dst codec for bypass
- Fixed dual MJPEG sink forcing preferred rgb565 on secondary path when src pixel format is already supported

### Features

- Added fast abort path for audio to avoid always wait for one huge frame

## v1.0.2~1

### Changes

- Updated `esp-codec-dev` dependency to v2.0.0-beta

## v1.0.2

### Bug Fixes

- Fixed bypass error when dual sink one sink match source exactly
- Fixed build issue

## v1.0.1

### Features

- Added support for fullspeed decode through `esp_capture_cfg_t::full_speed_decode` (video source is encoded and need decoded/re-encoded)
- Added `CONFIG_ESP_CAPTURE_VIDEO_DEC_OUT_POOL_SIZE` (default 2) for full-speed decode pool size

### Bug Fixes

- Enhanced error handler for pipeline error
  Disable share input when one path error, other path can continue to work
- Fixed dual sink audio pts and possible audio data wrongly used last frame
- Use atomic operation to load and set status variable to avoid voilation
- Fixed video raw bypass flag is not cleared in video path

## v1.0.0~1

### Docs

- Updated example README files to use the latest ESP Board Manager board selection commands and board names

## v1.0.0

### Changes

- Replaced the private data queue implementation with the shared `esp_gmf_data_queue` from `gmf_core`

### Bug Fixes

- Fixed video bypass release too early in restart case
- Fixed UT fails due to `esp32s31` related macro not enabled

## v0.8.4

### Features

- Added multiple overlay region support
- Added `share_overlay` configuration so that sinks can reuse frames after overlay

## v0.8.3

### Features

- Added support for `esp32s31` v4l2 source
- Added decode support when input format from camera is encoded (MJPEG) but wanted raw format (RGB565) data
- Added test cases to cover decoder support

### Bug Fixes

- Fixed print error log when acquire data when aborted by stop

## v0.8.2

### Features

- Update dependency `esp-sr` to v2.4

### Bug Fixes

- Fixed `v4l2_src` fixed negotiate may fail use un-saved results
- Fixed `esp_capture_sink_enable_muxer` wrong return value if not started yet
- Fixed `v4l2_src` fd leakage if open multiple times

## v0.8.1

### Features

- Updated dependency `esp_video` to v2.0
- Supported RGB565BE and RGB565LE convert in `v4l2` video source
- Added storage support for overlay in `video_render` example

### Bug Fixes

- Fixed map of `v4l2` format and `esp_capture` format
- Fixed `README` format error

## v0.8.0

### Bug Fixes

- Fixed setting crash for audio encoder and video encoder after stop
- Fixed dynamic enable muxer and sink setup streaming output not as expected

## v0.7.11

### Features

- Updated dependency `esp_muxer` to v1.2

### Bug Fixes

- Fixed user muxer url pattern context is overwrote

## v0.7.10

### Features

- Allowed reconfiguration for muxer after stop
- Added RGB565BE support for v4l2 video source

### Bug Fixes

- Fixed not mux any more after stop

## v0.7.9

### Features

- Added `esp_board_manager` support for examples
- Added more target support for `v4l2` video source
- Fixed muxer stopped instantly after start for stop message received pending

### Bug Fixes

- Fixed build warnings

## v0.7.8~1

### Bug Fixes

- Removed CONFIG_AUDIO_BOARD and CODEC_I2C_BACKWARD_COMPATIBLE in sdkconfig.defaults

## v0.7.8

### Features

- Added dependency `codec_board` in video_capture example yaml to adapt `gmf_app_utils` use `esp_board_manager`

## v0.7.7

### Features

- Fixed failed to set bitrate
- Added QP and GOP setting for H264

### Bug Fixes

- Fixed share queue release possible issue
- Fixed wrong received muxer data when audio/video path has error

## v0.7.6

### Features

- Support C++ build

## v0.7.5

### Bug Fixes

- Fixed AEC audio source not support multiple microphone
- Fixed can not create task stack in RAM

### Features

- Added `data_on_vad` option for AEC audio source to support only send data when VAD active
- Added `data_q_rewind` to support resend from old position

## v0.7.4

### Bug Fixes

- Fixed failed to start audio capture with PCM format
- Fixed dynamically enable disable sink failed after started
- Added get sink handle with same configuration after started
- Fixed sync lost if dynamical enable and disable sink
- Added test cases for audio bypass
- Added test cases for dynamically enable and disable sink
- Added multiple start and stop test cases

## v0.7.3

### Bug Fixes

- Fixed incorrect handling of `RGB565` and `YUV422P` formats in DVP video source
- Fixed `codec_dev` handle wrongly cleared
- Fixed audio source read hangup if read from device failed
- Fixed AEC source crash for default microphone layout not set

## v0.7.2

- Remove the dependency on the `codec_board` component.

## v0.7.1

### Features

- Updated esp-sr dependency to v2.1.5

## v0.7.0

### Features

- Initial version of `esp_capture`
