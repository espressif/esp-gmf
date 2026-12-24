# Changelog

## v1.2.1

### Bug Fixes

- Synchronize async `esp_gmf_io_seek()` worker start with `prev_close` to avoid racing connection replacement

## v1.2.0

### Features

- Added `ESP_FOURCC_G726` and `ESP_FOURCC_MS_ADPCM`
- Supported stopping a GMF task directly from `PAUSED` state without triggering a transient resume

### Bug Fixes

- Fixed multiple issues in GMF core, including memory leaks, invalid memory access, resource cleanup, data bus synchronization (`esp_gmf_rb_release_write` partial-write `ESP_GMF_IO_TIMEOUT` and `valid_size` update, `esp_gmf_fifo_acquire_write` timeout return), pipeline state handling, buffered I/O error propagation, URI parsing (scheme default port and RFC 3986 authority boundary), and argument/capability handling
- Fixed task scheduling and execution issues (including rejecting `stack <= 0` in `esp_gmf_task_init`), and improved unit test reliability and coverage
- Cleared stale event bits on `esp_gmf_task_run` and ordered stop action cleanup before signaling `STOP_BIT`
- Updated `pipeline->state` before invoking user callbacks, including `RUNNING` when the tail element opens
- Skipped reader drain wait on `esp_gmf_io_close` and used atomic operations for IO control flags
- Drained the full `drop_bytes` across ring-buffer wrap boundaries in `esp_gmf_io` `seek_in_cache` so cached seeks do not misalign subsequent reads
- Rolled back zero-byte non-EOS `release_write` calls in `esp_gmf_fifo` and `esp_gmf_pbuf` instead of enqueuing empty blocks to readers

## v1.1.0

### Features

- Added `esp_gmf_element_set_bypass` / `esp_gmf_element_get_bypass` with `bypass_policy` (`DISABLE` / `COMMON` / `CUSTOM`); COMMON passthrough runs in `esp_gmf_element_process_running`
- Added capability `ESP_GMF_CAPS_AUDIO_REVERB` for audio reverb effects
- Added capability `ESP_GMF_CAPS_AUDIO_DELAY` for audio delay effects
- Added an optional mutex handle on the base element; audio element init creates it on demand and `esp_gmf_element_deinit` releases it
- Added method metadata for getter associations and runtime-safe execution
- Added type-aware method argument constraints for ranges and indexed cardinality
- Added generic pipeline view APIs and linker-registered connectors for discovering named pipelines, handles, and directed connections
- Added `REVERB` capability definition (`ESP_GMF_CAPS_AUDIO_REVERB`)
- Added `DELAY` capability definition (`ESP_GMF_CAPS_AUDIO_DELAY`)

## v1.0.2

### Bug Fixes

- Fixed `ESP_LOG` using `%llu` before `%s` in `esp_gmf_io` crashing under newlib-nano format
- Fixed async `esp_gmf_io_seek` hanging when the reader was blocked in the driver (e.g. HTTP `recv`)

## v1.0.1

### Changes

- Removed unused internal function in `esp_gmf_data_queue` to fix build warning

### Features

- Added `esp_gmf_io_set_buffer_align` to set the buffer alignment of the IO internal data bus

### Bug Fixes

- Fixed IO payload buffer leakage due IO type mismatch when enable buffering tasks
- Fixed IO alignment not applied if alignment attr set without explicit call `esp_gmf_io_set_buffer_align`

## v1.0.0

### Features

- Added `esp_gmf_data_queue` and data bus factory support for variable-sized block queues
- Enhanced memory alignment support for GMF data_bus and payload
- Added a breaking change for the `esp_gmf_fifo_set_align` api usage
- Added `HOWL` capability definition
- Added `DOA` capability definition (`ESP_GMF_CAPS_AUDIO_DOA`)
- Added `MUXER` capability definition

### Bug Fixes

