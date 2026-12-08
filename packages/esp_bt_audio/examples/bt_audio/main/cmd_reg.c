/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_log.h"
#if CONFIG_BT_CLASSIC_ENABLED && (defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) || defined(CONFIG_GMF_EXAMPLE_HFP_AG))
#include "esp_bt_hub.h"
#include "esp_bt_hub_classic.h"
#endif  /* CONFIG_BT_CLASSIC_ENABLED && (defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) || defined(CONFIG_GMF_EXAMPLE_HFP_AG)) */

#include "esp_bt_audio_defs.h"
#include "esp_bt_audio_classic.h"
#include "esp_bt_audio_le.h"
#include "esp_bt_audio_vol.h"
#include "esp_bt_audio_media.h"
#include "esp_bt_audio_playback.h"
#include "esp_gmf_oal_sys.h"
#include "esp_bt_audio_tel.h"
#include "esp_bt_audio_pb.h"

#include "esp_board_manager.h"
#include "esp_board_manager_defs.h"
#include "dev_audio_codec.h"

#include "cmd_reg.h"

static uint8_t target_device_bda[6] = {0};
static char target_device_name[32] = {0};
static const char *TAG = "CMD_REG";

#if CONFIG_BT_CLASSIC_ENABLED && (defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) || defined(CONFIG_GMF_EXAMPLE_HFP_AG))
static esp_bt_hub_discovery_handle_t s_discovery;

static esp_err_t cli_classic_discovery_stop(void)
{
    esp_err_t ret;

    if (!s_discovery) {
        return ESP_ERR_INVALID_STATE;
    }

    ret = esp_bt_hub_classic_discovery_stop(s_discovery);
    if (ret == ESP_OK) {
        s_discovery = NULL;
    }
    return ret;
}

#define CLI_DISCOVERY_CLIENT_NAME  "bt_audio_cli"
#define CLI_CLASSIC_INQUIRY_LEN    10

static esp_bt_hub_client_handle_t s_discovery_client;

static esp_err_t cli_classic_discovery_start(void)
{
    esp_err_t ret;

    if (!s_discovery_client) {
        ret = esp_bt_hub_client_open(CLI_DISCOVERY_CLIENT_NAME, &s_discovery_client);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    if (s_discovery) {
        ret = cli_classic_discovery_stop();
        if (ret != ESP_OK) {
            return ret;
        }
    }

    ret = esp_bt_hub_classic_discovery_start(s_discovery_client, ESP_BT_INQ_MODE_GENERAL_INQUIRY,
                                             CLI_CLASSIC_INQUIRY_LEN, 0, &s_discovery);
    return ret;
}
#endif  /* CONFIG_BT_CLASSIC_ENABLED && (defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) || defined(CONFIG_GMF_EXAMPLE_HFP_AG)) */

#if CONFIG_GMF_EXAMPLE_A2DP_SOURCE || defined(CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMS)
#define CMD_VOLUME_REMOTE_CTRL 1
#endif

static int cmd_playback_play(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_playback_play();
    if (ret == ESP_OK) {
        printf("Media play command sent\n");
    } else {
        printf("Failed to send media play command: %s\n", esp_err_to_name(ret));
    }
    return 0;
}

static int cmd_playback_pause(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_playback_pause();
    if (ret == ESP_OK) {
        printf("Media pause command sent\n");
    } else {
        printf("Failed to send media pause command: %s\n", esp_err_to_name(ret));
    }
    return 0;
}

static int cmd_playback_stop(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_playback_stop();
    if (ret == ESP_OK) {
        printf("Media stop command sent\n");
    } else {
        printf("Failed to send media stop command: %s\n", esp_err_to_name(ret));
    }
    return 0;
}

static int cmd_playback_next(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_playback_next();
    if (ret == ESP_OK) {
        printf("Media next command sent\n");
    } else {
        printf("Failed to send media next command: %s\n", esp_err_to_name(ret));
    }
    return 0;
}

static int cmd_playback_prev(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_playback_prev();
    if (ret == ESP_OK) {
        printf("Media previous command sent\n");
    } else {
        printf("Failed to send media previous command: %s\n", esp_err_to_name(ret));
    }
    return 0;
}

static int cmd_playback_metadata(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: metadata <mask>\n");
        printf("  mask bits: 0x1 title, 0x2 artist, 0x4 album, 0x8 track_num,\n");
        printf("             0x10 num_tracks, 0x20 genre, 0x40 time, 0x80 cover, 0x100 player\n");
        return 1;
    }

    char *endptr = NULL;
    uint32_t mask = (uint32_t)strtoul(argv[1], &endptr, 0);
    if (argv[1][0] == '\0' || (endptr && *endptr != '\0')) {
        printf("Invalid mask: %s\n", argv[1]);
        return 1;
    }

    esp_err_t ret = esp_bt_audio_playback_request_metadata(mask);
    if (ret == ESP_OK) {
        printf("Media metadata request sent\n");
    } else {
        printf("Failed to send media metadata request: %s\n", esp_err_to_name(ret));
    }
    return 0;
}

