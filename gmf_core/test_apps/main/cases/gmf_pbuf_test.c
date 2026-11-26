/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"
#include "string.h"
#include "freertos/FreeRTOS.h"
#include "esp_private/esp_clk.h"
#include "esp_log.h"

#include "esp_gmf_oal_mem.h"
#include "gmf_ut_common.h"
#include "esp_gmf_pbuf.h"

static const char *TAG = "TEST_ESP_GMF_PBUF";
static bool        read_is_done;
static bool        write_is_done;
static bool        is_abort_read;
static bool        is_abort_write;
static bool        read_run;
static bool        write_run;

static const char *file_name  = "/sdcard/gmf_ut_test.mp3";
static const char *file2_name = "/sdcard/gmf_ut_test_out.mp3";
extern uint32_t    mem_start;

static void read_task(void *param)
{
    ESP_LOGI(TAG, "Going to read, %p", param);
    esp_gmf_pbuf_handle_t pbuf = (esp_gmf_pbuf_handle_t)param;
    FILE *f = fopen(file_name, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed on %s", __func__);
        goto read_task_err;
    }
    int read_len = 4 * 1024;
    char *buf = esp_gmf_oal_malloc(read_len);
    ESP_GMF_MEM_CHECK(TAG, buf, goto read_task_err);
    read_run = true;
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    int mem_start = 0;
    esp_gmf_data_bus_block_t blk = {0};
    while (read_run) {
        int ret = esp_gmf_pbuf_acquire_write(pbuf, &blk, read_len, portMAX_DELAY);
        if (ret == ESP_GMF_IO_FAIL) {
            // Pbuf is full, waiting the buffer to be read.
            vTaskDelay(1);
            continue;
        }
        if (ret == ESP_GMF_IO_ABORT) {
            is_abort_write = true;
            break;
        }
        ret = fread(blk.buf, 1, blk.buf_length, f);
        ESP_LOGD(TAG, "Reading from file, ret:%d, buf:%p, len:%d", ret, blk.buf, blk.buf_length);
        blk.valid_size = ret;
        start_cnt = esp_clk_rtc_time();
        esp_gmf_pbuf_release_write(pbuf, &blk, 0);
        total_cnt += (esp_clk_rtc_time() - start_cnt);
        if (ret != blk.buf_length) {
            esp_gmf_pbuf_done_write(pbuf);
            blk.is_last = true;
            read_run = false;
        }
    }
    fclose(f);
    esp_gmf_oal_free(buf);
    ESP_LOGI(TAG, "Done to read, %" PRIu32 ", memory time:%d", total_cnt, mem_start);
read_task_err:
    read_is_done = true;
    vTaskDelete(NULL);
}

static void write_task(void *param)
{
    ESP_LOGI(TAG, "Going to write, %p", param);
    esp_gmf_pbuf_handle_t pbuf = (esp_gmf_pbuf_handle_t)param;
    FILE *f = fopen(file2_name, "wb+");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        goto write_task_err;
    }
    write_run = true;
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    esp_gmf_data_bus_block_t blk = {0};
    while (write_run) {
        start_cnt = esp_clk_rtc_time();
        int ret = esp_gmf_pbuf_acquire_read(pbuf, &blk, 0, portMAX_DELAY);
        if (ret == ESP_GMF_IO_FAIL) {
            // Pbuf is empty, waiting the buffer to be fill.
            vTaskDelay(1);
            continue;
        }
        if (ret == ESP_GMF_IO_ABORT) {
            is_abort_read = true;
            break;
        }
        total_cnt += (esp_clk_rtc_time() - start_cnt);
        ESP_LOGD(TAG, "Writing to file, ret:%d, buf:%p, len:%d", ret, blk.buf, blk.valid_size);
        ret = fwrite(blk.buf, 1, blk.valid_size, f);
        if (blk.is_last) {
            write_run = false;
        }
        esp_gmf_pbuf_release_read(pbuf, &blk, 0);
    }
    ESP_LOGI(TAG, "Done to write, %" PRIu32 "", total_cnt);
write_task_err:
    fclose(f);
    write_is_done = true;
    vTaskDelete(NULL);
}

