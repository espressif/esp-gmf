/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

/**
 * @file esp_player_advance.h
 * @brief  ESP Player advanced API (custom decoders, external frame submit, per-handle tuning, ID3 metadata)
 *
 * @note  Optional APIs for replacing built-in decoder elements, pushing container-less
 *        encoded frames (fill/block URLs), runtime decoder configuration,
 *        per-handle GMF task / buffer tuning (multi-player), and ID3 tags.
 *        Most applications only need esp_player.h.
 */

#include "esp_gmf_pool.h"
#include "esp_gmf_task.h"

#include "esp_extractor_id3_parser.h"
#include "esp_player.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/** @brief Minimum explicit `esp_player_buffer_config_t::audio_render_frame_ms` value (ms) */
#define ESP_PLAYER_AUDIO_RENDER_FRAME_MS_MIN  (5U)

/** @brief Maximum explicit `esp_player_buffer_config_t::audio_render_frame_ms` value (ms) */
#define ESP_PLAYER_AUDIO_RENDER_FRAME_MS_MAX  (200U)

/**
 * @brief  Submitted frame type (video GOP or BT/audio packet classification)
 *
 * @note  Used with esp_player_submit_frame() only. Stored in esp_player_frame_t::frame_type.
 *        Reserved for future use; the player currently ignores this field.
 */
typedef enum {
    ESP_PLAYER_FRAME_TYPE_DEFAULT = 0,  /*!< Type not specified (default) */
    ESP_PLAYER_FRAME_TYPE_I_FRAME = 1,  /*!< Intra / key frame */
    ESP_PLAYER_FRAME_TYPE_P_FRAME = 2,  /*!< Predicted frame */
    ESP_PLAYER_FRAME_TYPE_B_FRAME = 3,  /*!< Bi-directional predicted frame */
    ESP_PLAYER_FRAME_TYPE_AUDI    = 4,  /*!< Compressed audio frame (e.g. BT codec payload) */
} esp_player_frame_type_t;

/**
 * @brief  Seek accuracy mode for one player instance
 */
typedef enum {
    ESP_PLAYER_SEEK_MODE_ACCURATE = 0,  /*!< Default: wait for every expected track at the target */
    ESP_PLAYER_SEEK_MODE_FAST     = 1,  /*!< MP4 video: audio from target; H.264 may wait next I-frame */
} esp_player_seek_mode_t;

/**
 * @brief  Frame payload for esp_player_submit_frame()
 */
typedef struct {
    esp_player_track_type_t  track_type;  /*!< Target track; NONE only for audio-only / video-only */
    void                    *data;        /*!< Frame data pointer */
    uint32_t                 data_len;    /*!< Frame data length in bytes */
    uint64_t                 pts;         /*!< Presentation timestamp in milliseconds */
    esp_player_frame_type_t  frame_type;  /*!< Frame type; reserved, ignored by the player today */
    bool                     is_bad;      /*!< Bad frame flag; maps to packet-loss concealment when true */
    bool                     eos;         /*!< End-of-stream flag; set true on the last frame of that stream */
} esp_player_frame_t;

/**
 * @brief  Per-handle GMF task configuration (optional; unset = built-in defaults)
 */
typedef struct {
    esp_gmf_task_config_t  extractor;
    esp_gmf_task_config_t  audio_decoder;
    esp_gmf_task_config_t  audio_render;
    esp_gmf_task_config_t  video_decoder;
    esp_gmf_task_config_t  video_render;
} esp_player_task_config_t;

