/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "argtable3/argtable3.h"
#include "driver/gpio.h"
#include "esp_system.h"
#include "esp_console.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_gmf_oal_sys.h"
#include "esp_gmf_app_cli.h"

#define TAG  "GMF_APP_CLI"

static esp_console_repl_t *repl = NULL;

#ifdef CONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS
#define WITH_TASKS_INFO 1
#endif  /* CONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS */

static int restart(int argc, char **argv)
{
    printf("Restarting\n");
    esp_restart();
}

static int free_mem(int argc, char **argv)
{
    printf("\nFree heap size: internal %u, psram %u\nmin  heap size: internal %u, psram %u\n",
           heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));

    return 0;
}

/** 'tasks' command prints the list of tasks and related information */
#if WITH_TASKS_INFO
static int tasks_info(int argc, char **argv)
{
    return esp_gmf_oal_sys_get_real_time_stats(1000, false);
}
#endif  // WITH_TASKS_INFO

static struct {
    struct arg_str *tag;
    struct arg_int *lvl;
    struct arg_end *end;
} log_args;

const static char *log_lvl_2_str(int lvl)
{
    switch (lvl) {
        case ESP_LOG_NONE:
            return "NONE";
        case ESP_LOG_ERROR:
            return "ERROR";
        case ESP_LOG_WARN:
            return "WARN";
        case ESP_LOG_INFO:
            return "INFO";
        case ESP_LOG_DEBUG:
            return "DEBUG";
        case ESP_LOG_VERBOSE:
            return "VERBOSE";
        default:
            return "UNKNOWN";
    }
}

static int log_set(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&log_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, log_args.end, argv[0]);
        return 1;
    }

    if (log_args.tag->count == 0 || log_args.lvl->count == 0) {
        return 2;
    }
    printf("Set log [%s] : %s\n", log_args.tag->sval[0], log_lvl_2_str(log_args.lvl->ival[0]));
    if (log_args.lvl->ival[0] <= ESP_LOG_VERBOSE && log_args.lvl->ival[0] >= ESP_LOG_NONE) {
        esp_log_level_set(log_args.tag->sval[0], log_args.lvl->ival[0]);
    } else {
        return 3;
    }
    return 0;
}

static struct {
    struct arg_int *io;
    struct arg_int *lvl;
    struct arg_end *end;
} io_args;

