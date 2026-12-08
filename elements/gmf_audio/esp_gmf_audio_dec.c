/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>
#include "esp_log.h"
#include "esp_gmf_oal_mem.h"
#include "esp_gmf_err.h"
#include "esp_gmf_audio_dec.h"
#include "esp_audio_types.h"
#include "esp_audio_simple_dec_default.h"
#include "gmf_audio_common.h"
#include "esp_gmf_cap.h"
#include "esp_fourcc.h"
#include "esp_gmf_caps_def.h"
#include "esp_gmf_audio_methods_def.h"
#include "esp_gmf_audio_element.h"
#include "esp_es_parse_types.h"
#include "esp_gmf_audio_helper.h"
#include "esp_gmf_oal_mutex.h"

#define DEFAULT_DEC_OUTPUT_BUFFER_SIZE  (1024)
#define SIMPLE_DEC_MIN_DETECT_TYPE_SIZE (10)
#define TS_PACKET_SYNC_BYTE             (0x47)
#define TS_PACKET_BYTE                  (188)
#define MATCH_HEADER(buf, offset, str)  (memcmp(buf + offset, str, sizeof(str) - 1) == 0)

#define AUDIO_DEC_INIT_SUBCFG_IF_NULL(cfg_type, cfg_var, default_cfg, err_msg) do {     \
    if ((dec_cfg)->dec_cfg == NULL) {                                                   \
        cfg_type cfg_var = default_cfg;                                                 \
        esp_gmf_err_t ret = audio_dec_set_subcfg(dec_cfg, &cfg_var, sizeof(cfg_type));  \
        ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, err_msg);                           \
    }                                                                                   \
} while (0)

/**
 * @brief  Audio simple decoder context in GMF
 */
typedef struct {
    esp_gmf_audio_element_t        parent;            /*!< The GMF audio decoder handle */
    esp_audio_simple_dec_handle_t  dec_hd;            /*!< The audio simple decoder handle */
    esp_audio_simple_dec_raw_t     in_data;           /*!< The audio simple decoder input data handle */
    esp_audio_simple_dec_out_t     out_data;          /*!< The audio simple decoder output data handle */
    int32_t                        buf_size;          /*!< The size of decoder out buffer */
    esp_gmf_payload_t             *in_load;           /*!< The input payload */
    uint64_t                       pts;               /*!< Audio pts */
    bool                           is_opened;         /*!< Whether the decoder is opened */
    bool                           need_reopen : 1;   /*!< Whether need to reopen.
                                                           True: Execute the close function first, then execute the open function.
                                                           False: Do nothing. */
} esp_gmf_audio_dec_t;

static const char *TAG = "ESP_GMF_ASMP_DEC";

static inline bool audio_check_with_parser(const uint8_t *buf, uint32_t buf_len, esp_es_parse_type_t type)
{
    extern esp_es_parse_func_t esp_es_parse_get_default(esp_es_parse_type_t parse_type);
    esp_es_parse_func_t parser = esp_es_parse_get_default(type);
    if (!parser) {
        return false;
    }
    esp_es_parse_raw_t in = {
        .buffer = (uint8_t *)buf,
        .len = buf_len,
        .bos = false,
    };
    esp_es_parse_frame_info_t info = {0};
    return ((parser(&in, &info) == ESP_ES_PARSE_ERR_OK) && (info.frame_size != 0));
}

static inline bool audio_dec_check_type(const uint8_t *buf, uint32_t buf_len, esp_audio_simple_dec_type_t dec_type)
{
    switch (dec_type) {
        case ESP_AUDIO_SIMPLE_DEC_TYPE_AMRNB:
            return MATCH_HEADER(buf, 0, "#!AMR\n");
        case ESP_AUDIO_SIMPLE_DEC_TYPE_AMRWB:
            return MATCH_HEADER(buf, 0, "#!AMR-WB\n");
        case ESP_AUDIO_SIMPLE_DEC_TYPE_WAV:
            return MATCH_HEADER(buf, 0, "RIFF");
        case ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC:
            return MATCH_HEADER(buf, 0, "fLaC");
        case ESP_AUDIO_SIMPLE_DEC_TYPE_M4A:
            return MATCH_HEADER(buf, 4, "ftyp");
        case ESP_AUDIO_SIMPLE_DEC_TYPE_TS:
            if (buf[0] == TS_PACKET_SYNC_BYTE) {
                if (buf_len > TS_PACKET_BYTE) {
                    return (buf[TS_PACKET_BYTE] == TS_PACKET_SYNC_BYTE);
                } else {
                    return false;
                }
            }
            return false;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_OGG:
            return MATCH_HEADER(buf, 0, "OggS");
        case ESP_AUDIO_SIMPLE_DEC_TYPE_AAC:
            return audio_check_with_parser(buf, buf_len, ESP_ES_PARSE_TYPE_AAC);
        case ESP_AUDIO_SIMPLE_DEC_TYPE_MP3:
            if (MATCH_HEADER(buf, 0, "ID3")) {
                return true;
            }
            return audio_check_with_parser(buf, buf_len, ESP_ES_PARSE_TYPE_MP3);
        default:
            return false;
    }
}

static inline esp_audio_simple_dec_type_t audio_dec_detect_type(const uint8_t *buf, uint32_t buf_len, esp_audio_simple_dec_type_t probe_type)
{
    if (buf == NULL || buf_len < SIMPLE_DEC_MIN_DETECT_TYPE_SIZE) {
        ESP_LOGW(TAG, "Detect buffer is NULL or too small to detect audio type, use default type: %d, buf: %p, buf_len: %ld", probe_type, buf, buf_len);
        return probe_type;
    }
    if (audio_dec_check_type(buf, buf_len, probe_type)) {
        return probe_type;
    }
    bool is_first_detect = true;
    while (1) {
        if (buf_len < SIMPLE_DEC_MIN_DETECT_TYPE_SIZE) {
            break;
        }
        for (int i = 0; i < sizeof(esp_gmf_audio_containers) / sizeof(esp_gmf_audio_containers[0]); i++) {
            if (probe_type == esp_gmf_audio_containers[i]) {
                if (is_first_detect) {
                    is_first_detect = false;
                    continue;
                }
            }
            if (audio_dec_check_type(buf, buf_len, esp_gmf_audio_containers[i])) {
                return esp_gmf_audio_containers[i];
            }
        }
        buf++;
        buf_len--;
    }
    ESP_LOGW(TAG, "Not found decoder type, use default type: %d", probe_type);
    return probe_type;
}

