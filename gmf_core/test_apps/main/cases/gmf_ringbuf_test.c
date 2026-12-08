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
#include "esp_gmf_ringbuffer.h"
#include "gmf_ut_common.h"

static const char *TAG = "TEST_ESP_GMF_RINGBUF";
static bool        read_is_done;
static bool        write_is_done;
static bool        is_abort_read;
static bool        is_abort_write;
static bool        read_run;
static bool        write_run;

static const char *file_name  = "/sdcard/gmf_ut_test.mp3";
static const char *file2_name = "/sdcard/gmf_ut_test_out.mp3";

static void read_task(void *param)
{
    ESP_LOGI(TAG, "Going to read, %p", param);
    esp_gmf_rb_handle_t rb = (esp_gmf_rb_handle_t)param;
    esp_gmf_data_bus_block_t blk = {0};
    FILE *f = fopen(file_name, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        TEST_ASSERT_NOT_NULL(f);
        goto read_task_err;
    }
    int len = 4096;
    blk.buf = esp_gmf_oal_malloc(len);
    blk.valid_size = len;
    ESP_GMF_MEM_CHECK(TAG, blk.buf, goto read_task_err);
    // TEST_ASSERT_NOT_NULL(blk.buf);
    read_run = true;
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    while (read_run) {
        esp_gmf_rb_acquire_write(rb, &blk, len, portMAX_DELAY);
        int ret = fread(blk.buf, 1, len, f);
        blk.valid_size = ret;
        if (ret == 0) {
            esp_gmf_rb_done_write(rb);
            blk.is_last = true;
            read_run = false;
        }
        start_cnt = esp_clk_rtc_time();
        ret = esp_gmf_rb_release_write(rb, &blk, portMAX_DELAY);
        if (ret != ESP_GMF_ERR_OK) {
            if (ret == ESP_GMF_IO_ABORT) {
                is_abort_write = true;
            }
            ESP_LOGE(TAG, "Acquire write failed, ret:%d", ret);
            break;
        }
        total_cnt += (esp_clk_rtc_time() - start_cnt);
    }
    ESP_LOGW(TAG, "Done to read, %ld", total_cnt);
read_task_err:
    if (f) {
        fclose(f);
    }
    if (blk.buf) {
        esp_gmf_oal_free(blk.buf);
    }
    read_is_done = true;
    vTaskDelete(NULL);
}

static void write_task(void *param)
{
    ESP_LOGI(TAG, "Going to write, %p", param);
    esp_gmf_rb_handle_t rb = (esp_gmf_rb_handle_t)param;
    esp_gmf_data_bus_block_t blk = {0};
    FILE *f = fopen(file2_name, "wb+");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed");
        TEST_ASSERT_NOT_NULL(f);
        goto write_task_err;
    }
    int len = 4096;
    blk.buf = esp_gmf_oal_malloc(len);
    blk.valid_size = len;
    ESP_GMF_MEM_CHECK(TAG, blk.buf, goto write_task_err);
    // TEST_ASSERT_NOT_NULL(blk.buf);
    write_run = true;
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    while (write_run) {
        start_cnt = esp_clk_rtc_time();
        int ret = esp_gmf_rb_acquire_read(rb, &blk, len, portMAX_DELAY);
        if (ret != ESP_GMF_ERR_OK) {
            if (ret == ESP_GMF_IO_ABORT) {
                is_abort_read = true;
            }
            ESP_LOGE(TAG, "Acquire read failed, ret:%d", ret);
            break;
        }
        total_cnt += (esp_clk_rtc_time() - start_cnt);

        ret = fwrite(blk.buf, 1, blk.valid_size, f);
        esp_gmf_rb_release_read(rb, &blk, 0);
        if (blk.is_last) {
            write_run = false;
            break;
        }
    }
    ESP_LOGW(TAG, "Done to write, %ld", total_cnt);
write_task_err:
    if (f) {
        fclose(f);
    }
    if (blk.buf) {
        esp_gmf_oal_free(blk.buf);
    }
    write_is_done = true;
    vTaskDelete(NULL);
}

TEST_CASE("Ringbuffer read and write on different task", "[ESP_GMF_RINGBUF]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_RINGBUF", ESP_LOG_VERBOSE);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    read_is_done = false;
    write_is_done = false;
    esp_gmf_rb_handle_t rb = NULL;
    esp_gmf_rb_create(2, 8 * 1024, &rb);
    ESP_LOGI(TAG, "TEST Create GMF ringbuffer, %p", rb);
    TEST_ASSERT_NOT_NULL(rb);
    xTaskCreate(read_task, "read", 4096, rb, 5, NULL);
    xTaskCreate(write_task, "write", 4096, rb, 5, NULL);
    while (1) {
        vTaskDelay(10 / portTICK_PERIOD_MS);
        if (read_is_done && write_is_done) {
            break;
        }
    }
    int ret = verify_two_files(file_name, file2_name);
    TEST_ASSERT_EQUAL(ret, ESP_OK);

    esp_gmf_rb_destroy(rb);

    esp_gmf_ut_release_fs();
    vTaskDelay(10 / portTICK_PERIOD_MS);
}

