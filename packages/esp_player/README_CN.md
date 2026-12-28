# ESP Player

- [![Component Registry](https://components.espressif.com/components/espressif/esp_player/badge.svg)](https://components.espressif.com/components/espressif/esp_player)

- [English Version](./README.md)

## 概述

`esp_player` 是乐鑫提供的嵌入式多媒体播放组件，在单实例内完成**解封装 → 解码 → 渲染**的完整链路，支持本地文件、HTTP(S) 流、HLS 以及无容器的外部帧喂入等场景，面向资源受限的 IoT 与多媒体应用。

## 特性

- **多种输入源**：本地文件（`file:///`）、HTTP/HTTPS 流、HLS（`.m3u8` 自动识别）、外部帧模式（`fill:///`、`block:///`）
- **常见封装容器**：WAV、MP4、M4A、TS、OGG、AVI、FLV、CAF；裸 ES 流文件（`.mp3`/`.aac`/`.flac`/`.amr`，无容器头）
- **音频解码格式**：AAC、MP3、Vorbis、Opus、FLAC、AMR-NB/WB、G.711 A-law/μ-law、ALAC、ADPCM、SBC、LC3
- **视频解码格式**：H.264、MJPEG
- **音视频同步**：可配置系统时钟、以音频为主钟、以视频为主钟、无同步（freerun）四种模式
- **播放控制**：播放、暂停、继续、停止、Seek（毫秒，默认 ACCURATE，可选 FAST，并可按实例设置解码等待预算）、倍速
- **音视频轨选择**：可分别开关音频/视频，支持多轨容器的轨道枚举与选择
- **网络缓冲**：基于队列水位的启动预缓冲与运行期重缓冲
- **事件通知**：支持同步回调与异步事件队列两种模式，覆盖播放状态、缓冲、错误、轨道信息等事件
- **自定义解码器**：通过工厂回调注册自定义 GMF 音视频解码元素，与内置解码器共存
- **按实例调参**（高级）：多 player 时可对每路 handle 单独覆盖 GMF task 与 buffer（API 见 `esp_player_advance.h`）

## 架构

`esp_player` 作为应用与 GMF 管线之间的协调层，负责状态机、命令分发与音视频同步，底层数据由 GMF Pipeline / Task / DataBus 驱动。

```mermaid
flowchart TB
  app["应用层"]
  api["esp_player_* API"]
  event["事件回调 / event_queue"]
  core["ESP Player Core\n(命令任务、状态机、A/V 同步)"]
  extractor["Extractor\n(解封装)"]
  audio["Audio Path\n(Decoder → Render)"]
  video["Video Path\n(Decoder → Render)"]
  gmf["GMF Pipeline / Task / DataBus"]

  app --> api --> core
  core --> event --> app
  core --> extractor
  extractor --> audio
  extractor --> video
  audio --> gmf
  video --> gmf
```

## API 概览

### 头文件分类

| 头文件 | 用途 |
|--------|------|
| `esp_player.h` | 模块 init/deinit + 核心播放控制 |
| `esp_player_types.h` | 类型定义（事件、错误码、轨道信息、帧结构等） |
| `esp_player_advance.h` | 高级能力：自定义解码器、解码器子配置（`esp_player_set_dec_cfg`）、FILL/BLOCK 轨配置（`esp_player_set_track_info`）、无容器喂帧、**按实例覆盖 GMF task / buffer**（`esp_player_set_task_config` / `esp_player_set_buffer_config`）、Seek 等待预算（`esp_player_set_seek_timeout`）与 Seek 模式（`esp_player_set_seek_mode`） |

### 生命周期 API

| API | 说明 |
|-----|------|
| `esp_player_init(config, handle)` | 初始化播放器，分配内部资源 |
| `esp_player_deinit(handle)` | 释放所有资源，handle 失效 |
| `esp_player_set_data_src(handle, src)` | 一次设置 AV mask、URL、同步模式（便捷接口） |
| `esp_player_set_av_mask(handle, mask)` | 单独配置音视频侧开关 |
| `esp_player_set_url(handle, url)` | 单独配置播放 URL，换源时调用 |
| `esp_player_set_sync_mode(handle, mode)` | 设置 A/V 同步模式（仅 `ESP_PLAYER_MASK_AV` 时有效） |

### 播放控制 API

| API | 说明 |
|-----|------|
| `esp_player_run(handle)` | 开始播放（非阻塞） |
| `esp_player_run_to_end(handle)` | 阻塞播放直到结束或出错 |
| `esp_player_pause(handle)` | 暂停 |
| `esp_player_resume(handle)` | 从暂停恢复 |
| `esp_player_stop(handle)` | 停止 |
| `esp_player_seek(handle, time_ms)` | 跳转到指定时间（毫秒） |
| `esp_player_set_seek_timeout(handle, timeout_ms)` | 设置解码器 Seek 完成等待预算；`0` 恢复 5000 ms；合法范围为 `[1000, 120000]` ms |
| `esp_player_set_seek_mode(handle, mode)` | 设置 `ESP_PLAYER_SEEK_MODE_ACCURATE`（默认）或 `ESP_PLAYER_SEEK_MODE_FAST` |
| `esp_player_set_speed(handle, speed)` | 设置倍速 |
| `esp_player_set_loop(handle, loop_count)` | 设置重复播放次数（`0` = 不循环，`N > 0` = 额外重复 N 次，`ESP_PLAYER_LOOP_INFINITE` = 无限循环） |

### 状态与信息 API

| API | 说明 |
|-----|------|
| `esp_player_get_state(handle, state)` | 获取当前播放主状态（权威快照，见 `esp_player_state_t`） |
| `esp_player_get_duration(handle, duration)` | 获取媒体总时长（毫秒） |
| `esp_player_get_play_time(handle, current_time)` | 获取当前播放进度（毫秒） |
| `esp_player_get_track_num(handle, type, track_num)` | 获取指定类型的轨道数 |
| `esp_player_get_track_info(handle, type, track_idx, track_info)` | 获取轨道信息（codec、采样率、分辨率等） |
| `esp_player_enable_track(handle, type, track_idx, enable)` | 选择或禁用指定轨道 |

### 事件

`esp_player_set_event_cb()` 注册同步回调，或用 `esp_player_set_event_queue()` 接收异步事件（元素大小为 `sizeof(esp_player_event_msg_t)`）。

| 事件 | 含义 |
|------|------|
| `ESP_PLAYER_EVENT_PLAYED` | 开始播放 |
| `ESP_PLAYER_EVENT_PAUSED` | 已暂停 |
| `ESP_PLAYER_EVENT_STOPPED` | 已停止 |
| `ESP_PLAYER_EVENT_SEEK_DONE` | Seek 完成；不保证首帧画面已经显示 |
| `ESP_PLAYER_EVENT_FINISHED` | 播放结束 |
| `ESP_PLAYER_EVENT_BUFFERING` | 正在缓冲 |
| `ESP_PLAYER_EVENT_BUFFERED` | 缓冲完成，恢复播放 |
| `ESP_PLAYER_EVENT_ERROR` | 播放出错，`data` 字段携带 `esp_player_error_source_t`。`ESP_PLAYER_ERROR_SOURCE_SEEK_TIMEOUT` 为非终止事件，不必重建 player |
| `ESP_PLAYER_EVENT_TRACK_INFO_PARSED` | 轨道信息解析完成 |
| `ESP_PLAYER_EVENT_AUDIO_INFO_PARSED` | 音频信息解析完成 |
| `ESP_PLAYER_EVENT_VIDEO_INFO_PARSED` | 视频信息解析完成 |

## URL 格式

### 标准 URI（`esp_gmf_uri_parse`，RFC 3986 风格）

| scheme | 示例 | 说明 |
|--------|------|------|
| `file` | `file:///sdcard/music/test.mp3` | 本地文件（三斜杠标准形式） |
| `file` | `/sdcard/music/test.mp3` | 裸 VFS 路径，内部规范为 `file:///` |
| `file` | `file://sdcard/music/test.mp3` | 兼容双斜杠形式（`sdcard` 为路径的一部分） |
| `file` | `file:///sdcard/test.pcm?sr=48000&ch=2&bits=16` | 无头裸 PCM，须带 `?query` |
| `http` / `https` | `https://example.com/audio/test.mp4` | HTTP(S) 流 |
| `http` | `http://192.168.1.10:8080/stream.aac` | 指定端口的 HTTP |
| `https` | `https://user:pass@example.com/audio/test.mp4` | 可选 `user:pass@` 基本认证 |
| `https`（HLS） | `https://example.com/live/playlist.m3u8` | 路径含 `.m3u8` 自动识别为 HLS |
| `http` | `http://example.com/audio/test.pcm?sr=48000&ch=2&bits=16` | 网络裸 PCM，须带 `?query` |

scheme 语法、authority 规则及 `?query` 参数：见 `esp_player_set_url()`。

### 外部帧模式（无容器）

适用于蓝牙 A2DP 裸帧、麦克风 PCM、自定义编码帧等场景。
URL 格式为 `fill:///name.codec[?params]` 或 `block:///name.codec[?params]`。裸 `fill:///` /
`block:///` 须在 run 前调用 `esp_player_set_track_info()`。

典型流程：

```text
set_av_mask → set_url("fill:///" 或 "block:///") → set_track_info(AUDIO 和/或 VIDEO)
→ run → submit_frame → 每路各自 eos
```

- `fill`：每次深拷贝一帧；`block`：零拷贝（buffer 须在解码完成前有效）。
- `name` 无实际语义；由 `.codec` 扩展名或 `set_track_info` 选择解码器。
- `esp_player_run()` 之后通过 `esp_player_submit_frame()` 喂帧（见 `esp_player_advance.h`）。
- 非 EOS 帧的 `data_len` 须大于 0。某轨 EOS 被接受后，该轨保持关闭直至下一轮 run。
- 同一实例上，每条轨道最多允许一个尚未返回的 `esp_player_submit_frame()` 调用（含 EOS）。同一轨道的连续调用不要求固定线程。音频与视频可以并发提交。
- `ESP_PLAYER_MASK_AV` 时，每帧 `frame->track_type` 须为 AUDIO 或 VIDEO，且两路各自提交一次 eos。
- 解码器私有选项（如 AAC `no_adts`）可用 `esp_player_set_dec_cfg()` 或 URL query 设置。

| 场景 | 示例 |
|------|------|
| 裸 PCM | `fill:///test.pcm?sr=16000&ch=1&bits=16` |
| PCM（零拷贝） | `block:///test.pcm?sr=16000&ch=1&bits=16` |
| AAC（标准 ADTS） | `fill:///test.aac` |
| AAC（无 ADTS 头，如 BT A2DP） | `fill:///test.aac?no_adts=1` |
| HE-AAC 裸帧 | `fill:///test.aac?no_adts=1&aac_plus=1` |
| OPUS 裸帧 | `fill:///test.opus?sr=16000&ch=2&frame_dms=20` |
| 裸 / AV fill | `fill:///` + 每路 `esp_player_set_track_info()` |
| 裸 / AV block | `block:///` + 每路 `esp_player_set_track_info()` |

常用 query 参数：`sr`（采样率）、`ch`（声道数）、`bits`（位宽）、`no_adts`（AAC 无头）、`aac_plus`（HE-AAC）、`frame_dms`（OPUS/LC3 帧时长）、`plc`（SBC/LC3 丢包补偿）等；完整列表见 `esp_player_set_url()`。

## 快速开始

### 环境要求

- **ESP-IDF**：`>= 5.3`（见 `idf_component.yml`）

### 集成到工程

通过 ESP-IDF Component Manager：

```yaml
dependencies:
  espressif/esp_player:
    version: "^1.0"
```

### 配置

通过 `menuconfig` → **ESP Player**：

- **Enable Audio / Video Playback Path**：编译期音/视频通路
- **Input IO sources**：按需开启 `file://`、`http(s)://`、HLS（`.m3u8`）；未开启的 scheme 在 `esp_player_set_url()` 返回 `ESP_PLAYER_ERR_INVALID_ARG`。

多实例或各路资源配置不同时，可在 `esp_player_init()` 之后、`esp_player_run()` 之前对 handle 调用 `esp_player_set_task_config()` / `esp_player_set_buffer_config()`（见 `esp_player_advance.h`）覆盖默认的 task、buffer、音频渲染帧时长（`audio_render_frame_ms`，默认 20 ms）及网络缓冲参数。

### 初始化

按 `esp_player_set_av_mask()` 启用的通路配置 render handle（详见 `esp_player_config_t` 注释）：

| av_mask | 必填 handle |
|---------|-------------|
| `ESP_PLAYER_MASK_AUDIO` | `audio_render_hd` |
| `ESP_PLAYER_MASK_VIDEO` | `video_render_hd` |
| `ESP_PLAYER_MASK_AV` | 两者均必填 |

不使用的通路可传 NULL（如纯音频时 `video_render_hd = NULL`）。

```c
#include "esp_player.h"

esp_player_config_t config = ESP_PLAYER_CONFIG_DEFAULT();
config.audio_render_hd = audio_render_handle;   /* esp_audio_render_stream_handle_t，由 esp_audio_render_stream_get() 获取 */
config.video_render_hd = video_render_handle;   /* esp_video_render_handle_t，由 esp_video_render_create() 创建；纯音频可为 NULL */

esp_player_handle_t player = NULL;
esp_player_init(&config, &player);
```

### 播放音频文件

```c
static esp_player_err_t player_event_cb(esp_player_event_msg_t *msg, void *ctx)
{
    if (msg->event_type == ESP_PLAYER_EVENT_FINISHED) {
        /* 播放结束处理 */
    }
    if (msg->event_type == ESP_PLAYER_EVENT_ERROR) {
        /* 错误处理，msg->data 携带 esp_player_error_source_t */
    }
    return ESP_PLAYER_ERR_OK;
}

esp_player_set_event_cb(player, player_event_cb, NULL);

esp_player_data_src_t src = ESP_PLAYER_DATA_SRC("file:///sdcard/test.mp3", ESP_PLAYER_MASK_AUDIO);
esp_player_set_data_src(player, &src);
esp_player_run(player);
```

### Seek 模式与等待预算

- 在 IDLE、STOPPED、FINISHED 或 ERROR 下设置 `esp_player_set_seek_mode()` 与 `esp_player_set_seek_timeout()`。两项设置都保存在 handle 上，跨 run 与换源仍然有效。
- 默认模式为 ACCURATE，等待每一条应有轨道在目标位置出现解码输入。
- FAST 仅对真实 MP4 且已选中视频轨的源生效。AV Seek 此时等待音频到达目标输入；仅视频 Seek 仍等待视频输入。其他格式保持正常等待策略。
- 对 H.264，画面可能要等到下一 I 帧才恢复。`ESP_PLAYER_EVENT_SEEK_DONE` 不表示该画面已经显示。
- 同一次 Seek 的各轨共用一份解码器输入等待预算，不含暂停、定位和管线重启。默认 5000 ms；`0` 恢复 5000 ms；非 0 值须在 `[1000, 120000]` ms。
- 纯等待超时上报 `ESP_PLAYER_EVENT_ERROR`，payload 为 `ESP_PLAYER_ERROR_SOURCE_SEEK_TIMEOUT`，不发 `SEEK_DONE`，不拆轨，保持 PLAYING 或 PAUSED，不必重建 player。`esp_player_stop()` 取消进行中的等待，且不上报 `SEEK_DONE` 或 `ERROR`。

```c
esp_player_set_seek_mode(player, ESP_PLAYER_SEEK_MODE_ACCURATE);
esp_player_set_seek_timeout(player, 20000);  /* 0 restores 5000 ms */
esp_player_set_url(player, "file:///sdcard/test.mp4");
esp_player_run(player);
/* Seek from the application task after ESP_PLAYER_EVENT_PLAYED. */
```

### 播放音视频文件

```c
esp_player_data_src_t src = ESP_PLAYER_DATA_SRC("file:///sdcard/test.mp4", ESP_PLAYER_MASK_AV);
esp_player_set_data_src(player, &src);
esp_player_run(player);
```

### 换源

换源时只需调用 `esp_player_set_url()`（mask 不变则无需重新设置），player 内部会自动完成旧管线的拆除与新源的重建：

```c
esp_player_stop(player);
esp_player_set_url(player, "file:///sdcard/next.mp3");
esp_player_run(player);
```

### 销毁

```c
esp_player_deinit(player);
```

## 性能

### 测试环境

| 芯片 | CPU | SPI RAM | Flash |
|------|-----|---------|-------|
| ESP32-S3 | 240 MHz | 80 MHz | QIO |
| ESP32-S31 | 320 MHz | 200 MHz | QIO |
| ESP32-P4 | 400 MHz | 250 MHz | QIO |

### 音频性能

播放本地 SD 卡文件，MP3 和 AAC 对比。

| 芯片 | 格式 | Internal (KB) | PSRAM (KB) | Total (KB) | CPU (%) | 启播 (ms) | 复播 (ms) |
|------|------|---------------|------------|------------|---------|-----------|-----------|
| ESP32-S3 | MP3 | 8.8 | 91.8 | 100.6 | 5 | 32 | 27 |
| ESP32-S3 | AAC | 10.1 | 106.4 | 116.5 | 3 | 19 | 6 |
| ESP32-S31 | MP3 | 7.2 | 91.8 | 99.0 | 4 | 16 | 6 |
| ESP32-S31 | AAC | 8.6 | 106.4 | 115.0 | 5 | 16 | 6 |
| ESP32-P4 | MP3 | 7.2 | 91.8 | 99.0 | 3 | 15 | 3 |
| ESP32-P4 | AAC | 10.1 | 106.4 | 116.5 | 3 | 11 | 2 |

说明：
- **启播延时**：`esp_player_run()` 到第一帧音频输出的时间
- **复播延时**：`esp_player_stop()` + `esp_player_run()`（不换 URL）到第一帧音频输出的时间

### ESP Player 与 ESP-Audio 播放性能对比

`esp_audio` 是 ESP-ADF v2.x 版本的播放音频的播放器。下表使用 ESP32-S3，在相同格式和测试条件下对比 `esp_audio` 与 `esp_player` 的资源开销、启播和复播时间。表格中 `esp_player` 行括号内容表示相比 `esp_audio` 的降幅。

| 格式 | 组件 | Internal (KB) | PSRAM (KB) | Total (KB) | CPU (%) | 启播 (ms) | 复播 (ms) |
|------|------|---------------|------------|------------|---------|-----------|-----------|
| MP3 | esp_audio | 19.0 | 109.1 | 128.1 | 8 | 74 | 74 |
| MP3 | esp_player | 8.8（降低 53.7%） | 91.8（降低 15.9%） | 100.6（降低 21.5%） | 5（降低 37.5%） | 32（降低 56.8%） | 27（降低 63.5%） |
| AAC | esp_audio | 35.7 | 182.9 | 218.6 | 5 | 80 | 80 |
| AAC | esp_player | 10.1（降低 71.7%） | 106.4（降低 41.8%） | 116.5（降低 46.7%） | 3（降低 40.0%） | 19（降低 76.3%） | 6（降低 92.5%） |

### 视频性能

| 芯片 | 格式 | 最大性能 |
|------|------|----------|
| ESP32-S3 | H264 | 320x240@18fps |
| ESP32-S31 | H264 | 320x240@55fps |
| ESP32-S31 | H264 | 640x480@13fps |
| ESP32-P4 | H264 | 320x240@68fps |
| ESP32-P4 | H264 | 640x480@18fps |
| ESP32-S3 | MJPEG | 320x240@28fps |
| ESP32-S31 | MJPEG | 320x240@>120fps |
| ESP32-S31 | MJPEG | 640x480@66fps |
| ESP32-S31 | MJPEG | 1280x720@32fps |
| ESP32-P4 | MJPEG | 320x240@>120fps |
| ESP32-P4 | MJPEG | 640x480@91fps |
| ESP32-P4 | MJPEG | 1280x720@30fps |

说明：
- H264 在上述芯片上均使用软件解码。
- MJPEG 在 ESP32-S3 上使用软件解码，在 ESP32-S31 和 ESP32-P4 上使用硬件解码。
- 视频播放对内存和算力要求较高，建议使用带 PSRAM 的 ESP32-S31、ESP32-P4 等芯片。若需要较高分辨率的 MJPEG 视频，推荐使用支持硬件 MJPEG 解码的 ESP32-S31、ESP32-P4。

### 内存优化

在 menuconfig 中按实际格式和硬件裁剪功能：

| 区域 | Menuconfig / API | 建议（本地纯音频） |
|------|------------------|-------------------|
| Player | `Enable Audio Playback Path` / `Enable Video Playback Path` | 开音频、关视频 |
| Player | `Input IO sources`（`file://`、`http(s)://`、`HLS`） | 仅本地播放时只开 `file://` |
| Player | `esp_player_set_task_config()` / `esp_player_set_buffer_config()`（`esp_player_advance.h`） | 栈余量允许或多实例差异大时按实例调整 |
| Extractor | `Espressif Extractor Configuration`，各容器 extractor | 只开实际使用的格式 |
| Audio codec | `Audio Codec Configuration`，decoders | 只开所需 decoder，encoder 全关 |
| Codec device | `Audio Codec Device Configuration` | 只开板载 codec |

开启 PSRAM（`SPIRAM`、`FREERTOS_TASK_CREATE_ALLOW_EXT_MEM`）可将大栈和缓冲放到片外，降低 internal RAM 占用。

## 示例

示例代码请参阅 [示例](./examples) 文件夹，包含音频播放与音视频播放程序。