- Fixed IO task hold race that could stop the task and cause databus read timeout
- Fixed data_bus reset not restoring write semaphore, which could leave IO task stuck in `acquire_write`
- Fixed GMF port payload reallocation to honor buffer address and size alignment requirements
- Corrected FLV FourCC code from `FLV1` to `FLV`

## v0.8.4

### Features

- Fixed build warnings on IDFv6.x
- Added alias for `Gray` for `Grey` fourcc

## v0.8.3

### Bug Fixes

- Fixed resource leak in `esp_gmf_io_open` when `io->open()` fails, now properly cleans up task, event group and data bus

## v0.8.2

### Features

- Added `TS`, `CAF` and `G722` fourcc

### Bug Fixes

- Modified `FLV` fourcc

## v0.8.1

### Bug Fixes

- Fixed `esp_gmf_io_seek` could not seek exactly to the end of the file
- Fixed `esp_gmf_io_reload` could not reload correctly after an abort
- Fixed reopening IO could fail when data_bus enabled
- Improved resource cleanup logic during IO close to ensure resources are properly released after the pipeline stop

## v0.8.0

### Features

- Added abort support for GMF task
- Added API esp_gmf_task_set_abort_strategy to control state transition after abort
- Unified runtime state handling macro: `GMF_TASK_HANDLE_PAUSE_AND_STOP` for pause/stop
- New job error: `ESP_GMF_JOB_ERR_ABORT = ESP_GMF_IO_ABORT`
- Added `DRC` and `MBC` capability definition
- Enhanced `esp_gmf_task_run`: Optimized to return immediately before time-consuming IO operations, enabling users to abort ongoing IO via `esp_gmf_task_stop`
- Enhanced `esp_gmf_task_stop`: Enhanced with retry logic to ensure task termination, adds a warning if user-specified timeout is shorter than the actual execution time
- Enhanced gmf_io
  - Added async buffer logic for gmf_io
  - Added configuration of gmf_io buffering task scheduler
  - Added speed measurement for gmf_io
  - Added done and abort capability for gmf_io
  - Added `read_filter` callback to support custom payload processing
- Added API esp_gmf_db_clear_abort for condition which no need reset after abort
- Added API esp_gmf_db_reset_done_write for `block`, `fifo` and `pbuf`
- Added API esp_gmf_io_reload with new uri
- Added API esp_gmf_pipeline_set_pause_on_start and esp_gmf_task_set_pause_on_start for pausing the pipeline task before processing jobs
- Added `esp_gmf_pool_get_io_tag_by_url` to support dynamic IO selection based on URL
- Added `get_score` callback to `esp_gmf_io_t` to support URL-based scoring mechanism

### Bug Fixes

- `esp_gmf_element_process_open`: allows the first element's IN port to be NULL, still checks that non-last elements have a non-NULL OUT port
- `esp_gmf_task_run`: clears any left-over PAUSE/STOP event bits before running to prevent issues for the current run
- Fixed block data bus read data wrong in corner case
- Fixed reuse pipeline crash if task stop timeout

## v0.7.10

### Features

- Added `esp_gmf_pipeline_iterate_element` to support iteration over elements in the GMF pipeline

### Bug Fixes

- Fixed missing tail reset for pbuf data_bus when fill and empty lists are empty

## v0.7.9~1

### Features

- Added VUY444 packed pixel format FourCC code

## v0.7.9

### Bug Fixes

- Fixed block data_bus abort return miss unlock
- Fixed pbuf data_bus reset miss buffer and count process
- Fixed unit test for `esp_gmf_db_abort` through a random time delay before abort
- Corrected read and write task return logic for data_bus unit test

## v0.7.8

### Bug Fixes

- Fixed pre-release input port when bypass of payload in last element
- Use atomic operation to avoid task action flag race condition
- Fixed `esp_gmf_node_del_at` corner cases

## v0.7.7

### Bug Fixes