static esp_gmf_err_t _dec_caps_iter_fun(uint32_t attr_index, esp_gmf_cap_attr_t *attr)
{
    switch (attr_index) {
        case 0: {
            const static uint32_t support_dec_type[] = {ESP_FOURCC_MP3, ESP_FOURCC_AAC, ESP_FOURCC_OPUS, ESP_FOURCC_FLAC, ESP_FOURCC_AMRNB, ESP_FOURCC_AMRWB, ESP_FOURCC_ALAC,
                                                        ESP_FOURCC_M4A, ESP_FOURCC_ALAW, ESP_FOURCC_ULAW, ESP_FOURCC_LC3, ESP_FOURCC_SBC, ESP_FOURCC_PCM,
                                                        ESP_FOURCC_VORBIS, ESP_FOURCC_OGG, ESP_FOURCC_G722,
                                                        ESP_FOURCC_G726, ESP_FOURCC_MS_ADPCM};
            ESP_GMF_CAP_ATTR_SET_DISCRETE(attr, ESP_FOURCC_TO_INT('T', 'Y', 'P', 'E'), (uint32_t *)&support_dec_type,
                                          sizeof(support_dec_type) / sizeof(uint32_t), sizeof(uint32_t));
            break;
        }
        default:
            attr->prop_type = ESP_GMF_PROP_TYPE_NONE;
            return ESP_GMF_ERR_NOT_SUPPORT;
    }
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t __audio_dec_reconfig(esp_gmf_element_handle_t handle, esp_gmf_args_desc_t *arg_desc,
                                          uint8_t *buf, int buf_len)
{
    ESP_GMF_NULL_CHECK(TAG, buf, return ESP_GMF_ERR_INVALID_ARG);
    esp_audio_simple_dec_cfg_t *config = (esp_audio_simple_dec_cfg_t *)buf;
    return esp_gmf_audio_dec_reconfig(handle, config);
}

static esp_gmf_err_t __audio_dec_reconfig_by_sound_info(esp_gmf_element_handle_t handle, esp_gmf_args_desc_t *arg_desc,
                                                        uint8_t *buf, int buf_len)
{
    ESP_GMF_NULL_CHECK(TAG, buf, return ESP_GMF_ERR_INVALID_ARG);
    esp_gmf_info_sound_t *snd_info = (esp_gmf_info_sound_t *)buf;
    return esp_gmf_audio_dec_reconfig_by_sound_info(handle, snd_info);
}

static inline esp_gmf_err_t dupl_esp_audio_simple_cfg(esp_audio_simple_dec_cfg_t *config, esp_audio_simple_dec_cfg_t **new_config)
{
    void *sub_cfg = NULL;
    *new_config = esp_gmf_oal_calloc(1, sizeof(*config));
    ESP_GMF_MEM_VERIFY(TAG, *new_config, {return ESP_GMF_ERR_MEMORY_LACK;}, "audio simple decoder configuration", sizeof(*config));
    memcpy(*new_config, config, sizeof(*config));
    if (config->dec_cfg && (config->cfg_size > 0)) {
        sub_cfg = esp_gmf_oal_calloc(1, config->cfg_size);
        ESP_GMF_MEM_VERIFY(TAG, sub_cfg, {esp_gmf_oal_free(*new_config); return ESP_GMF_ERR_MEMORY_LACK;},
                           "decoder configuration", config->cfg_size);
        memcpy(sub_cfg, config->dec_cfg, config->cfg_size);
        (*new_config)->dec_cfg = sub_cfg;
    }
    return ESP_GMF_JOB_ERR_OK;
}

static esp_gmf_err_t audio_dec_set_subcfg(esp_audio_simple_dec_cfg_t *dec_cfg, void *sub_cfg, int32_t sub_cfg_sz)
{
    dec_cfg->dec_cfg = esp_gmf_oal_calloc(1, sub_cfg_sz);
    ESP_GMF_MEM_CHECK(TAG, dec_cfg->dec_cfg, return ESP_GMF_ERR_MEMORY_LACK;);
    dec_cfg->cfg_size = sub_cfg_sz;
    memcpy(dec_cfg->dec_cfg, sub_cfg, sub_cfg_sz);
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t audio_dec_reconfig_dec_by_sound_info(esp_gmf_element_handle_t handle, esp_gmf_info_sound_t *info)
{
    esp_audio_simple_dec_cfg_t *dec_cfg = (esp_audio_simple_dec_cfg_t *)OBJ_GET_CFG(handle);
    if (dec_cfg == NULL) {
        dec_cfg = esp_gmf_oal_calloc(1, sizeof(esp_audio_simple_dec_cfg_t));
        ESP_GMF_MEM_VERIFY(TAG, dec_cfg, return ESP_GMF_ERR_MEMORY_LACK, "audio simple decoder configuration", sizeof(esp_audio_simple_dec_cfg_t));
        esp_gmf_obj_set_config(handle, dec_cfg, sizeof(esp_audio_simple_dec_cfg_t));
    }
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    bool same_type = (info->format_id == dec_cfg->dec_type) ? (true) : (false);
    dec_cfg->dec_type = info->format_id;
    // free sub cfg first
    if (dec_cfg->dec_cfg && (same_type == false)) {
        esp_gmf_oal_free(dec_cfg->dec_cfg);
        dec_cfg->dec_cfg = NULL;
        dec_cfg->cfg_size = 0;
    }
    switch (info->format_id) {
        case ESP_AUDIO_SIMPLE_DEC_TYPE_MP3:
        case ESP_AUDIO_SIMPLE_DEC_TYPE_AMRWB:
        case ESP_AUDIO_SIMPLE_DEC_TYPE_AMRNB:
        case ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC:
        case ESP_AUDIO_SIMPLE_DEC_TYPE_WAV:
        case ESP_AUDIO_SIMPLE_DEC_TYPE_M4A:
        case ESP_AUDIO_SIMPLE_DEC_TYPE_TS:
        case ESP_AUDIO_SIMPLE_DEC_TYPE_OGG:
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_AAC:
            if (dec_cfg->dec_cfg == NULL) {
                esp_aac_dec_cfg_t aac_cfg = {
                    .no_adts_header = false,
                    .aac_plus_enable = true,
                };
                ret = audio_dec_set_subcfg(dec_cfg, &aac_cfg, sizeof(esp_aac_dec_cfg_t));
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to set AAC decoder configuration");
            }
            esp_aac_dec_cfg_t *aac_cfg = (esp_aac_dec_cfg_t *)dec_cfg->dec_cfg;
            aac_cfg->sample_rate = info->sample_rates;
            aac_cfg->channel = info->channels;
            aac_cfg->bits_per_sample = info->bits;
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_RAW_OPUS:
            if (dec_cfg->dec_cfg == NULL) {
                esp_opus_dec_cfg_t opus_cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
                opus_cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_20_MS;
                ret = audio_dec_set_subcfg(dec_cfg, &opus_cfg, sizeof(esp_opus_dec_cfg_t));
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to set OPUS decoder configuration");
            }
            esp_opus_dec_cfg_t *opus_cfg = (esp_opus_dec_cfg_t *)dec_cfg->dec_cfg;
            opus_cfg->channel = info->channels;
            opus_cfg->sample_rate = info->sample_rates;
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_PCM:
            AUDIO_DEC_INIT_SUBCFG_IF_NULL(esp_pcm_dec_cfg_t, pcm_cfg, ESP_PCM_DEC_CONFIG_DEFAULT(),
                                          "Failed to set PCM decoder configuration");
            esp_pcm_dec_cfg_t *pcm_cfg = (esp_pcm_dec_cfg_t *)dec_cfg->dec_cfg;
            pcm_cfg->sample_rate = info->sample_rates;
            pcm_cfg->channel = info->channels;
            pcm_cfg->bits_per_sample = info->bits;
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_G711A:
        case ESP_AUDIO_SIMPLE_DEC_TYPE_G711U:
            AUDIO_DEC_INIT_SUBCFG_IF_NULL(esp_g711_dec_cfg_t, g711_cfg, ESP_G711_DEC_CONFIG_DEFAULT(),
                                          "Failed to set G711 decoder configuration");
            esp_g711_dec_cfg_t *g711_cfg = (esp_g711_dec_cfg_t *)dec_cfg->dec_cfg;
            g711_cfg->channel = info->channels;
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_ADPCM:
            AUDIO_DEC_INIT_SUBCFG_IF_NULL(esp_adpcm_dec_cfg_t, adpcm_cfg, ESP_ADPCM_DEC_CONFIG_DEFAULT(),
                                          "Failed to set ADPCM decoder configuration");
            esp_adpcm_dec_cfg_t *adpcm_cfg = (esp_adpcm_dec_cfg_t *)dec_cfg->dec_cfg;
            adpcm_cfg->bits_per_sample = 4;
            adpcm_cfg->channel = info->channels;
            adpcm_cfg->sample_rate = info->sample_rates;
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_SBC:
            if (dec_cfg->dec_cfg == NULL) {
                esp_sbc_dec_cfg_t sbc_cfg = {
                    .sbc_mode = ESP_SBC_MODE_STD,
                    .ch_num = 2,
                    .enable_plc = false,
                };
                ret = audio_dec_set_subcfg(dec_cfg, &sbc_cfg, sizeof(esp_sbc_dec_cfg_t));
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to set SBC decoder configuration");
            }
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_LC3:
            AUDIO_DEC_INIT_SUBCFG_IF_NULL(esp_lc3_dec_cfg_t, lc3_cfg, ESP_LC3_DEC_CONFIG_DEFAULT(),
                                          "Failed to set LC3 decoder configuration");
            esp_lc3_dec_cfg_t *lc3_cfg = (esp_lc3_dec_cfg_t *)dec_cfg->dec_cfg;
            lc3_cfg->channel = info->channels;
            lc3_cfg->sample_rate = info->sample_rates;
            lc3_cfg->bits_per_sample = info->bits;
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_VORBIS:
            AUDIO_DEC_INIT_SUBCFG_IF_NULL(esp_vorbis_dec_cfg_t, vorbis_cfg, ESP_VORBIS_DEC_CONFIG_DEFAULT(),
                                          "Failed to set VORBIS decoder configuration");
            esp_vorbis_dec_cfg_t *vorbis_cfg = (esp_vorbis_dec_cfg_t *)dec_cfg->dec_cfg;
            if (vorbis_cfg->info_header == NULL || vorbis_cfg->info_size == 0 || vorbis_cfg->setup_header == NULL || vorbis_cfg->setup_size == 0) {
                ESP_LOGW(TAG, "VORBIS decoder initialized with default config. Please use `esp_gmf_audio_dec_reconfig` to set VORBIS configuration for successful decoding");
            }
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_ALAC:
            AUDIO_DEC_INIT_SUBCFG_IF_NULL(esp_alac_dec_cfg_t, alac_cfg, ESP_ALAC_DEC_CONFIG_DEFAULT(),
                                          "Failed to set ALAC decoder configuration");
            esp_alac_dec_cfg_t *alac_cfg = (esp_alac_dec_cfg_t *)dec_cfg->dec_cfg;
            if (alac_cfg->codec_spec_info == NULL || alac_cfg->spec_info_len == 0) {
                ESP_LOGW(TAG, "ALAC decoder initialized with default config. Please use `esp_gmf_audio_dec_reconfig` to set ALAC configuration for successful decoding");
            }
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_G722:
            if (dec_cfg->dec_cfg == NULL) {
                esp_g722_dec_cfg_t g722_cfg = {
                    .sample_rate = 16000,
                    .bitrate = 64000,
                    .packed = true,
                };
                ret = audio_dec_set_subcfg(dec_cfg, &g722_cfg, sizeof(esp_g722_dec_cfg_t));
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to set G722 decoder configuration");
            }
            esp_g722_dec_cfg_t *g722_cfg = (esp_g722_dec_cfg_t *)dec_cfg->dec_cfg;
            g722_cfg->sample_rate = info->sample_rates > 0 ? info->sample_rates : g722_cfg->sample_rate;
            if (info->bitrate > 0) {
                g722_cfg->bitrate = info->bitrate;
            }
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_G726:
            if (dec_cfg->dec_cfg == NULL) {
                esp_g726_dec_cfg_t g726_cfg = {
                    .sample_rate = 8000,
                    .bitrate = 32000,
                    .packed = true,
                };
                ret = audio_dec_set_subcfg(dec_cfg, &g726_cfg, sizeof(esp_g726_dec_cfg_t));
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to set G726 decoder configuration");
            }
            esp_g726_dec_cfg_t *g726_cfg = (esp_g726_dec_cfg_t *)dec_cfg->dec_cfg;
            g726_cfg->sample_rate = info->sample_rates > 0 ? info->sample_rates : g726_cfg->sample_rate;
            if (info->bitrate > 0) {
                g726_cfg->bitrate = info->bitrate;
            }
            break;
        case ESP_AUDIO_SIMPLE_DEC_TYPE_MS_ADPCM:
            if (dec_cfg->dec_cfg == NULL) {
                esp_ms_adpcm_dec_cfg_t ms_adpcm_cfg = {
                    .sample_rate = 16000,
                    .channel = ESP_AUDIO_MONO,
                    .bits_per_sample = 4,
                    .block_size = 256,
                };
                ret = audio_dec_set_subcfg(dec_cfg, &ms_adpcm_cfg, sizeof(esp_ms_adpcm_dec_cfg_t));
                ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to set MS-ADPCM decoder configuration");
            }
            esp_ms_adpcm_dec_cfg_t *ms_adpcm_cfg = (esp_ms_adpcm_dec_cfg_t *)dec_cfg->dec_cfg;
            if (info->sample_rates > 0) {
                ms_adpcm_cfg->sample_rate = info->sample_rates;
            }
            if (info->channels > 0) {
                ms_adpcm_cfg->channel = info->channels;
            }
            break;
        default:
            dec_cfg->dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
            ESP_LOGW(TAG, "Not support for simple decoder type %ld", info->format_id);
            return ESP_GMF_ERR_NOT_SUPPORT;
    }
    ESP_LOGD(TAG, "The new dec type is %d", dec_cfg->dec_type);
    return ESP_GMF_ERR_OK;
}

static inline void free_esp_audio_simple_cfg(esp_audio_simple_dec_cfg_t *config)
{
    if (config) {
        if (config->dec_cfg) {
            esp_gmf_oal_free(config->dec_cfg);
            config->cfg_size = 0;
        }
        esp_gmf_oal_free(config);
    }
}

static esp_gmf_err_t esp_gmf_audio_dec_new(void *cfg, esp_gmf_obj_handle_t *handle)
{
    return esp_gmf_audio_dec_init((esp_audio_simple_dec_cfg_t *)cfg, (esp_gmf_element_handle_t *)handle);
}

static esp_gmf_job_err_t esp_gmf_audio_dec_open(esp_gmf_element_handle_t self, void *para)
{
    esp_gmf_audio_dec_t *audio_dec = (esp_gmf_audio_dec_t *)self;
    esp_audio_simple_dec_cfg_t *dec_cfg = (esp_audio_simple_dec_cfg_t *)OBJ_GET_CFG(self);
    ESP_GMF_NULL_CHECK(TAG, dec_cfg, return ESP_GMF_ERR_FAIL);
    esp_gmf_job_err_t ret = ESP_GMF_JOB_ERR_OK;
    esp_gmf_oal_mutex_lock(ESP_GMF_ELEMENT_GET(self)->lock);
    // If the decoder is a frame decoder, no need to probe type, open it directly
    if ((esp_gmf_audio_helper_is_frame_dec(dec_cfg->dec_type) || dec_cfg->use_frame_dec == true) &&
        (audio_dec->is_opened == false)) {
        esp_audio_simple_dec_open(dec_cfg, &audio_dec->dec_hd);
        ESP_GMF_CHECK(TAG, audio_dec->dec_hd, {ret = ESP_GMF_JOB_ERR_FAIL; goto __aud_dec_open_exit;}, "Failed to open simple decoder handle");
        audio_dec->is_opened = true;
    }
    esp_gmf_port_enable_payload_share(ESP_GMF_ELEMENT_GET(self)->in, false);
    audio_dec->buf_size = DEFAULT_DEC_OUTPUT_BUFFER_SIZE;
    audio_dec->need_reopen = false;
__aud_dec_open_exit:
    esp_gmf_oal_mutex_unlock(ESP_GMF_ELEMENT_GET(self)->lock);
    ESP_LOGD(TAG, "Open, el: %p, cfg: %p, type: %s", self, dec_cfg, esp_audio_simple_dec_get_name(dec_cfg->dec_type));
    return ret;
}

static esp_gmf_job_err_t esp_gmf_audio_dec_close(esp_gmf_element_handle_t self, void *para)
{
    ESP_LOGD(TAG, "Closed, %p", self);
    esp_gmf_audio_dec_t *audio_dec = (esp_gmf_audio_dec_t *)self;
    esp_gmf_oal_mutex_lock(ESP_GMF_ELEMENT_GET(self)->lock);
    if (audio_dec->dec_hd != NULL) {
        esp_audio_simple_dec_close(audio_dec->dec_hd);
        audio_dec->is_opened = false;
        audio_dec->dec_hd = NULL;
    }
    esp_gmf_oal_mutex_unlock(ESP_GMF_ELEMENT_GET(self)->lock);
    audio_dec->pts = 0;
    esp_gmf_info_sound_t snd_info = {0};
    audio_dec->in_load = NULL;
    audio_dec->in_data.len = 0;
    esp_gmf_audio_el_set_snd_info(self, &snd_info);
    return ESP_GMF_ERR_OK;
}

static esp_gmf_job_err_t esp_gmf_audio_dec_process(esp_gmf_element_handle_t self, void *para)
{
    esp_gmf_port_t *in_port = ESP_GMF_ELEMENT_GET(self)->in;
    esp_gmf_port_t *out = ESP_GMF_ELEMENT_GET(self)->out;
    esp_audio_err_t ret = ESP_AUDIO_ERR_OK;
    esp_gmf_job_err_t out_len = ESP_GMF_JOB_ERR_OK;
    esp_gmf_err_io_t load_ret = ESP_GMF_IO_OK;
    esp_gmf_audio_dec_t *audio_dec = (esp_gmf_audio_dec_t *)self;
    esp_gmf_payload_t *out_load = NULL;
    esp_audio_simple_dec_info_t dec_info = {0};
    esp_gmf_info_sound_t snd_info = {0};
    if (audio_dec->in_data.len == 0) {
        load_ret = esp_gmf_port_acquire_in(in_port, &audio_dec->in_load, ESP_GMF_ELEMENT_GET(audio_dec)->in_attr.data_size, in_port->wait_ticks);
        ESP_GMF_PORT_ACQUIRE_IN_CHECK(TAG, load_ret, out_len, {goto __aud_proc_release;});
        audio_dec->in_data.buffer = audio_dec->in_load->buf;
        audio_dec->in_data.len = audio_dec->in_load->valid_size;
        audio_dec->in_data.consumed = 0;
        audio_dec->in_data.eos = audio_dec->in_load->is_done;
        audio_dec->in_data.frame_recover = (audio_dec->in_load->meta_flag & ESP_GMF_META_FLAG_AUD_RECOVERY_PLC) ? 1 : 0;
        if (audio_dec->in_load->pts != 0) {
            audio_dec->pts = audio_dec->in_load->pts;
        }
    }
    if (audio_dec->is_opened == false && audio_dec->in_data.len > 0) {
        esp_audio_simple_dec_cfg_t *dec_cfg = (esp_audio_simple_dec_cfg_t *)OBJ_GET_CFG(self);
        esp_audio_simple_dec_type_t dec_type = audio_dec_detect_type(audio_dec->in_data.buffer, audio_dec->in_data.len, dec_cfg->dec_type);
        if (dec_type != ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
            if (dec_cfg->dec_type != dec_type) {
                esp_gmf_info_sound_t aud_info = {
                    .format_id = dec_type,
                };
                audio_dec_reconfig_dec_by_sound_info(self, &aud_info);
                dec_cfg = (esp_audio_simple_dec_cfg_t *)OBJ_GET_CFG(self);
            }
            ESP_LOGD(TAG, "Detected audio type: %s", esp_audio_simple_dec_get_name(dec_cfg->dec_type));
            esp_audio_simple_dec_open(dec_cfg, &audio_dec->dec_hd);
            ESP_GMF_CHECK(TAG, audio_dec->dec_hd, {return ESP_GMF_JOB_ERR_FAIL;}, "Failed to open simple decoder handle");
            audio_dec->is_opened = true;
        } else {
            ESP_LOGE(TAG, "Failed to detect decoder type");
            out_len = ESP_GMF_JOB_ERR_FAIL;
            goto __aud_proc_release;
        }
    }
    ESP_LOGV(TAG, "Read, in_len: %ld, done: %d\r\n", audio_dec->in_data.len, audio_dec->in_load ? audio_dec->in_load->is_done : -1);
    load_ret = esp_gmf_port_acquire_out(out, &out_load, audio_dec->buf_size, ESP_GMF_MAX_DELAY);
    ESP_GMF_PORT_ACQUIRE_OUT_CHECK(TAG, load_ret, out_len, {goto __aud_proc_release;});
    out_load->valid_size = 0;
    audio_dec->out_data.buffer = out_load->buf;
    audio_dec->out_data.len = out_load->buf_length;
    if (audio_dec->in_data.len == 0) {
        if (audio_dec->in_load->is_done == true) {
            out_len = ESP_GMF_JOB_ERR_DONE;
            out_load->is_done = audio_dec->in_load->is_done;
            ESP_LOGD(TAG, "Return done, line:%d", __LINE__);
            goto __aud_proc_release;
        } else {
            out_len = ESP_GMF_JOB_ERR_CONTINUE;
            ESP_LOGD(TAG, "Return Continue, size:%d", audio_dec->in_load->valid_size);
            goto __aud_proc_release;
        }
    }
    if (audio_dec->need_reopen) {
        if (audio_dec->dec_hd != NULL) {
            esp_audio_simple_dec_close(audio_dec->dec_hd);
            esp_audio_simple_dec_cfg_t *dec_cfg = (esp_audio_simple_dec_cfg_t *)OBJ_GET_CFG(self);
            esp_audio_simple_dec_open(dec_cfg, &audio_dec->dec_hd);
            ESP_GMF_CHECK(TAG, audio_dec->dec_hd, {return ESP_GMF_JOB_ERR_FAIL;}, "Failed to reopen simple decoder handle");
            audio_dec->need_reopen = false;
        }
    }
    while (1) {
        audio_dec->out_data.decoded_size = 0;
        ret = esp_audio_simple_dec_process(audio_dec->dec_hd, &audio_dec->in_data, &audio_dec->out_data);
        if (ret != ESP_AUDIO_ERR_OK && ret != ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
            ESP_LOGE(TAG, "Failed to decode data, ret: %d", ret);
            out_len = ESP_GMF_JOB_ERR_FAIL;
            goto __aud_proc_release;
        }
        if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
            load_ret = esp_gmf_port_release_out(out, out_load, out->wait_ticks);
            ESP_GMF_PORT_RELEASE_OUT_CHECK(TAG, load_ret, out_len, {goto __aud_proc_release;});
            load_ret = esp_gmf_port_acquire_out(out, &out_load, audio_dec->out_data.needed_size, ESP_GMF_MAX_DELAY);
            ESP_GMF_PORT_ACQUIRE_OUT_CHECK(TAG, load_ret, out_len, {goto __aud_proc_release;});
            ESP_LOGW(TAG, "Not enough memory for out, need:%d, old: %ld, new: %d", (int)audio_dec->out_data.needed_size,
                     audio_dec->out_data.len, out_load->buf_length);
            audio_dec->out_data.buffer = out_load->buf;
            audio_dec->out_data.len = out_load->buf_length;
            audio_dec->buf_size = audio_dec->out_data.needed_size;
            continue;
        }
        if (audio_dec->in_data.consumed <= audio_dec->in_data.len) {
            audio_dec->in_data.buffer += audio_dec->in_data.consumed;
            audio_dec->in_data.len -= audio_dec->in_data.consumed;
        }
        ESP_LOGV(TAG, "Dec, out len: %ld, need: %ld, in len: %ld, consumed: %ld, dec: %ld",
                 audio_dec->out_data.len, audio_dec->out_data.needed_size,
                 audio_dec->in_data.len, audio_dec->in_data.consumed, audio_dec->out_data.decoded_size);
        ESP_LOGV(TAG, "buf: %p, sz: %d, dec: %ld", out_load->buf, out_load->valid_size, audio_dec->out_data.decoded_size);
        if (audio_dec->out_data.decoded_size > 0) {
            esp_audio_simple_dec_get_info(audio_dec->dec_hd, &dec_info);
            if (dec_info.sample_rate == 0 || dec_info.channel == 0 || dec_info.bits_per_sample == 0) {
                ESP_LOGW(TAG, "Invalid audio info after decode, drop frame: rate:%ld, ch:%d, bits:%d",
                         dec_info.sample_rate, dec_info.channel, dec_info.bits_per_sample);
                if (audio_dec->in_data.len > 0) {
                    continue;
                }
                if (audio_dec->in_load && audio_dec->in_load->is_done) {
                    out_load->is_done = audio_dec->in_load->is_done;
                    out_len = ESP_GMF_JOB_ERR_DONE;
                } else {
                    out_len = ESP_GMF_JOB_ERR_CONTINUE;
                }
                break;
            }
            esp_gmf_audio_el_get_snd_info(self, &snd_info);
            if (snd_info.sample_rates != dec_info.sample_rate
                || snd_info.channels != dec_info.channel
                || snd_info.bits != dec_info.bits_per_sample) {
                ESP_LOGD(TAG, "NOTIFY Info, rate: %d, bits: %d, ch: %d --> rate: %ld, bits: %d, ch: %d",
                         snd_info.sample_rates, snd_info.bits, snd_info.channels, dec_info.sample_rate, dec_info.bits_per_sample, dec_info.channel);
                GMF_AUDIO_UPDATE_SND_INFO(self, dec_info.sample_rate, dec_info.bits_per_sample, dec_info.channel);
            }
            out_load->valid_size = audio_dec->out_data.decoded_size;
            out_load->pts = audio_dec->pts;
            audio_dec->pts += GMF_AUDIO_CALC_PTS(out_load->valid_size, dec_info.sample_rate, dec_info.channel, dec_info.bits_per_sample);
            esp_gmf_audio_el_update_file_pos(self, out_load->valid_size);
            if (audio_dec->in_load != NULL && audio_dec->in_data.len > 0) {
                ESP_LOGD(TAG, "Return truncate, in len:%ld", audio_dec->in_data.len);
                out_len = ESP_GMF_JOB_ERR_TRUNCATE;
                goto __aud_proc_release;
            }
            out_load->is_done = audio_dec->in_load->is_done;
            if (out_load->is_done) {
                out_len = ESP_GMF_JOB_ERR_DONE;
            }
        } else {
            if (audio_dec->in_data.len > 0) {
                continue;
            }
            if (audio_dec->in_load && audio_dec->in_load->is_done) {
                out_load->is_done = audio_dec->in_load->is_done;
                ESP_LOGD(TAG, "Return done, line:%d", __LINE__);
                out_len = ESP_GMF_JOB_ERR_DONE;
            } else {
                ESP_LOGD(TAG, "Return Continue, in len:%ld", audio_dec->in_data.len);
                out_len = ESP_GMF_JOB_ERR_CONTINUE;
            }
        }
        ESP_LOGV(TAG, "Release IN, in_len: %ld, done: %d, decoded_size: %ld",
                 audio_dec->in_data.len, audio_dec->in_load ? audio_dec->in_load->is_done : -1, audio_dec->out_data.decoded_size);
        break;
    }
__aud_proc_release:
    if (out_load != NULL) {
        load_ret = esp_gmf_port_release_out(out, out_load, out->wait_ticks);
        if ((load_ret < ESP_GMF_IO_OK) && (load_ret != ESP_GMF_IO_ABORT)) {
            ESP_LOGE(TAG, "OUT port release error, ret:%d", load_ret);
            out_len = ESP_GMF_JOB_ERR_FAIL;
        }
    }
    // If decoding fails or there is no data on input side, release input port
    if ((out_len == ESP_GMF_JOB_ERR_FAIL) || (audio_dec->in_load && (audio_dec->in_data.len == 0))) {
        load_ret = esp_gmf_port_release_in(in_port, audio_dec->in_load, ESP_GMF_MAX_DELAY);
        if ((load_ret < ESP_GMF_IO_OK) && (load_ret != ESP_GMF_IO_ABORT)) {
            ESP_LOGE(TAG, "IN port release error, ret:%d", load_ret);
            out_len = ESP_GMF_JOB_ERR_FAIL;
        }
        audio_dec->in_load = NULL;
    }
    return out_len;
}

static esp_gmf_err_t esp_gmf_audio_dec_destroy(esp_gmf_element_handle_t self)
{
    ESP_LOGD(TAG, "Destroyed, %p", self);
    free_esp_audio_simple_cfg(OBJ_GET_CFG(self));
    esp_gmf_audio_el_deinit(self);
    esp_gmf_oal_free(self);
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _load_dec_caps_func(esp_gmf_element_handle_t handle)
{
    esp_gmf_cap_t *caps = NULL;
    esp_gmf_cap_t dec_caps = {0};
    dec_caps.cap_eightcc = ESP_GMF_CAPS_AUDIO_DECODER;
    dec_caps.attr_fun = _dec_caps_iter_fun;
    int ret = esp_gmf_cap_append(&caps, &dec_caps);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, {return ret;}, "Failed to create capability");

    esp_gmf_element_t *el = (esp_gmf_element_t *)handle;
    el->caps = caps;
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t _load_dec_methods_func(esp_gmf_element_handle_t handle)
{
    esp_gmf_method_t *method = NULL;
    esp_gmf_args_desc_t *set_args = NULL;
    esp_gmf_args_desc_t *reconfig_args = NULL;

    esp_gmf_args_desc_t *sndinfo_args = NULL;
    esp_gmf_err_t ret = esp_gmf_args_desc_append(&sndinfo_args, AMETHOD_ARG(DECODER, RECONFIG_BY_SND_INFO, INFO_TYPE), ESP_GMF_ARGS_TYPE_UINT32,
                                                 sizeof(uint32_t), offsetof(esp_gmf_info_sound_t, format_id));
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append type argument");
    ret = esp_gmf_args_desc_append(&sndinfo_args, AMETHOD_ARG(DECODER, RECONFIG_BY_SND_INFO, INFO_SAMPLERATE), ESP_GMF_ARGS_TYPE_INT32,
                                   sizeof(int32_t), offsetof(esp_gmf_info_sound_t, sample_rates));
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append sample_rates argument");
    ret = esp_gmf_args_desc_append(&sndinfo_args,
                                   AMETHOD_ARG(DECODER, RECONFIG_BY_SND_INFO, INFO_CHANNEL),
                                   ESP_GMF_ARGS_TYPE_UINT8, sizeof(uint8_t), 12);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append channels argument");
    ret = esp_gmf_args_desc_append(&sndinfo_args,
                                   AMETHOD_ARG(DECODER, RECONFIG_BY_SND_INFO, INFO_BITS),
                                   ESP_GMF_ARGS_TYPE_UINT8, sizeof(uint8_t), 13);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append bits argument");
    ret = esp_gmf_args_desc_append_array(&set_args, AMETHOD_ARG(DECODER, RECONFIG_BY_SND_INFO, INFO), sndinfo_args,
                                         sizeof(esp_gmf_info_sound_t), 0);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append sound info argument");
    ret = esp_gmf_method_append(&method, AMETHOD(DECODER, RECONFIG_BY_SND_INFO), __audio_dec_reconfig_by_sound_info, set_args);
    ESP_GMF_RET_ON_ERROR(TAG, ret, return ret, "Failed to register %s method", AMETHOD(DECODER, RECONFIG_BY_SND_INFO));

    set_args = NULL;
    ret = esp_gmf_args_desc_append(&reconfig_args, AMETHOD_ARG(DECODER, RECONFIG, CFG_TYPE), ESP_GMF_ARGS_TYPE_INT32,
                                   sizeof(int32_t), offsetof(esp_audio_simple_dec_cfg_t, dec_type));
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append type argument");
    ret = esp_gmf_args_desc_append(&reconfig_args, AMETHOD_ARG(DECODER, RECONFIG, CFG_SUBCFGPTR), ESP_GMF_ARGS_TYPE_INT32,
                                   sizeof(int32_t), offsetof(esp_audio_simple_dec_cfg_t, dec_cfg));
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append cfg argument");
    ret = esp_gmf_args_desc_append(&reconfig_args, AMETHOD_ARG(DECODER, RECONFIG, CFG_SUBCFGSZ), ESP_GMF_ARGS_TYPE_UINT32,
                                   sizeof(uint32_t), offsetof(esp_audio_simple_dec_cfg_t, cfg_size));
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append cfg_sz argument");
    ret = esp_gmf_args_desc_append_array(&set_args, AMETHOD_ARG(DECODER, RECONFIG, CFG), reconfig_args,
                                         sizeof(esp_audio_simple_dec_cfg_t), 0);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, return ret, "Failed to append config argument");
    ret = esp_gmf_method_append(&method, AMETHOD(DECODER, RECONFIG), __audio_dec_reconfig, set_args);
    ESP_GMF_RET_ON_ERROR(TAG, ret, return ret, "Failed to register %s method", AMETHOD(DECODER, RECONFIG));

    esp_gmf_element_t *el = (esp_gmf_element_t *)handle;
    el->method = method;
    return ESP_GMF_ERR_OK;
}

esp_gmf_err_t esp_gmf_audio_dec_reconfig(esp_gmf_element_handle_t handle, esp_audio_simple_dec_cfg_t *config)
{
    ESP_GMF_NULL_CHECK(TAG, handle, return ESP_GMF_ERR_INVALID_ARG);
    ESP_GMF_NULL_CHECK(TAG, config, return ESP_GMF_ERR_INVALID_ARG);
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    esp_audio_simple_dec_cfg_t *new_config = NULL;
    esp_gmf_oal_mutex_lock(ESP_GMF_ELEMENT_GET(handle)->lock);
    ret = dupl_esp_audio_simple_cfg(config, &new_config);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, goto __aud_dec_recfg_exit, "Failed to duplicate audio decoder configuration");
    free_esp_audio_simple_cfg(OBJ_GET_CFG(handle));
    esp_gmf_obj_set_config(handle, new_config, sizeof(*config));
    esp_gmf_audio_dec_t *audio_dec = (esp_gmf_audio_dec_t *)handle;
    audio_dec->need_reopen = true;
__aud_dec_recfg_exit:
    esp_gmf_oal_mutex_unlock(ESP_GMF_ELEMENT_GET(handle)->lock);
    return ret;
}

