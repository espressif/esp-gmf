/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_log.h"
#include "soc/soc_caps.h"
#include "esp_console.h"
#include "argtable3/argtable3.h"

#include "esp_gmf_io.h"
#include "esp_gmf_pipeline.h"
#include "esp_gmf_pool.h"
#include "esp_gmf_app_setup_peripheral.h"

#include "esp_gmf_io_codec_dev.h"
#include "esp_gmf_app_cli.h"
#include "esp_board_manager.h"
#include "esp_board_manager_defs.h"
#include "dev_audio_codec.h"
#include "gmf_loader_setup_defaults.h"

#if SOC_SDMMC_HOST_SUPPORTED == 1
#define VOICE2FILE  (false)
#endif  /* SOC_SDMMC_HOST_SUPPORTED == 1 */
#if CONFIG_GMF_AI_AUDIO_WAKEUP_ENABLE == true || CONFIG_GMF_AI_AUDIO_INIT_WN == true
#define WAKENET_ENABLE  (true)
#else
#define WAKENET_ENABLE  (false)
#endif  /* CONFIG_GMF_AI_AUDIO_WAKEUP_ENABLE */
#ifdef CONFIG_GMF_AI_AUDIO_VOICE_COMMAND_ENABLE
#define VCMD_ENABLE  (true)
#else
#define VCMD_ENABLE  (false)
#endif  /* CONFIG_GMF_AI_AUDIO_VOICE_COMMAND_ENABLE */
#define QUIT_CMD_FOUND  (BIT0)

#define WITH_AFE    (CONFIG_GMF_AI_AUDIO_INIT_AFE)

#if WITH_AFE == true
#include "esp_gmf_afe.h"
#else
#include "esp_gmf_wn.h"
#endif  /* WITH_AFE == true */

static const char *TAG = "AI_AUDIO_WWE";

#if WITH_AFE == true
static bool speeching = false;
static bool wakeup = false;
#endif  /* WITH_AFE == true */
static EventGroupHandle_t g_event_group = NULL;
#if WITH_AFE == true
static esp_gmf_element_handle_t g_afe = NULL;
#endif  /* WITH_AFE == true */
/* Guards g_afe/g_event_group against app_main's teardown: a plain NULL check races the free */
static StaticSemaphore_t g_cmd_lock_buf;
static SemaphoreHandle_t g_cmd_lock = NULL;

static uint8_t count_codec_label_channels(const char *label)
{
    if (label == NULL || label[0] == '\0') {
        return 0;
    }
    uint8_t channels = 1;
    for (const char *p = label; *p != '\0'; p++) {
        if (*p == ',') {
            channels++;
        }
    }
    return channels;
}

static uint8_t get_board_record_channel_count(const dev_audio_codec_config_t *codec_cfg)
{
    uint8_t channels = count_codec_label_channels(codec_cfg->codec_adc_cfg.label);
    if (channels == 0) {
        channels = codec_cfg->adc_data_cfg.pattern_num;
    }
    return channels;
}

static void get_board_audio_info(esp_gmf_app_codec_info_t *codec_info, uint8_t *input_ch_num, uint8_t *input_ch_bits)
{
    dev_audio_codec_config_t *adc_cfg = NULL;
    ESP_ERROR_CHECK(esp_board_manager_get_device_config(ESP_BOARD_DEVICE_NAME_AUDIO_ADC, (void **)&adc_cfg));

    codec_info->record_info.sample_rate = 16000;
    codec_info->play_info.sample_rate = codec_info->record_info.sample_rate;
    uint8_t record_channels = get_board_record_channel_count(adc_cfg);
    if (record_channels) {
        codec_info->record_info.channel = record_channels;
    } else {
        ESP_LOGW(TAG, "Board does not describe the microphone channel count, keep the default %d",
                 codec_info->record_info.channel);
    }

    *input_ch_num = codec_info->record_info.channel;
    *input_ch_bits = codec_info->record_info.bits_per_sample;
}

