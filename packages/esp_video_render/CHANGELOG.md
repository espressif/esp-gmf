# Changelog

## v1.2.0~1

### Changes

- Updated example and test app `esp_board_manager` dependencies to `~1.0.0-beta1`
- Removed obsolete `CONFIG_CODEC_BOARD` entry from `examples/video_player/sdkconfig.defaults.esp32p4`

## v1.2.0

### Breaking Changes

- Widened `esp_video_render_frame_t::pts` from `uint32_t` to `uint64_t`

### Features

- Added `esp_video_render_stream_get_disp_rect()` to query stream display rectangle
- Added `esp_video_render_proc_acquire()` and `esp_video_render_proc_release()` to keep a processor alive across concurrent close

### Changes

- Updated all depended GMF components to v1.2

### Bug Fixes

- Clear the blend exit bit so the next stop waits for the blend thread, and report `CLOSED` when the last stream closes
- Reject a display or task change while a stream is open, and release the stream mutex if rotate fails
- Keep the LCD backend inside its two framebuffers when `fb_num` is larger than 2
- An output worker that exits on error rejects later writes, and it marks itself stopped before signaling exit
- Passthrough proc uses the configured output port, and a failed proc add leaves elements that are already linked
- Keep the frame PTS through the processor
- Repaint the area a cached widget leaves, and do not link the same overlay container twice
- Dual-display init no longer tears down a display that is already up, and playback waits until the SD card is mounted
- The video player keeps the decode proc alive until the decode task finishes its current write

## v1.1.0

### Changes

- Updated all depended GMF components to v1.1

## v1.0.0~2

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.0~1

### Docs

- Updated example README files to use the latest ESP Board Manager board selection commands and board names

## v1.0.0

### Features

- Added manual compose mode to optimize resource usage
- Skip unnecessary repaint when container is invisible
- Skip overlay blend when video stream has no new frame (overlay drawn on same stream buffer)
- Switched the `esp_board_manager` dependency in test apps and examples from local `override_path` to the standalone component at [espressif/esp-board-manager](https://github.com/espressif/esp-board-manager); pinned to `^0.5.11`.
- Removed the example-local `idf_ext.py` board-manager forwarders; the recommended entry point is now [`esp-bmgr-assist`](https://pypi.org/project/esp-bmgr-assist/) (`pip install esp-bmgr-assist` then `idf.py bmgr ...`).
- Updated example READMEs accordingly.
- Replaced the weak private data queue implementation with the shared `esp_gmf_data_queue` from `gmf_core`.

### Bug Fixes

- Fixed DPI display using wrong API to get frame buffer
- Fixed RGB display not using RGB565LE as default output format
- Fixed memory not aligned when PSRAM cache line set to 128

## v0.8.1

### Bug Fixes

- Fixed build error of `dual_eyes` example on IDFv6.x

## v0.8.0

### Features

- Initial version of `esp_video_render`
  - Support basic video render (decode, display, display rectangle, source rectangle, multiple streams, z-order, alpha, blend etc)
  - Support multiple render backend
  - Support for dual stream, video processor
  - Support overlay and basic widget system (image widget and text widget)
  - Support PC emulation based on gstream CLI
