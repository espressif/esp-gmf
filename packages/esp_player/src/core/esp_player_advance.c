/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <inttypes.h>
#include <stdlib.h>

#include "esp_player_advance.h"
#include "esp_fourcc.h"
#include "player_events.h"
#include "player_internal.h"
#include "player_submit_frame.h"

static inline bool player_can_submit_frame(const esp_player_stream_t *stream)
{
    esp_player_state_t st = __atomic_load_n(&stream->main_state, __ATOMIC_SEQ_CST);
    bool stopping = __atomic_load_n(&stream->is_stop, __ATOMIC_SEQ_CST);
    return !stopping && (st == ESP_PLAYER_STATE_PLAYING || st == ESP_PLAYER_STATE_PREPARING);
}

void player_free_custom_elements(esp_player_stream_t *stream)
{
    if (stream == NULL) {
        return;
    }
    free(stream->custom_elements);
    stream->custom_elements = NULL;
}

esp_player_err_t esp_player_set_custom_elements(esp_player_handle_t handle,
                                                const esp_player_custom_elements_t *custom)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set custom elements. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (custom == NULL) {
        player_free_custom_elements(stream);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_OK;
    }
    if (stream->custom_elements == NULL) {
        stream->custom_elements = (esp_player_custom_elements_t *)calloc(1, sizeof(esp_player_custom_elements_t));
        if (stream->custom_elements == NULL) {
            ESP_LOGE(ESP_PLAYER_TAG, "Failed to allocate custom elements");
            PLAYER_STREAM_UNLOCK(stream);
            return ESP_PLAYER_ERR_NO_MEM;
        }
    }
    *stream->custom_elements = *custom;
    PLAYER_STREAM_UNLOCK(stream);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_set_dec_cfg(esp_player_handle_t handle, esp_player_format_t type, void *cfg, uint32_t cfg_sz)
{
    if (handle == NULL || cfg == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, cfg: %p", handle, cfg);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set dec cfg. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    esp_player_err_t ret = player_set_dec_cfg_impl(stream, type, cfg, cfg_sz);
    PLAYER_STREAM_UNLOCK(stream);
    return ret;
}

esp_player_err_t esp_player_set_track_info(esp_player_handle_t handle,
                                           const esp_player_track_info_t *info)
{
    if (handle == NULL || info == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, info: %p", handle, info);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set track info. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (info->track_type == ESP_PLAYER_TRACK_TYPE_VIDEO) {
        esp_player_err_t ret = player_set_video_track_info(stream, &info->video_info);
        PLAYER_STREAM_UNLOCK(stream);
        return ret;
    }
    if (info->track_type == ESP_PLAYER_TRACK_TYPE_AUDIO) {
        esp_player_err_t ret = player_set_audio_track_info(stream, &info->audio_info);
        PLAYER_STREAM_UNLOCK(stream);
        return ret;
    }
    PLAYER_STREAM_UNLOCK(stream);
    ESP_LOGE(ESP_PLAYER_TAG, "Invalid track_type: %d", (int)info->track_type);
    return ESP_PLAYER_ERR_INVALID_ARG;
}

esp_player_err_t esp_player_submit_frame(esp_player_handle_t handle, esp_player_frame_t *frame, uint32_t timeout_ms)
{
    if (handle == NULL || frame == NULL || (frame->data == NULL && (!frame->eos || frame->data_len > 0))) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, frame: %p, frame->data: %p", handle, frame, frame == NULL ? NULL : frame->data);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    if (!player_can_submit_frame(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to submit frame. state: %d", stream->main_state);
        return ESP_PLAYER_ERR_INVALID_STATE;
    }
    if (!frame->eos && frame->data_len == 0) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, non-EOS frame has zero length");
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    __atomic_add_fetch(&stream->submit_inflight, 1, __ATOMIC_SEQ_CST);
    if (!player_can_submit_frame(stream)) {
        if (__atomic_sub_fetch(&stream->submit_inflight, 1, __ATOMIC_SEQ_CST) == 0) {
            player_set_events(stream, _CTRL_SUBMIT_IDLE);
        }
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to submit frame. state: %d", stream->main_state);
        return ESP_PLAYER_ERR_INVALID_STATE;
    }
    esp_player_err_t ret = ESP_PLAYER_ERR_NOT_SUPPORT;
    if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_FILL) {
        ret = player_submit_frame_fill(stream, frame, timeout_ms);
    } else if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_BLOCK) {
        ret = player_submit_frame_block(stream, frame);
    } else {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to submit frame: set correct url first");
    }
    if (__atomic_sub_fetch(&stream->submit_inflight, 1, __ATOMIC_SEQ_CST) == 0) {
        player_set_events(stream, _CTRL_SUBMIT_IDLE);
    }
    return ret;
}

esp_player_err_t esp_player_set_task_config(esp_player_handle_t handle, const esp_player_task_config_t *config)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set task config. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    esp_player_err_t ret = player_set_task_config_impl(stream, config);
    PLAYER_STREAM_UNLOCK(stream);
    return ret;
}

esp_player_err_t esp_player_set_buffer_config(esp_player_handle_t handle, const esp_player_buffer_config_t *config)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set buffer config. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    esp_player_err_t ret = player_set_buffer_config_impl(stream, config);
    PLAYER_STREAM_UNLOCK(stream);
    return ret;
}

esp_player_err_t esp_player_set_seek_timeout(esp_player_handle_t handle, uint32_t timeout_ms)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (timeout_ms != 0
        && (timeout_ms < PLAYER_SEEK_TIMEOUT_MS_MIN || timeout_ms > PLAYER_SEEK_TIMEOUT_MS_MAX)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid seek timeout: %" PRIu32 " (valid range: [%u, %u] or 0)",
                 timeout_ms, (unsigned)PLAYER_SEEK_TIMEOUT_MS_MIN, (unsigned)PLAYER_SEEK_TIMEOUT_MS_MAX);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set seek timeout. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    stream->seek.timeout_ms = (timeout_ms == 0) ? PLAYER_DEFAULT_SEEK_TIMEOUT_MS : timeout_ms;
    PLAYER_STREAM_UNLOCK(stream);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_set_seek_mode(esp_player_handle_t handle, esp_player_seek_mode_t mode)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (mode != ESP_PLAYER_SEEK_MODE_ACCURATE && mode != ESP_PLAYER_SEEK_MODE_FAST) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid seek mode: %d", (int)mode);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set seek mode. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    stream->seek.mode = mode;
    PLAYER_STREAM_UNLOCK(stream);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_enable_id3_parse(esp_player_handle_t handle, bool enable)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set ID3 parse enable. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (stream->id3.enable == enable) {
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_OK;
    }
    stream->id3.enable = enable;
    player_id3_reset(stream);
    PLAYER_STREAM_UNLOCK(stream);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_get_id3_info(esp_player_handle_t handle, const esp_extractor_id3_info_t **info)
{
    if (handle == NULL || info == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, info: %p", handle, info);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    if (player_current_format(stream) != ESP_FOURCC_MP3) {
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (stream->id3.parser == NULL) {
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    const esp_extractor_id3_info_t *parsed = NULL;
    esp_extractor_err_t ret = esp_extractor_id3_parser_get_info(stream->id3.parser, &parsed);
    if (ret == ESP_EXTRACTOR_ERR_OK && parsed != NULL) {
        *info = parsed;
        return ESP_PLAYER_ERR_OK;
    }
    if (!stream->id3.finalize_done) {
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    return ESP_PLAYER_ERR_FAIL;
}