#if VOICE2FILE == true && WITH_AFE == true
#define VOICE2FILE_QUEUE_LEN   (16)
#define VOICE2FILE_TASK_STACK  (3072)
#define VOICE2FILE_TASK_PRIO   (4)

/**
 * @brief  Message to writer task.
 */
typedef struct {
    enum {
        SAVE_TO_FILE,
        QUIT_TASK,
    } id;           /**< Message ID. */
    uint8_t *data;  /**< Pointer to copied audio data; NULL for state-only (e.g. VAD_END). */
    int      len;   /**< Length in bytes; < 0 means poison (task exit). */
} voice2file_msg_t;

static QueueHandle_t voice2file_queue = NULL;

static void voice2file_task(void *arg)
{
#define MAX_FNAME_LEN  (50)
    FILE *fp = NULL;
    int fcnt = 0;
    voice2file_msg_t msg;

    while (xQueueReceive(voice2file_queue, &msg, portMAX_DELAY) == pdTRUE) {
        if (msg.id == QUIT_TASK) {
            if (fp) {
                fclose(fp);
                fp = NULL;
            }
            if (msg.data) {
                esp_gmf_oal_free(msg.data);
            }
            break;
        }
        if (speeching && msg.id == SAVE_TO_FILE) {
            if (msg.data && msg.len > 0) {
                if (!fp) {
                    char fname[MAX_FNAME_LEN] = {0};
                    snprintf(fname, MAX_FNAME_LEN - 1, "/sdcard/16k_16bit_1ch_%d.pcm", fcnt++);
                    fp = fopen(fname, "wb");
                    if (!fp) {
                        ESP_LOGE(TAG, "Open failed");
                    }
                }
                if (fp) {
                    fwrite(msg.data, (size_t)msg.len, 1, fp);
                }
            }
        } else {
            if (fp) {
                ESP_LOGI(TAG, "File closed");
                fclose(fp);
                fp = NULL;
            }
        }
        if (msg.data) {
            esp_gmf_oal_free(msg.data);
        }
    }
    while (xQueueReceive(voice2file_queue, &msg, 0) == pdTRUE) {
        if (msg.data) {
            esp_gmf_oal_free(msg.data);
        }
    }
    vQueueDelete(voice2file_queue);
    voice2file_queue = NULL;
    vTaskDelete(NULL);
}
#endif  /* VOICE2FILE == true && WITH_AFE == true */

static esp_err_t _pipeline_event(esp_gmf_event_pkt_t *event, void *ctx)
{
    ESP_LOGI(TAG, "CB: RECV Pipeline EVT: el:%s-%p, type:%d, sub:%s, payload:%p, size:%d,%p",
             OBJ_GET_TAG(event->from), event->from, event->type, esp_gmf_event_get_state_str(event->sub),
             event->payload, event->payload_size, ctx);
    return 0;
}