static int cmd_volume_set(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: vol_set <volume>\n");
        printf("  volume: 0-100\n");
        return 1;
    }

    int volume = atoi(argv[1]);
    if (volume < 0 || volume > 100) {
        printf("Volume must be between 0 and 100\n");
        return 1;
    }
#ifdef CMD_VOLUME_REMOTE_CTRL
    esp_err_t ret = esp_bt_audio_vol_set_absolute((uint32_t)volume);
    if (ret == ESP_OK) {
        printf("Volume set to %d\n", volume);
    } else {
        printf("Failed to set volume: %s\n", esp_err_to_name(ret));
    }
#else   /* CMD_VOLUME_REMOTE_CTRL */
    dev_audio_codec_handles_t *codec_handle = NULL;
    esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_DAC, (void **)&codec_handle);
    esp_codec_dev_set_out_vol(codec_handle->codec_dev, volume);

    esp_err_t ret = esp_bt_audio_vol_notify((uint32_t)volume);
    if (ret == ESP_OK) {
        printf("Volume set to %d\n", volume);
    } else {
        printf("Failed to set volume: %s\n", esp_err_to_name(ret));
    }
#endif  /* CMD_VOLUME_REMOTE_CTRL */
    return 0;
}

static int cmd_volume_up(int argc, char **argv)
{
#ifdef CMD_VOLUME_REMOTE_CTRL
    esp_err_t ret = esp_bt_audio_vol_set_relative(true);
    if (ret == ESP_OK) {
        printf("Volume up\n");
    } else {
        printf("Failed to increase volume: %s\n", esp_err_to_name(ret));
    }
#else   /* CMD_VOLUME_REMOTE_CTRL */
    int current_volume = 0;
    dev_audio_codec_handles_t *codec_handle = NULL;
    esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_DAC, (void **)&codec_handle);
    esp_codec_dev_get_out_vol(codec_handle->codec_dev, &current_volume);
    current_volume = (current_volume >= 90) ? 100 : current_volume + 10;
    esp_codec_dev_set_out_vol(codec_handle->codec_dev, current_volume);

    esp_err_t ret = esp_bt_audio_vol_notify(current_volume);
    if (ret == ESP_OK) {
        printf("Volume up to %d\n", (int)current_volume);
    } else {
        printf("Failed to increase volume: %s\n", esp_err_to_name(ret));
    }
#endif  /* CMD_VOLUME_REMOTE_CTRL */
    return 0;
}

static int cmd_volume_down(int argc, char **argv)
{
#ifdef CMD_VOLUME_REMOTE_CTRL
    esp_err_t ret = esp_bt_audio_vol_set_relative(false);
    if (ret == ESP_OK) {
        printf("Volume down\n");
    } else {
        printf("Failed to decrease volume: %s\n", esp_err_to_name(ret));
    }
#else   /* CMD_VOLUME_REMOTE_CTRL */
    int current_volume = 0;
    dev_audio_codec_handles_t *codec_handle = NULL;
    esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_AUDIO_DAC, (void **)&codec_handle);
    esp_codec_dev_get_out_vol(codec_handle->codec_dev, &current_volume);
    current_volume = (current_volume <= 10) ? 0 : current_volume - 10;
    esp_codec_dev_set_out_vol(codec_handle->codec_dev, current_volume);

    esp_err_t ret = esp_bt_audio_vol_notify(current_volume);
    if (ret == ESP_OK) {
        printf("Volume down to %d\n", (int)current_volume);
    } else {
        printf("Failed to decrease volume: %s\n", esp_err_to_name(ret));
    }
#endif  /* CMD_VOLUME_REMOTE_CTRL */
    return 0;
}

#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
static bool is_target_bda_empty(void)
{
    for (int i = 0; i < sizeof(target_device_bda); ++i) {
        if (target_device_bda[i] != 0) {
            return false;
        }
    }
    return true;
}

static bool parse_bda(const char *str, uint8_t *bda)
{
    return sscanf(str, "%02hhx:%02hhx:%02hhx:%02hhx:%02hhx:%02hhx",
                  &bda[0], &bda[1], &bda[2], &bda[3], &bda[4], &bda[5]) == 6;
}

