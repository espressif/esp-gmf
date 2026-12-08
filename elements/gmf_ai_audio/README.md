# GMF AI Audio

- [![Component Registry](https://components.espressif.com/components/espressif/gmf_ai_audio/badge.svg)](https://components.espressif.com/components/espressif/gmf_ai_audio)

- [中文版](./README_CN.md)

`GMF AI Audio` is an artificial intelligence audio processing module that provides users with convenient and easy-to-use intelligent audio processing algorithms at the [GMF](https://github.com/espressif/esp-gmf) framework, such as voice wake-up, command word recognition, and echo cancellation. Currently, it offers the following modules based on `esp-sr`:

- [esp_gmf_afe_manager](./src/esp_gmf_afe_manager.c): `audio front end(afe)` manager
- [esp_gmf_aec](./src/esp_gmf_aec.c): Echo Cancellation
- [esp_gmf_wn](./src/esp_gmf_wn.c): A standalone wake word detection module that can be used independently
- [esp_gmf_afe](./src/esp_gmf_afe.c): An easy-to-use interface based on the `audio front end (afe)` from `esp-sr`, providing functionalities such as voice wake-up, command word recognition, and speech detection
- [esp_gmf_vad](./src/esp_gmf_vad.c): A standalone voice activity detection module that can be used independently
- [esp_gmf_ns](./src/esp_gmf_ns.c): A standalone noise suppression module
- [esp_gmf_doa](./src/esp_gmf_doa.c): Direction of arrival estimation based on two microphone channels

| Name | Tag | Function | Method | Input Channel Number | Output Channel Number | Model Partition Dependency | Input Frame Length | Notes |
|:----:|:----:|:----:|:----:|:----:|:----:|:----:|:----:|:----|
| esp_gmf_afe | ai_afe | Audio front-end processing: Wake word detection, command word recognition, voice enhancement, echo cancellation, noise suppression, automatic gain control | `start_vcmd_det` | 1-4 | 1 | Yes | 256(sample) | Currently supports up to 2 microphone channels + 1 speaker reference signal, remaining channel selection marked as N, requires following voice command detection procedure |
| esp_gmf_aec | ai_aec | Echo cancellation: Eliminates echo interference in audio, improves voice quality | None | 1-4 | 1 | No | 256(sample) | Input channels can be set to multiple microphones, uses first microphone channel and reference channel for calculation, must include reference signal |
| esp_gmf_wn | ai_wn | Independent wake word detection: Lightweight wake word detection, independent of AFE, low resource consumption | None | 1-4 | 1 | Yes | 256(sample) | Supports up to 3 microphone channels, microphone channel count in input format must match working mode |
| esp_gmf_vad | ai_vad | Standalone voice activity detection: Detects the presence of human speech in audio | None | 1 | 1 | VADNet backend only | 480(sample) | Output passes the input audio through unchanged, VAD state changes are notified via callback, supports WebRTC and VADNet backends |
| esp_gmf_ns | ai_ns | Standalone noise suppression: Reduces background noise in audio, improves voice quality | None | 1 | 1 | NSNet2 backend only | 160(sample) | Supports WebRTC NS and NSNet2 backends |
| esp_gmf_doa | ai_doa | Direction of arrival estimation: Estimates the sound source direction from two microphone channels | None | 2-4 | 0 | No | 1024(sample) | Input format must contain exactly two `M` microphone channels, estimated DOA angle is notified via callback, no audio data output |

## AFE Manager `esp_gmf_afe_manager`

The feed and fetch task settings each expose `stack_in_internal`. Set it to `true` before creating the manager to allocate that task's stack in internal RAM. The default (`false`, including zero-initialized settings) preserves PSRAM allocation when PSRAM and static allocation are enabled; otherwise task stacks remain in internal RAM. This option affects only these two task stacks, not AFE models, audio buffers, or ESP-SR internal tasks.

```c
esp_gmf_afe_manager_cfg_t cfg = DEFAULT_GMF_AFE_MANAGER_CFG(afe_cfg, read_cb, read_ctx, result_cb, result_ctx);
cfg.feed_task_setting.stack_in_internal = true;
cfg.fetch_task_setting.stack_in_internal = true;
```

### Features

- Manages the data path and task scheduling of the Audio Front-End (AFE)
- Supports dynamic enabling/disabling of features (e.g., wake-up, AEC, VAD)
- Provides multi-task coordination to ensure real-time audio stream processing

### Key Characteristics

- Task Management: Creates independent `feed_task` and `fetch_task` for audio data input and result processing
- Feature Control: Dynamically toggle algorithm modules via `esp_afe_manager_enable_features`
- Event-Driven: Supports suspend/resume operations (`esp_afe_manager_suspend`) for low-power scenarios

### System Diagram

  ```mermaid
  graph LR
    subgraph AFE Manager
        DATA_CB[Raw Data]
        FEED_TASK[feed_task<br>Audio Input Task]
        FETCH_TASK[fetch_task<br>Result Processing Task]
        AFE_CORE[AFE Core<br>esp_afe_sr_iface]
        EVENT_CB[Result Callback]
        CTRL_IF[Control Interface]
    end

    FEED_TASK -->|Data Callback| DATA_CB
    FEED_TASK -->|Raw Audio Data| AFE_CORE
    AFE_CORE -->|Processing Results| FETCH_TASK
    FETCH_TASK -->|Result Callback<br>Data/Wake-Up/VAD/Command Words| EVENT_CB
    CTRL_IF -->|Suspend/Resume Interface| FEED_TASK
    CTRL_IF -->|Suspend/Resume Interface| FETCH_TASK
    CTRL_IF -->|Feature Toggle Interface<br>AEC/VAD/SE| AFE_CORE
  ```

## Echo Cancellation `esp_gmf_aec`

### Features

- Eliminates echo interference in audio to improve voice quality
- Supports multi-channel input and single-channel output

### Technical Specifications

- Supported Hardware: See [esp-sr](https://github.com/espressif/esp-sr)
- Input Format
  - Sampling Rate: 8 kHz (requires `type = AFE_TYPE_VC_8K` in the config) and 16 kHz
  - Bit Width: 16-bit PCM
- Channel Configuration: String identifiers (e.g., `MMNR`)
  - `M`: Microphone Channel
  - `R`: Reference Signal Channel
  - `N`: Invalid Signal
- Output Format: 16-bit single-channel PCM

## Wake Word Detection `esp_gmf_wn`

### Features

- Runs independently without AFE dependency, low resource usage
- Supports multi-channel input and single-channel output
- Notifies wake word detection results via callback function

### Technical Specifications

- Supported Hardware: See [esp-sr](https://github.com/espressif/esp-sr)
- Input Format
  - Sampling Rate: 16 kHz
  - Bit Width: 16-bit PCM
- Channel Configuration: String identifiers (e.g., `MMNR`)
  - `M`: Microphone Channel
  - `R`: Reference Signal Channel
  - `N`: Invalid Signal
- Output Format: 16-bit single-channel PCM

## Speech Recognition `esp_gmf_afe`

### Features

- Voice Wake-Up (Wake Word Detection)
- Command Word Recognition
- Voice Activity Detection (VAD) and State Management

### Key Characteristics

- Supported Hardware: See [esp-sr](https://github.com/espressif/esp-sr)
- Input and Output: Same as described in `esp_gmf_aec`
- Unified Event Interface: Notifies events (wake-up start/end, VAD state changes, command word triggers) via callback functions
- State Machine Management: Automatically maintains transitions between wake-up, speech, and silence states

### System Diagram

  ```mermaid
  graph TD
    subgraph Audio Preprocessing
      RAW[Audio Data]
    end

    subgraph GMF_AFE
        AFE_MGR[AFE Manager<br>esp_gmf_afe_manager]
        INPUT_RB[Input Buffer]
        OUTPUT_RB[Output Buffer]
        STATE_MACHINE[Wake-Up/VAD State Machine]
        MN_DET[Command Word Detection]
        DELAY[Delay Mechanism]
    end

    subgraph Application Layer
      EVENT_CB[Event Callback]
      OUT_PORT[Data Output]
    end

    RAW -->|Processed Audio Data| INPUT_RB
    INPUT_RB -->|Data Callback| AFE_MGR
    AFE_MGR -->|Result Callback<br>Data| OUTPUT_RB
    AFE_MGR -->|Result Callback<br>Wake-Up/VAD Events| STATE_MACHINE
    AFE_MGR -->|Result Callback<br>Data| MN_DET
    OUTPUT_RB --> DELAY --> OUT_PORT
    STATE_MACHINE -->|Event Notification| EVENT_CB
    MN_DET -->|Event Notification| EVENT_CB
  ```

### `esp_gmf_afe_cfg_t` Advanced Configuration Parameters

  | Parameter | Description | Default Value |
  | --- | --- | --- |
  | **wakeup_time**   | Time in milliseconds to trigger wake-up end event if no voice activity is detected after enabling wake-up | 10000 (ms) |
  | **wakeup_end**    | Time in milliseconds to trigger wake-up end event after detecting silence following voice activity | 2000 (ms) |
  | **vcmd_timeout**  | Timeout for command word detection. After timeout, the interface must be called again to start a new detection round | 5760 (ms) |
  | **delay_samples** | Output data delay to compensate for VAD detection lag. The specified data length (in samples) should be greater than or equal to `afe_config_t.vad_min_speech_ms` configured during AFE manager initialization | 2048 (samples) |

### Wake Word and VAD State Machine

The following illustrates state transitions when features are enabled. The `/` character indicates the triggered user event

- **Enable Wake Word Detection, Disable VAD**

  This scenario focuses on detecting wake words and can be configured (`wakeup_time`) to trigger an end event after a certain period

  Enable this scenario in the [wwe](./examples/wwe/) example through menuconfig:

  ```
  CONFIG_GMF_AI_AUDIO_INIT_AFE=y
  CONFIG_GMF_AI_AUDIO_WAKEUP_ENABLE=y
  CONFIG_GMF_AI_AUDIO_AFE_VAD_ENABLE=n
  ```

  ```mermaid
  stateDiagram-v2
      [*] --> IDLE

      IDLE --> WAKEUP: Wake Word / (WAKEUP_START)

      WAKEUP --> IDLE: Timer (wakeup_time) Timeout / (WAKEUP_END)
  ```

- **Enable VAD, Disable Wake Word Detection**

  This scenario focuses on detecting voice activity and triggers corresponding events at the start and end of speech

  Enable this scenario in the [wwe](./examples/wwe/) example through menuconfig:

  ```
  CONFIG_GMF_AI_AUDIO_INIT_AFE=y
  CONFIG_GMF_AI_AUDIO_WAKEUP_ENABLE=n
  CONFIG_GMF_AI_AUDIO_AFE_VAD_ENABLE=y
  ```

  ```mermaid
  stateDiagram-v2
      [*] --> IDLE

      IDLE --> SPEECHING: Voice Detected / (VAD_START)

      SPEECHING --> IDLE: Noise or Silence Detected / (VAD_END)
  ```

- **Enable Both Wake Word Detection and VAD**

  This scenario combines wake word detection with voice activity detection to avoid frequent voice activity events outside the wake word interval

  Enable this scenario in the [wwe](./examples/wwe/) example through menuconfig:

  ```
  CONFIG_GMF_AI_AUDIO_INIT_AFE=y
  CONFIG_GMF_AI_AUDIO_WAKEUP_ENABLE=y
  CONFIG_GMF_AI_AUDIO_AFE_VAD_ENABLE=y
  ```

  ```mermaid
  stateDiagram-v2
      [*] --> IDLE

      IDLE --> WAKEUP: Wake Word / (WAKEUP_START)

      WAKEUP --> SPEECHING: Voice Detected / (VAD_START)
      WAKEUP --> IDLE: Timer (wakeup_time) Timeout / (WAKEUP_END)

      SPEECHING --> WAIT_FOR_SLEEP: Noise or Silence Detected / (VAD_END)

      WAIT_FOR_SLEEP --> SPEECHING: Voice Detected / (VAD_START)
      WAIT_FOR_SLEEP --> IDLE: Timer (wakeup_end) Timeout / (WAKEUP_END)
  ```

### Command Word Detection

Users need to decide when to start command word detection. A typical use case is to enable detection after the state machine pushes a (WAKEUP_START) event and determine the next operation based on the detected command word index in the callback function

- Command word detection is independent of the wake word state machine
- Command word detection supports continuous detection until timeout

## Voice Activity Detection `esp_gmf_vad`

### Features

- Standalone voice activity detection, independent of AFE, low resource usage
- Supports WebRTC VAD and VADNet (model-based) backends
- Notifies VAD state changes via callback function

### Technical Specifications

- Supported Hardware: See [esp-sr](https://github.com/espressif/esp-sr)
- Input Format
  - Sampling Rate: 8 kHz, 16 kHz, and 32 kHz for the WebRTC backend; the VADNet backend uses the sampling rate required by the model (16 kHz by default)
  - Bit Width: 16-bit PCM
- Channels: Single-channel input
- Frame Length: 10, 20, or 30 ms for the WebRTC backend (30 ms by default); the VADNet backend uses the frame size required by the model
- Model Partition: Required only by the VADNet backend
- Output Format: 16-bit single-channel PCM; the input audio is passed through unchanged, and VAD state changes are reported via the result callback

## Noise Suppression `esp_gmf_ns`

### Features

- Standalone noise suppression, reduces background noise to improve voice quality
- Supports WebRTC NS and NSNet2 (model-based) backends

### Technical Specifications

- Supported Hardware: See [esp-sr](https://github.com/espressif/esp-sr)
- Input Format
  - Sampling Rate: 16 kHz
  - Bit Width: 16-bit PCM
- Channels: Single-channel input and output
- Frame Length: 10, 20, or 30 ms for the WebRTC NS backend (10 ms by default); the NSNet2 backend uses the frame size required by the model
- Model Partition: Required only by the NSNet2 backend (default model name `nsnet2`)
- Output Format: 16-bit single-channel PCM (denoised audio)

## Direction of Arrival `esp_gmf_doa`

### Features

- Estimates the sound source direction using two microphone channels
- Pure algorithm implementation, no model partition required
- Notifies DOA estimation results via callback function

### Technical Specifications

- Supported Hardware: See [esp-sr](https://github.com/espressif/esp-sr)
- Input Format
  - Sampling Rate: 16 kHz
  - Bit Width: 16-bit PCM
- Channel Configuration: String identifiers (e.g., `MM`); must contain exactly two `M` microphone channels
  - `M`: Microphone Channel
  - `R`: Reference Signal Channel
  - `N`: Invalid Signal
- Frame Length: 64 ms by default (1024 samples at 16 kHz), configurable from 4 to 1000 ms; larger values increase latency and memory usage (~4 bytes per sample, per microphone channel)
- Model Partition: Not required
- Output: No audio data output; the estimated DOA angle is reported via the result callback

## Usage

For example code, refer to the [examples](./examples) folder for the Wake Word Detection and Audio Echo Cancellation demos.

You can also create and compile a project using the following commands, taking the `aec_rec` project as an example. Before starting, make sure you have a working [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/get-started/index.html) environment.

### 1. Create the Example Project

Create the `aec_rec` example project based on the `gmf_ai_audio` component (using version v0.7.0 as an example; update the version as needed):

```shell
idf.py create-project-from-example "espressif/gmf_ai_audio=0.7.0:aec_rec"
```

### 2. Build and Flash the Project Using an ESP32-S3 Board

```shell
cd aec_rec
idf.py set-target esp32s3
idf.py -p YOUR_PORT flash monitor
```