#if WITH_AFE == true
void esp_gmf_afe_event_cb(esp_gmf_obj_handle_t obj, esp_gmf_afe_evt_t *event, void *user_data)
{
    switch (event->type) {
        case ESP_GMF_AFE_EVT_WAKEUP_START: {
            wakeup = true;
#if WAKENET_ENABLE == true && VCMD_ENABLE == true
            esp_gmf_afe_vcmd_detection_cancel(obj);
            esp_gmf_afe_vcmd_detection_begin(obj);
#endif  /* WAKENET_ENABLE == true && VCMD_ENABLE == true */
            if (event->event_data) {
                esp_gmf_afe_wakeup_info_t *info = event->event_data;
                ESP_LOGI(TAG, "WAKEUP_START [%d : %d]", info->wake_word_index, info->wakenet_model_index);
            } else {
                ESP_LOGI(TAG, "WAKEUP_START");
            }
            break;
        }
        case ESP_GMF_AFE_EVT_WAKEUP_END: {
            wakeup = false;
#if WAKENET_ENABLE == true && VCMD_ENABLE == true
            esp_gmf_afe_vcmd_detection_cancel(obj);
#endif  /* WAKENET_ENABLE == true && VCMD_ENABLE == true */
            ESP_LOGI(TAG, "WAKEUP_END");
            break;
        }
        case ESP_GMF_AFE_EVT_VAD_START: {
#if WAKENET_ENABLE != true && VCMD_ENABLE == true
            esp_gmf_afe_vcmd_detection_cancel(obj);
            esp_gmf_afe_vcmd_detection_begin(obj);
#endif  /* WAKENET_ENABLE != true && VCMD_ENABLE == true */
            speeching = true;
            ESP_LOGI(TAG, "VAD_START");
            break;
        }
        case ESP_GMF_AFE_EVT_VAD_END: {
#if WAKENET_ENABLE != true && VCMD_ENABLE == true
            esp_gmf_afe_vcmd_detection_cancel(obj);
#endif  /* WAKENET_ENABLE != true && VCMD_ENABLE == true */
            speeching = false;
            ESP_LOGI(TAG, "VAD_END");
            break;
        }
        case ESP_GMF_AFE_EVT_VCMD_DECT_TIMEOUT: {
            ESP_LOGI(TAG, "VCMD_DECT_TIMEOUT");
            break;
        }
        default: {
            esp_gmf_afe_vcmd_info_t *info = event->event_data;
            ESP_LOGW(TAG, "Command %d, phrase_id %d, prob %f, str: %s",
                     event->type, info->phrase_id, info->prob, info->str);
            break;
        }
    }
}
#else
static void esp_gmf_wn_event_cb(esp_gmf_obj_handle_t obj, int32_t trigger_ch, void *user_ctx)
{
    static int32_t cnt = 1;
    ESP_LOGI(TAG, "WWE detected on channel %" PRIi32 ", cnt: %" PRIi32, trigger_ch, cnt++);
    if (cnt >= 10) {
        xEventGroupSetBits(g_event_group, QUIT_CMD_FOUND);
    }
}
#endif  /* WITH_AFE == true */

static void voice_2_file(uint8_t *buffer, int len)
{
#if VOICE2FILE == true && WITH_AFE == true
    if (!voice2file_queue) {
        return;
    }
    uint8_t *copy = NULL;
    if (len > 0 && buffer) {
        copy = esp_gmf_oal_malloc(len);
        if (!copy) {
            ESP_LOGE(TAG, "voice2file: malloc failed");
            return;
        }
        memcpy(copy, buffer, (size_t)len);
    }
    voice2file_msg_t msg = {
        .data = copy,
        .len = len,
    };
    if (xQueueSend(voice2file_queue, &msg, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "voice2file: queue full, drop");
        if (copy) {
            esp_gmf_oal_free(copy);
        }
    }
#endif  /* VOICE2FILE == true && WITH_AFE == true */
}

static esp_gmf_err_io_t outport_acquire_write(void *handle, esp_gmf_payload_t *load, int wanted_size, int block_ticks)
{
    ESP_LOGD(TAG, "Acquire write");
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_io_t outport_release_write(void *handle, esp_gmf_payload_t *load, int block_ticks)
{
    ESP_LOGD(TAG, "Release write");
    voice_2_file(load->buf, load->valid_size);
    return ESP_GMF_IO_OK;
}

#if WITH_AFE == true
static struct {
    struct arg_int *keep;
    struct arg_end *end;
} keep_args;

static int keep_awake(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&keep_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, keep_args.end, argv[0]);
        return ESP_FAIL;
    }
    xSemaphoreTake(g_cmd_lock, portMAX_DELAY);
    if (g_afe) {
        esp_gmf_afe_keep_awake(g_afe, keep_args.keep->ival[0]);
        printf("Keep awake: %d\n", keep_args.keep->ival[0]);
    } else {
        ESP_LOGE(TAG, "AFE not found");
    }
    xSemaphoreGive(g_cmd_lock);
    return ESP_OK;
}

static struct {
    struct arg_str *cmd;
    struct arg_end *end;
} trigger_args;