#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC && (CONFIG_GMF_EXAMPLE_A2DP_SOURCE || CONFIG_GMF_EXAMPLE_A2DP_SINK)
static int cmd_connect_device(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: classic_connect <mac_address>\n");
        printf("Example: classic_connect 01:02:03:04:05:06\n");
        return 1;
    }

    uint8_t bda[6] = {0};
    if (!parse_bda(argv[1], bda)) {
        printf("Invalid MAC address format. Use: XX:XX:XX:XX:XX:XX\n");
        return 1;
    }
#if CONFIG_GMF_EXAMPLE_A2DP_SOURCE
    esp_err_t ret = esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, bda);
#elif CONFIG_GMF_EXAMPLE_A2DP_SINK
    esp_err_t ret = esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK, bda);
#endif  /* CONFIG_GMF_EXAMPLE_A2DP_SOURCE */
    if (ret == ESP_OK) {
        printf("Connecting to device %s...\n", argv[1]);
        memcpy(target_device_bda, bda, sizeof(target_device_bda));
    } else {
        printf("Failed to connect: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_disconnect_device(int argc, char **argv)
{
    if (is_target_bda_empty()) {
        printf("No device is currently connected.\n");
        return 1;
    }
#if CONFIG_GMF_EXAMPLE_A2DP_SOURCE
    esp_err_t ret = esp_bt_audio_classic_disconnect(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, target_device_bda);
#elif CONFIG_GMF_EXAMPLE_A2DP_SINK
    esp_err_t ret = esp_bt_audio_classic_disconnect(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SNK, target_device_bda);
#endif  /* CONFIG_GMF_EXAMPLE_A2DP_SOURCE */
    if (ret == ESP_OK) {
        printf("Disconnecting device...\n");
        memset(target_device_bda, 0, sizeof(target_device_bda));
    } else {
        printf("Failed to disconnect: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC && (CONFIG_GMF_EXAMPLE_A2DP_SOURCE || CONFIG_GMF_EXAMPLE_A2DP_SINK) */

#if CONFIG_GMF_EXAMPLE_HFP_HF
static int cmd_hf_connect(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: hf_connect <mac_address>\n");
        printf("Example: hf_connect 01:02:03:04:05:06\n");
        return 1;
    }

    uint8_t bda[6];
    if (!parse_bda(argv[1], bda)) {
        printf("Invalid MAC address format. Use: XX:XX:XX:XX:XX:XX\n");
        return 1;
    }

    esp_err_t ret = esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF, bda);
    if (ret == ESP_OK) {
        printf("Connecting HFP HF to device %s...\n", argv[1]);
        memcpy(target_device_bda, bda, sizeof(target_device_bda));
    } else {
        printf("Failed to connect HFP HF: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_hf_disconnect(int argc, char **argv)
{
    if (is_target_bda_empty()) {
        printf("No device is currently connected.\n");
        return 1;
    }

    esp_err_t ret = esp_bt_audio_classic_disconnect(ESP_BT_AUDIO_CLASSIC_ROLE_HFP_HF, target_device_bda);
    if (ret == ESP_OK) {
        printf("Disconnecting HFP HF device...\n");
        memset(target_device_bda, 0, sizeof(target_device_bda));
    } else {
        printf("Failed to disconnect HFP HF: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}
#endif  /* CONFIG_GMF_EXAMPLE_HFP_HF */

#if CONFIG_GMF_EXAMPLE_HFP_AG
static int cmd_ag_connect(int argc, char **argv)
{
    if (argc != 2) {
        printf("Usage: ag_connect <mac_address>\n");
        printf("Example: ag_connect 01:02:03:04:05:06\n");
        return 1;
    }

    uint8_t bda[6] = {0};
    if (!parse_bda(argv[1], bda)) {
        printf("Invalid MAC address format. Use: XX:XX:XX:XX:XX:XX\n");
        return 1;
    }

    esp_err_t stop_ret = cli_classic_discovery_stop();
    if (stop_ret != ESP_OK && stop_ret != ESP_ERR_INVALID_STATE) {
        printf("Failed to stop discovery: %s\n", esp_err_to_name(stop_ret));
        return 1;
    }

    esp_err_t ret = esp_bt_audio_classic_connect(ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG, bda);
    if (ret == ESP_OK) {
        printf("Connecting HFP AG to device %s...\n", argv[1]);
        printf("Wait for log: Connection state: SLC_CONNECTED\n");
        memcpy(target_device_bda, bda, sizeof(target_device_bda));
    } else {
        printf("Failed to connect HFP AG: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_ag_disconnect(int argc, char **argv)
{
    if (is_target_bda_empty()) {
        printf("No device is currently connected.\n");
        return 1;
    }

    esp_err_t ret = esp_bt_audio_classic_disconnect(ESP_BT_AUDIO_CLASSIC_ROLE_HFP_AG, target_device_bda);
    if (ret == ESP_OK) {
        printf("Disconnecting HFP AG device...\n");
        memset(target_device_bda, 0, sizeof(target_device_bda));
    } else {
        printf("Failed to disconnect HFP AG: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}
#endif  /* CONFIG_GMF_EXAMPLE_HFP_AG */
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */

static int cmd_call_answer(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_call_answer(0);
    if (ret == ESP_OK) {
        printf("Call answer command sent\n");
    } else {
        printf("Failed to send call answer command: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_call_reject(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_call_reject(0);
    if (ret == ESP_OK) {
        printf("Call reject/terminate command sent\n");
    } else {
        printf("Failed to send call reject/terminate command: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_call_dial(int argc, char **argv)
{
    if (argc > 2) {
        printf("Usage: call_dial [number]\n");
        printf("  number: Optional. If omitted, use the role default number/redial behavior\n");
        return 1;
    }
    const char *number = (argc == 2) ? argv[1] : NULL;
    esp_err_t ret = esp_bt_audio_call_dial(number);
    if (ret == ESP_OK) {
        printf("Call dial command sent\n");
    } else {
        printf("Failed to send call dial command: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_pb_fetch(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: pb_fetch <target> [start_idx] [count]\n");
        printf("  target (1-5 only):\n");
        printf("    1  Main phonebook\n");
        printf("    2  Incoming call history\n");
        printf("    3  Outgoing call history\n");
        printf("    4  Missed call history\n");
        printf("    5  Combined call history\n");
        printf("  start_idx: Start index (default 0)\n");
        printf("  count:     Number of entries, 0 = fetch all (default 0)\n");
        return 1;
    }

    char *endptr = NULL;
    unsigned long tv = strtoul(argv[1], &endptr, 0);
    if (argv[1][0] == '\0' || (endptr && *endptr != '\0') || tv < 1 || tv > 5) {
        printf("Invalid target: %s (use 1-5, see pb_fetch with no args)\n", argv[1]);
        return 1;
    }
    uint8_t target = (uint8_t)tv;

    uint16_t start_idx = 0;
    uint16_t count = 0;
    if (argc >= 3) {
        char *endptr = NULL;
        unsigned long v = strtoul(argv[2], &endptr, 0);
        if (argv[2][0] == '\0' || (endptr && *endptr != '\0') || v > 0xFFFF) {
            printf("Invalid start_idx: %s\n", argv[2]);
            return 1;
        }
        start_idx = (uint16_t)v;
    }
    if (argc >= 4) {
        char *endptr = NULL;
        unsigned long v = strtoul(argv[3], &endptr, 0);
        if (argv[3][0] == '\0' || (endptr && *endptr != '\0') || v > 0xFFFF) {
            printf("Invalid count: %s\n", argv[3]);
            return 1;
        }
        count = (uint16_t)v;
    }

    esp_err_t ret = esp_bt_audio_pb_fetch(target, start_idx, count);
    if (ret == ESP_OK) {
        printf("Phonebook/call history fetch request sent (target=%u, start=%u, count=%u)\n",
               (unsigned)target, (unsigned)start_idx, (unsigned)count);
    } else {
        printf("Failed to send pb_fetch: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
static int cmd_le_connect(int argc, char **argv)
{
    uint8_t bda[6] = {0};
    uint8_t addr_type = 0;
    uint32_t timeout_ms = CONFIG_GMF_EXAMPLE_LE_SCAN_TIMEOUT_MS;

    if (argc < 3) {
        printf("Usage: le_connect <addr_type> <address> [timeout_ms]\n");
        printf("Address is LSB-first (first octet is the least significant), same as LE scan results.\n");
        printf("Example: le_connect 0 01:02:03:04:05:06 10000\n");
        return 1;
    }
    addr_type = (uint8_t)strtoul(argv[1], NULL, 0);
    if (sscanf(argv[2], "%02hhx:%02hhx:%02hhx:%02hhx:%02hhx:%02hhx",
               &bda[0], &bda[1], &bda[2], &bda[3], &bda[4], &bda[5]) != 6) {
        printf("Invalid address format. Use LSB-first XX:XX:XX:XX:XX:XX\n");
        return 1;
    }
    if (argc >= 4) {
        timeout_ms = (uint32_t)strtoul(argv[3], NULL, 0);
    }
    esp_bt_audio_le_scan_stop();
    esp_err_t ret = esp_bt_audio_le_connect(addr_type, bda, timeout_ms);
    if (ret == ESP_OK) {
        printf("LE connect started (%s)\n", argv[2]);
        return 0;
    }
    printf("Failed to start LE connect: %s\n", esp_err_to_name(ret));
    return 1;
}

static int cmd_le_disconnect(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_le_disconnect();
    if (ret == ESP_OK) {
        printf("LE disconnect requested\n");
    } else {
        printf("Failed to disconnect LE link: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

#ifdef CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS
static int cmd_bms_start(int argc, char **argv)
{
    bool adv_was_running = false;
    esp_err_t ret = esp_bt_audio_le_is_advertising(&adv_was_running);
    if (ret != ESP_OK) {
        printf("Failed to query BMS advertising: %s\n", esp_err_to_name(ret));
        return 1;
    }
    ret = esp_bt_audio_le_set_advertising(true);
    if (ret != ESP_OK) {
        printf("Failed to start BMS advertising: %s\n", esp_err_to_name(ret));
        return 1;
    }
    ret = esp_bt_audio_le_broadcast_source_start();
    if (ret == ESP_OK) {
        printf("BMS stream started\n");
        return 0;
    }
    printf("Failed to start BMS stream: %s\n", esp_err_to_name(ret));
    if (!adv_was_running) {
        esp_err_t adv_ret = esp_bt_audio_le_set_advertising(false);
        if (adv_ret != ESP_OK) {
            printf("Failed to restore BMS advertising: %s\n", esp_err_to_name(adv_ret));
        }
    }
    return 1;
}

static int cmd_bms_stop(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_le_broadcast_source_stop();
    if (ret != ESP_OK) {
        printf("Failed to stop BMS stream: %s\n", esp_err_to_name(ret));
        return 1;
    }
    ret = esp_bt_audio_le_set_advertising(false);
    if (ret != ESP_OK) {
        printf("Failed to stop BMS advertising: %s\n", esp_err_to_name(ret));
        return 1;
    }
    printf("BMS stream stopped\n");
    return 0;
}
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS */

#ifdef CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMS
static int cmd_ums_start(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_le_unicast_start();
    if (ret == ESP_OK) {
        printf("UMS start requested on ASE-ready members "
               "(CSIP set search runs automatically after connect/CSIS).\n");
    } else {
        printf("Failed to start UMS stream: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_ums_stop(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_le_unicast_stop();
    if (ret == ESP_OK) {
        printf("UMS unicast stopped\n");
    } else {
        printf("Failed to stop UMS stream: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMS */
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */

#if CONFIG_BT_CLASSIC_ENABLED && defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE)
static int cmd_start_media(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_media_start(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC, NULL);
    if (ret == ESP_OK) {
        printf("Media started\n");
    } else {
        printf("Failed to start media: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}

static int cmd_stop_media(int argc, char **argv)
{
    esp_err_t ret = esp_bt_audio_media_stop(ESP_BT_AUDIO_CLASSIC_ROLE_A2DP_SRC);
    if (ret == ESP_OK) {
        printf("Media stopped\n");
    } else {
        printf("Failed to stop media: %s\n", esp_err_to_name(ret));
    }
    return ret == ESP_OK ? 0 : 1;
}
#endif  /* CONFIG_BT_CLASSIC_ENABLED && defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) */
static int disc_session_stop(void)
{
    int started = 0;

#if CONFIG_BT_CLASSIC_ENABLED && (defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) || defined(CONFIG_GMF_EXAMPLE_HFP_AG))
    esp_err_t classic_ret = cli_classic_discovery_stop();
    if (classic_ret == ESP_OK) {
        printf("Classic inquiry stopped\n");
        started++;
    } else if (classic_ret != ESP_ERR_INVALID_STATE) {
        printf("Failed to stop classic inquiry: %s\n", esp_err_to_name(classic_ret));
    }
#endif  /* CONFIG_BT_CLASSIC_ENABLED && (defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) || defined(CONFIG_GMF_EXAMPLE_HFP_AG)) */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    esp_err_t le_ret = esp_bt_audio_le_scan_stop();
    if (le_ret == ESP_OK) {
        printf("LE scan stopped\n");
        started++;
    } else {
        printf("Failed to stop LE scan: %s\n", esp_err_to_name(le_ret));
    }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
    return started > 0 ? 0 : 1;
}

void cli_bt_discovery_stop(void)
{
    disc_session_stop();
}

static int cmd_disc_start(int argc, char **argv)
{
    const char *name = NULL;
    uint32_t timeout_ms = 0;
#define ERR_RETURN()  {                                                  \
    printf("Usage: disc_start [-n <device_name>] [-t <timeout_ms>]\n");  \
    return 1;                                                            \
}

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-n") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                ERR_RETURN();
            }
            name = argv[++i];
        } else if (strcmp(argv[i], "-t") == 0) {
            char *end = NULL;

            if (i + 1 >= argc) {
                ERR_RETURN();
            }
            unsigned long value = strtoul(argv[++i], &end, 0);
            if (end == argv[i] || *end != '\0') {
                ERR_RETURN();
            }
            timeout_ms = (uint32_t)value;
        } else {
            ERR_RETURN();
        }
    }

    memset(target_device_name, 0, sizeof(target_device_name));
    if (name) {
        strncpy(target_device_name, name, sizeof(target_device_name) - 1);
        target_device_name[sizeof(target_device_name) - 1] = '\0';
        printf("Will auto-connect to '%s' when found\n", target_device_name);
    }

    int started = 0;
#if CONFIG_BT_CLASSIC_ENABLED && (defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) || defined(CONFIG_GMF_EXAMPLE_HFP_AG))
    esp_err_t classic_ret = cli_classic_discovery_start();
    if (classic_ret == ESP_OK) {
        printf("Classic inquiry started\n");
        started++;
    } else {
        printf("Failed to start classic inquiry: %s\n", esp_err_to_name(classic_ret));
    }
#endif  /* CONFIG_BT_CLASSIC_ENABLED && (defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) || defined(CONFIG_GMF_EXAMPLE_HFP_AG)) */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    timeout_ms = timeout_ms > 0 ? timeout_ms : CONFIG_GMF_EXAMPLE_LE_SCAN_TIMEOUT_MS;
    esp_err_t le_ret = esp_bt_audio_le_scan_start(timeout_ms);
    if (le_ret == ESP_OK) {
        printf("LE scan started (%u ms)\n", (unsigned)timeout_ms);
        started++;
    } else {
        printf("Failed to start LE scan: %s\n", esp_err_to_name(le_ret));
    }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
    return started > 0 ? 0 : 1;
}

static int cmd_disc_stop(int argc, char **argv)
{
    return disc_session_stop();
}

void cli_register_bt(void)
{
    const esp_console_cmd_t play_cmd = {
        .command = "play",
        .help = "Send media play command",
        .hint = NULL,
        .func = &cmd_playback_play,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&play_cmd));

    const esp_console_cmd_t pause_cmd = {
        .command = "pause",
        .help = "Send media pause command",
        .hint = NULL,
        .func = &cmd_playback_pause,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&pause_cmd));

    const esp_console_cmd_t stop_cmd = {
        .command = "stop",
        .help = "Send media stop command",
        .hint = NULL,
        .func = &cmd_playback_stop,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&stop_cmd));

    const esp_console_cmd_t next_cmd = {
        .command = "next",
        .help = "Send media next track command",
        .hint = NULL,
        .func = &cmd_playback_next,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&next_cmd));

    const esp_console_cmd_t prev_cmd = {
        .command = "prev",
        .help = "Send media previous track command",
        .hint = NULL,
        .func = &cmd_playback_prev,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&prev_cmd));

    const esp_console_cmd_t metadata_cmd = {
        .command = "metadata",
        .help = "Request media metadata with mask",
        .hint = "<mask>",
        .func = &cmd_playback_metadata,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&metadata_cmd));

    const esp_console_cmd_t vol_set_cmd = {
        .command = "vol_set",
        .help = "Set volume level (0-100)",
        .hint = "<volume>",
        .func = &cmd_volume_set,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&vol_set_cmd));

    const esp_console_cmd_t vol_up_cmd = {
        .command = "vol_up",
        .help = "Increase volume by 10",
        .hint = NULL,
        .func = &cmd_volume_up,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&vol_up_cmd));

    const esp_console_cmd_t vol_down_cmd = {
        .command = "vol_down",
        .help = "Decrease volume by 10",
        .hint = NULL,
        .func = &cmd_volume_down,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&vol_down_cmd));

#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC && (CONFIG_GMF_EXAMPLE_A2DP_SOURCE || CONFIG_GMF_EXAMPLE_A2DP_SINK)
    {
        const esp_console_cmd_t connect_cmd = {
            .command = "classic_connect",
            .help = "Connect to a Classic Bluetooth device",
            .hint = "<mac_address>",
            .func = &cmd_connect_device,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&connect_cmd));
    }

    {
        const esp_console_cmd_t disconnect_cmd = {
            .command = "classic_disconnect",
            .help = "Disconnect from current Classic Bluetooth device",
            .hint = NULL,
            .func = &cmd_disconnect_device,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&disconnect_cmd));
    }

#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC && (CONFIG_GMF_EXAMPLE_A2DP_SOURCE || CONFIG_GMF_EXAMPLE_A2DP_SINK) */

#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC
#if CONFIG_GMF_EXAMPLE_HFP_HF
    {
        const esp_console_cmd_t hf_connect_cmd = {
            .command = "hf_connect",
            .help = "Connect HFP HF to a Bluetooth device",
            .hint = "<mac_address>",
            .func = &cmd_hf_connect,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&hf_connect_cmd));
    }

    {
        const esp_console_cmd_t hf_disconnect_cmd = {
            .command = "hf_disconnect",
            .help = "Disconnect HFP HF from current Bluetooth device",
            .hint = NULL,
            .func = &cmd_hf_disconnect,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&hf_disconnect_cmd));
    }
#endif  /* CONFIG_GMF_EXAMPLE_HFP_HF */

#if CONFIG_GMF_EXAMPLE_HFP_AG
    {
        const esp_console_cmd_t ag_connect_cmd = {
            .command = "ag_connect",
            .help = "Connect HFP AG to a Bluetooth HF device",
            .hint = "<mac_address>",
            .func = &cmd_ag_connect,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&ag_connect_cmd));
    }

    {
        const esp_console_cmd_t ag_disconnect_cmd = {
            .command = "ag_disconnect",
            .help = "Disconnect HFP AG from current Bluetooth device",
            .hint = NULL,
            .func = &cmd_ag_disconnect,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&ag_disconnect_cmd));
    }

#endif  /* CONFIG_GMF_EXAMPLE_HFP_AG */
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC */

    const esp_console_cmd_t call_answer_cmd = {
        .command = "call_answer",
        .help = "Answer incoming call or simulate AG answer",
        .hint = NULL,
        .func = &cmd_call_answer,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&call_answer_cmd));

    const esp_console_cmd_t call_reject_cmd = {
        .command = "call_reject",
        .help = "Reject or terminate call",
        .hint = NULL,
        .func = &cmd_call_reject,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&call_reject_cmd));

    const esp_console_cmd_t call_dial_cmd = {
        .command = "call_dial",
        .help = "Dial number or simulate AG outgoing call",
        .hint = "[number]",
        .func = &cmd_call_dial,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&call_dial_cmd));

    const esp_console_cmd_t pb_fetch_cmd = {
        .command = "pb_fetch",
        .help = "Fetch phonebook or call history, target 1-5 = main_pb/incoming/outgoing/missed/combined",
        .hint = "<target> [start_idx] [count]",
        .func = &cmd_pb_fetch,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&pb_fetch_cmd));

#if CONFIG_BT_CLASSIC_ENABLED && defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE)
    const esp_console_cmd_t start_media_cmd = {
        .command = "start_media",
        .help = "Start media playback",
        .hint = NULL,
        .func = &cmd_start_media,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&start_media_cmd));

    const esp_console_cmd_t stop_media_cmd = {
        .command = "stop_media",
        .help = "Stop media playback",
        .hint = NULL,
        .func = &cmd_stop_media,
    };
    ESP_ERROR_CHECK(esp_console_cmd_register(&stop_media_cmd));
#endif  /* CONFIG_BT_CLASSIC_ENABLED && defined(CONFIG_GMF_EXAMPLE_A2DP_SOURCE) */

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC || CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    {
        const esp_console_cmd_t disc_start_cmd = {
            .command = "disc_start",
            .help = "Start discovery for enabled Classic and/or LE",
            .hint = "[-n <device_name>] [-t <timeout_ms>]",
            .func = &cmd_disc_start,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&disc_start_cmd));
    }

    {
        const esp_console_cmd_t disc_stop_cmd = {
            .command = "disc_stop",
            .help = "Stop discovery started by disc_start",
            .hint = NULL,
            .func = &cmd_disc_stop,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&disc_stop_cmd));
    }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_CLASSIC || CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */

#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    {
        const esp_console_cmd_t le_connect_cmd = {
            .command = "le_connect",
            .help = "Connect LE peer",
            .hint = "<addr_type> <mac_address> [timeout_ms]",
            .func = &cmd_le_connect,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&le_connect_cmd));
    }

    {
        const esp_console_cmd_t le_disconnect_cmd = {
            .command = "le_disconnect",
            .help = "Disconnect LE ACL link",
            .hint = NULL,
            .func = &cmd_le_disconnect,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&le_disconnect_cmd));
    }

#ifdef CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS
    {
        const esp_console_cmd_t bms_start_cmd = {
            .command = "bms_start",
            .help = "Start BMS stream",
            .hint = NULL,
            .func = &cmd_bms_start,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&bms_start_cmd));
    }

    {
        const esp_console_cmd_t bms_stop_cmd = {
            .command = "bms_stop",
            .help = "Stop BMS stream",
            .hint = NULL,
            .func = &cmd_bms_stop,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&bms_stop_cmd));
    }
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_BMS */

#ifdef CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMS
    {
        const esp_console_cmd_t ums_start_cmd = {
            .command = "ums_start",
            .help = "Start UMS on ASE-ready members (set search is automatic after CSIS)",
            .hint = NULL,
            .func = &cmd_ums_start,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&ums_start_cmd));
    }

    {
        const esp_console_cmd_t ums_stop_cmd = {
            .command = "ums_stop",
            .help = "Stop UMS unicast client stream",
            .hint = NULL,
            .func = &cmd_ums_stop,
        };
        ESP_ERROR_CHECK(esp_console_cmd_register(&ums_stop_cmd));
    }
#endif  /* CONFIG_GMF_EXAMPLE_LE_TMAP_ROLE_UMS */
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
}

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
static int tasks_info(int argc, char **argv)
{
    return esp_gmf_oal_sys_get_real_time_stats(1000, false);
}

static bool parse_log_level(const char *level_str, esp_log_level_t *level)
{
    if (strcmp(level_str, "none") == 0 || strcmp(level_str, "0") == 0) {
        *level = ESP_LOG_NONE;
    } else if (strcmp(level_str, "error") == 0 || strcmp(level_str, "err") == 0 || strcmp(level_str, "1") == 0) {
        *level = ESP_LOG_ERROR;
    } else if (strcmp(level_str, "warn") == 0 || strcmp(level_str, "warning") == 0 || strcmp(level_str, "2") == 0) {
        *level = ESP_LOG_WARN;
    } else if (strcmp(level_str, "info") == 0 || strcmp(level_str, "3") == 0) {
        *level = ESP_LOG_INFO;
    } else if (strcmp(level_str, "debug") == 0 || strcmp(level_str, "4") == 0) {
        *level = ESP_LOG_DEBUG;
    } else if (strcmp(level_str, "verbose") == 0 || strcmp(level_str, "5") == 0) {
        *level = ESP_LOG_VERBOSE;
    } else {
        return false;
    }
    return true;
}

static int log_level(int argc, char **argv)
{
    if (argc != 3) {
        printf("Usage: log_level <tag|*> <none|error|warn|info|debug|verbose|0-5>\n");
        printf("Example: log_level CLK_SYNC_EL debug\n");
        printf("Example: log_level * warn\n");
        return 1;
    }

    esp_log_level_t level = ESP_LOG_NONE;
    if (!parse_log_level(argv[2], &level)) {
        printf("Invalid log level: %s\n", argv[2]);
        return 1;
    }

    esp_log_level_set(argv[1], level);
    printf("Set log level: tag=%s level=%s\n", argv[1], argv[2]);
    return 0;
}

void cli_register_sys()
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
        {
            .command = "tasks",
            .help = "Get information about running tasks",
            .hint = NULL,
            .func = &tasks_info,
        },
        {
            .command = "log_level",
            .help = "Set runtime log level for a tag or *",
            .hint = "<tag|*> <level>",
            .func = &log_level,
        }};

    for (int i = 0; i < sizeof(cmds) / sizeof(esp_console_cmd_t); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
}

void cli_init(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_config.prompt = "BTAudio >";
#if CONFIG_ESP_CONSOLE_UART
    esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uart_config, &repl_config, &repl));