/**
 * @brief  Per-handle buffer tuning (optional; unset = built-in defaults)
 *
 * @note  Buffer config mainly contain 2 part
 *
 *        Common:
 *
 *         Applies to all sources (`file://`, `http://`, `https://`, `hls://`, `fill://`, `block://`):
 *
 *        - `extractor_pool_size` — demux output pool (bytes). Non-zero: same size for audio and
 *          video; 0: built-in per-track default (audio and video may differ). Caps compressed
 *          frame data held before the fixed-depth extractor-to-decoder queue.
 *        - `audio_render_frame_ms` — audio render chunk duration in `[5, 200]` ms; `0` selects
 *          the built-in default (`20` ms). Controls how many milliseconds of decoded PCM are
 *          accumulated before each write to `esp_audio_render` (and how often the audio render
 *          PTS updates). Shorter values lower first-audio latency and jitter sensitivity for
 *          real-time streams; longer values reduce render task wakeups for local playback.
 *
 *        Network:
 *
 *        Applies to `http://`, `https://`, and `hls://` only; ignored for `file://`:
 *
 *        - `http_read_buf_size` — HTTP/HLS read-ahead ring buffer (bytes); 0 = built-in default
 *        - `prebuffer_resume_ms`, `rebuffer_enter_ms`, `rebuffer_resume_ms`, `rebuffer_grace_ms`,
 *           buffering gate thresholds (ms); 0 = built-in default per field
 *
 *        Gate is on for network URLs when `ESP_PLAYER_DEFAULT_NETWORK_BUFFERING` is non-zero
 *        and `disable_network_buffering` is false. Set the flag in IDLE, STOPPED, FINISHED, or ERROR
 *        before the next run to skip the gate for that playback (for example a live stream)
 *        while leaving HTTP read-ahead and demux pool sizes unchanged. Duration is the
 *        master-clock PTS span (newest queued − newest consumed; AUDIO by default). A full
 *        demux pool or end-of-stream releases the gate; a seek re-arms it. While PLAYING the
 *        extractor will not keep filling video if the audio queue is empty.
 *
 *        Data path:
 *            network URL
 *              -> HTTP read buffer (`http_read_buf_size`)
 *              -> extractor (`extractor_pool_size`)
 *              -> extractor-to-decoder queue
 *                   | Gate      | Condition                                       | Action                  |
 *                   |-----------|-------------------------------------------------|-------------------------|
 *                   | PRE       | effective >= `prebuffer_resume_ms`              | leave startup buffering |
 *                   | RE enter  | effective <= `rebuffer_enter_ms` for `grace_ms` | enter re-buffering      |
 *                   | RE resume | effective >= `rebuffer_resume_ms`               | resume playback         |
 *              -> decoder
 *              -> render
 */
typedef struct {
    /* Common — all URL schemes */
    uint32_t  extractor_pool_size;    /*!< Demux pool (bytes); non-zero: shared A/V; 0 = built-in default */
    uint32_t  audio_render_frame_ms;  /*!< Audio render chunk duration in [5, 200] ms; 0 = built-in default (20 ms) */

    /* Network — http/https/hls only (ignored for file://) */
    uint32_t  http_read_buf_size;  /*!< HTTP/HLS read-ahead (bytes); 0 = built-in default */

    /* Network — buffering gate */
    uint32_t  prebuffer_resume_ms;        /*!< Startup: resume when effective >= threshold (ms); 0 = built-in default */
    uint32_t  rebuffer_enter_ms;          /*!< Runtime: enter when effective <= threshold (ms); 0 = built-in default */
    uint32_t  rebuffer_resume_ms;         /*!< Runtime: resume when effective >= threshold (ms); 0 = built-in default */
    uint32_t  rebuffer_grace_ms;          /*!< Runtime: low-buffer duration before enter (ms); 0 = built-in default */
    bool      disable_network_buffering;  /*!< True: skip the network buffering gate for the next run; false: built-in default */
} esp_player_buffer_config_t;

/**
 * @brief  Custom audio decoder factory
 *
 * @note  Called when the player builds the audio decoder. Return ESP_PLAYER_ERR_OK
 *        with a GMF decoder element to replace the built-in decoder; return
 *        ESP_PLAYER_ERR_NOT_SUPPORT to use the built-in decoder; any other code
 *        aborts playback. The element must use object tag "aud_dec".
 *
 * @param[in]   user_ctx     From esp_player_custom_elements_t::user_ctx
 * @param[in]   codec_cc     Track FourCC (e.g. ESP_FOURCC_MP3)
 * @param[in]   info         Stream info (read-only)
 * @param[out]  out_element  Output GMF element on ESP_PLAYER_ERR_OK
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Custom decoder accepted
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Fall back to built-in decoder
 *       - Other                       Abort playback
 */