static int io_set(int argc, char **argv)
{
    int nerrors = arg_parse(argc, argv, (void **)&io_args);
    if (nerrors != 0) {
        arg_print_errors(stderr, io_args.end, argv[0]);
        return 1;
    }

    if (io_args.io->count == 0 || io_args.lvl->count == 0) {
        return 2;
    }
    if (io_args.io->ival[0] < 0 || io_args.io->ival[0] >= GPIO_PIN_COUNT
        || !GPIO_IS_VALID_OUTPUT_GPIO(io_args.io->ival[0])) {
        ESP_LOGE("GPIO", "Invalid output pin %d", io_args.io->ival[0]);
        return 3;
    }
    printf("Set IO [%d] - [%d]\n", io_args.io->ival[0], io_args.lvl->ival[0]);
    if (io_args.lvl->ival[0] == 0 || io_args.lvl->ival[0] == 1) {
        gpio_config_t io_conf = {
            .pin_bit_mask = (1ULL << io_args.io->ival[0]),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_ENABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        if (gpio_config(&io_conf) != ESP_OK) {
            ESP_LOGE("GPIO", "Failed to configure pin %d", io_args.io->ival[0]);
            return 3;
        }
        gpio_set_level(io_args.io->ival[0], io_args.lvl->ival[0]);
    } else {
        return 3;
    }
    return 0;
}

static void free_cli_args(void)
{
    if (log_args.tag) {
        free(log_args.tag);
        log_args.tag = NULL;
    }
    if (log_args.lvl) {
        free(log_args.lvl);
        log_args.lvl = NULL;
    }
    if (log_args.end) {
        free(log_args.end);
        log_args.end = NULL;
    }
    if (io_args.io) {
        free(io_args.io);
        io_args.io = NULL;
    }
    if (io_args.lvl) {
        free(io_args.lvl);
        io_args.lvl = NULL;
    }
    if (io_args.end) {
        free(io_args.end);
        io_args.end = NULL;
    }
}

esp_err_t cli_register_sys()
{
    static const esp_console_cmd_t cmds[] = {
        {
            .command = "restart",
            .help = "Software reset of the chip",
            .hint = NULL,
            .func = &restart,
        },
        {
            .command = "free",
            .help = "Get the current size of free heap memory",
            .hint = NULL,
            .func = &free_mem,
        },
#if WITH_TASKS_INFO
        {
            .command = "tasks",
            .help = "Get information about running tasks",
            .hint = NULL,
            .func = &tasks_info,
        },
#endif  /* WITH_TASKS_INFO */
        {
            .command = "log",
            .help = "Set the log mode",
            .hint = NULL,
            .func = &log_set,
            .argtable = &log_args,
        },
        {
            .command = "io",
            .help = "Set the io level",
            .hint = NULL,
            .func = &io_set,
            .argtable = &io_args,
        }};

    log_args.tag = arg_str0(NULL, NULL, "<string>", "TAG of the log want to be set");
    log_args.lvl = arg_int0(NULL, NULL, "<0 - 5>", "Log level want to be set");
    log_args.end = arg_end(2);

    io_args.io = arg_int0(NULL, NULL, "<0 - 40>", "GPIO Number");
    io_args.lvl = arg_int0(NULL, NULL, "<0 - 1>", "IO level want to be set");
    io_args.end = arg_end(2);

    for (int i = 0; i < sizeof(cmds) / sizeof(esp_console_cmd_t); i++) {
        esp_err_t ret = esp_console_cmd_register(&cmds[i]);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    return ESP_OK;
}

esp_err_t esp_gmf_app_cli_init(const char *prompt, console_cmds_register cmds)
{
    if (repl) {
        ESP_LOGW(TAG, "CLI already initialized. Your commands may not be registered.");
        return ESP_OK;
    }

    esp_err_t ret = ESP_OK;

    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();

    repl_config.prompt = prompt;

    // init console REPL environment
#if CONFIG_ESP_CONSOLE_UART
    esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ret = esp_console_new_repl_uart(&uart_config, &repl_config, &repl);
#elif CONFIG_ESP_CONSOLE_USB_CDC
    esp_console_dev_usb_cdc_config_t cdc_config = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
    ret = esp_console_new_repl_usb_cdc(&cdc_config, &repl_config, &repl);
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t usbjtag_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ret = esp_console_new_repl_usb_serial_jtag(&usbjtag_config, &repl_config, &repl);
#else
    (void)repl_config;
    ESP_LOGE(TAG, "No console backend (UART / USB CDC / USB Serial JTAG) is selected");
    ret = ESP_ERR_NOT_SUPPORTED;
#endif  /* CONFIG_ESP_CONSOLE_UART */
    if (ret != ESP_OK) {
        goto _exit;
    }

    ret = cli_register_sys();
    if (ret == ESP_OK) {
        // start console REPL
        ret = esp_console_start_repl(repl);
    }
    if (ret != ESP_OK) {
        repl->del(repl);
        goto _exit;
    }
    if (cmds) {
        cmds();
    }
    return ESP_OK;
_exit:
    free_cli_args();
    repl = NULL;
    ESP_LOGE(TAG, "CLI initialization failed, ret: %s", esp_err_to_name(ret));
    return (ret == ESP_ERR_NO_MEM || ret == ESP_ERR_INVALID_ARG) ? ret : ESP_FAIL;
}

void esp_gmf_app_cli_deinit(void)
{
    if (repl) {
        esp_console_stop_repl(repl);
        free_cli_args();
        repl = NULL;
    }
}