static int trigger(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&trigger_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, trigger_args.end, argv[0]);
        return ESP_FAIL;
    }
    xSemaphoreTake(g_cmd_lock, portMAX_DELAY);
    if (g_afe) {
        if (strcmp(trigger_args.cmd->sval[0], "wakeup") == 0) {
            esp_gmf_afe_trigger_wakeup(g_afe);
        } else if (strcmp(trigger_args.cmd->sval[0], "sleep") == 0) {
            esp_gmf_afe_trigger_sleep(g_afe);
        }
    } else {
        ESP_LOGE(TAG, "AFE not found");
    }
    xSemaphoreGive(g_cmd_lock);
    return 0;
}
#endif  /* WITH_AFE == true */

static int quit(int argc, char **argv)
{
    /* Console commands stay registered after the demo tears down and deletes the event group */
    xSemaphoreTake(g_cmd_lock, portMAX_DELAY);
    if (g_event_group == NULL) {
        ESP_LOGW(TAG, "Demo already finished");
    } else {
        xEventGroupSetBits(g_event_group, QUIT_CMD_FOUND);
    }
    xSemaphoreGive(g_cmd_lock);
    return 0;
}

static void wwe_cmds_register(void)
{
#if WITH_AFE == true
    esp_console_cmd_t cmd_keep = {
        .command = "keep",
        .help = "keep awake",
        .hint = NULL,
        .func = &keep_awake,
        .argtable = &keep_args,
    };
    keep_args.keep = arg_int0(NULL, NULL, "<0 - 1>", "Keep awake");
    keep_args.end = arg_end(1);
    esp_console_cmd_register(&cmd_keep);

    esp_console_cmd_t cmd_trigger_wakeup = {
        .command = "trigger",
        .help = "trigger wakeup or sleep",
        .hint = NULL,
        .func = &trigger,
        .argtable = &trigger_args,
    };
    trigger_args.cmd = arg_str0(NULL, NULL, "<wakeup|sleep>", "Trigger wakeup or sleep");
    trigger_args.end = arg_end(1);
    esp_console_cmd_register(&cmd_trigger_wakeup);
#endif  /* WITH_AFE == true */

    esp_console_cmd_t cmd_quit = {
        .command = "quit",
        .help = "quit",
        .hint = NULL,
        .func = &quit,
        .argtable = NULL,
    };
    esp_console_cmd_register(&cmd_quit);
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_gmf_app_codec_info_t codec_info = ESP_GMF_APP_CODEC_INFO_DEFAULT();
    uint8_t input_ch_num = 0;
    uint8_t input_ch_bits = 0;
    get_board_audio_info(&codec_info, &input_ch_num, &input_ch_bits);
    esp_gmf_app_setup_codec_dev(&codec_info);
#if VOICE2FILE == true && WITH_AFE == true
    void *sdcard_handle = NULL;
    esp_gmf_app_setup_sdcard(&sdcard_handle);
    voice2file_queue = xQueueCreate(VOICE2FILE_QUEUE_LEN, sizeof(voice2file_msg_t));
    if (voice2file_queue) {
        xTaskCreate(voice2file_task, "voice2file", VOICE2FILE_TASK_STACK, NULL,
                    VOICE2FILE_TASK_PRIO, NULL);
    }
#endif  /* VOICE2FILE == true && WITH_AFE == true */
    g_event_group = xEventGroupCreate();
    g_cmd_lock = xSemaphoreCreateMutexStatic(&g_cmd_lock_buf);

    esp_gmf_pool_handle_t pool = NULL;
    esp_gmf_pool_init(&pool);
    gmf_loader_setup_all_defaults(pool);

    esp_gmf_pipeline_handle_t pipe = NULL;
    esp_gmf_task_handle_t task = NULL;
#if WITH_AFE == true
    const char *name[] = {"ai_afe"};
#else
    const char *name[] = {"ai_wn"};
#endif  /* WITH_AFE == true */
    esp_gmf_pool_new_pipeline(pool, "io_codec_dev", name, sizeof(name) / sizeof(char *), NULL, &pipe);
    if (pipe == NULL) {
        ESP_LOGE(TAG, "There is no pipeline");
        goto __quit;
    }
    esp_gmf_io_codec_dev_set_dev(ESP_GMF_PIPELINE_GET_IN_INSTANCE(pipe), esp_gmf_app_get_record_handle());
#if WITH_AFE == true
    esp_gmf_pipeline_get_el_by_name(pipe, "ai_afe", &g_afe);
    esp_gmf_afe_set_event_cb(g_afe, esp_gmf_afe_event_cb, NULL);
#else
    esp_gmf_element_handle_t wn = NULL;
    esp_gmf_pipeline_get_el_by_name(pipe, "ai_wn", &wn);
    esp_gmf_wn_set_detect_cb(wn, esp_gmf_wn_event_cb, NULL);
#endif  /* WITH_AFE == true */
    esp_gmf_port_handle_t outport = NEW_ESP_GMF_PORT_OUT_BYTE(outport_acquire_write,
                                                              outport_release_write,
                                                              NULL,
                                                              NULL,
                                                              2048,
                                                              100);
    esp_gmf_pipeline_reg_el_port(pipe, name[0], ESP_GMF_IO_DIR_WRITER, outport);

    esp_gmf_info_sound_t info = {
        .sample_rates = codec_info.record_info.sample_rate,
        .channels = input_ch_num,
        .bits = input_ch_bits,
    };
    esp_gmf_pipeline_report_info(pipe, ESP_GMF_INFO_SOUND, &info, sizeof(info));

    esp_gmf_task_cfg_t cfg = DEFAULT_ESP_GMF_TASK_CONFIG();
    cfg.ctx = NULL;
    cfg.cb = NULL;
    cfg.thread.core = 0;
    cfg.thread.prio = 5;
    cfg.thread.stack = 5120;
    esp_gmf_task_init(&cfg, &task);
    esp_gmf_pipeline_bind_task(pipe, task);
    esp_gmf_pipeline_loading_jobs(pipe);
    esp_gmf_pipeline_set_event(pipe, _pipeline_event, NULL);
    esp_gmf_pipeline_run(pipe);

    esp_gmf_app_cli_init("Audio >", wwe_cmds_register);

    while (1) {
        EventBits_t bits = xEventGroupWaitBits(g_event_group, QUIT_CMD_FOUND, pdTRUE, pdFALSE, portMAX_DELAY);
        if (bits & QUIT_CMD_FOUND) {
            ESP_LOGI(TAG, "Quit command found, stopping pipeline");
            break;
        }
    }

__quit:
    xSemaphoreTake(g_cmd_lock, portMAX_DELAY);
#if WITH_AFE == true
    /* Console commands stay registered after teardown, stop them from using the AFE element before it is freed */
    g_afe = NULL;
#endif  /* WITH_AFE == true */
    if (pipe) {
        esp_gmf_pipeline_stop(pipe);
        esp_gmf_pipeline_destroy(pipe);
        pipe = NULL;
    }
    if (task) {
        esp_gmf_task_deinit(task);
        task = NULL;
    }
    if (pool) {
        gmf_loader_teardown_all_defaults(pool);
        esp_gmf_pool_deinit(pool);
        pool = NULL;
    }
    esp_gmf_app_teardown_codec_dev();
#if VOICE2FILE == true && WITH_AFE == true
    if (voice2file_queue) {
        voice2file_msg_t msg = {.id = QUIT_TASK};
        xQueueSend(voice2file_queue, &msg, portMAX_DELAY);
    }
    if (sdcard_handle) {
        esp_gmf_app_teardown_sdcard(sdcard_handle);
        sdcard_handle = NULL;
    }
#endif  /* VOICE2FILE == true && WITH_AFE == true */
    if (g_event_group) {
        vEventGroupDelete(g_event_group);
        g_event_group = NULL;
    }
    xSemaphoreGive(g_cmd_lock);
    ESP_LOGW(TAG, "Wake word engine demo finished");
}