TEST_CASE("Abort when Ringbuffer read and write on different task", "[ESP_GMF_RINGBUF]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_RINGBUF", ESP_LOG_VERBOSE);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_rb_handle_t rb = NULL;
    esp_gmf_rb_create(2, 8 * 1024, &rb);
    ESP_LOGI(TAG, "TEST Create GMF ringbuffer, %p", rb);
    TEST_ASSERT_NOT_NULL(rb);
    uint32_t task_prio[3][2] = {{5, 2}, {2, 2}, {2, 5}};
    for (size_t i = 0; i < 3; i++) {
        read_is_done = false;
        write_is_done = false;
        is_abort_read = false;
        is_abort_write = false;
        xTaskCreate(read_task, "read", 4096, rb, task_prio[i % 3][0], NULL);
        xTaskCreate(write_task, "write", 4096, rb, task_prio[i % 3][1], NULL);
        int timeout_ms = 100 * ((i % 3) + 1);
        while (1) {
            vTaskDelay(10 / portTICK_PERIOD_MS);
            timeout_ms -= 10;
            if (timeout_ms == 0) {
                esp_gmf_rb_abort(rb);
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
        esp_gmf_rb_reset(rb);
    }
    esp_gmf_rb_destroy(rb);
    esp_gmf_ut_release_fs();
    vTaskDelay(10 / portTICK_PERIOD_MS);
}

TEST_CASE("Abort and clear abort function", "[ESP_GMF_RINGBUF]")
{
    esp_log_level_set("*", ESP_LOG_INFO);

    esp_gmf_rb_handle_t rb = NULL;
    esp_gmf_rb_create(2, 1024, &rb);
    TEST_ASSERT_NOT_NULL(rb);
    esp_gmf_data_bus_block_t blk = {0};
    blk.buf = esp_gmf_oal_malloc(512);
    TEST_ASSERT_NOT_NULL(blk.buf);
    blk.valid_size = 512;
    uint8_t test_data[512];
    memset(test_data, 0xCC, sizeof(test_data));

    int ret = esp_gmf_rb_acquire_write(rb, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    memcpy(blk.buf, test_data, sizeof(test_data));
    blk.valid_size = sizeof(test_data);
    ret = esp_gmf_rb_release_write(rb, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_rb_abort(rb);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_rb_acquire_read(rb, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_ABORT, ret);
    esp_gmf_rb_release_read(rb, &blk, 0);

    blk.valid_size = sizeof(test_data);
    esp_gmf_rb_acquire_write(rb, &blk, sizeof(test_data), portMAX_DELAY);
    ret = esp_gmf_rb_release_write(rb, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_ABORT, ret);

    ret = esp_gmf_rb_clear_abort(rb);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_rb_acquire_read(rb, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);
    TEST_ASSERT_EQUAL(sizeof(test_data), blk.valid_size);

    for (int i = 0; i < sizeof(test_data); i++) {
        TEST_ASSERT_EQUAL(0xCC, ((uint8_t *)blk.buf)[i]);
    }

    ret = esp_gmf_rb_release_read(rb, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_rb_acquire_write(rb, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    memcpy(blk.buf, test_data, sizeof(test_data));
    blk.valid_size = sizeof(test_data);
    ret = esp_gmf_rb_release_write(rb, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    esp_gmf_oal_free(blk.buf);
    esp_gmf_rb_destroy(rb);
}

TEST_CASE("Partial write timeout updates valid_size and preserves error", "[ESP_GMF_RINGBUF]")
{
    esp_gmf_rb_handle_t rb = NULL;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_rb_create(100, 1, &rb));
    TEST_ASSERT_NOT_NULL(rb);

    uint8_t src[80];
    uint8_t dst[100] = {0};
    for (size_t i = 0; i < sizeof(src); i++) {
        src[i] = (uint8_t)(i + 1);
    }

    esp_gmf_data_bus_block_t blk = {
        .buf = src,
        .buf_length = 60,
        .valid_size = 60,
        .is_last = false,
    };
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_rb_release_write(rb, &blk, 0));
    TEST_ASSERT_EQUAL(60, blk.valid_size);

    /* Non-blocking partial write: 40 bytes fit, 40 remain -> TIMEOUT with valid_size == 40 */
    blk.buf = src;
    blk.buf_length = 80;
    blk.valid_size = 80;
    blk.is_last = false;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_TIMEOUT, esp_gmf_rb_release_write(rb, &blk, 0));
    TEST_ASSERT_EQUAL(40, blk.valid_size);

    /* Blocking finite timeout when full and is_last=true -> still TIMEOUT, valid_size == 0, not marked done */
    blk.buf = src;
    blk.buf_length = 10;
    blk.valid_size = 10;
    blk.is_last = true;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_TIMEOUT, esp_gmf_rb_release_write(rb, &blk, 1));
    TEST_ASSERT_EQUAL(0, blk.valid_size);

    /* Read all 100 bytes; is_last must not be set because the timed-out write failed */
    esp_gmf_data_bus_block_t rblk = {
        .buf = dst,
        .buf_length = sizeof(dst),
        .valid_size = sizeof(dst),
    };
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_rb_acquire_read(rb, &rblk, 100, 0));
    TEST_ASSERT_EQUAL(100, rblk.valid_size);
    TEST_ASSERT_FALSE(rblk.is_last);
    TEST_ASSERT_EQUAL_MEMORY(src, dst, 60);
    TEST_ASSERT_EQUAL_MEMORY(src, dst + 60, 40);

    /* Finite-timeout partial write: fill 70, then try writing 50 with block_ticks=1 -> 30 written, TIMEOUT */
    blk.buf = src;
    blk.buf_length = 70;
    blk.valid_size = 70;
    blk.is_last = false;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_rb_release_write(rb, &blk, 0));
    blk.buf = src;
    blk.buf_length = 50;
    blk.valid_size = 50;
    blk.is_last = true;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_TIMEOUT, esp_gmf_rb_release_write(rb, &blk, 1));
    TEST_ASSERT_EQUAL(30, blk.valid_size);

    esp_gmf_rb_destroy(rb);
}
