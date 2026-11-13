/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include "string.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_gmf_new_databus.h"
#include "esp_log.h"
#include "esp_gmf_obj.h"
#include "esp_gmf_err.h"
#include "esp_gmf_oal_mem.h"
#include "esp_gmf_element.h"

#include "esp_audio_simple_player_private.h"
#include "esp_audio_simple_dec.h"
#include "esp_gmf_uri_parser.h"
#include "audio_simple_player_pool.h"
#include "esp_gmf_audio_helper.h"
#include "esp_audio_dec_default.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_gmf_audio_dec.h"
#include "esp_fourcc.h"

#define ASP_PIPELINE_STOPPED_BIT  BIT(0)
#define ASP_PIPELINE_FINISHED_BIT BIT(1)
#define ASP_PIPELINE_ERROR_BIT    BIT(2)
#define ASP_PREFER_FORMAT_ID      (ESP_FOURCC_MP3)

static const char *TAG = "AUD_SIMP_PLAYER";
static uint8_t esp_asp_decoder_ref_count = 0;

// String representation of the states
const char *esp_asp_state_strings[] = {
    "ESP_AUD_SIMPLE_PLAYER_NONE",
    "ESP_AUD_SIMPLE_PLAYER_RUNNING",
    "ESP_AUD_SIMPLE_PLAYER_PAUSED",
    "ESP_AUD_SIMPLE_PLAYER_STOPPED",
    "ESP_AUD_SIMPLE_PLAYER_FINISHED",
    "ESP_AUD_SIMPLE_PLAYER_ERROR"};

static const char *el_names[] = {
    "aud_dec",
#ifdef CONFIG_ESP_AUDIO_SIMPLE_PLAYER_RESAMPLE_EN
    "aud_rate_cvt",
#endif  /* CONFIG_ESP_AUDIO_SIMPLE_PLAYER_RESAMPLE_EN */
#ifdef CONFIG_ESP_AUDIO_SIMPLE_PLAYER_CH_CVT_EN
    "aud_ch_cvt",
#endif  /* CONFIG_ESP_AUDIO_SIMPLE_PLAYER_CH_CVT_EN */
#ifdef CONFIG_ESP_AUDIO_SIMPLE_PLAYER_BIT_CVT_EN
    "aud_bit_cvt",
#endif  /* CONFIG_ESP_AUDIO_SIMPLE_PLAYER_BIT_CVT_EN */
};

static inline void _get_asp_st(esp_gmf_event_state_t in, esp_asp_state_t *out)
{
    if (in == ESP_GMF_EVENT_STATE_RUNNING) {
        *out = ESP_ASP_STATE_RUNNING;
    } else if (in == ESP_GMF_EVENT_STATE_PAUSED) {
        *out = ESP_ASP_STATE_PAUSED;
    } else if (in == ESP_GMF_EVENT_STATE_STOPPED) {
        *out = ESP_ASP_STATE_STOPPED;
    } else if (in == ESP_GMF_EVENT_STATE_FINISHED) {
        *out = ESP_ASP_STATE_FINISHED;
    } else if (in == ESP_GMF_EVENT_STATE_ERROR) {
        *out = ESP_ASP_STATE_ERROR;
    }
}

static esp_err_t _pipeline_event(esp_gmf_event_pkt_t *event, void *ctx)
{
    ESP_LOGD(TAG, "CB: RECV Pipeline EVT: el:%s-%p, type:%x, sub:%s, payload:%p, size:%d,%p",
             "OBJ_GET_TAG(event->from)", event->from, event->type, esp_gmf_event_get_state_str(event->sub),
             event->payload, event->payload_size, ctx);
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)ctx;
    esp_asp_event_pkt_t user_evt = {0};
    if ((event->type == ESP_GMF_EVT_TYPE_CHANGE_STATE) && (event->sub > ESP_GMF_EVENT_STATE_OPENING)) {
        // Track the state and wake up the waiters even if no user event callback is set
        _get_asp_st((esp_gmf_event_state_t)event->sub, &player->state);
        if (player->event_cb) {
            user_evt.type = ESP_ASP_EVENT_TYPE_STATE;
            user_evt.payload = &player->state;
            user_evt.payload_size = sizeof(player->state);
            player->event_cb(&user_evt, player->user_ctx);
        }
        if (player->wait_event) {
            if (event->sub == ESP_GMF_EVENT_STATE_STOPPED) {
                xEventGroupSetBits((EventGroupHandle_t)player->wait_event, ASP_PIPELINE_STOPPED_BIT);
            } else if (event->sub == ESP_GMF_EVENT_STATE_FINISHED) {
                xEventGroupSetBits((EventGroupHandle_t)player->wait_event, ASP_PIPELINE_FINISHED_BIT);
            } else if (event->sub == ESP_GMF_EVENT_STATE_ERROR) {
                xEventGroupSetBits((EventGroupHandle_t)player->wait_event, ASP_PIPELINE_ERROR_BIT);
            }
        }
    } else if ((event->type == ESP_GMF_EVT_TYPE_REPORT_INFO) && player->event_cb) {
        esp_gmf_info_sound_t esp_gmf_info = {0};
        memcpy(&esp_gmf_info, event->payload, event->payload_size);
        esp_asp_music_info_t info = {0};
        info.sample_rate = esp_gmf_info.sample_rates;
        info.bitrate = esp_gmf_info.bitrate;
        info.channels = esp_gmf_info.channels;
        info.bits = esp_gmf_info.bits;

        user_evt.type = ESP_ASP_EVENT_TYPE_MUSIC_INFO;
        user_evt.payload = &info;
        user_evt.payload_size = sizeof(info);
        player->event_cb(&user_evt, player->user_ctx);
    }
    return ESP_GMF_ERR_OK;
}