typedef esp_player_err_t (*esp_player_audio_decoder_factory_t)(void *user_ctx, uint32_t codec_cc,
                                                               const esp_player_audio_stream_info_t *info,
                                                               esp_gmf_element_handle_t *out_element);

/**
 * @brief  Custom video decoder factory
 *
 * @note  Same semantics as esp_player_audio_decoder_factory_t. The element must
 *        use object tag "vid_dec".
 *
 * @param[in]   user_ctx     From esp_player_custom_elements_t::user_ctx
 * @param[in]   codec_cc     Track FourCC (e.g. ESP_FOURCC_H264)
 * @param[in]   info         Stream info (read-only)
 * @param[out]  out_element  Output GMF element on ESP_PLAYER_ERR_OK
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Custom decoder accepted
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Fall back to built-in decoder
 *       - Other                       Abort playback
 */
typedef esp_player_err_t (*esp_player_video_decoder_factory_t)(void *user_ctx,
                                                               uint32_t codec_cc,
                                                               const esp_player_video_stream_info_t *info,
                                                               esp_gmf_element_handle_t *out_element);

/**
 * @brief  Custom audio/video decoder hooks
 *
 * @note  Used to support customized audio/video decoders. If a factory returns
 *        ESP_PLAYER_ERR_OK, it replaces the built-in decoder for that track.
 *        If the factory is NULL or returns ESP_PLAYER_ERR_NOT_SUPPORT, the
 *        built-in decoder is used. Configure with esp_player_set_custom_elements();
 *        if not changed, the previous setting is reused on the next play.
 */
typedef struct {
    esp_player_audio_decoder_factory_t  adec_factory;  /*!< NULL to use built-in audio decoder */
    esp_player_video_decoder_factory_t  vdec_factory;  /*!< NULL to use built-in video decoder */
    void                               *user_ctx;      /*!< Passed to both factories */
} esp_player_custom_elements_t;

/**
 * @brief  Set custom audio/video decoder hooks
 *
 * @note  Copies `custom` into the player. Pass NULL to clear. The caller may free
 *        `custom` after return. Keep `user_ctx` valid while factories may run.
 *
 * @param[in]  handle  Player handle
 * @param[in]  custom  Hook snapshot, or NULL to use built-in decoders only
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Setting successful
 *       - ESP_PLAYER_ERR_INVALID_ARG  Invalid handle
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Not allowed in current state
 *       - ESP_PLAYER_ERR_NO_MEM       Out of memory
 */
esp_player_err_t esp_player_set_custom_elements(esp_player_handle_t handle,
                                                const esp_player_custom_elements_t *custom);

/**
 * @brief  Set built-in audio decoder configuration
 *
 * @note  The built-in decoder uses default settings unless configured here.
 *        Call this API to control decode behavior precisely (e.g. AAC no-ADTS,
 *        sample rate). The setting is copied into the player; if not changed,
 *        the next play reuses it.
 *        Ignored when a custom audio decoder factory handles the codec.
 *        For fill/block URLs, simple params may also be set via URL query string.
 *
 * @param[in]  handle  Player handle
 * @param[in]  type    Codec FourCC (ESP_FOURCC_* in esp_fourcc.h)
 * @param[in]  cfg     Decoder configuration; may be freed after return
 * @param[in]  cfg_sz  Configuration size in bytes
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Setting successful
 *       - ESP_PLAYER_ERR_INVALID_ARG  Invalid parameters
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Not allowed in current state or unknown codec
 *       - ESP_PLAYER_ERR_FAIL         Reconfig failed while decoder is active
 *       - ESP_PLAYER_ERR_TIMEOUT      Failed to take internal lock
 */