static void wr_rd_task(void *param)
{
    ESP_LOGI(TAG, "Going to write and read, %p", param);
    esp_gmf_pbuf_handle_t pbuf = (esp_gmf_pbuf_handle_t)param;
    FILE *f = fopen(file_name, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        goto wr_task_err;
    }
    FILE *fw = fopen(file2_name, "wb+");
    if (fw == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        goto wr_task_err;
    }
    int read_len = 4 * 1024;
    read_run = true;
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    int mem_start = 0;
    esp_gmf_data_bus_block_t blk = {0};
    while (read_run) {
        esp_gmf_pbuf_acquire_write(pbuf, &blk, read_len, portMAX_DELAY);
        int ret = fread(blk.buf, 1, blk.buf_length, f);
        blk.valid_size = ret;
        start_cnt = esp_clk_rtc_time();
        esp_gmf_pbuf_release_write(pbuf, &blk, 0);
        total_cnt += (esp_clk_rtc_time() - start_cnt);
        if (ret != read_len) {
            esp_gmf_pbuf_done_write(pbuf);
            blk.is_last = true;
            ESP_LOGE(TAG, "Reading less than expected, buf:%p, vld:%d, len:%d, expected:%d", blk.buf, blk.valid_size, blk.buf_length, read_len);
        } else {
            ESP_LOGD(TAG, "Reading, buf:%p,vld:%d, len:%d, expected:%d", blk.buf, blk.valid_size, blk.buf_length, read_len);
        }

        esp_gmf_data_bus_block_t rd_blk = {0};
        start_cnt = esp_clk_rtc_time();
        ret = esp_gmf_pbuf_acquire_read(pbuf, &rd_blk, 0, portMAX_DELAY);
        total_cnt += (esp_clk_rtc_time() - start_cnt);
        ESP_LOGD(TAG, "Witing, ret:%d, buf:%p, buf:%d, last:%d", ret, rd_blk.buf, rd_blk.valid_size, rd_blk.is_last);
        ret = fwrite(rd_blk.buf, 1, rd_blk.valid_size, fw);
        if (rd_blk.is_last == true) {
            read_run = 0;
        }
        esp_gmf_pbuf_release_read(pbuf, &rd_blk, 0);
    }
    fclose(f);
    fclose(fw);
    // esp_gmf_oal_free(buf);
    ESP_LOGI(TAG, "Done to read, %ld, memory time:%d", total_cnt, mem_start);
wr_task_err:
    read_is_done = true;
    vTaskDelete(NULL);
}

// Multiple acquire write one times
// And check the capacity
static void wr_rd_task2(void *param)
{
    ESP_LOGI(TAG, "Going to write and read, %p", param);
    esp_gmf_pbuf_handle_t pbuf = (esp_gmf_pbuf_handle_t)param;
    FILE *f = fopen(file_name, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        goto wr_task_err;
    }
    FILE *fw = fopen(file2_name, "wb+");
    if (fw == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        goto wr_task_err;
    }
    int read_len = 4 * 1024;
    read_run = true;
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    int mem_start = 0;
    esp_gmf_data_bus_block_t blk = {0};
    while (read_run) {
        for (int i = 0; i < 3; ++i) {
            esp_gmf_pbuf_acquire_write(pbuf, &blk, read_len, portMAX_DELAY);
            int ret = fread(blk.buf, 1, blk.buf_length, f);
            blk.valid_size = ret;
            start_cnt = esp_clk_rtc_time();
            esp_gmf_pbuf_release_write(pbuf, &blk, 0);
            total_cnt += (esp_clk_rtc_time() - start_cnt);
            if (ret != read_len) {
                ESP_LOGW(TAG, "Write, buf:%p,vld:%d, len:%d,%d", blk.buf, blk.valid_size, blk.buf_length, blk.is_last);
                esp_gmf_pbuf_done_write(pbuf);
                blk.is_last = true;
                break;
            } else {
                ESP_LOGD(TAG, "Write, buf:%p,vld:%d, len:%d", blk.buf, blk.valid_size, blk.buf_length);
            }
        }

        esp_gmf_data_bus_block_t rd_blk = {0};
        start_cnt = esp_clk_rtc_time();
        while (1) {
            int ret = esp_gmf_pbuf_acquire_read(pbuf, &rd_blk, 0, portMAX_DELAY);
            if (ret == ESP_GMF_IO_FAIL) {
                break;
            }
            total_cnt += (esp_clk_rtc_time() - start_cnt);
            ret = fwrite(rd_blk.buf, 1, rd_blk.valid_size, fw);
            if (rd_blk.is_last == true) {
                read_run = 0;
                ESP_LOGW(TAG, "Read, %p, buf_len:%d, last:%d", rd_blk.buf, rd_blk.valid_size, rd_blk.is_last);
                break;
            } else {
                ESP_LOGD(TAG, "Read, %p, buf_len:%d, last:%d", rd_blk.buf, rd_blk.valid_size, rd_blk.is_last);
            }
            esp_gmf_pbuf_release_read(pbuf, &rd_blk, 0);
        }
    }
    fclose(f);
    fclose(fw);
    ESP_LOGI(TAG, "Done to read, %ld, memory time:%d", total_cnt, mem_start);
wr_task_err:
    read_is_done = true;
    vTaskDelete(NULL);
}

