/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_gmf_oal_thread.h"
#include "esp_gmf_oal_mem.h"
#include "esp_gmf_oal_sys.h"

#define TAG  "GMF_APP_SYS"

typedef enum {
    SYS_MONITOR_STATE_STOPPED  = 0,
    SYS_MONITOR_STATE_STARTED  = 1,
    SYS_MONITOR_STATE_STOPPING = 2,
} sys_monitor_state_t;

static volatile sys_monitor_state_t mon_state = SYS_MONITOR_STATE_STOPPED;

static void sys_monitor_task(void *para)
{
    while (mon_state == SYS_MONITOR_STATE_STARTED) {
        vTaskDelay(5000 / portTICK_PERIOD_MS);
        esp_gmf_oal_sys_get_real_time_stats(1000, false);
        ESP_GMF_MEM_SHOW("MONITOR");
    }
    mon_state = SYS_MONITOR_STATE_STOPPED;
    esp_gmf_oal_thread_delete(NULL);
}

void esp_gmf_app_sys_monitor_start(void)
{
    if (mon_state == SYS_MONITOR_STATE_STARTED) {
        ESP_LOGW(TAG, "System monitor already started");
        return;
    }
    mon_state = SYS_MONITOR_STATE_STARTED;
    if (esp_gmf_oal_thread_create(NULL, "sys_monitor", sys_monitor_task, NULL,
                                  (4 * 1024), 1, true, 0) != ESP_GMF_ERR_OK) {
        mon_state = SYS_MONITOR_STATE_STOPPED;
    }
}

void esp_gmf_app_sys_monitor_stop(void)
{
    if (mon_state != SYS_MONITOR_STATE_STOPPED) {
        mon_state = SYS_MONITOR_STATE_STOPPING;
        while (mon_state != SYS_MONITOR_STATE_STOPPED) {
            vTaskDelay(100 / portTICK_PERIOD_MS);
        }
    }
}