esp_player_err_t esp_player_set_dec_cfg(esp_player_handle_t handle, esp_player_format_t type, void *cfg, uint32_t cfg_sz);

/**
 * @brief  Set one track's metadata for fill/block playback
 *
 * @note  Call once per enabled track before run. Typical sequence:
 *
 *            set_av_mask(...) → set_url("fill:///" or "block:///")
 *            → set_track_info(AUDIO and/or VIDEO)
 *            → [AV] set_sync_mode(...) → run() → submit_frame(...)
 *
 *        - AUDIO: copies `audio_info` and selects the built-in decoder type
 *          (default sub-cfg). sample_rate / channels / bits_per_sample stay on the
 *          track and are applied when the decoder pipeline is created.
 *          Codec-private options (e.g. AAC no_adts) use esp_player_set_dec_cfg()
 *          or fill/block URL query parameters.
 *        - VIDEO: copies `video_info`. `format` is required. `width`/`height` are
 *          metadata (render display / fps); the decoder→render frame pool is sized
 *          from the decoder header (SPS etc.), so they may be 0 if unknown.
 *
 * @param[in]  handle  Player handle
 * @param[in]  info    Track info; `track_type` selects the union member;
 *                     the selected `*.format` must not be ESP_PLAYER_FORMAT_NONE
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Setting successful
 *       - ESP_PLAYER_ERR_INVALID_ARG  Invalid handle, info, track_type, or format
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Not allowed in current state, track not in av_mask,
 *                                     or audio format has no built-in dec cfg mapping
 *       - ESP_PLAYER_ERR_NO_MEM       Allocation failed
 *       - ESP_PLAYER_ERR_TIMEOUT      Failed to take internal lock
 *       - ESP_PLAYER_ERR_FAIL         Decoder reconfig failed while active
 */
esp_player_err_t esp_player_set_track_info(esp_player_handle_t handle,
                                           const esp_player_track_info_t *info);

/**
 * @brief  Submit one encoded frame (fill/block virtual URL mode)
 *
 * @note  Advanced API for container-less input (Bluetooth raw frames, mic PCM, etc.).
 *        Most applications use file/HTTP URLs and do not need this function.
 *
 *        Workflow (audio-only or video-only):
 *            set_av_mask → set_url("fill:///…" or "block:///…")
 *            → set_track_info(...) / URL codec params / set_dec_cfg as needed
 *            → run() → submit_frame() loop → eos on last frame
 *            → wait ESP_PLAYER_EVENT_FINISHED
 *
 *        Workflow (FILL/BLOCK + ESP_PLAYER_MASK_AV):
 *            set_av_mask(AV) → set_url("fill:///" or "block:///")
 *            → set_track_info(AUDIO) → set_track_info(VIDEO)
 *            → set_sync_mode(...) → run()
 *            → submit_frame(AUDIO) and submit_frame(VIDEO), optionally in parallel
 *            → eos once on each stream → wait ESP_PLAYER_EVENT_FINISHED
 *
 *        Do not use esp_player_run_to_end() on this path; it blocks before any frame
 *        is submitted.
 *
 *        Waiting semantics per call:
 *            FILL  — timeout_ms limits internal queue enqueue wait only. Decode and
 *                    render continue asynchronously after ESP_PLAYER_ERR_OK. Frame data
 *                    is deep-copied; the caller may reuse frame->data immediately.
 *            BLOCK — blocks until the decoder finishes that stream's frame; keep
 *                    frame->data valid until the call returns. timeout_ms is ignored.
 *                    After the EOS frame returns, still wait for
 *                    ESP_PLAYER_EVENT_FINISHED so the render pipeline can drain.
 *
 *        Callable only in PREPARING or PLAYING. Once EOS is accepted, that track
 *        stays closed until the next run; the other track can still receive frames.
 *        FILL and BLOCK support audio-only, video-only, and MASK_AV.
 *
 * @par Thread safety
 *        In FILL and BLOCK modes, callers must make at most one call at a time
 *        per player handle and track.
 *        Wait for each esp_player_submit_frame() call to return before submitting the next frame
 *        on that track, including EOS. Successive calls may come from different tasks.
 *        Audio and video may be submitted concurrently.
 *
 * @param[in]  handle      Player handle
 * @param[in]  frame       Frame payload; non-EOS data_len must be > 0.
 *                         frame->data must not be NULL unless frame->eos is true and frame->data_len is 0
 * @param[in]  timeout_ms  FILL: max wait to enqueue (ms). BLOCK: ignored
 *
 * @return
 *       - ESP_PLAYER_ERR_OK             Frame accepted (FILL: enqueued; BLOCK: decoded)
 *       - ESP_PLAYER_ERR_INVALID_ARG    Invalid parameters, track_type routing, or wrong av_mask
 *       - ESP_PLAYER_ERR_NOT_SUPPORT    Not a fill/block URL
 *       - ESP_PLAYER_ERR_INVALID_STATE  Not PREPARING or PLAYING, frame queue uninitialized/aborted,
 *                                       or the track has already accepted EOS
 *       - ESP_PLAYER_ERR_TIMEOUT        FILL: queue full and enqueue timed out
 *       - ESP_PLAYER_ERR_FAIL           Queue error or frame exceeds FILL queue capacity
 */
