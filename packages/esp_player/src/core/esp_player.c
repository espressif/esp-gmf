/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "esp_player.h"
#include "player_internal.h"
#include "player_pipeline.h"
#include "player_submit_frame.h"
#include "player_url.h"
#include "esp_gmf_oal_thread.h"

static void player_cmd_task(void *arg)
{
    esp_player_stream_t *stream = (esp_player_stream_t *)arg;
    esp_player_cmd_msg_t cmd;
    while (1) {
        if (xQueueReceive(stream->cmd_queue, &cmd, portMAX_DELAY) == pdTRUE) {
            handle_state_cmd(stream, &cmd);
            if (cmd.cmd_type == ESP_PLAYER_CMD_QUIT) {
                ESP_LOGD(ESP_PLAYER_TAG, "Command task exiting, deleting itself");
                stream->cmd_task = NULL;
                player_set_events(stream, _CTRL_PLAYER_QUIT);
                esp_gmf_oal_thread_delete(NULL);
            }
        }
    }
}

static void _player_clean_pipeline(esp_player_stream_t *stream)
{
    player_destroy_audio_path(stream);
    player_destroy_video_path(stream);
    player_destroy_extractor_path(stream);
}

static esp_player_track_info_t *player_cached_track_info(esp_player_stream_t *stream, esp_player_track_type_t type)
{
    if (type == ESP_PLAYER_TRACK_TYPE_AUDIO) {
        if ((stream->av_mask & ESP_PLAYER_MASK_AUDIO) && stream->audio_side) {
            return &stream->audio_side->track_info;
        }
    } else if ((stream->av_mask & ESP_PLAYER_MASK_VIDEO) && stream->video_side) {
        return &stream->video_side->track_info;
    }
    return NULL;
}

esp_player_err_t esp_player_init(esp_player_config_t *config, esp_player_handle_t *handle)
{
    if (handle == NULL || config == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, config: %p", handle, config);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_err_t ve = player_validate_init_config(config);
    if (ve != ESP_PLAYER_ERR_OK) {
        return ve;
    }
    esp_player_err_t ret = ESP_PLAYER_ERR_OK;

    esp_player_stream_t *stream = (esp_player_stream_t *)calloc(1, sizeof(esp_player_stream_t));
    if (stream == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to allocate memory for stream");
        return ESP_PLAYER_ERR_NO_MEM;
    }
    stream->audio_render_hd = config->audio_render_hd;
    stream->video_render_hd = config->video_render_hd;

    stream->cmd_queue = xQueueCreate(ESP_PLAYER_CMD_QUEUE_SIZE, sizeof(esp_player_cmd_msg_t));
    if (stream->cmd_queue == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to create command queue");
        ret = ESP_PLAYER_ERR_NO_MEM;
        goto _exit;
    }

    stream->sync_evt = xEventGroupCreate();
    if (stream->sync_evt == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to create sync event group");
        ret = ESP_PLAYER_ERR_NO_MEM;
        goto _exit;
    }

    stream->lock = xSemaphoreCreateMutex();
    if (stream->lock == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to create mutex");
        ret = ESP_PLAYER_ERR_NO_MEM;
        goto _exit;
    }

    stream->lock_resource = xSemaphoreCreateMutex();
    if (stream->lock_resource == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to create mutex");
        ret = ESP_PLAYER_ERR_NO_MEM;
        goto _exit;
    }

    portMUX_INITIALIZE(&stream->seek.lock);

    player_state_init();

    if (esp_gmf_oal_thread_create((esp_gmf_oal_thread_t *)&stream->cmd_task, "player_cmd", player_cmd_task, stream, 4096, 5, true, tskNO_AFFINITY) != ESP_GMF_ERR_OK) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to create command task");
        ret = ESP_PLAYER_ERR_FAIL;
        goto _exit;
    }

    stream->dec_frame_mode = ESP_PLAYER_DEC_FRAME_MODE_UNKNOWN;
    stream->seek.timeout_ms = PLAYER_DEFAULT_SEEK_TIMEOUT_MS;
    stream->seek.mode = ESP_PLAYER_SEEK_MODE_ACCURATE;
    player_sync_config_t sync_cfg = PLAYER_SYNC_CONFIG_DEFAULT();
    sync_cfg.bit_ctx = stream;
    sync_cfg.audio_resume_bit = _CTRL_PLAYER_SYNC_AUDIO_RESUMED;
    sync_cfg.video_resume_bit = _CTRL_PLAYER_SYNC_VIDEO_RESUMED;
    sync_cfg.audio_render_stream = stream->audio_render_hd;
    ret = player_sync_create(&sync_cfg, &stream->sync_handle);
    if (ret != ESP_PLAYER_ERR_OK || stream->sync_handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to create sync handle");
        goto _exit;
    }

    *handle = stream;
    return ret;
_exit:
    esp_player_deinit(stream);
    return ret;
}