static int asp_func_acquire_read(void *handle, esp_gmf_data_bus_block_t *blk, uint32_t wanted_size, int block_ticks)
{
    if (blk->buf == NULL) {
        return ESP_FAIL;
    }
    esp_asp_func_t *func = (esp_asp_func_t *)handle;
    int ret = func->cb(blk->buf, wanted_size, func->user_ctx);
    if (ret < 0 || ret > (int)wanted_size) {
        ESP_LOGE(TAG, "Input CB wrong size %d, treat as EOS", ret);
        blk->valid_size = 0;
        blk->is_last = true;
        return 0;
    }
    blk->valid_size = ret;
    blk->is_last = false;
    ESP_LOGD(TAG, "%s, vld:%d, blk:%p", __func__, blk->valid_size, blk);
    if (ret == 0) {
        blk->is_last = true;
        return 0;
    }
    return ret;
}

static int asp_func_release_read(void *handle, esp_gmf_data_bus_block_t *blk, int block_ticks)
{
    blk->valid_size = 0;
    return ESP_OK;
}

static int asp_func_acquire_write(void *handle, esp_gmf_data_bus_block_t *blk, uint32_t wanted_size, int block_ticks)
{
    if (blk->buf) {
        return wanted_size;
    }
    return wanted_size;
}

static int asp_func_release_write(void *handle, esp_gmf_data_bus_block_t *blk, int block_ticks)
{
    int ret = 0;
    ESP_LOGD(TAG, "%s, vld:%d, blk:%p", __func__, blk->valid_size, blk);
    esp_asp_func_t *func = (esp_asp_func_t *)handle;
    if (blk->valid_size) {
        ret = func->cb(blk->buf, blk->valid_size, func->user_ctx);
    }
    return ret;
}