- Uniformed the `esp_gmf_db_abort` and `esp_gmf_db_done_write` behavior for all data_bus types
- Uniformed the `esp_gmf_db_reset` behavior for all data_bus types
- Fixed wrong return values for data_bus related api
- Fixed incorrect comments for data_bus related api
- Fixed create fifo data_bus use wrong handle type
- Added unit test for `esp_gmf_db_abort`
- Added `esp_gmf_db_reset` and `esp_gmf_db_done_write` in unit test

## v0.7.6

### Bug Fixes

- Fixed racing condition when load method and capability
- Fixed dependency and non-dependency element wrong open order
- Refine some warning log output
- Correct logic for API `esp_gmf_pipeline_get_next_el`

## v0.7.5

### Features

- Support C++ build

## v0.7.4

### Bug Fixes

- Fixed incorrect bit shift in the macro converting FourCC code to a string

## v0.7.3

### Bug Fixes

- Fixed possible dead lock for released port after close
- Fixed pipeline previous action state not cleared after stopped
- Fixed incorrect task stack information when using `esp_gmf_oal_sys_get_real_time_stats`

## v0.7.2

### Bug Fixes

- Fixed an issue where the pipeline overwrote the event callback state when both input and output IO operations failed

## v0.7.1

### Bug Fixes

- Fixed a bug where the pause and stop operations lagged and caused the run API call to fail

## v0.7.0

### Features
- Added `esp_gmf_pool_iterate_element` to support iteration over elements in the GMF pool
- Added FourCC codes to represent video element caps
- Optimized GMF argument and method name handling to avoid unnecessary copying
- Added `esp_gmf_oal_get_spiram_cache_align` for retrieving SPIRAM cache alignment
- Added helper macros for defining and retrieving GMF method and argument identifiers
- Added helper function for GMF method execution
- Added `esp_gmf_io_reset` API to reset the IO thread and reload jobs
- Added `meta_flag` field to `esp_gmf_payload_t` to support audio decoder recovery status tracking
- Added raw_pcm in `esp_fourcc.h`
- Added `esp_gmf_pool_register_element_at_head` for insertion of elements at the head of the pool
- Enhanced `esp_gmf_oal_thread_delete` to accept NULL handle as a valid input
- Enhanced GMF task to avoid race condition when stop

### Bug Fixes

- Fixed pause timeout caused by missing sync event when pause producer entered an error state
- Fixed a thread safety issue with the gmf_task `running` flag
- Fixed parameter type mismatch in memory transfer operations to ensure data integrity
- Corrected return value validation for *acq_write/read and *acq_release_write/read callback function which in esp_gmf_ring_buffer.c
- Fixed issue where element name renaming in the pool was lost when duplicate new one from it
- Fixed `esp_gmf_cache_acquire` still report OK even not cache enough data
- Fixed stop timeout occurred due to an element keep on report CONTINUE
- Fixed method helper to support method without argument
- Fixed used after free when once job return TRUNCATE
- Removed unused configuration buffer for GMF task
- Fixed memory leakage when clear-up when `esp_gmf_task_init` failed

## v0.6.1

### Bug Fixes

- Fixed an issue where gmf_task failed to wait for event bits
- Fixed compilation failure when building for P4


## v0.6.0

### Features
- Added GMF element capabilities
- Added GMF port attribution functionality
- Added gmf_cache APIs for GMF payload caching
- Added truncated loop path handling for gmf_task execution
- Added memory alignment support for GMF fifo bus
- Renamed component to `gmf_core`

### Bug Fixes

- Fixed support for NULL configuration in GMF object initialization
- Standardized return values of port and data bus acquire/release APIs to esp_gmf_err_io_t only
- Improved task list output formatting

## v0.5.1

### Bug Fixes

- Fixed an issue where the block data bus returns a valid size when the done flag is set
- Fixed an issue where the block unit test contained incorrect code


## v0.5.0

### Features

- Initial version of `esp-gmf-core`
