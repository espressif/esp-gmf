# Changelog

## v1.2.0

### Break Change

- `video_el_acquire_payload`, `vid_dec`, and overlay now return `ESP_GMF_JOB_ERR_ABORT` when acquire returns `ESP_GMF_IO_ABORT`, instead of `ESP_GMF_JOB_ERR_OK`

### Changes

- Updated all depended GMF components to v1.2
- Matched README method names to the registered method strings

### Bug Fixes

- Color convert, crop, rotate, and scale apply setter updates under the element lock; all four imgfx elements report new output geometry from `process()` after reconfigure
- `vid_ppa` keeps user destination width, height, and format across the next open
- Overlay `set_alpha` now applies to a single window across close
- Overlay enable, region, and process now share the element lock
- Overlay region realloc now clears the full new entries
- Overlay `process` unlocks the config mutex once after snapshot so multi-region mix does not double-unlock
- Overlay PPA blend probe treats `YUV420` (OUYY background) as supported below IDF 5.5.3; only newer blend modes stay version-gated
- Overlay mixers reject overlay windows that fall outside the current frame after a mid-stream geometry shrink
- Imgfx event receivers update `cfg`/`need_recfg` under the element lock; `GMF_VIDEO_UPDATE_CONFIG` accumulates `need_recfg`; setters read `obj->cfg` while reconfigure is pending
- Video element `init` frees tag/cfg without taking the element mutex when failure happens before `esp_gmf_video_el_init`
- `vid_fps_cvt` rejects a destination frame rate of 0
- Encoder QP setter now returns setup errors
- Decoder `set_out_pool` falls back to the legacy path if pool setup fails
- Suppressed false error logs in `vid_dec` and `vid_overlay` when ports return `ESP_GMF_IO_ABORT` on stop
- `vid_ppa` refuses a frame when the live software-bridge size exceeds the scratch allocated at open
- Shared `esp_gmf_video_handle_events` updates `src_info` through `esp_gmf_video_el_set_src_info`
- Propagated `decoded_frame.pts` from the video decoder instead of overwriting it with `in_load->pts`, and skipped empty DPB reorder delay frames (`decoded_size == 0`) in `vid_dec`

## v1.1.1

### Bug Fixes

- Fixed `vid_ppa` wrongly selecting 2D-DMA instead of PPA when scaling, rotating, or cropping `RGB888` / `RGB565` frames
- Fixed `vid_ppa` erroneously setting `rgb_swap` for `RGB565` to `O_UYY_E_VYY` conversion

## v1.1.0

### Changes

- Updated `esp_image_effects` dependency to `~1.2.0`
- Added `RGB888 -> OUVV_EVYY` converter for `vid_ppa`

## v1.0.3

### Features

- Added `esp_gmf_video_enc_set_force_idr` for H.264 encoder
  - Forces the next encoded frame to be an IDR frame and resets the GOP (one-shot)

### Bug Fixes

- Fixed `vid_ppa` exit wrongly as treat timeout as error
- Fixed `vid_dec` not reset output size when decode error

## v1.0.2

### Features

- Added full speed conversion for `vid_ppa` through `esp_gmf_video_ppa_set_full_speed`
  - Typical use cases like high speed encoding after conversion in one pipeline
  - Limitation: `vid_ppa` should be the first element in pipeline

## v1.0.1~1

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.1

### Features

- Added `esp_gmf_video_dec_set_out_pool` for decode-into reusable frame pool (zero-copy share with downstream)

## v1.0.0

- Fixed build error of `vid_ppa` and `vid_overlay` on IDF v5.5.0

## v0.8.8

### Bug Fixes

- Fixed bypass mode failing to acquire output buffer when frame `valid_size` is smaller than the default port acquire size (768 bytes)
- Fixed `vid_enc` bypass release order (release output port before input port)

## v0.8.7

### Features

- Added hardware blend support for `vid_overlay` element
- Added multiple regions support for `vid_overlay` element
- Added detailed test cases for `vid_overlay` element

### Bug Fixes

- Fixed build error on IDFv5.x of `vid_ppa`

## v0.8.6

### Bug Fixes

- Fixed build error on IDFv5.x

## v0.8.5

### Features

- Added support for `esp32s31` v4l2 source
- Fixed decoder overwrote fps to 0 when decoded fps not set
- Added software color convert support for `vid_ppa`

### Bug Fixes

- Fixed print error log when acquire data when aborted by stop

## v0.8.4

### Features

- Updated `esp_image_effects` dependency to `~1.1.0`

## v0.8.3

### Bug Fixes

- Use aligned buffer alignment for all video elements
- Fixed can not decode when video output not 16 pixels alignment
- Added global lock `vid_ppa` to avoid racing condition on PPA access
- Fixed rotate not take effect if angle is 180 for `vid_ppa`

## v0.8.2

### Bug Fixes

- Fixed `gmf_video` wrongly report video info when open (either non-bypass or failed)

## v0.8.1

### Features

- Added `esp_gmf_video_param_get_dst_fmts_by_codec` function

### Bug Fixes

- Added fine-grained mutex protection for internal handle calls across `gmf_video` elements to improve thread safety

## v0.8.0

No further changes. Version updated to align with other components.

## v0.7.1

### Features

- Add QP and GOP setting support for video encoder element

## v0.7.0

### Features

This is the initial release of the `gmf_video` component, introducing the following features:

* Core video processing elements: decoder, encoder, frame rate converter, overlay mixer, and hardware-accelerated Pixel Processing Accelerator (PPA)
* Software-based video effects: cropper, scaler, color converter, and rotator