esp_player_err_t esp_player_deinit(esp_player_handle_t handle)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;

    if (stream->cmd_task) {
        esp_player_cmd_msg_t cmd = {
            .cmd_type = ESP_PLAYER_CMD_QUIT,
            .data = NULL,
            .data_len = 0};
        PLAYER_STREAM_LOCK(stream);
        esp_player_err_t ret = player_send_cmd(stream, &cmd);
        if (ret != ESP_PLAYER_ERR_OK) {
            ESP_LOGE(ESP_PLAYER_TAG, "Failed to send QUIT command during deinit");
            PLAYER_STREAM_UNLOCK(stream);
            return ret;
        }
        player_set_events(stream, _CTRL_PLAYER_SEEK_CANCEL);
        PLAYER_STREAM_UNLOCK(stream);
        player_wait_events(stream, _CTRL_PLAYER_QUIT, portMAX_DELAY);
    }

    _player_clean_pipeline(stream);

    if (stream->audio_side) {
        free(stream->audio_side);
        stream->audio_side = NULL;
    }
    if (stream->video_side) {
        free(stream->video_side);
        stream->video_side = NULL;
    }

    player_destroy_input_io(stream);
    if (stream->io_pool) {
        esp_gmf_pool_deinit(stream->io_pool);
        stream->io_pool = NULL;
    }

    if (stream->sync_handle) {
        player_sync_destroy(stream->sync_handle);
        stream->sync_handle = NULL;
    }

    if (stream->sync_evt) {
        player_clear_events(stream, _CTRL_ALL_EVENTS);
        vEventGroupDelete(stream->sync_evt);
        stream->sync_evt = NULL;
    }

    if (stream->lock) {
        vSemaphoreDelete(stream->lock);
        stream->lock = NULL;
    }
    if (stream->lock_resource) {
        vSemaphoreDelete(stream->lock_resource);
        stream->lock_resource = NULL;
    }

    if (stream->buffer_ctrl) {
        free(stream->buffer_ctrl);
        stream->buffer_ctrl = NULL;
    }

    player_deinit_decoder_subcfg(stream);
    player_free_custom_elements(stream);
    player_free_runtime_config(stream);
    player_id3_reset(stream);
    free(stream->frame_url);
    stream->frame_url = NULL;

    if (stream->cmd_queue) {
        vQueueDelete(stream->cmd_queue);
        stream->cmd_queue = NULL;
    }
    free(stream);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_set_av_mask(esp_player_handle_t handle, uint8_t mask)
{
    if (handle == NULL || mask == 0) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, mask: 0x%x", handle, (unsigned)mask);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    const uint8_t build_mask = player_build_time_av_mask();
    if ((mask & ~build_mask) != 0) {
        ESP_LOGE(ESP_PLAYER_TAG, "av_mask 0x%x requests path(s) not built in (build_mask 0x%x)", mask, build_mask);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (!player_build_time_has_full_av() && mask == ESP_PLAYER_MASK_AV) {
        ESP_LOGE(ESP_PLAYER_TAG, "ESP_PLAYER_MASK_AV requires both audio and video at build time");
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (stream->lock == NULL || stream->lock_resource == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "lock or lock_resource is NULL");
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    xSemaphoreTake(stream->lock, portMAX_DELAY);
    xSemaphoreTake(stream->lock_resource, portMAX_DELAY);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set av_mask. state: %d", stream->main_state);
        xSemaphoreGive(stream->lock_resource);
        xSemaphoreGive(stream->lock);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (stream->av_mask == mask) {
        xSemaphoreGive(stream->lock_resource);
        xSemaphoreGive(stream->lock);
        return ESP_PLAYER_ERR_OK;
    }

    esp_player_err_t ret = player_side_reconcile(stream, mask);
    if (ret != ESP_PLAYER_ERR_OK) {
        xSemaphoreGive(stream->lock_resource);
        xSemaphoreGive(stream->lock);
        return ret;
    }
    stream->av_mask = mask;
    xSemaphoreGive(stream->lock_resource);
    xSemaphoreGive(stream->lock);
    ESP_LOGI(ESP_PLAYER_TAG, "Set av_mask: %d", mask);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_set_url(esp_player_handle_t handle, const char *url)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle is NULL");
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set url. url: %s, state: %d", url ? url : "(null)", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    esp_player_err_t ret = _player_update_url(stream, url);
    PLAYER_STREAM_UNLOCK(stream);
    return ret;
}

esp_player_err_t esp_player_set_sync_mode(esp_player_handle_t handle, esp_player_sync_mode_t sync_mode)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle is NULL");
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_err_t ret = player_validate_sync_mode(sync_mode);
    if (ret != ESP_PLAYER_ERR_OK) {
        return ret;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set sync mode. mode: %d, state: %d", (int)sync_mode, stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    if (stream->sync_handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Sync handle not ready");
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_FAIL;
    }
    ret = player_sync_set_mode(stream->sync_handle, sync_mode);
    PLAYER_STREAM_UNLOCK(stream);
    if (ret == ESP_PLAYER_ERR_OK) {
        ESP_LOGI(ESP_PLAYER_TAG, "Set sync_mode: %d", (int)sync_mode);
    }
    return ret;
}

