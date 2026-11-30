# ESP Bluetooth Audio (`esp_bt_audio`)

- [![Component Registry](https://components.espressif.com/components/espressif/esp_bt_audio/badge.svg)](https://components.espressif.com/components/espressif/esp_bt_audio)

- [中文](./README_CN.md)

## Overview

`esp_bt_audio` is an advanced Bluetooth audio component from Espressif for unified management of Classic Bluetooth and LE Audio audio capabilities. The component integrates underlying Bluetooth protocols and audio flows, providing unified initialization, data flow, and event notification flows, thus simplifying Bluetooth audio application development. Based on the configured **role**, the component automatically completes initialization and management of the corresponding protocols, and reports connection status, audio stream status, playback control, and other information to the application layer through a unified event mechanism.

In addition, `esp_bt_audio` provides flexible data access methods:
  - **Packet I/O**: directly obtain Bluetooth audio packets; usable from any code
  - **GMF I/O** (`esp_gmf_io_bt`): connect Bluetooth audio streams to ESP-GMF

`esp_bt_audio` significantly reduces development complexity of Bluetooth audio applications while improving application-layer code reusability and extensibility. It is suitable for headphones, speakers, smart devices, and other Bluetooth audio scenarios.

## Features

- **Bluetooth host stack**
  - **Classic audio** requires **Bluedroid** to be enabled (`CONFIG_BT_BLUEDROID_ENABLED`)
  - **LE Audio** requires **NimBLE** with Bluetooth Audio and ISO support (`CONFIG_BT_NIMBLE_ENABLED`, `CONFIG_BT_AUDIO`, `CONFIG_BT_ISO`)
- **Classic Bluetooth profiles**
  - **A2DP Sink**: receive audio from a source (phone/PC) and render locally
  - **A2DP Source**: send local audio to a remote sink (speaker/headset)
  - **HFP Hands-Free (HF)**: conversational audio use cases
  - **AVRCP Controller/Target**: playback control, metadata, notifications
  - **PBAP Client Equipment**: fetch phonebook and call history from the phone
- **LE Audio profiles and roles**
  - **BAP Unicast Server**: expose sink/source ASEs for LE unicast media or conversational audio
  - **CAP Initiator / BAP Unicast Client**: discover remote Sink ASEs and stream mono or CSIP-coordinated stereo media as a TMAP UMS initiator
  - **BAP Broadcast Source/Sink**: send or receive LC3 broadcast audio streams
  - **Scan Delegator**: accept broadcast assistant requests for broadcast discovery and synchronization
  - **TMAP support**: configure CT, UMR, UMS, BMR, and BMS role combinations; UMR must be configured with BMR, while CG is rejected until a TBS (Call Control) Server is available
  - **VCP/MCP/MICP/CCP/CSIP**: volume, media control, microphone, call control, and coordinated-set support
- **Event callback model** (`esp_bt_audio_event_cb_t`)
  - connection state. Classic inquiry and LE Audio advertisements are parsed from the host GAP callback
  - stream allocation/start/stop/release
  - media control commands, playback status/metadata
  - absolute/relative volume events
  - call state and telephony status
  - phonebook and call-history entries
- **Stream abstraction** (`esp_bt_audio_stream_handle_t`)
  - query codec info, direction, context
  - query ISO interval for LE Audio streams (`esp_bt_audio_stream_get_iso_interval`)
  - acquire/release read and write packets
  - retain/release stream references when a handle must outlive its event callback
- **Optional ESP-GMF integration**
  - `esp_gmf_io_bt` connects a Bluetooth stream to a GMF pipeline

## Architecture

`esp_bt_audio` acts as an **adapter layer** between the application and the Bluetooth protocol stack: it exposes a unified interface and stream abstraction upward, and integrates with the BT host (Bluedroid / NimBLE) and profiles below, converging underlying callbacks and state into a single event and data interface so the application does not need to deal with per-profile or per-host differences. Classic and LE Audio streams both use the same stream lifecycle and packet I/O model.

```mermaid
flowchart TB
  app["Your application"]
  evt["esp_bt_audio events"]
  core["esp_bt_audio<br/>(init + role management)"]
  stream["Audio streams"]
  classic["Classic profiles<br/>A2DP / HFP / AVRCP / PBAP"]
  le["LE Audio profiles<br/>BAP / TMAP / VCP / MCP / CCP"]
  host["BT host<br/>Bluedroid / NimBLE"]
  ctrl["BT controller"]
  gmf["Optional: GMF IO"]

  app --> core;
  core --> evt --> app;
  classic -- "callbacks" --> evt;
  host -- "stack callbacks" --> evt;
  core --> classic --> host --> ctrl;
  core --> le --> host --> ctrl;
  classic --> stream;
  le --> stream;
  stream -- "state changes" --> evt;
  app --> gmf --> stream;
```

## API overview

### Header files

| Header | What it is for |
|--------|----------------|
| `esp_bt_audio.h` | module init/deinit + event callback wiring |
| `esp_bt_audio_event.h` | event IDs and event payload structures |
| `esp_bt_audio_defs.h` | roles (A2DP/HFP/AVRCP), basic enums/defs |
| `esp_bt_audio_classic.h` | Classic discovery/connect/scan-mode helpers (Bluedroid) |
| `esp_bt_audio_le.h` | LE Audio scan/connect/disconnect and broadcast sync helpers (NimBLE) |
| `esp_bt_audio_stream.h` | stream abstraction: codec info, direction/context, packet APIs |
| `esp_bt_audio_media.h` | transport control for local media sending (A2DP source) |
| `esp_bt_audio_playback.h` | playback controller commands + metadata/notification helpers |
| `esp_bt_audio_vol.h` | absolute/relative volume control + notifications |
| `esp_bt_audio_tel.h` | telephony: call state, tel status, call control |
| `esp_bt_audio_pb.h` | phonebook and call history |
| `esp_bt_audio_le_playback_sync.h` | optional LE Audio playback start/clock synchronization helpers (`CONFIG_SOC_MODEM_SUPPORT_ETM`) |
| `io/esp_gmf_io_bt.h` | optional GMF I/O adapter (`CONFIG_ESP_BT_AUDIO_GMF_IO_SUPPORT=y`) |

### Event types

`esp_bt_audio_event_cb_t` receives `(event, event_data, user_ctx)`. The type of `event_data` is determined by `event`.

| Event | Payload type (`event_data`) | Typical use |
|-------|-----------------------------|-------------|
| `ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG` | `esp_bt_audio_event_classic_profile_st_t` | track A2DP/HFP/AVRCP/PBAP independently |
| `ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG` | `esp_bt_audio_event_le_peer_st_t` | track LE ACL and security lifecycle |
| `ESP_BT_AUDIO_EVENT_LE_SERVICE_DISCOVERY_STATE_CHG` | `esp_bt_audio_event_le_service_discovery_st_t` | track the GATT service discovery procedure |
| `ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITY_STATE_CHG` | `esp_bt_audio_event_le_remote_capability_st_t` | track each remote LE Audio service/role capability |
| `ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITIES_COMPLETE` | `esp_bt_audio_le_remote_capability_snapshot_t` | consume the aggregate remote capability result |
| `ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG` | `esp_bt_audio_event_stream_st_t` | bind pipelines, start/stop processing |
| `ESP_BT_AUDIO_EVENT_MEDIA_CTRL_CMD` | `esp_bt_audio_event_media_ctrl_t` | remote play/pause/next/prev |
| `ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG` | `esp_bt_audio_event_playback_st_t` | play status / position |
| `ESP_BT_AUDIO_EVENT_PLAYBACK_METADATA` | `esp_bt_audio_event_playback_metadata_t` | title/artist/album/etc |
| `ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE` | `esp_bt_audio_event_vol_absolute_t` | apply absolute volume |
| `ESP_BT_AUDIO_EVENT_VOL_RELATIVE` | `esp_bt_audio_event_vol_relative_t` | step volume up/down |
| `ESP_BT_AUDIO_EVENT_CALL_STATE_CHG` | `esp_bt_audio_event_call_state_t` | call state/direction/URI per call index |
| `ESP_BT_AUDIO_EVENT_TEL_STATUS_CHG` | `esp_bt_audio_event_tel_status_chg_t` | battery, signal, roaming, network, operator name |
| `ESP_BT_AUDIO_EVENT_PHONEBOOK_COUNT` | `uint16_t` | total phonebook entry count |
| `ESP_BT_AUDIO_EVENT_PHONEBOOK_ENTRY` | `esp_bt_audio_pb_entry_t` | one phonebook record: names and number list |
| `ESP_BT_AUDIO_EVENT_PHONEBOOK_HISTORY` | `esp_bt_audio_pb_history_t` | one call-history record: contact, type, timestamp |
| `ESP_BT_AUDIO_EVENT_BIG_SYNC_LOST` | none | LE Audio BIG synchronization lost |
| `ESP_BT_AUDIO_EVENT_PA_SYNC_LOST` | none | LE Audio PA synchronization lost |

#### Typical event flow

##### Audio source

```mermaid
sequenceDiagram
  participant App
  participant BT as esp_bt_audio
  participant Host as Bluetooth host
  App->>BT: esp_bt_audio_init(roles + event_cb)
  App->>Host: discovery/connect helpers (optional)
  Host-->>BT: connection events
  BT-->>App: ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG
  App->>BT: esp_bt_audio_media_start(A2DP_SRC)
  BT->>Host: start send
  Host-->>BT: start success
  BT-->>App: ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG (ALLOCATED)
  App->>App: configure encoder
  BT-->>App: ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG (STARTED)
  App->>App: start encoding / start feeding
  App->>BT: feed encoded frames
  BT->>Host: encoded frames
```

##### Audio sink

```mermaid
sequenceDiagram
  participant App
  participant BT as esp_bt_audio
  participant Host as Bluetooth host
  App->>BT: esp_bt_audio_init(roles + event_cb)
  Host-->>BT: connection events
  BT-->>App: ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG
  Host-->>BT: stream open (remote source started)
  BT-->>App: ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG (ALLOCATED)
  App->>App: configure decoder
  BT-->>App: ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG (STARTED)
  Host-->>BT: encoded frames
  BT-->>App: encoded frames
  App->>App: start decoding / consume frames
```

### Stream types

- **Direction**
  - `ESP_BT_AUDIO_STREAM_DIR_SINK`: downlink (receive). The stream outputs **encoded frames**. Use `acquire_read` / `release_read`.
  - `ESP_BT_AUDIO_STREAM_DIR_SOURCE`: uplink (send). The stream expects **encoded frames**. Use `acquire_write` / `release_write`.
- **Context** (`esp_bt_audio_stream_context_t`)
  - Identifies the use case (e.g. `MEDIA`, `CONVERSATIONAL`) so the application can select an appropriate processing path.
- **Codec info** (`esp_bt_audio_stream_codec_info_t`)
  - Parameters (`codec_type`, `sample_rate`, `channels`, `bits`, `frame_size`, ...) plus `codec_cfg` (type determined by `codec_type`).

#### Stream lifecycle

Stream lifecycle is maintained internally by the component. All state transitions are reported via `ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG`. Use the `state` field (`ALLOCATED` / `STARTED` / `STOPPED` / `RELEASED`) to branch.

```mermaid
stateDiagram-v2
  [*] --> ALLOCATED: stream created
  ALLOCATED --> STARTED: audio becomes active
  STARTED --> STOPPED: audio becomes inactive
  STOPPED --> RELEASED: transport resources released
  RELEASED --> ALLOCATED: reusable LE stream reconfigured
  RELEASED --> [*]: Classic profile owner released
```

Notes:

- **ALLOCATED**: query codec/dir/context, allocate codec resources, and finish required initialization
- **STARTED**: start the encode/decode process (begin processing audio data)
- **STOPPED**: stop the encode/decode process
- **RELEASED**: detach application resources. Classic streams close and are freed after their last retained
  reference is released; LE streams can be reused after a normal BAP release and close only during profile teardown.
  Teardown reports final STOPPED/RELEASED cleanup states when the current LE allocation was not already released.

The `stream_handle` in a stream-state event is borrowed and is guaranteed to remain valid only while the callback
runs. Call `esp_bt_audio_stream_retain()` inside the callback before storing it or passing it to asynchronous work,
then call `esp_bt_audio_stream_release()` when that owner is done. `esp_gmf_io_bt_set_stream()` performs this
retain/release ownership transfer for its binding automatically.

#### Typical data flows

##### Audio Sink (remote → ESP)

```mermaid
flowchart LR
  phone["Phone/PC<br/>A2DP source"] -->|SBC frames| bt_link["Bluetooth link"];
  bt_link --> bt_stream["esp_bt_audio stream<br/>DIR=SINK"];
  bt_stream --> acq_reader["acquire read(stream)"];
  acq_reader --> audio_dec["audio decoder"];
  audio_dec --> rel_read["release read(stream)"];
  rel_read --> convert["rate/ch/bit convert"];
  convert --> codec_dev["codec_dev (I2S/DAC)"];
```

##### Audio Source (ESP → remote)

```mermaid
flowchart LR
  src["File / Mic / Pipeline"] --> convert["rate/ch/bit convert"];
  convert --> acq_writer["acquire write(stream)"];
  acq_writer --> audio_enc["audio encoder"];
  audio_enc --> rel_write["release write(stream)"];
  rel_write --> bt_stream["esp_bt_audio stream<br/>DIR=SOURCE"];
  bt_stream --> bt_link["Bluetooth link"];
  bt_link --> spk["Speaker/Headset<br/>A2DP sink"];
```

## Getting started

### Requirements

- **ESP-IDF**: `>= 5.5` (see `idf_component.yml`); LE Audio requires `>= 6.1.1`

### Integrate into project

If you use the ESP-IDF Component Manager:

```yaml
dependencies:
  espressif/esp_bt_audio:
    version: "^1.0"
```

This component depends on ESP-IDF's `bt` component. When `CONFIG_ESP_BT_AUDIO_GMF_IO_SUPPORT=y`, it also pulls in `gmf_core` and `gmf_io` (see `idf_component.yml`).

### Configuration

#### Enable Classic profiles in ESP-IDF

Classic profile–related source code is compiled only when the corresponding ESP-IDF options are enabled:

- `CONFIG_BT_CLASSIC_ENABLED`
- `CONFIG_BT_A2DP_ENABLE`
- `CONFIG_BT_A2DP_USE_EXTERNAL_CODEC`
- `CONFIG_BT_HFP_ENABLE`
- `CONFIG_BT_HFP_AUDIO_DATA_PATH_HCI`
- `CONFIG_BT_HFP_USE_EXTERNAL_CODEC`
- `CONFIG_BT_AVRCP_ENABLED`
- `CONFIG_BT_PBAC_ENABLED`

#### Enable LE Audio in ESP-IDF

LE Audio support is compiled when NimBLE and ESP-IDF Bluetooth Audio/ISO options are enabled:

- `CONFIG_BT_NIMBLE_ENABLED`
- `CONFIG_BT_AUDIO`
- `CONFIG_BT_ISO`

Optional LE profile switches use ESP-IDF Bluetooth Audio options, including `CONFIG_BT_BAP_UNICAST_SERVER`, `CONFIG_BT_BAP_UNICAST_CLIENT`, `CONFIG_BT_BAP_BROADCAST_SOURCE`, `CONFIG_BT_BAP_BROADCAST_SINK`, `CONFIG_BT_BAP_SCAN_DELEGATOR`, `CONFIG_BT_VCP_VOL_REND`, `CONFIG_BT_MCC`, `CONFIG_BT_MICP_MIC_DEV`, `CONFIG_BT_TBS_CLIENT`, `CONFIG_BT_CSIP_SET_MEMBER`, and `CONFIG_BT_TMAP`.

For a BAP Broadcast Source, `esp_bt_audio_le_bsrc_cfg_t` requires `stream_num` streams in one BIG, from 1 to `CONFIG_BT_BAP_BROADCAST_SRC_STREAM_COUNT`. It also accepts optional per-stream `stream_locations[]` for the first `ESP_BT_AUDIO_LE_BSRC_STREAM_MAX` (2) BIS (`ESP_BT_AUDIO_AUDIO_LOC_*`, 0 = mono; additional BIS are mono), and an `lc3_preset` named by its sample rate, frame duration, frame size, and reliability (`HQ` / `HR`), for example `ESP_BT_AUDIO_LE_BSRC_LC3_PRESET_16KHZ_10MS_40B_HQ`. A zero `lc3_preset` keeps the default 48 kHz, 10 ms, 100-byte HQ configuration.

#### Enable GMF I/O adapter (optional)

`esp_gmf_io_bt` is compiled only when:

- `menuconfig` → `ESP Bluetooth Audio` → `Enable GMF IO Support` (`CONFIG_ESP_BT_AUDIO_GMF_IO_SUPPORT`)

### Initialization

Typical initialization flow:

1. Initialize NVS (Bluetooth uses it)
2. Call `esp_bt_hub_init()` with the device name, automatic pairing option, and controller configuration
3. Call `esp_bt_audio_init()` with Classic and/or LE roles plus the event callback

Minimal example skeleton:

```c
#include "esp_bt_audio.h"
#include "esp_bt_hub.h"

static void bt_audio_event_cb(esp_bt_audio_event_t event, void *event_data, void *user_data);

void init_bt_audio(void)
{
    esp_bt_hub_config_t host_cfg = ESP_BT_HUB_CONFIG_DEFAULT();

    snprintf(host_cfg.device_name, sizeof(host_cfg.device_name), "ESP-BT-Audio");
    ESP_ERROR_CHECK(esp_bt_hub_init(&host_cfg));

    esp_bt_audio_config_t cfg = {
        .event_cb = bt_audio_event_cb,
        .event_user_ctx = NULL,
        .classic.roles = ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK | ESP_BT_AUDIO_CLASSIC_ROLE_AVRC_TG,
    };

    ESP_ERROR_CHECK(esp_bt_audio_init(&cfg));
}
```

### Event handling

The application registers an event callback (`event_cb`) at init. Classic profile state, LE peer and capability state, stream lifecycle, playback control commands, metadata, and volume are reported through this callback. A Classic profile connection is distinct from an LE ACL or security transition. LE GATT service discovery has its own procedure state. Remote capabilities describe the peer endpoint, for example a remote MCS server discovered by the local MCC. An available TMAP capability carries the peer role mask in `data.tmap.roles`; capability-specific union data is otherwise ignored. The final aggregate snapshot can also be queried with `esp_bt_audio_le_get_remote_capabilities()`. Device discovery is a host GAP subscription: `esp_bt_hub_classic_inquiry_result_parse()` fills a Classic inquiry result. For an LE Audio advertisement, call `esp_bt_hub_le_adv_report_parse()` and then `esp_bt_audio_le_adv_report_parse()`. In the callback, branch on `event`, cast `event_data` to the corresponding type, and handle as needed. The callback runs synchronously in the context that reports the event; there is no dedicated event-dispatch task. Return promptly, and do not block or call APIs that may wait on the same Bluetooth host or profile task. `event_data` and any memory referenced by it are valid only until the callback returns; deep-copy ordinary payloads before queuing them. For a stream handle, retain the handle during the callback and release it after the asynchronous consumer is finished.

Remote capability identifiers name the peer role: CAP Acceptor, BAP Unicast Server, CSIS Set Member, VCS Server, MCS Server, or TBS Server. Thus local VCC, MCC, and Call Control Client discovery is reported as remote VCS, MCS, and TBS server capability respectively.

LE Audio client roles register their profile discovery operation during initialization. After a peer is secured and the host GATT database is ready, the component runs the registered operations in dependency order. TMAP precedes CAP/BAP, VCS requires a discovered BAP Unicast Server, and TBS/MCS run afterward. Operations are serialized across peers and have a completion timeout; optional or inapplicable services are reported as unavailable, and capabilities not attempted because a required capability or TMAP role was missing are reported as skipped, without blocking later operations.

A2DP and HFP report connecting, connected, disconnecting, and disconnected states. AVRCP and PBAP report connected and disconnected only because their backends do not expose intermediate transitions.

Example skeleton for `bt_audio_event_cb` (implement each case as needed):

```c
static void bt_audio_event_cb(esp_bt_audio_event_t event, void *event_data, void *user_data)
{
    switch (event) {
    case ESP_BT_AUDIO_EVENT_CLASSIC_PROFILE_STATE_CHG: {
        // esp_bt_audio_event_classic_profile_st_t *st = event_data;
        // Track the connection state of st->role independently
        break;
    }
    case ESP_BT_AUDIO_EVENT_LE_PEER_STATE_CHG: {
        // esp_bt_audio_event_le_peer_st_t *st = event_data;
        // Distinguish ACL_CONNECTED, SECURED, DISCONNECTED, and FAILED
        break;
    }
    case ESP_BT_AUDIO_EVENT_LE_SERVICE_DISCOVERY_STATE_CHG: {
        // esp_bt_audio_event_le_service_discovery_st_t *st = event_data;
        // Track DISCOVERING, RESOLVED, or FAILED GATT service discovery
        break;
    }
    case ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITY_STATE_CHG: {
        // esp_bt_audio_event_le_remote_capability_st_t *st = event_data;
        // For an available TMAP capability, read st->data.tmap.roles
        break;
    }
    case ESP_BT_AUDIO_EVENT_LE_REMOTE_CAPABILITIES_COMPLETE: {
        // esp_bt_audio_le_remote_capability_snapshot_t *snapshot = event_data;
        // Inspect the attempted, available, unavailable, failed, and skipped masks
        break;
    }
    case ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG: {
        // esp_bt_audio_event_stream_st_t *st = event_data;
        // For state ALLOCATED/STARTED/STOPPED/RELEASED: configure codec, bind GMF IO, start/stop data I/O
        break;
    }
    case ESP_BT_AUDIO_EVENT_MEDIA_CTRL_CMD: {
        // esp_bt_audio_event_media_ctrl_t *cmd = event_data;
        // Handle remote media control commands (play/pause/previous/next etc.)
        break;
    }
    case ESP_BT_AUDIO_EVENT_PLAYBACK_STATUS_CHG: {
        // esp_bt_audio_event_playback_st_t *st = event_data;
        // Update playback status and position
        break;
    }
    case ESP_BT_AUDIO_EVENT_PLAYBACK_METADATA: {
        // esp_bt_audio_event_playback_metadata_t *meta = event_data;
        // Show title, artist, album etc.
        break;
    }
    case ESP_BT_AUDIO_EVENT_VOL_ABSOLUTE: {
        // esp_bt_audio_event_vol_absolute_t *vol = event_data;
        // Apply absolute volume (sync to local output)
        break;
    }
    case ESP_BT_AUDIO_EVENT_VOL_RELATIVE: {
        // esp_bt_audio_event_vol_relative_t *vol = event_data;
        // Handle volume step (up/down)
        break;
    }
    case ESP_BT_AUDIO_EVENT_CALL_STATE_CHG: {
        // esp_bt_audio_event_call_state_t *call = event_data;
        // Update call list (idx, dir, state, uri); answer/reject via esp_bt_audio_call_*()
        break;
    }
    case ESP_BT_AUDIO_EVENT_TEL_STATUS_CHG: {
        // esp_bt_audio_event_tel_status_chg_t *tel = event_data;
        // Handle tel status (type + data: battery, signal_strength, roaming, network, operator_name)
        break;
    }
    case ESP_BT_AUDIO_EVENT_PHONEBOOK_COUNT: {
        // uint16_t count = *(uint16_t *)event_data;
        // Total entry count for the phone book
        break;
    }
    case ESP_BT_AUDIO_EVENT_PHONEBOOK_ENTRY: {
        // esp_bt_audio_pb_entry_t *entry = event_data;
        // Parse fullname, name fields, and tel[] (type + number, up to ESP_BT_AUDIO_PB_TEL_LIST_MAX)
        break;
    }
    case ESP_BT_AUDIO_EVENT_PHONEBOOK_HISTORY: {
        // esp_bt_audio_pb_history_t *history = event_data;
        // Call log: entry, property (e.g. RECEIVED/DIALED/MISSED), timestamp (e.g. YYYYMMDDTHHMMSSZ)
        break;
    }
    case ESP_BT_AUDIO_EVENT_BIG_SYNC_LOST: {
        // LE Audio BIG synchronization was lost; restart broadcast discovery/sync as needed
        break;
    }
    case ESP_BT_AUDIO_EVENT_PA_SYNC_LOST: {
        // LE Audio PA synchronization was lost; restart PA sync as needed
        break;
    }
    default:
        break;
    }
}
```

### GMF IO overview

When `CONFIG_ESP_BT_AUDIO_GMF_IO_SUPPORT=y`, the component provides `esp_gmf_io_bt`, which adapts a Bluetooth audio stream to GMF I/O so it can be used in a GMF pipeline.

#### Implementation layer

- **ESP-GMF** (Espressif General Multimedia Framework) is a lightweight framework for IoT multimedia. For more, see the [README](https://github.com/espressif/esp-gmf/blob/main/README.md).
- In **GMF-Core**, a pipeline’s input (IN) and output (OUT) are represented by **GMF-IO**, with a unified data interface: `acquire_read` / `release_read`, `acquire_write` / `release_write`.
- **esp_gmf_io_bt** is one GMF-IO implementation; it feeds the Bluetooth stream into GMF's DataBus and chains it with other GMF elements (decoder, encoder, resampler, etc.).


#### Usage

1. **Register and create**: Register `io_bt` in the GMF pool as reader and/or writer; `stream` may be `NULL` at init.
2. **Bind stream**: In the event callback, on `ESP_BT_AUDIO_EVENT_STREAM_STATE_CHG` with `state == ESP_BT_AUDIO_STREAM_STATE_ALLOCATED`, call `esp_gmf_io_bt_set_stream(io_handle, stream_handle)` so the current Bluetooth stream is bound to the pipeline’s IN or OUT, according to stream direction.
3. **Direction mapping**: Bluetooth **sink** stream (receive) → pipeline **IN**, use `io_bt` **reader**; Bluetooth **source** stream (send) → pipeline **OUT**, use `io_bt` **writer**.
4. **Run/stop**: On stream STARTED/STOPPED (and similar) events, run or stop the pipeline that is bound to that stream. LE source packets are queued by `io_bt` and submitted through the BAP stream API by the stream layer, which paces them at the negotiated SDU interval; lower-layer scheduling and flow control remain inside `esp_ble_audio` and the controller.

#### Typical pipeline combinations

- **A2DP Sink (remote → local playback)**: `io_bt` (reader) → decoder (aud_dec) → resample/channel convert (aud_rate_cvt, aud_ch_cvt) → `io_codec_dev` (writer, I2S/speaker).

```c
const char *el[] = {"aud_dec", "aud_rate_cvt", "aud_ch_cvt"};
esp_gmf_pool_new_pipeline(pool, "io_bt", el, sizeof(el) / sizeof(char *), "io_codec_dev", &sink_pipe);
```

- **A2DP Source (local → remote)**: `io_file` or `io_codec_dev` (reader) → decoder (if needed) → encoder (aud_enc) → `io_bt` (writer).

```c
const char *el[] = {"aud_dec", "aud_rate_cvt", "aud_ch_cvt", "aud_enc"};
esp_gmf_pool_new_pipeline(pool, "io_file", el, sizeof(el) / sizeof(char *), "io_bt", &source_pipe);
```

### Telephony (`esp_bt_audio_tel.h`)

`esp_bt_audio_tel.h` provides event reporting for call state and telephony status, plus call control APIs.

- **Call control**: answer (`esp_bt_audio_call_answer`), reject/hang up (`esp_bt_audio_call_reject`), dial (`esp_bt_audio_call_dial`).
- **Call state**: delivered via `ESP_BT_AUDIO_EVENT_CALL_STATE_CHG`; covers incoming, dialing, active, held, etc.
- **Telephony status**: delivered via `ESP_BT_AUDIO_EVENT_TEL_STATUS_CHG`; covers battery, signal, roaming, network, operator name, etc.

### Phonebook and call history

- **Connection**: This feature uses Classic Bluetooth. After the phone is paired, call `esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_PBAP_PCE, addr)` with the peer address to establish the session.
- **Fetch**: Call `esp_bt_audio_pb_fetch()` to retrieve part or all of the phonebook and call history.

### Classic helper APIs

`esp_bt_audio_classic.h` connects and disconnects a Classic audio role. Inquiry, discoverability, and scan mode belong to `esp_bt_hub`. The audio component no longer sets Classic connectable or discoverable mode. The application must vote with `esp_bt_hub_classic_scan_mode_set()`. If it does not vote connectable, an A2DP sink or HFP device is not connectable.

### LE Audio helper APIs

When LE Audio is enabled, `esp_bt_audio_le.h` provides helper operations such as:

- start/stop an LE Audio scan (`esp_bt_audio_le_scan_start`, `esp_bt_audio_le_scan_stop`). Generic LE scan and the bond database are `esp_bt_hub_le_scan_start()` and `esp_bt_hub_le_bond_count()`
- connect/disconnect LE ACL links (`esp_bt_audio_le_connect`, `esp_bt_audio_le_disconnect`)
- synchronize to or terminate synchronization with broadcast audio (`esp_bt_audio_le_broadcast_sync`, `esp_bt_audio_le_pa_sync_terminate`)

## Usage

For example code, refer to the [examples](./examples) folder for Bluetooth audio playback and sending demos.

You can also create a project using the following commands, taking the `bt_audio` project as an example. Before starting, make sure you have a working [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/get-started/index.html) environment.

### Create the Example Project

Create the `bt_audio` example project based on the `esp_bt_audio` component (using version v0.8.0 as an example; update the version as needed):

```shell
idf.py create-project-from-example "espressif/esp_bt_audio=0.8.0:bt_audio"
```