esp_player_err_t esp_player_submit_frame(esp_player_handle_t handle, esp_player_frame_t *frame, uint32_t timeout_ms);

/**
 * @brief  Override GMF task parameters for one player instance
 *
 * @note  Advanced / multi-player tuning. Allowed in IDLE, STOPPED, FINISHED, or ERROR.
 *        Pass NULL to restore built-in defaults. Takes effect when pipeline tasks
 *        are created on the `esp_player_run()` (after `esp_player_set_url()` /
 *        `esp_player_set_data_src()` as usual).
 *
 * @param[in]  handle  Player handle
 * @param[in]  config  Task configuration, or NULL to clear override
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Success
 *       - ESP_PLAYER_ERR_INVALID_ARG  Invalid handle
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Not allowed in current player state
 *       - ESP_PLAYER_ERR_NO_MEM       Allocation failed
 */
esp_player_err_t esp_player_set_task_config(esp_player_handle_t handle, const esp_player_task_config_t *config);

/**
 * @brief  Override buffer / queue parameters for one player instance
 *
 * @note  Advanced / multi-player tuning. Allowed in IDLE, STOPPED, FINISHED, or ERROR.
 *        Pass NULL to restore built-in defaults. See esp_player_buffer_config_t for the
 *        Common and Network field groups and the buffering gate data path.
 *        `extractor_pool_size` applies when pipelines are (re)created;
 *        `audio_render_frame_ms` applies on the next `esp_player_run()`;
 *        `http_read_buf_size` applies when network IO is opened.
 *
 * @param[in]  handle  Player handle
 * @param[in]  config  Buffer configuration, or NULL to clear override
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Success
 *       - ESP_PLAYER_ERR_INVALID_ARG  Invalid handle or out-of-range field (e.g. audio_render_frame_ms)
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Not allowed in current player state
 *       - ESP_PLAYER_ERR_NO_MEM       Allocation failed
 */
esp_player_err_t esp_player_set_buffer_config(esp_player_handle_t handle, const esp_player_buffer_config_t *config);