esp_player_err_t esp_player_set_data_src(esp_player_handle_t handle, const esp_player_data_src_t *src)
{
    if (handle == NULL || src == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, src: %p", handle, src);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (src->av_mask == 0) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid av_mask: 0");
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (src->url == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, url is NULL");
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_err_t ret = player_validate_sync_mode(src->sync_mode);
    if (ret != ESP_PLAYER_ERR_OK) {
        return ret;
    }

    ret = esp_player_set_av_mask(handle, src->av_mask);
    if (ret != ESP_PLAYER_ERR_OK) {
        return ret;
    }
    ret = esp_player_set_url(handle, src->url);
    if (ret != ESP_PLAYER_ERR_OK) {
        return ret;
    }
    ret = esp_player_set_sync_mode(handle, src->sync_mode);
    if (ret != ESP_PLAYER_ERR_OK) {
        return ret;
    }
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_set_event_cb(esp_player_handle_t handle, esp_player_event_callback_t cb, void *ctx)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set event cb. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    stream->event_cb = cb;
    stream->event_ctx = ctx;
    PLAYER_STREAM_UNLOCK(stream);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_set_event_queue(esp_player_handle_t handle, void *queue)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, queue: %p", handle, (void *)queue);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGE(ESP_PLAYER_TAG, "Failed to set event queue. state: %d", stream->main_state);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    stream->event_queue = (QueueHandle_t)queue;
    PLAYER_STREAM_UNLOCK(stream);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_run(esp_player_handle_t handle)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;

    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGW(ESP_PLAYER_TAG, "Cannot run in state: %s", get_state_name(stream->main_state));
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_INVALID_STATE;
    }
    player_clear_events(stream, _CTRL_PLAYER_RUN);

    esp_player_cmd_msg_t cmd = {
        .cmd_type = ESP_PLAYER_CMD_PREPARE,
        .data = NULL,
        .data_len = 0};

    esp_player_err_t ret = player_send_cmd(stream, &cmd);
    if (ret != ESP_PLAYER_ERR_OK) {
        PLAYER_STREAM_UNLOCK(stream);
        return ret;
    }

    PLAYER_STREAM_UNLOCK(stream);
    player_wait_events(stream, _CTRL_PLAYER_RUN, portMAX_DELAY);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_run_to_end(esp_player_handle_t handle)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;

    PLAYER_STREAM_LOCK(stream);
    if (!is_state_allowed_for_operation(stream)) {
        ESP_LOGW(ESP_PLAYER_TAG, "Cannot run_to_end in state: %s", get_state_name(stream->main_state));
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_INVALID_STATE;
    }
    player_clear_events(stream, _CTRL_RUN_TO_END);
    stream->run_failed = false;
    esp_player_cmd_msg_t cmd = {
        .cmd_type = ESP_PLAYER_CMD_PREPARE,
        .data = NULL,
        .data_len = 0};
    esp_player_err_t ret = player_send_cmd(stream, &cmd);
    if (ret != ESP_PLAYER_ERR_OK) {
        PLAYER_STREAM_UNLOCK(stream);
        return ret;
    }
    PLAYER_STREAM_UNLOCK(stream);

    ret = player_wait_events(stream, _CTRL_RUN_TO_END, portMAX_DELAY);
    if (ret != ESP_PLAYER_ERR_OK) {
        return ret;
    }
    if (stream->run_failed) {
        ESP_LOGE(ESP_PLAYER_TAG, "esp_player_run_to_end ended by playback error");
        return ESP_PLAYER_ERR_FAIL;
    }
    ESP_LOGD(ESP_PLAYER_TAG, "esp_player_run_to_end completed");
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_pause(esp_player_handle_t handle)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, line: %d", handle, __LINE__);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;

    PLAYER_STREAM_LOCK(stream);
    if (stream->main_state != ESP_PLAYER_STATE_PLAYING) {
        ESP_LOGW(ESP_PLAYER_TAG, "Cannot pause in state: %s", get_state_name(stream->main_state));
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_INVALID_STATE;
    }
    player_clear_events(stream, _CTRL_PLAYER_PAUSED);
    esp_player_cmd_msg_t cmd = {
        .cmd_type = ESP_PLAYER_CMD_PAUSE,
        .data = NULL,
        .data_len = 0};
    esp_player_err_t ret = player_send_cmd(stream, &cmd);
    if (ret != ESP_PLAYER_ERR_OK) {
        PLAYER_STREAM_UNLOCK(stream);
        return ret;
    }

    PLAYER_STREAM_UNLOCK(stream);
    player_wait_events(stream, _CTRL_PLAYER_PAUSED, portMAX_DELAY);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_resume(esp_player_handle_t handle)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, line: %d", handle, __LINE__);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;

    PLAYER_STREAM_LOCK(stream);
    if (stream->main_state != ESP_PLAYER_STATE_PAUSED) {
        ESP_LOGW(ESP_PLAYER_TAG, "Cannot resume in state: %s", get_state_name(stream->main_state));
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_INVALID_STATE;
    }
    player_clear_events(stream, _CTRL_PLAYER_RESUMED);
    esp_player_cmd_msg_t cmd = {
        .cmd_type = ESP_PLAYER_CMD_RESUME,
        .data = NULL,
        .data_len = 0};
    esp_player_err_t ret = player_send_cmd(stream, &cmd);
    if (ret != ESP_PLAYER_ERR_OK) {
        PLAYER_STREAM_UNLOCK(stream);
        return ret;
    }

    PLAYER_STREAM_UNLOCK(stream);
    player_wait_events(stream, _CTRL_PLAYER_RESUMED, portMAX_DELAY);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_stop(esp_player_handle_t handle)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, line: %d", handle, __LINE__);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;

    PLAYER_STREAM_LOCK(stream);
    if (stream->main_state == ESP_PLAYER_STATE_IDLE || stream->main_state == ESP_PLAYER_STATE_STOPPED) {
        ESP_LOGW(ESP_PLAYER_TAG, "No need to stop in state: %s", get_state_name(stream->main_state));
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_OK;
    }
    player_clear_events(stream, _CTRL_PLAYER_STOPPED);
    esp_player_cmd_msg_t cmd = {
        .cmd_type = ESP_PLAYER_CMD_STOP,
        .data = NULL,
        .data_len = 0};
    esp_player_err_t ret = player_send_cmd(stream, &cmd);
    if (ret != ESP_PLAYER_ERR_OK) {
        PLAYER_STREAM_UNLOCK(stream);
        return ret;
    }
    player_set_events(stream, _CTRL_PLAYER_SEEK_CANCEL);

    PLAYER_STREAM_UNLOCK(stream);
    player_wait_events(stream, _CTRL_PLAYER_STOPPED, portMAX_DELAY);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_seek(esp_player_handle_t handle, uint64_t time_ms)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, time_ms: %" PRIu64 ", line: %d", handle, time_ms, __LINE__);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;

    PLAYER_STREAM_LOCK(stream);
    if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_BLOCK || stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_FILL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Cannot seek in dec_frame_mode: %d", stream->dec_frame_mode);
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_FAIL;
    }

    if (stream->dec_frame_mode == ESP_PLAYER_DEC_FRAME_MODE_UNKNOWN) {
        ESP_LOGE(ESP_PLAYER_TAG, "Cannot seek before a source is set");
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_INVALID_STATE;
    }
    if (player_seek_in_progress(stream)) {
        ESP_LOGW(ESP_PLAYER_TAG, "Seek rejected: previous seek in flight (state=%s)",
                 get_state_name(stream->main_state));
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_INVALID_STATE;
    }

    if (stream->main_state != ESP_PLAYER_STATE_PREPARING
        && stream->main_state != ESP_PLAYER_STATE_PLAYING
        && stream->main_state != ESP_PLAYER_STATE_PAUSED) {
        stream->seek.start_pos_ms = time_ms;
        stream->seek.bookmark_gen++;
        player_sync_reset(stream->sync_handle);
        player_sync_set_seek_target(stream->sync_handle, time_ms);
        PLAYER_STREAM_UNLOCK(stream);
        esp_player_event_msg_t event_msg = {
            .event_type = ESP_PLAYER_EVENT_SEEK_DONE,
            .data = NULL,
            .data_len = 0,
        };
        ESP_LOGD(ESP_PLAYER_TAG, "Seek done, state: %s, time_ms: %" PRIu64, get_state_name(stream->main_state), time_ms);
        player_send_event(stream, &event_msg);
        return ESP_PLAYER_ERR_OK;
    }
    uint64_t *seek_time = (uint64_t *)malloc(sizeof(uint64_t));
    if (seek_time == NULL) {
        PLAYER_STREAM_UNLOCK(stream);
        return ESP_PLAYER_ERR_NO_MEM;
    }
    *seek_time = time_ms;
    player_clear_events(stream, _CTRL_PLAYER_SEEKING);
    esp_player_cmd_msg_t cmd = {
        .cmd_type = ESP_PLAYER_CMD_SEEK,
        .data = seek_time,
        .data_len = sizeof(time_ms),
        .seek_gen = stream->seek.bookmark_gen + 1};
    /* Every accepted seek owns the newest bookmark generation, queued or synchronous.
     * Publish it before the command becomes visible to the command task. */
    stream->seek.bookmark_gen = cmd.seek_gen;
    esp_player_err_t ret = player_send_cmd(stream, &cmd);
    if (ret != ESP_PLAYER_ERR_OK) {
        stream->seek.bookmark_gen = cmd.seek_gen - 1;
        free(seek_time);
        PLAYER_STREAM_UNLOCK(stream);
        return ret;
    }

    PLAYER_STREAM_UNLOCK(stream);
    player_wait_events(stream, _CTRL_PLAYER_SEEKING, portMAX_DELAY);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_set_speed(esp_player_handle_t handle, float speed)
{
    if (handle == NULL || speed <= 0.0f) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, speed: %f, line: %d", handle, speed, __LINE__);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_err_t ret = ESP_PLAYER_ERR_OK;
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    player_set_speed_impl(stream, speed, &ret);
    PLAYER_STREAM_UNLOCK(stream);
    return ret;
}

