# Changelog

## v1.3.0~1

### Changes

- Updated `bt_audio` example `esp_board_manager` dependency to `~1.0.0-beta1`
- Removed deprecated `CONFIG_ESP_BOARD_DEV_LCD_TOUCH_I2C_SUPPORT` from `examples/bt_audio/sdkconfig.defaults.esp32s31.bluedroid`

## v1.3.0

### Breaking Changes

v1.3.0 is not source-compatible with v1.2.0.

- The Bluetooth host moved to the new `espressif/esp_bt_hub` component. Call `esp_bt_hub_init()` before `esp_bt_audio_init()`; removed `esp_bt_audio_host.h`, `esp_bt_audio_host_init()`, `esp_bt_audio_host_deinit()`, and `esp_bt_audio_config_t.host_config`
- `esp_bt_audio` no longer sets the Classic scan mode. Call `esp_bt_hub_classic_scan_mode_set()` yourself, otherwise an A2DP Sink or HFP device is not connectable
- Removed device discovery from `esp_bt_audio`: `ESP_BT_AUDIO_EVENT_DEVICE_DISCOVERED`, `ESP_BT_AUDIO_EVENT_DISCOVERY_STATE_CHG`, `esp_bt_audio_classic_discovery_start()`, `esp_bt_audio_classic_discovery_stop()`, `esp_bt_audio_classic_set_scan_mode()`, `esp_bt_audio_le_scan_start_ext()`, and `esp_bt_audio_le_get_bond_count()` are replaced by the `esp_bt_hub` APIs. Parse LE Audio advertisements from the host GAP callback with `esp_bt_hub_le_adv_report_parse()` and `esp_bt_audio_le_adv_report_parse()`
- Replaced `ESP_BT_AUDIO_EVENT_CONNECTION_STATE_CHG` and `ESP_BT_AUDIO_EVENT_CONNECTION_FAILED` with `ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG` for Classic profiles and `ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG` for LE peers; the following `esp_bt_audio_event_t` values are renumbered
- The `stream_handle` carried by an event is valid only during the callback. Call `esp_bt_audio_stream_retain()` to keep it and `esp_bt_audio_stream_release()` when done; `esp_gmf_io_bt` retains its bound stream itself
- `esp_bt_audio_deinit()` returns `esp_err_t`: it disconnects LE peers and releases the BLE Audio common layer, stays initialized when it fails, and rejects calls from the event callback
- `esp_bt_audio_le_is_advertising()` returns `esp_err_t` and reports the advertising state through `bool *is_advertising`
- `esp_bt_audio_stream_set_local_data()` returns `esp_err_t` instead of the previous local data pointer
- LE addresses in events and APIs are LSB-first, matching BLE Audio/ISO events; Classic addresses remain MSB-first
- Removed the A2DP and LE source send-task config fields and `CONFIG_ESP_BT_AUDIO_LE_TX_QUEUE_DEPTH`
- Removed `esp_gmf_io_bt_set_discard_pace()`

### Features

- Added LE service discovery and remote capability reporting: `ESP_BT_AUDIO_EVENT_LE_SERVICE_DISCOVERY_STATE_CHG`, `ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITY_STATE_CHG`, `ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITIES_COMPLETE`, and `esp_bt_audio_le_get_remote_capabilities()`
- Added the microphone mute API in `esp_bt_audio_mic.h` and `ESP_BT_AUDIO_EVENT_MIC_MUTE`
- Added the media player name (`ESP_BT_AUDIO_PLAYBACK_METADATA_PLAYER_NAME`) and ID3-embedded cover art to the LE Audio media control client
- `esp_bt_audio_call_dial()` with a NULL or empty number redials the last call on LE Audio

### Changes

- Updated all depended GMF components to v1.2
- Updated `esp_audio_codec` dependency to `~2.7`

### Bug Fixes

- Reported `ESP_BT_AUDIO_EVENT_BIG_SYNC_LOST` when BIG synchronization is lost while PA stays synced
- Requested LE security on an inbound link only when the peer is bonded, as the MCP, CCP, and MICP client roles specify

## v1.2.0

### Features

- Extended the LE Broadcast Source configuration with a stream count, per-BIS audio locations, and named LC3 broadcast presets
- Added `esp_bt_audio_le_is_advertising()` to query whether LE advertising is running
- Added CAP Initiator BAP Unicast Client and TMAP Unicast Media Sender (UMS), including CSIP coordinated-set discovery and dual-earbud stereo
- Added LE bond-count/discovery metadata and `ESP_BT_AUDIO_EVENT_CONNECTION_FAILED`
- Added `esp_bt_audio_le_connect_cancel()` to abort a pending LE ACL connection attempt

### Breaking Changes

- Renamed `esp_bt_audio_le_csip_cfg_t` to `esp_bt_audio_le_csip_set_member_cfg_t` and `esp_bt_audio_le_cfg_t.csip` to `csip_set_member`; applications using the old CSIP configuration names must update them
- Added `conn_handle` to `esp_bt_audio_event_connection_st_t` (Classic events keep it 0); event consumers that copy the struct by the previous layout must be updated

### Bug Fixes

- Fix A2DP sink initialization race condition
- Aligned LE stream `codec_info.channels` with Classic Bluetooth by storing audio location bits (`ESP_BT_AUDIO_AUDIO_LOC_*`) instead of a channel count

## v1.1.0~2

### Changes

- Updated `esp_audio_codec` dependency to `~2.6`

## v1.1.0~1

### Changes

- Changed dependency version constraints from `^` (automatic minor updates) to `~` (automatic patch updates) to improve compatibility

## v1.1.0

### Features

- Added AAC codec support for A2DP
- Added HFP Audio Gateway integration
- Added support of Bluedroid host of BLE Audio

### Bug Fixes

- Fixed a bug where zero-length packets were dropped

## v1.0.0~1

### Docs

- Updated example README files to use the latest ESP Board Manager board selection commands and board names

## v1.0.0

### Features

- Pinned the `esp_board_manager` dependency in the `bt_audio` example to the standalone component at [espressif/esp-board-manager](https://github.com/espressif/esp-board-manager).
- Reworked the example README "Build Preparation" section to use [`esp-bmgr-assist`](https://pypi.org/project/esp-bmgr-assist/) and `idf.py bmgr`; removed the manual `IDF_EXTRA_ACTIONS_PATH` instructions.
- Added clock synchronization check
- Added support for PAST in Auracast
- Added UI support to the `bt_audio` example for Classic Bluetooth and LE Audio

## 0.8.2

### Features

- Support BLE Audio

## 0.8.1

### Features

- Support retrieving album artwork during AVRCP from a paired device
- Support accessing remote phonebook and call history via PBAP

## v0.8.0

### Features

- Initial version of Bluetooth AudioComponents