esp_gmf_err_t esp_gmf_audio_dec_reconfig_by_sound_info(esp_gmf_element_handle_t handle, esp_gmf_info_sound_t *info)
{
    ESP_GMF_NULL_CHECK(TAG, handle, return ESP_GMF_ERR_INVALID_ARG);
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    esp_gmf_oal_mutex_lock(ESP_GMF_ELEMENT_GET(handle)->lock);
    ret = audio_dec_reconfig_dec_by_sound_info(handle, info);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, goto __aud_dec_recfg_info_exit, "Failed to reconfig simple decoder by sound information");
    esp_gmf_audio_dec_t *audio_dec = (esp_gmf_audio_dec_t *)handle;
    audio_dec->need_reopen = true;
__aud_dec_recfg_info_exit:
    esp_gmf_oal_mutex_unlock(ESP_GMF_ELEMENT_GET(handle)->lock);
    return ret;
}

static esp_gmf_job_err_t esp_gmf_audio_dec_reset(esp_gmf_element_handle_t handle, void *para)
{
    ESP_GMF_NULL_CHECK(TAG, handle, return ESP_GMF_ERR_INVALID_ARG);
    esp_gmf_audio_dec_t *audio_dec = (esp_gmf_audio_dec_t *)handle;
    esp_gmf_port_t *in_port = ESP_GMF_ELEMENT_GET(handle)->in;
    esp_gmf_job_err_t ret = ESP_GMF_ERR_OK;
    esp_gmf_oal_mutex_lock(ESP_GMF_ELEMENT_GET(handle)->lock);
    if (audio_dec->dec_hd != NULL) {
        esp_audio_err_t dec_ret = esp_audio_simple_dec_reset(audio_dec->dec_hd);
        if (dec_ret != ESP_AUDIO_ERR_OK) {
            ret = ESP_GMF_ERR_FAIL;
            goto __aud_dec_reset_exit;
        }
    }
    if (audio_dec->in_load != NULL) {
        // The input buffer cached and not consumed, need to release it
        esp_gmf_err_io_t load_ret = esp_gmf_port_release_in(in_port, audio_dec->in_load, ESP_GMF_MAX_DELAY);
        if ((load_ret < ESP_GMF_IO_OK) && (load_ret != ESP_GMF_IO_ABORT)) {
            ESP_LOGW(TAG, "Failed to release input port during reset, ret: %d", load_ret);
        }
        audio_dec->in_load = NULL;
    }
    memset(&audio_dec->in_data, 0, sizeof(esp_audio_simple_dec_raw_t));
    memset(&audio_dec->out_data, 0, sizeof(esp_audio_simple_dec_out_t));
    audio_dec->pts = 0;
__aud_dec_reset_exit:
    esp_gmf_oal_mutex_unlock(ESP_GMF_ELEMENT_GET(handle)->lock);
    ESP_LOGD(TAG, "Audio decoder reset");
    return ret;
}

