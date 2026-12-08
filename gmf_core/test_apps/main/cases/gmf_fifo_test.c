/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <sys/stat.h>
#include "unity.h"
#include "string.h"
#include "freertos/FreeRTOS.h"
#include "esp_private/esp_clk.h"
#include "esp_log.h"

#include "esp_gmf_oal_mem.h"
#include "esp_gmf_fifo.h"
#include "gmf_ut_common.h"

static const char *TAG = "TEST_ESP_GMF_FIFO";
static bool read_is_done;
static bool write_is_done;
static bool is_abort_read;
static bool is_abort_write;
static bool read_run;
static bool write_run;
static bool read_open_failed;
static bool write_open_failed;

static const char *file_name  = "/sdcard/gmf_ut_test.mp3";
static const char *file2_name = "/sdcard/gmf_ut_test_out.mp3";

static void read_task(void *param)
{
    esp_gmf_fifo_handle_t fifo = (esp_gmf_fifo_handle_t)param;
    esp_gmf_data_bus_block_t blk = {0};
    FILE *f = fopen(file_name, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        read_open_failed = true;
        esp_gmf_fifo_abort(fifo);
        goto read_task_err;
    }

    int len = 4096;
    struct stat sz = {0};
    stat(file_name, &sz);
    ESP_LOGI(TAG, "Going to read, %p, file size %ld", param, sz.st_size);
    read_run = true;
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    uint32_t file_size = 0;
    while (read_run) {
        int ret = esp_gmf_fifo_acquire_write(fifo, &blk, len, portMAX_DELAY);
        if (ret != ESP_GMF_ERR_OK) {
            if (ret == ESP_GMF_IO_ABORT) {
                is_abort_write = true;
            }
            ESP_LOGE(TAG, "Acquire write failed, ret:%d", ret);
            break;
        }
        ret = fread(blk.buf, 1, len, f);
        blk.valid_size = ret;
        file_size +=blk.valid_size;
        start_cnt = esp_clk_rtc_time();
        esp_gmf_fifo_release_write(fifo, &blk, portMAX_DELAY);
        total_cnt += (esp_clk_rtc_time() - start_cnt);
        if (ret == 0) {
            esp_gmf_fifo_done_write(fifo);
            blk.is_last = true;
            read_run = false;
        }
    }
    ESP_LOGW(TAG, "Done to read, consumed time:%ld, read size:%ld", total_cnt, file_size);
read_task_err:
    if (f) {
        fclose(f);
    }
    read_is_done = true;
    vTaskDelete(NULL);
}

static void write_task(void *param)
{
    ESP_LOGI(TAG, "Going to write, %p", param);
    esp_gmf_fifo_handle_t fifo = (esp_gmf_fifo_handle_t)param;
    esp_gmf_data_bus_block_t blk = {0};
    FILE *f = fopen(file2_name, "wb+");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        write_open_failed = true;
        esp_gmf_fifo_abort(fifo);
        goto write_task_err;
    }
    int len = 4096;
    write_run = true;
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    uint32_t file_size = 0;
    while (write_run) {
        start_cnt = esp_clk_rtc_time();
        int ret = esp_gmf_fifo_acquire_read(fifo, &blk, len, portMAX_DELAY);
        if (ret != ESP_GMF_ERR_OK) {
            if (ret == ESP_GMF_IO_ABORT) {
                is_abort_read = true;
            }
            ESP_LOGE(TAG, "Acquire read failed, ret:%d", ret);
            break;
        }
        total_cnt += (esp_clk_rtc_time() - start_cnt);
        file_size += blk.valid_size;

        ret = fwrite(blk.buf, 1, blk.valid_size, f);
        fflush(f);
        esp_gmf_fifo_release_read(fifo, &blk, 0);
        if (blk.is_last) {
            write_run = false;
            break;
        }
    }
    ESP_LOGW(TAG, "Done to write, consumed time:%ld, file size:%ld", total_cnt, file_size);
write_task_err:
    if (f) {
        fclose(f);
    }
    write_is_done = true;
    vTaskDelete(NULL);
}

TEST_CASE("FIFO read and write on different task", "[ESP_GMF_FIFO]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_FIFO", ESP_LOG_VERBOSE);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_fifo_handle_t fifo = NULL;
    esp_gmf_fifo_create(10, 1, &fifo);
    ESP_LOGI(TAG, "TEST Create GMF FIFO, %p", fifo);
    TEST_ASSERT_NOT_NULL(fifo);
    uint8_t priority[][2] = {{5, 5}, {0, 10}, {10, 0}};

    for (size_t i = 0; i < sizeof(priority) / sizeof(priority[0]); i++) {
        ESP_LOGW(TAG, "Test FIFO with priority %d, %d\r\n", priority[i][0], priority[i][1]);
        read_is_done = false;
        write_is_done = false;
        read_open_failed = false;
        write_open_failed = false;
        xTaskCreate(read_task, "read", 4096, fifo, priority[i][0], NULL);
        xTaskCreate(write_task, "write", 4096, fifo, priority[i][1], NULL);
        while (1) {
            vTaskDelay(10 / portTICK_PERIOD_MS);
            if (read_is_done && write_is_done) {
                break;
            }
        }
        if (read_open_failed || write_open_failed) {
            break;
        }
        int ret = verify_two_files(file_name, file2_name);
        TEST_ASSERT_EQUAL(ret, ESP_OK);
        esp_gmf_fifo_reset(fifo);
    }

    esp_gmf_fifo_destroy(fifo);

    esp_gmf_ut_release_fs();
    vTaskDelay(10 / portTICK_PERIOD_MS);
    TEST_ASSERT_FALSE_MESSAGE(read_open_failed, "Open input file failed");
    TEST_ASSERT_FALSE_MESSAGE(write_open_failed, "Open output file failed");
}