static int __setup_pipeline(esp_audio_simple_player_t *player, const char *uri, esp_asp_music_info_t *music_info)
{
    int ret = 0;
    char *in_str = NULL;
    if (esp_gmf_pool_get_io_tag_by_url(player->pool, uri, ESP_GMF_IO_DIR_READER, &in_str) == ESP_GMF_ERR_OK) {
        ESP_LOGI(TAG, "Use the tag of io from pool, in_str:%s", in_str);
    } else if (strncasecmp(uri, "raw", strlen("raw")) == 0) {
        if (player->cfg.in.cb == NULL) {
            ESP_LOGE(TAG, "No registered in raw callback, uri:%s", uri);
            return ESP_GMF_ERR_NOT_SUPPORT;
        }
    } else {
        ESP_LOGE(TAG, "The URI is invalid or no support IO, uri:%s", uri);
        return ESP_GMF_ERR_INVALID_URI;
    }

    if (player->pipe == NULL) {
        esp_gmf_pool_new_pipeline(player->pool, in_str, el_names, sizeof(el_names) / sizeof(char *), NULL, &player->pipe);
        if (player->pipe == NULL) {
            ESP_LOGE(TAG, "Failed to create an new pipeline");
            return ESP_GMF_ERR_FAIL;
        }
        if (in_str == NULL) {
            esp_gmf_port_handle_t in_port = NEW_ESP_GMF_PORT_IN_BYTE(asp_func_acquire_read, asp_func_release_read, NULL, &player->cfg.in, 1024, ESP_GMF_MAX_DELAY);
            ESP_GMF_CHECK(TAG, in_port, {ret = ESP_GMF_ERR_MEMORY_LACK; goto __setup_new_pipe_err;}, "Failed to create in port");
            ret = esp_gmf_pipeline_reg_el_port(player->pipe, OBJ_GET_TAG(player->pipe->head_el), ESP_GMF_IO_DIR_READER, in_port);
            ESP_GMF_RET_ON_ERROR(TAG, ret, {esp_gmf_port_deinit(in_port); goto __setup_new_pipe_err;}, "Failed to register in port for head element, ret:%x", ret);
        }
        esp_gmf_port_handle_t out_port = NEW_ESP_GMF_PORT_OUT_BYTE(asp_func_acquire_write, asp_func_release_write, NULL, &player->cfg.out, 2048, ESP_GMF_MAX_DELAY);
        ESP_GMF_CHECK(TAG, out_port, {ret = ESP_GMF_ERR_MEMORY_LACK; goto __setup_new_pipe_err;}, "Failed to create out port");
        ret = esp_gmf_pipeline_reg_el_port(player->pipe, OBJ_GET_TAG(player->pipe->last_el), ESP_GMF_IO_DIR_WRITER, out_port);
        ESP_GMF_RET_ON_ERROR(TAG, ret, {esp_gmf_port_deinit(out_port); goto __setup_new_pipe_err;}, "Failed to register out port for tail element, ret:%x", ret);
    } else {
        esp_gmf_pipeline_reset(player->pipe);
        esp_gmf_io_handle_t in_io = NULL;
        esp_gmf_pipeline_get_in(player->pipe, &in_io);
        if (in_str == NULL) {
            // raw:// has no pool IO. Drop the previous reader and feed the pipeline from cfg.in.
            if (in_io != NULL) {
                esp_gmf_pipeline_set_io(player->pipe, NULL, ESP_GMF_IO_DIR_READER);
                esp_gmf_obj_delete(in_io);
                ret = esp_gmf_element_unregister_in_port(player->pipe->head_el, NULL);
                ESP_GMF_RET_ON_ERROR(TAG, ret, goto __setup_pipe_err, "Failed to unregister in port, ret:%x", ret);
            }
            // A pipeline from set_pipeline has no reader port until run attaches cfg.in.
            if (ESP_GMF_ELEMENT_GET_IN_PORT(player->pipe->head_el) == NULL) {
                esp_gmf_port_handle_t in_port = NEW_ESP_GMF_PORT_IN_BYTE(asp_func_acquire_read, asp_func_release_read, NULL, &player->cfg.in, 1024, ESP_GMF_MAX_DELAY);
                ESP_GMF_CHECK(TAG, in_port, {ret = ESP_GMF_ERR_MEMORY_LACK; goto __setup_pipe_err;}, "Failed to create in port");
                ret = esp_gmf_element_register_in_port((esp_gmf_element_handle_t)player->pipe->head_el, in_port);
                ESP_GMF_RET_ON_ERROR(TAG, ret, {esp_gmf_port_deinit(in_port); goto __setup_pipe_err;}, "Failed to register raw in port for head element, ret:%x", ret);
            }
        } else if ((in_io == NULL) || (strcasecmp(OBJ_GET_TAG(in_io), in_str) != 0)) {
            esp_gmf_io_handle_t new_io = NULL;

            ret = esp_gmf_pool_new_io(player->pool, in_str, ESP_GMF_IO_DIR_READER, &new_io);
            ESP_GMF_RET_ON_ERROR(TAG, ret, goto __setup_pipe_err, "Failed to create IN IO instance, ret:%x", ret);
            esp_gmf_pipeline_replace_in(player->pipe, new_io);
            if (in_io) {
                esp_gmf_obj_delete(in_io);
            }
            // aud_dec has a single in port. Drop the raw callback port too, when there is no previous IO.
            esp_gmf_element_unregister_in_port(player->pipe->head_el, NULL);
            esp_gmf_io_type_t io_type = 0;
            esp_gmf_io_get_type(new_io, &io_type);
            esp_gmf_port_handle_t in_port = NULL;
            if (io_type == ESP_GMF_IO_TYPE_BYTE) {
                in_port = NEW_ESP_GMF_PORT_IN_BYTE(esp_gmf_io_acquire_read, esp_gmf_io_release_read, NULL, new_io,
                                                   (ESP_GMF_ELEMENT_GET(player->pipe->head_el)->in_attr.data_size), ESP_GMF_MAX_DELAY);
            } else if (io_type == ESP_GMF_IO_TYPE_BLOCK) {
                in_port = NEW_ESP_GMF_PORT_IN_BLOCK(esp_gmf_io_acquire_read, esp_gmf_io_release_read, NULL, new_io,
                                                    (ESP_GMF_ELEMENT_GET(player->pipe->head_el)->in_attr.data_size), ESP_GMF_MAX_DELAY);
            } else {
                ESP_LOGE(TAG, "The IN type is incorrect,%d, [%p-%s]", io_type, new_io, OBJ_GET_TAG(new_io));
                ret = ESP_GMF_ERR_NOT_SUPPORT;
                goto __setup_pipe_err;
            }
            ESP_GMF_NULL_CHECK(TAG, in_port, {ret = ESP_GMF_ERR_MEMORY_LACK; goto __setup_pipe_err;});
            ret = esp_gmf_element_register_in_port((esp_gmf_element_handle_t)player->pipe->head_el, in_port);
            ESP_GMF_RET_ON_ERROR(TAG, ret, goto __setup_pipe_err, "Failed to register in port for head element, ret:%x", ret);
            ESP_LOGD(TAG, "TO link IN port, [%p-%s],new:%p", new_io, OBJ_GET_TAG(new_io), in_port);
        }
        if (ESP_GMF_ELEMENT_GET_OUT_PORT(player->pipe->last_el) == NULL) {
            esp_gmf_port_handle_t out_port = NEW_ESP_GMF_PORT_OUT_BYTE(asp_func_acquire_write, asp_func_release_write, NULL, &player->cfg.out, 2048, ESP_GMF_MAX_DELAY);
            ESP_GMF_CHECK(TAG, out_port, {ret = ESP_GMF_ERR_MEMORY_LACK; goto __setup_pipe_err;}, "Failed to create out port");
            ret = esp_gmf_pipeline_reg_el_port(player->pipe, OBJ_GET_TAG(player->pipe->last_el), ESP_GMF_IO_DIR_WRITER, out_port);
            ESP_GMF_RET_ON_ERROR(TAG, ret, {esp_gmf_port_deinit(out_port); goto __setup_pipe_err;}, "Failed to register out port for tail element, ret:%x", ret);
        }
    }
    esp_gmf_pipeline_bind_task(player->pipe, player->work_task);
    esp_gmf_element_handle_t dec_el = NULL;
    ret = esp_gmf_pipeline_get_el_by_name(player->pipe, "aud_dec", &dec_el);
    ESP_GMF_RET_ON_ERROR(TAG, ret, goto __setup_pipe_err, "There is no decoder in pipeline");
    if (music_info) {
        esp_gmf_info_sound_t info = {
            .sample_rates = music_info->sample_rate,
            .channels = music_info->channels,
            .bits = music_info->bits,
            .bitrate = music_info->bitrate,
        };
        esp_gmf_audio_helper_get_audio_type_by_uri(uri, &info.format_id);
        info.format_id = (info.format_id == 0) ? ASP_PREFER_FORMAT_ID : info.format_id;
        ESP_LOGI(TAG, "Reconfig decoder by music info, rate:%d, channels:%d, bits:%d, bitrate:%d", info.sample_rates, info.channels, info.bits, info.bitrate);
        ret = esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &info);
    } else {
        esp_gmf_info_sound_t info = {
            .sample_rates = 16000,
            .channels = 1,
            .bits = 16,
            .bitrate = 0,
        };
        esp_gmf_audio_helper_get_audio_type_by_uri(uri, &info.format_id);
        info.format_id = (info.format_id == 0) ? ASP_PREFER_FORMAT_ID : info.format_id;
        ret = esp_gmf_audio_dec_reconfig_by_sound_info(dec_el, &info);
    }
    ESP_GMF_RET_ON_ERROR(TAG, ret, goto __setup_pipe_err, "Failed to reconfig decoder, ret:%x, uri:%s", ret, uri);
    ret = esp_gmf_pipeline_set_in_uri(player->pipe, uri);
    ESP_GMF_RET_ON_ERROR(TAG, ret, goto __setup_pipe_err, "Failed set URI for in stream, ret:%x", ret);
    ret = esp_gmf_pipeline_loading_jobs(player->pipe);
    ESP_GMF_RET_ON_ERROR(TAG, ret, goto __setup_pipe_err, "Failed loading jobs for pipeline, ret:%x", ret);