#elif CONFIG_ESP_CONSOLE_USB_CDC
    esp_console_dev_usb_cdc_config_t cdc_config = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_cdc(&cdc_config, &repl_config, &repl));
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t usbjtag_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&usbjtag_config, &repl_config, &repl));
#endif  /* CONFIG_ESP_CONSOLE_UART */

    cli_register_sys();
    cli_register_bt();

    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}

bool cli_bt_device_found(esp_bt_audio_tech_t tech, const char *name)
{
    bool connect = false;

    if (!name || target_device_name[0] == '\0' || strstr(name, target_device_name) == NULL) {
        return false;
    }

#if CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_A2DP_SOURCE
    if (tech == ESP_BT_AUDIO_TECH_CLASSIC) {
        connect = true;
    }
#endif  /* CONFIG_BT_CLASSIC_ENABLED && CONFIG_GMF_EXAMPLE_A2DP_SOURCE */
#if CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE
    if (tech == ESP_BT_AUDIO_TECH_LE) {
        connect = true;
    }
#endif  /* CONFIG_GMF_EXAMPLE_AUDIO_TECH_LE */
    if (!connect) {
        return false;
    }

    ESP_LOGI(TAG, "Found target device '%s', scheduling auto-connect...", target_device_name);
    return true;
}

void cli_bt_target_consume(void)
{
    memset(target_device_name, 0, sizeof(target_device_name));
}

void cli_bt_device_conn_st_chg(const uint8_t *bda, bool connected)
{
    if (connected) {
        memcpy(target_device_bda, bda, sizeof(target_device_bda));
    } else {
        memset(target_device_bda, 0, sizeof(target_device_bda));
    }
}
