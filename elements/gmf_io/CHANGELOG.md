# Changelog

## v1.2.1

### Bug Fixes

- Fixed gzip failures from duplicate Content-Encoding by creating one gzip decoder per HTTP response
- Resume HTTP at the prefetched offset and skip decoded bytes on gzip seeks and reconnects

## v1.2.0

### Changes

- Updated all depended GMF components to v1.2

### Bug Fixes

- Cleaned up HTTP client resources on open failure and handled abort signals during open, skip, and read
- Fixed `embed_flash` IO out-of-range file index check and avoided truncating the stored URI in place during open
- Fixed `FILE` handle leak and dangling pointer on `file` IO open failure paths
- Used `fstat` instead of `stat` on opened reader files in `file` IO to avoid redundant path lookup and checked its return value
- Bounded HTTP 301/302 redirects, handled `identity` and unsupported `Content-Encoding` headers properly, and propagated negative write results as failure in `http` IO
- Reused the event group across reopens and deregistered the TX callback on close in `i2s_pdm` writer IO
- Added output buffer size bounds check in `gzip_miniz_zip` and fixed `FEXTRA` length handling across split reads in `gzip_miniz`
- Quoted filenames in generated CMake list and matched ESP-IDF embedded asm symbol names in `mk_flash_embed_tone.py`
- Corrected header documentation in `esp_gmf_io_embed_flash.h` and `esp_gmf_io_http.h`, and removed stray backtick in `README_CN.md`

## v1.1.0

### Changes

- Updated all depended GMF components to v1.1

## v1.0.2

### Bug Fixes

- Fixed HTTP IO treating status 200 as a successful Range seek, which caused FLAC playback to resync in a loop when the server does not support Range requests

## v1.0.1~1

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.0.1

### Changes

- Updated `esp-codec-dev` dependency to v2.0.0-beta

### Bug Fixes

- Fixed codec device IO read/write failure on empty payloads

## v1.0.0

### Features

- Added default certificate bundle support for HTTP IO when certificate bundle is enabled

## v0.8.1

### Bug Fixes

- Fixed compilation errors on IDF v6.0+

## v0.8.0

### Features

- Added configuration of IO buffering task scheduler
- Added API reload of IO with new uri
- Added URL scoring support for `http`, `file` and `embed_flash` IO elements to enable dynamic selection
- Centralized `pos` management and logging to the base IO class

## v0.7.6

### Features

- Support C++ build

## v0.7.5

### Bug Fixes

- Fixed the issue where idf_build_set_property is not a valid function for component

## v0.7.4

### Bug Fixes

- Fixed data bus init when direction is write in `io_http`

## v0.7.3

### Bug Fixes

- Fixed cache caps issues for esp32 in `io_file`

## v0.7.2

### Features

- Added io_file cache size configuration to enhance read and write performance

### Bug Fixes

- Delay task creation to open stage in `io_http` to avoid task resource waste if no used

## v0.7.1

- Updated `esp-codec-dev` dependency to v1.4.0

## v0.7.0

### Features

- Added `esp_gmf_io_codec_dev_set_dev` API to set the audio codec device handle
- Added `esp_gmf_io_http_set_event_callback` API to set an HTTP event callback
- Added basic reset functionality to each IO to properly clean up resources and reset state

### Bug Fixes
- Fixed an issue where HTTP IO did not reset the thread and databus properly
- Fixed file open check for treat return error as valid fd
- Corrected return value validation for *acq_write/read and *acq_release_write/read callback function implementations
- Fixed HTTP connection timeout handling during _http_close operations
- Standardize TAG identifier format across all I/O elements with `io` prefix


## v0.6.3

### Bug Fixes

- Changed the tag for embedded flash IO from `embed_flash` to `embed`
- Refactor the script to make the generated files follow our coding style

## v0.6.2

### Features

- Limit the version of `esp_codec_dev`

## v0.6.1

- Fixed memory leaks in I/O flash destroy API
- Corrected default values for I/O file and I/O I2S elements to ensure stable initialization
- Enforced esp_gmf_err_t return type for all element initialization functions (I/O flash, HTTP)

## v0.6.0

### Features
- Added support for NULL object configuration
- Renamed component to `gmf_io`
- Updated the License

### Bug Fixes
- Standardized return values of port and data bus acquire/release APIs to esp_gmf_err_io_t only

## v0.5.1

### Bug Fixes

- Fixed the component requirements


## v0.5.0

### Features

- Initial version of `esp-gmf-io`