TEST_CASE("One task for read write test", "[ESP_GMF_PBUF]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("ESP_GMF_PBUF", ESP_LOG_INFO);
    ESP_LOGI(TAG, "TEST Create GMF Pbuf");

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    read_is_done = false;
    esp_gmf_pbuf_handle_t pbuf = NULL;
    esp_gmf_pbuf_create(10, &pbuf);
    ESP_LOGI(TAG, "TEST Create GMF, %p", pbuf);
    TEST_ASSERT_NOT_NULL(pbuf);
    uint32_t start_cnt = esp_clk_rtc_time();
    xTaskCreate(wr_rd_task, "one_rw", 4096, pbuf, 5, NULL);
    while (1) {
        vTaskDelay(2 / portTICK_PERIOD_MS);
        if (read_is_done) {
            break;
        }
    }
    ESP_LOGW(TAG, "Taken %lld ms to copy file, start to verify the files", (esp_clk_rtc_time() - start_cnt) / 1000);
    int ret = verify_two_files(file_name, file2_name);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    esp_gmf_pbuf_destroy(pbuf);
    esp_gmf_ut_release_fs();
    vTaskDelay(100);
    ESP_LOGI(TAG, "%s,%d", __func__, __LINE__);
}

TEST_CASE("One task for multiple read write test", "[ESP_GMF_PBUF]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("ESP_GMF_PBUF", ESP_LOG_INFO);
    ESP_LOGI(TAG, "TEST Create GMF Pbuf");

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    read_is_done = false;
    esp_gmf_pbuf_handle_t pbuf = NULL;
    esp_gmf_pbuf_create(10, &pbuf);
    ESP_LOGI(TAG, "TEST Create GMF, %p", pbuf);
    TEST_ASSERT_NOT_NULL(pbuf);
    uint32_t start_cnt = esp_clk_rtc_time();
    xTaskCreate(wr_rd_task2, "MULT_RW", 4096, pbuf, 5, NULL);
    while (1) {
        vTaskDelay(2 / portTICK_PERIOD_MS);
        if (read_is_done) {
            break;
        }
    }
    ESP_LOGW(TAG, "Taken %lld ms to copy file.Start verify the files", (esp_clk_rtc_time() - start_cnt) / 1000);
    int ret = verify_two_files(file_name, file2_name);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    esp_gmf_pbuf_destroy(pbuf);
    esp_gmf_ut_release_fs();
    vTaskDelay(100);
    ESP_LOGI(TAG, "%s,%d", __func__, __LINE__);
}

TEST_CASE("Read task and write task thread safe test", "[ESP_GMF_PBUF]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("ESP_GMF_PBUF", ESP_LOG_INFO);
    ESP_LOGI(TAG, "TEST Create GMF Pbuf");

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    read_is_done = false;
    write_is_done = false;
    esp_gmf_pbuf_handle_t pbuf = NULL;
    esp_gmf_pbuf_create(10, &pbuf);
    ESP_LOGI(TAG, "TEST Create GMF, %p", pbuf);
    TEST_ASSERT_NOT_NULL(pbuf);
    uint32_t start_cnt = esp_clk_rtc_time();
    xTaskCreate(read_task, "read", 4096, pbuf, 3, NULL);
    xTaskCreate(write_task, "wr_to_file", 4096, pbuf, 3, NULL);
    while (1) {
        vTaskDelay(2 / portTICK_PERIOD_MS);
        if (read_is_done && write_is_done) {
            break;
        }
    }
    ESP_LOGW(TAG, "Taken %lld ms to copy file.Start verify the files", (esp_clk_rtc_time() - start_cnt) / 1000);
    int ret = verify_two_files(file_name, file2_name);
    TEST_ASSERT_EQUAL(ESP_OK, ret);

    esp_gmf_pbuf_destroy(pbuf);
    esp_gmf_ut_release_fs();
    ESP_LOGI(TAG, "%s,%d", __func__, __LINE__);
}