TEST_CASE("Abort when FIFO read and write on different task", "[ESP_GMF_FIFO]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_FIFO", ESP_LOG_VERBOSE);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_fifo_handle_t fifo = NULL;
    esp_gmf_fifo_create(10, 1, &fifo);
    ESP_LOGI(TAG, "TEST Create GMF FIFO, %p", fifo);
    TEST_ASSERT_NOT_NULL(fifo);
    uint8_t priority[][2] = {{5, 5}, {0, 10}, {10, 0}};

    for (size_t i = 0; i < sizeof(priority) / sizeof(priority[0]); i++) {
        ESP_LOGW(TAG, "Test FIFO with priority %d, %d\r\n", priority[i][0], priority[i][1]);
        read_is_done = false;
        write_is_done = false;
        read_open_failed = false;
        write_open_failed = false;
        is_abort_read = false;
        is_abort_write = false;
        xTaskCreate(read_task, "read", 4096, fifo, priority[i][0], NULL);
        xTaskCreate(write_task, "write", 4096, fifo, priority[i][1], NULL);
        int timeout_ms = 100 * ((i % 3) + 1);
        while (1) {
            vTaskDelay(10 / portTICK_PERIOD_MS);
            timeout_ms -= 10;
            if (timeout_ms == 0) {
                esp_gmf_fifo_abort(fifo);
                vTaskDelay(100 / portTICK_PERIOD_MS);
            }
            if (read_is_done && write_is_done) {
                break;
            }
        }
        if (read_open_failed || write_open_failed) {
            break;
        }
        if (write_run) {
            TEST_ASSERT_TRUE(is_abort_read);
        }
        if (read_run) {
            TEST_ASSERT_TRUE(is_abort_write);
        }
        esp_gmf_fifo_reset(fifo);
    }

    esp_gmf_fifo_destroy(fifo);

    esp_gmf_ut_release_fs();
    vTaskDelay(10 / portTICK_PERIOD_MS);
    TEST_ASSERT_FALSE_MESSAGE(read_open_failed, "Open input file failed");
    TEST_ASSERT_FALSE_MESSAGE(write_open_failed, "Open output file failed");
}

TEST_CASE("Abort and clear abort function", "[ESP_GMF_FIFO]")
{
    esp_log_level_set("*", ESP_LOG_INFO);

    esp_gmf_fifo_handle_t fifo = NULL;
    esp_gmf_fifo_create(4, 1024, &fifo);
    TEST_ASSERT_NOT_NULL(fifo);
    esp_gmf_data_bus_block_t blk = {0};
    uint8_t test_data[1024];
    memset(test_data, 0xAA, sizeof(test_data));

    int ret = esp_gmf_fifo_acquire_write(fifo, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    memcpy(blk.buf, test_data, sizeof(test_data));
    blk.valid_size = sizeof(test_data);
    ret = esp_gmf_fifo_release_write(fifo, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_fifo_abort(fifo);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_fifo_acquire_read(fifo, &blk, sizeof(test_data), 0);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_ABORT, ret);

    ret = esp_gmf_fifo_acquire_write(fifo, &blk, sizeof(test_data), 0);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_ABORT, ret);

    ret = esp_gmf_fifo_clear_abort(fifo);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_fifo_acquire_read(fifo, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);
    TEST_ASSERT_EQUAL(sizeof(test_data), blk.valid_size);

    for (int i = 0; i < sizeof(test_data); i++) {
        TEST_ASSERT_EQUAL(0xAA, ((uint8_t *)blk.buf)[i]);
    }

    ret = esp_gmf_fifo_release_read(fifo, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_fifo_acquire_write(fifo, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    memcpy(blk.buf, test_data, sizeof(test_data));
    blk.valid_size = sizeof(test_data);
    ret = esp_gmf_fifo_release_write(fifo, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    esp_gmf_fifo_destroy(fifo);
}

TEST_CASE("FIFO zero-byte non-EOS release_write rolls back", "[ESP_GMF_FIFO]")
{
    esp_gmf_fifo_handle_t fifo = NULL;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_fifo_create(2, 1, &fifo));
    TEST_ASSERT_NOT_NULL(fifo);

    esp_gmf_data_bus_block_t blk = {0};
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_fifo_acquire_write(fifo, &blk, 256, 0));
    blk.valid_size = 0;
    blk.is_last = false;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_fifo_release_write(fifo, &blk, 0));

    /* Reader must not see a 0-byte non-EOS block */
    esp_gmf_data_bus_block_t rblk = {0};
    TEST_ASSERT_EQUAL(ESP_GMF_IO_TIMEOUT, esp_gmf_fifo_acquire_read(fifo, &rblk, 256, 0));

    /* Subsequent real write still succeeds and reuses the rolled-back slot */
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_fifo_acquire_write(fifo, &blk, 256, 0));
    memset(blk.buf, 0x5A, 128);
    blk.valid_size = 128;
    blk.is_last = true;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_fifo_release_write(fifo, &blk, 0));

    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_fifo_acquire_read(fifo, &rblk, 256, 0));
    TEST_ASSERT_EQUAL(128, rblk.valid_size);
    TEST_ASSERT_TRUE(rblk.is_last);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_fifo_release_read(fifo, &rblk, 0));

    esp_gmf_fifo_destroy(fifo);
}