esp_gmf_err_t esp_gmf_audio_dec_init(esp_audio_simple_dec_cfg_t *config, esp_gmf_element_handle_t *handle)
{
    ESP_GMF_NULL_CHECK(TAG, handle, {return ESP_GMF_ERR_INVALID_ARG;});
    *handle = NULL;
    esp_gmf_err_t ret = ESP_GMF_ERR_OK;
    esp_gmf_audio_dec_t *dec_hd = esp_gmf_oal_calloc(1, sizeof(esp_gmf_audio_dec_t));
    ESP_GMF_MEM_VERIFY(TAG, dec_hd, {return ESP_GMF_ERR_MEMORY_LACK;}, "audio decoder", sizeof(esp_gmf_audio_dec_t));
    esp_gmf_obj_t *obj = (esp_gmf_obj_t *)dec_hd;
    obj->new_obj = esp_gmf_audio_dec_new;
    obj->del_obj = esp_gmf_audio_dec_destroy;
    esp_audio_simple_dec_cfg_t *cfg = NULL;
    if (config) {
        dupl_esp_audio_simple_cfg(config, &cfg);
    } else {
        esp_audio_simple_dec_cfg_t dcfg = DEFAULT_ESP_GMF_AUDIO_DEC_CONFIG();
        dupl_esp_audio_simple_cfg(&dcfg, &cfg);
    }
    ESP_GMF_CHECK(TAG, cfg, {ret = ESP_GMF_ERR_MEMORY_LACK; goto ES_DEC_FAIL;}, "Failed to allocate audio decoder configuration");
    esp_gmf_obj_set_config(obj, cfg, sizeof(esp_audio_simple_dec_cfg_t));
    ret = esp_gmf_obj_set_tag(obj, "aud_dec");
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, goto ES_DEC_FAIL, "Failed to set obj tag");
    esp_gmf_element_cfg_t el_cfg = {0};
    ESP_GMF_ELEMENT_IN_PORT_ATTR_SET(el_cfg.in_attr, ESP_GMF_EL_PORT_CAP_SINGLE, 0, 0,
        ESP_GMF_PORT_TYPE_BLOCK | ESP_GMF_PORT_TYPE_BYTE, 512);
    ESP_GMF_ELEMENT_OUT_PORT_ATTR_SET(el_cfg.out_attr, ESP_GMF_EL_PORT_CAP_SINGLE, 0, 0,
        ESP_GMF_PORT_TYPE_BLOCK | ESP_GMF_PORT_TYPE_BYTE, 512);
    el_cfg.dependency = false;
    ret = esp_gmf_audio_el_init(dec_hd, &el_cfg);
    ESP_GMF_RET_ON_NOT_OK(TAG, ret, goto ES_DEC_FAIL, "Failed to initialize audio decoder element");
    ESP_LOGD(TAG, "Initialization, %s-%p", OBJ_GET_TAG(obj), obj);
    ESP_GMF_ELEMENT_GET(dec_hd)->ops.open = esp_gmf_audio_dec_open;
    ESP_GMF_ELEMENT_GET(dec_hd)->ops.process = esp_gmf_audio_dec_process;
    ESP_GMF_ELEMENT_GET(dec_hd)->ops.close = esp_gmf_audio_dec_close;
    ESP_GMF_ELEMENT_GET(dec_hd)->ops.load_caps = _load_dec_caps_func;
    ESP_GMF_ELEMENT_GET(dec_hd)->ops.load_methods = _load_dec_methods_func;
    ESP_GMF_ELEMENT_GET(dec_hd)->ops.reset = esp_gmf_audio_dec_reset;
    *handle = obj;
    return ESP_GMF_ERR_OK;
ES_DEC_FAIL:
    esp_gmf_audio_dec_destroy(obj);
    return ret;
}