esp_player_err_t esp_player_set_loop(esp_player_handle_t handle, int32_t loop_count)
{
    if (handle == NULL || loop_count < ESP_PLAYER_LOOP_INFINITE) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, loop_count: %" PRId32, handle, loop_count);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    PLAYER_STREAM_LOCK(stream);
    stream->loop_count = loop_count;
    PLAYER_STREAM_UNLOCK(stream);
    ESP_LOGI(ESP_PLAYER_TAG, "Set loop_count: %" PRId32, loop_count);
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_get_state(esp_player_handle_t handle, esp_player_state_t *state)
{
    if (handle == NULL || state == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, state: %p", handle, state);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    *state = stream->main_state;
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_get_duration(esp_player_handle_t handle, uint64_t *duration)
{
    if (handle == NULL || duration == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, duration: %p", handle, duration);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    *duration = 0;
    esp_gmf_element_handle_t ext_el = player_extractor_el(stream);
    if (ext_el == NULL) {
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    const esp_extractor_stream_type_t types[2] = {
        ESP_EXTRACTOR_STREAM_TYPE_AUDIO,
        ESP_EXTRACTOR_STREAM_TYPE_VIDEO,
    };
    uint64_t max_duration = 0;
    bool any_track = false;
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        int8_t active = -1;
        if (player_extractor_track_active(ext_el, types[i], &active) != ESP_GMF_ERR_OK || active < 0) {
            continue;
        }
        esp_extractor_stream_info_t info = {0};
        if (player_extractor_get_stream_info(ext_el, types[i], (uint16_t)active, &info) == ESP_GMF_ERR_OK) {
            any_track = true;
            if (info.duration > max_duration) {
                max_duration = info.duration;
            }
        }
    }
    if (!any_track) {
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    *duration = max_duration;
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_get_play_time(esp_player_handle_t handle, uint64_t *current_time)
{
    if (handle == NULL || current_time == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, current_time: %p", handle, current_time);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    if (stream->sync_handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, Sync handle: %p", stream->sync_handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    uint64_t audio_pts = player_sync_get_audio_render_pts_ms_with_latency(stream->sync_handle);
    uint64_t video_pts = player_sync_get_video_render_pts_ms(stream->sync_handle);
    bool want_audio = (stream->av_mask & ESP_PLAYER_MASK_AUDIO) != 0;
    bool want_video = (stream->av_mask & ESP_PLAYER_MASK_VIDEO) != 0;
    bool has_audio = want_audio;
    bool has_video = want_video;
    if (want_audio && want_video) {
        bool has_audio_pipe = player_pipe_is_expected(stream, PLAYER_PIPE_AUDIO_RENDER);
        bool has_video_pipe = player_pipe_is_expected(stream, PLAYER_PIPE_VIDEO_RENDER);
        /* Pipe states reset to NONE once stopped; fall back to non-zero clocks for the stop position. */
        has_audio = (has_audio_pipe || has_video_pipe) ? has_audio_pipe : (audio_pts > 0);
        has_video = (has_audio_pipe || has_video_pipe) ? has_video_pipe : (video_pts > 0);
    }
    if (has_audio && has_video) {
        *current_time = (audio_pts < video_pts) ? audio_pts : video_pts;
    } else {
        *current_time = has_audio ? audio_pts : (has_video ? video_pts : 0);
    }
    /* Render clocks stay 0 until a frame is accepted. The seek/start position fills that gap. */
    if (*current_time == 0) {
        *current_time = player_sync_get_seek_target(stream->sync_handle);
    }
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_get_track_num(esp_player_handle_t handle, esp_player_track_type_t type, uint16_t *track_num)
{
    if (handle == NULL || track_num == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, track_num: %p", handle, track_num);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (type != ESP_PLAYER_TRACK_TYPE_AUDIO && type != ESP_PLAYER_TRACK_TYPE_VIDEO) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid track type: %d", (int)type);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    esp_gmf_element_handle_t ext_el = player_extractor_el(stream);
    if (ext_el != NULL) {
        esp_extractor_stream_type_t extractor_type = (type == ESP_PLAYER_TRACK_TYPE_AUDIO) ? ESP_EXTRACTOR_STREAM_TYPE_AUDIO : ESP_EXTRACTOR_STREAM_TYPE_VIDEO;
        if (player_extractor_get_stream_num(ext_el, extractor_type, track_num) != ESP_GMF_ERR_OK) {
            ESP_LOGE(ESP_PLAYER_TAG, "Failed to get stream num");
            return ESP_PLAYER_ERR_FAIL;
        }
        return ESP_PLAYER_ERR_OK;
    }
    if (player_cached_track_info(stream, type) != NULL) {
        *track_num = 1;
        return ESP_PLAYER_ERR_OK;
    }
    ESP_LOGW(ESP_PLAYER_TAG, "Unsupported operation, It is not a streaming, player handle: %p line: %d", handle, __LINE__);
    return ESP_PLAYER_ERR_FAIL;
}

esp_player_err_t esp_player_get_track_info(esp_player_handle_t handle, esp_player_track_type_t type, uint16_t track_idx, esp_player_track_info_t *track_info)
{
    if (handle == NULL || track_info == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p, track_info: %p", handle, track_info);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    if (type != ESP_PLAYER_TRACK_TYPE_AUDIO && type != ESP_PLAYER_TRACK_TYPE_VIDEO) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid track type: %d", (int)type);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    esp_player_track_info_t *cached = player_cached_track_info(stream, type);
    if (cached == NULL) {
        return ESP_PLAYER_ERR_NOT_SUPPORT;
    }
    esp_gmf_element_handle_t ext_el = player_extractor_el(stream);
    if (ext_el != NULL) {
        if (player_extractor_get_track_info(ext_el, type, track_idx, track_info) == ESP_GMF_ERR_OK) {
            return ESP_PLAYER_ERR_OK;
        }
        return ESP_PLAYER_ERR_FAIL;
    }
    if (track_idx != 0) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid track_idx: %u (single-path mode supports index 0 only)", (unsigned)track_idx);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    memcpy(track_info, cached, sizeof(esp_player_track_info_t));
    return ESP_PLAYER_ERR_OK;
}

esp_player_err_t esp_player_enable_track(esp_player_handle_t handle, esp_player_track_type_t type, uint16_t track_idx, bool enable)
{
    if (handle == NULL) {
        ESP_LOGE(ESP_PLAYER_TAG, "Invalid argument, handle: %p", handle);
        return ESP_PLAYER_ERR_INVALID_ARG;
    }
    esp_player_stream_t *stream = (esp_player_stream_t *)handle;
    esp_gmf_element_handle_t ext_el = player_extractor_el(stream);
    if (stream->av_mask == ESP_PLAYER_MASK_AV && ext_el) {
        if (type != ESP_PLAYER_TRACK_TYPE_AUDIO && type != ESP_PLAYER_TRACK_TYPE_VIDEO) {
            ESP_LOGE(ESP_PLAYER_TAG, "Invalid track type: %d", (int)type);
            return ESP_PLAYER_ERR_INVALID_ARG;
        }
        esp_extractor_stream_type_t extrator_type = (type == ESP_PLAYER_TRACK_TYPE_AUDIO) ? ESP_EXTRACTOR_STREAM_TYPE_AUDIO : ESP_EXTRACTOR_STREAM_TYPE_VIDEO;
        if (player_extractor_enable_stream(ext_el, extrator_type, track_idx, enable) != ESP_GMF_ERR_OK) {
            ESP_LOGE(ESP_PLAYER_TAG, "Failed to enable track, type: %d, track_idx: %d, enable: %d, line: %d", extrator_type, track_idx, enable, __LINE__);
            return ESP_PLAYER_ERR_FAIL;
        }
        return ESP_PLAYER_ERR_OK;
    }
    ESP_LOGI(ESP_PLAYER_TAG, "operation is only supported in AV extractor mode, player handle: %p line: %d", handle, __LINE__);
    return ESP_PLAYER_ERR_NOT_SUPPORT;
}