/**
 * @brief  Set the decoder seek-done wait budget for one player instance
 *
 * @note  Allowed in IDLE, STOPPED, FINISHED, or ERROR. The setting is stored on
 *        the handle and kept across run cycles and source changes.
 *        `timeout_ms == 0` restores the built-in default of 5000 ms.
 *        A non-zero value must be in `[1000, 120000]` ms.
 *        The budget applies only to the decoder seek-done wait after pause,
 *        extractor locate, and pipeline rebuild. Those preceding steps are not
 *        counted. On a pure wait timeout the player emits one asynchronous
 *        ESP_PLAYER_EVENT_ERROR with payload ESP_PLAYER_ERROR_SOURCE_SEEK_TIMEOUT,
 *        does not emit SEEK_DONE, does not enter ERROR, and continues from the
 *        currently available position (PLAYING) or stays PAUSED. Applications
 *        must not treat that event as a requirement to rebuild or end playback.
 *        esp_player_stop() cancels the wait without SEEK_DONE or ERROR.
 *        This call takes the player API lock, is not ISR-safe, and may block
 *        until the lock is acquired.
 *
 * @param[in]  handle      Player handle
 * @param[in]  timeout_ms  Wait budget in milliseconds; 0 restores 5000 ms
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Success
 *       - ESP_PLAYER_ERR_INVALID_ARG  Invalid handle, or timeout_ms is not 0 and outside [1000, 120000]
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Not allowed in current player state
 */
esp_player_err_t esp_player_set_seek_timeout(esp_player_handle_t handle, uint32_t timeout_ms);

/**
 * @brief  Set the seek accuracy mode for one player instance
 *
 * @note  Allowed in IDLE, STOPPED, FINISHED, or ERROR. Stored on the handle across
 *        run cycles and source changes. Default is ESP_PLAYER_SEEK_MODE_ACCURATE.
 *        FAST is applied only for a real MP4 source with a selected video track.
 *        Other formats, audio-only sources, and unsupported extractor control keep
 *        the ACCURATE wait. Both modes share one decoder wait budget per seek.
 *        Takes the player API lock; not ISR-safe.
 *
 * @param[in]  handle  Player handle
 * @param[in]  mode    Seek accuracy mode
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Success
 *       - ESP_PLAYER_ERR_INVALID_ARG  If handle is NULL, or mode is not a defined enumerator
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  If the current player state does not allow this call
 */
esp_player_err_t esp_player_set_seek_mode(esp_player_handle_t handle, esp_player_seek_mode_t mode);

/**
 * @brief  Enable or disable ID3 tag parsing for MP3 sources
 *
 * @note  Disabled by default (saves memory). Only affects bare `.mp3` sources and
 *        must be called in IDLE / STOPPED / FINISHED / ERROR. When enabled, the player opens
 *        an ID3 parser on the next run; parsed tags stay in that parser handle until
 *        the source changes, ID3 parsing is disabled, or the player is deinited.
 *        Toggling this setting clears any previously parsed tags for the current source.
 *
 * @param[in]  handle  Player handle
 * @param[in]  enable  true to parse ID3 tags, false to skip parsing
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           Success
 *       - ESP_PLAYER_ERR_INVALID_ARG  Invalid handle
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Not allowed in current player state
 */
esp_player_err_t esp_player_enable_id3_parse(esp_player_handle_t handle, bool enable);

/**
 * @brief  Get ID3 tag metadata from the current MP3 source
 *
 * @note  Requires `esp_player_enable_id3_parse(handle, true)` first. Metadata is
 *        available once stream probe completes and stays valid until the source
 *        changes, ID3 parsing is disabled, or the player is deinited. Returned
 *        pointers refer to memory owned by the internal ID3 parser; do not free them.
 *
 * @param[in]   handle  Player handle
 * @param[out]  info    Parsed ID3 information (`esp_extractor_id3_info_t`)
 *
 * @return
 *       - ESP_PLAYER_ERR_OK           ID3 metadata available
 *       - ESP_PLAYER_ERR_INVALID_ARG  Invalid handle or NULL info
 *       - ESP_PLAYER_ERR_NOT_SUPPORT  Not MP3, ID3 parsing disabled, or probe not done yet
 *       - ESP_PLAYER_ERR_FAIL         MP3 source has no ID3 tag
 */
esp_player_err_t esp_player_get_id3_info(esp_player_handle_t handle, const esp_extractor_id3_info_t **info);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