__setup_pipe_err:
    return ret;

__setup_new_pipe_err:
    // Drop the half-built pipeline so that the next run creates it again
    esp_gmf_pipeline_destroy(player->pipe);
    player->pipe = NULL;
    return ret;
}

esp_gmf_err_t esp_audio_simple_player_new(esp_asp_cfg_t *cfg, esp_asp_handle_t *handle)
{
    ESP_GMF_NULL_CHECK(TAG, cfg, { return ESP_GMF_ERR_INVALID_ARG;});
    ESP_GMF_NULL_CHECK(TAG, cfg->out.cb, { return ESP_GMF_ERR_INVALID_ARG;});
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG;});
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)esp_gmf_oal_calloc(1, sizeof(esp_audio_simple_player_t));
    ESP_GMF_CHECK(TAG, player, return ESP_GMF_ERR_MEMORY_LACK, "No memory to create a new simple player");
    esp_gmf_pool_init(&player->pool);
    if (player->pool == NULL) {
        ESP_LOGE(TAG, "Failed to create the ASP pool");
        esp_gmf_oal_free(player);
        return ESP_GMF_ERR_MEMORY_LACK;
    }
    if (esp_asp_decoder_ref_count == 0){
        esp_audio_dec_register_default();
        esp_audio_simple_dec_register_default();
    }
    esp_asp_decoder_ref_count++;

    esp_gmf_err_t ret = asp_pool_register_audio(player);
    ESP_GMF_RET_ON_ERROR(TAG, ret, goto __new_player_err, "Failed to register audio elements, ret:%x", ret);
    ret = asp_pool_register_io(player);
    ESP_GMF_RET_ON_ERROR(TAG, ret, goto __new_player_err, "Failed to register IOs, ret:%x", ret);
    memcpy(&player->cfg, cfg, sizeof(player->cfg));
    player->task_cfg = (esp_gmf_task_cfg_t)DEFAULT_ESP_GMF_TASK_CONFIG();
    player->task_cfg.ctx = NULL;
    player->task_cfg.cb = NULL;
    if (cfg->task_stack > 0) {
        player->task_cfg.thread.stack = cfg->task_stack;
    }
    if (cfg->task_prio > 0) {
        player->task_cfg.thread.prio = cfg->task_prio;
    }
    player->task_cfg.thread.core = cfg->task_core;
    player->task_cfg.thread.stack_in_ext = cfg->task_stack_in_ext;
    player->wait_event = (void *)xEventGroupCreate();
    esp_gmf_task_init(&player->task_cfg, &player->work_task);
    if (player->work_task == NULL || player->wait_event == NULL) {
        ESP_LOGE(TAG, "No memory to create a new simple player");
        ret = ESP_GMF_ERR_MEMORY_LACK;
        goto __new_player_err;
    }
    esp_gmf_task_set_timeout(player->work_task, 5000);
    *handle = player;
    return ESP_GMF_ERR_OK;