TEST_CASE("Abort when read task and write task thread safe test", "[ESP_GMF_PBUF]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("ESP_GMF_PBUF", ESP_LOG_INFO);
    ESP_LOGI(TAG, "TEST Create GMF Pbuf");

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_pbuf_handle_t pbuf = NULL;
    esp_gmf_pbuf_create(10, &pbuf);
    ESP_LOGI(TAG, "TEST Create GMF, %p", pbuf);
    TEST_ASSERT_NOT_NULL(pbuf);
    for (size_t i = 0; i < 3; i++) {
        read_is_done = false;
        write_is_done = false;
        is_abort_read = false;
        is_abort_write = false;
        xTaskCreate(read_task, "read", 4096, pbuf, 3, NULL);
        xTaskCreate(write_task, "wr_to_file", 4096, pbuf, 3, NULL);
        int timeout_ms = 100 * ((i % 3) + 1);
        while (1) {
            vTaskDelay(10 / portTICK_PERIOD_MS);
            timeout_ms -= 10;
            if (timeout_ms == 0) {
                esp_gmf_pbuf_abort(pbuf);
                vTaskDelay(100 / portTICK_PERIOD_MS);
            }
            if (read_is_done && write_is_done) {
                break;
            }
        }
        if (write_run) {
            TEST_ASSERT_TRUE(is_abort_read);
        }
        if (read_run) {
            TEST_ASSERT_TRUE(is_abort_write);
        }
        esp_gmf_pbuf_reset(pbuf);
    }
    esp_gmf_pbuf_destroy(pbuf);
    esp_gmf_ut_release_fs();
    ESP_LOGI(TAG, "%s,%d", __func__, __LINE__);
}

TEST_CASE("Abort and clear abort function", "[ESP_GMF_PBUF]")
{
    esp_log_level_set("*", ESP_LOG_INFO);

    esp_gmf_pbuf_handle_t pbuf = NULL;
    esp_gmf_pbuf_create(4, &pbuf);
    TEST_ASSERT_NOT_NULL(pbuf);
    esp_gmf_data_bus_block_t blk = {0};
    uint8_t test_data[512];
    memset(test_data, 0xEE, sizeof(test_data));

    int ret = esp_gmf_pbuf_acquire_write(pbuf, &blk, 512, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    memcpy(blk.buf, test_data, sizeof(test_data));
    blk.valid_size = sizeof(test_data);
    ret = esp_gmf_pbuf_release_write(pbuf, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_pbuf_abort(pbuf);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_pbuf_acquire_read(pbuf, &blk, 512, 0);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_ABORT, ret);

    ret = esp_gmf_pbuf_acquire_write(pbuf, &blk, 512, 0);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_ABORT, ret);

    ret = esp_gmf_pbuf_clear_abort(pbuf);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_pbuf_acquire_read(pbuf, &blk, 512, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);
    TEST_ASSERT_EQUAL(sizeof(test_data), blk.valid_size);

    for (int i = 0; i < sizeof(test_data); i++) {
        TEST_ASSERT_EQUAL(0xEE, ((uint8_t *)blk.buf)[i]);
    }

    ret = esp_gmf_pbuf_release_read(pbuf, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_pbuf_acquire_write(pbuf, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    memcpy(blk.buf, test_data, sizeof(test_data));
    blk.valid_size = sizeof(test_data);
    ret = esp_gmf_pbuf_release_write(pbuf, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    esp_gmf_pbuf_destroy(pbuf);
}

TEST_CASE("PBUF zero-byte non-EOS release_write rolls back", "[ESP_GMF_PBUF]")
{
    esp_gmf_pbuf_handle_t pbuf = NULL;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_pbuf_create(1, &pbuf));
    TEST_ASSERT_NOT_NULL(pbuf);

    esp_gmf_data_bus_block_t blk = {0};
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_pbuf_acquire_write(pbuf, &blk, 256, 0));
    blk.valid_size = 0;
    blk.is_last = false;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_pbuf_release_write(pbuf, &blk, 0));

    /* Reader must not see a 0-byte non-EOS block, and capacity=1 must not be exhausted */
    esp_gmf_data_bus_block_t rblk = {0};
    TEST_ASSERT_EQUAL(ESP_GMF_IO_FAIL, esp_gmf_pbuf_acquire_read(pbuf, &rblk, 256, 0));

    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_pbuf_acquire_write(pbuf, &blk, 256, 0));
    memset(blk.buf, 0xA5, 128);
    blk.valid_size = 128;
    blk.is_last = true;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_pbuf_release_write(pbuf, &blk, 0));

    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_pbuf_acquire_read(pbuf, &rblk, 256, 0));
    TEST_ASSERT_EQUAL(128, rblk.valid_size);
    TEST_ASSERT_TRUE(rblk.is_last);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_pbuf_release_read(pbuf, &rblk, 0));

    esp_gmf_pbuf_destroy(pbuf);
}