__new_player_err:
    if (player->work_task) {
        esp_gmf_task_deinit(player->work_task);
    }
    if (player->wait_event) {
        vEventGroupDelete(player->wait_event);
    }
    esp_gmf_pool_deinit(player->pool);
    if (esp_asp_decoder_ref_count == 1) {
        esp_audio_dec_unregister_default();
        esp_audio_simple_dec_unregister_default();
    }
    esp_asp_decoder_ref_count--;
    esp_gmf_oal_free(player);
    return ret;
}

esp_gmf_err_t esp_audio_simple_player_set_event(esp_asp_handle_t handle, const esp_asp_event_func event_cb, void *ctx)
{
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG;});
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)handle;
    player->event_cb = event_cb;
    player->user_ctx = ctx;
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t simple_player_run(esp_asp_handle_t handle, const char *uri, esp_asp_music_info_t *music_info, bool to_end)
{
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG;});
    ESP_GMF_NULL_CHECK(TAG, uri, { return ESP_GMF_ERR_INVALID_ARG;});
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)handle;
    const char *play_mode = to_end ? "sync play" : "async play";
    if ((player->state == ESP_ASP_STATE_RUNNING) || (player->state == ESP_ASP_STATE_PAUSED)) {
        ESP_LOGE(TAG, "The player still running, call stop first on %s, st:%d", play_mode, player->state);
        return ESP_GMF_ERR_INVALID_STATE;
    }
    int ret = __setup_pipeline(player, uri, music_info);
    ESP_GMF_RET_ON_ERROR(TAG, ret, return ret, "Failed to setup pipeline on %s, ret:%x", play_mode, ret);
    if (player->cfg.prev) {
        ret = player->cfg.prev((esp_asp_handle_t)player, player->cfg.prev_ctx);
        ESP_GMF_RET_ON_ERROR(TAG, ret, return ret, "Failed to run previous action on %s, ret:%x", play_mode, ret);
    }
    player->state = ESP_ASP_STATE_NONE;
    esp_gmf_pipeline_set_event(player->pipe, _pipeline_event, player);
    xEventGroupClearBits(player->wait_event, ASP_PIPELINE_ERROR_BIT | ASP_PIPELINE_STOPPED_BIT | ASP_PIPELINE_FINISHED_BIT);
    ret = esp_gmf_pipeline_run(player->pipe);
    ESP_GMF_RET_ON_ERROR(TAG, ret, return ret, "Run pipeline failed on %s, ret: %x", play_mode, ret);
    if (!to_end) {
        return ret;
    }

    EventBits_t uxBits = xEventGroupWaitBits(player->wait_event, ASP_PIPELINE_ERROR_BIT | ASP_PIPELINE_STOPPED_BIT | ASP_PIPELINE_FINISHED_BIT,
                                             pdTRUE, pdFALSE, portMAX_DELAY);
    if (uxBits & ASP_PIPELINE_ERROR_BIT) {
        return ESP_GMF_ERR_FAIL;
    }
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t esp_audio_simple_player_run(esp_asp_handle_t handle, const char *uri, esp_asp_music_info_t *music_info)
{
    return simple_player_run(handle, uri, music_info, false);
}

esp_gmf_err_t esp_audio_simple_player_run_to_end(esp_asp_handle_t handle, const char *uri, esp_asp_music_info_t *music_info)
{
    return simple_player_run(handle, uri, music_info, true);
}

esp_gmf_err_t esp_audio_simple_player_stop(esp_asp_handle_t handle)
{
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG;});
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)handle;
    return esp_gmf_pipeline_stop(player->pipe);
}

esp_gmf_err_t esp_audio_simple_player_pause(esp_asp_handle_t handle)
{
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG;});
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)handle;
    return esp_gmf_pipeline_pause(player->pipe);
}

esp_gmf_err_t esp_audio_simple_player_resume(esp_asp_handle_t handle)
{
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG;});
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)handle;
    return esp_gmf_pipeline_resume(player->pipe);
}

esp_gmf_err_t esp_audio_simple_player_get_state(esp_asp_handle_t handle, esp_asp_state_t *state)
{
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG;});
    ESP_GMF_NULL_CHECK(TAG, state, { return ESP_GMF_ERR_INVALID_ARG;});
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)handle;
    *state = player->state;
    return ESP_GMF_ERR_OK;
}

const char *esp_audio_simple_player_state_to_str(esp_asp_state_t state)
{
    if (state >= ESP_ASP_STATE_NONE && state <= ESP_ASP_STATE_ERROR) {
        return esp_asp_state_strings[state];
    }
    return "UNKNOWN";  // Handle invalid state
}

esp_gmf_err_t esp_audio_simple_player_destroy(esp_asp_handle_t handle)
{
    ESP_GMF_NULL_CHECK(TAG, handle, { return ESP_GMF_ERR_INVALID_ARG;});
    esp_audio_simple_player_t *player = (esp_audio_simple_player_t *)handle;
    if ((player->state == ESP_ASP_STATE_RUNNING) || (player->state == ESP_ASP_STATE_PAUSED)) {
        ESP_LOGW(TAG, "The player still running, call stop first, st: % d", player->state);
    }
    if (player->pipe && player->pipe->thread) {
        esp_gmf_err_t ret = esp_gmf_pipeline_stop(player->pipe);
        if (ret != ESP_GMF_ERR_OK) {
            ESP_LOGW(TAG, "Failed to stop the player before destroy, ret:%x", ret);
        }
    }
    esp_gmf_task_deinit(player->work_task);
    esp_gmf_pipeline_destroy(player->pipe);
    esp_gmf_pool_deinit(player->pool);
    if (player->wait_event) {
        vEventGroupDelete(player->wait_event);
    }
    // Unregister the default decoders only after the worker and all decoder instances are gone
    if (esp_asp_decoder_ref_count == 1) {
        esp_audio_dec_unregister_default();
        esp_audio_simple_dec_unregister_default();
    }
    esp_asp_decoder_ref_count--;
    esp_gmf_oal_free(player);

    return ESP_GMF_ERR_OK;
}
