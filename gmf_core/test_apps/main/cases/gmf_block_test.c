/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"
#include "string.h"
#include <unistd.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "esp_private/esp_clk.h"
#include "esp_log.h"

#include "esp_random.h"
#include "esp_gmf_oal_mem.h"
#include "gmf_ut_common.h"
#include "esp_gmf_block.h"

static const char *TAG = "TEST_ESP_GMF_BLOCK";
static bool read_is_done;
static bool write_is_done;
static bool is_abort_read;
static bool is_abort_write;
static uint8_t block_size_type;  // 1 for random size; 2 for specific size; others is fixed size
static bool use_random_delay;
static uint32_t specific_block_size = 0;

static volatile bool read_run = false;
static volatile bool write_run = false;

static const char *file_name = "/sdcard/gmf_ut_test2.mp3";
static const char *file2_name = "/sdcard/gmf_ut_test_out.mp3";
int file2_indx = 0;
char file2_path[100] = "";
static uint32_t block_pace_us;

static void block_set_pace(uint32_t writer_chunk, uint32_t reader_chunk, uint32_t loops, uint32_t budget_ms)
{
    struct stat st = {0};
    block_pace_us = 100;
    if (stat(file_name, &st) != 0 || st.st_size <= 0 || writer_chunk == 0 || reader_chunk == 0 || loops == 0) {
        ESP_LOGW(TAG, "Pace fallback %u us", block_pace_us);
        return;
    }
    uint64_t writer_sleeps = ((uint64_t)st.st_size + writer_chunk - 1) / writer_chunk;
    uint64_t reader_sleeps = ((uint64_t)st.st_size + reader_chunk - 1) / reader_chunk;
    uint64_t sleeps = (writer_sleeps + reader_sleeps) * loops;
    uint64_t us = ((uint64_t)budget_ms * 1000ULL) / sleeps;
    if (us < 20) {
        us = 20;
    }
    if (us > 3000) {
        us = 3000;
    }
    block_pace_us = (uint32_t)us;
    ESP_LOGI(TAG, "Pace %u us, file %ld, chunks %u/%u, loops %u, budget %u ms",
             block_pace_us, (long)st.st_size, writer_chunk, reader_chunk, loops, budget_ms);
}

static void block_pace_sleep(void)
{
    if (use_random_delay && block_pace_us > 0) {
        int random_delay = esp_random() % block_pace_us + block_pace_us / 2;
        usleep(random_delay);
    }
}

static void acquire_write_task(void *param)
{
    esp_gmf_block_handle_t bk = (esp_gmf_block_handle_t)param;
    FILE *f = fopen(file_name, "rb");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed on %s, %d", file_name, __LINE__);
        /* Unblock a reader already waiting in acquire_read(). */
        esp_gmf_block_done_write(bk);
        read_is_done = true;
        vTaskDelete(NULL);
    }
    uint8_t *buf = NULL;
    uint32_t start_cnt = 0;
    uint64_t total_cnt = 0;
    uint32_t wanted_size = 2000;
    esp_gmf_data_bus_block_t blk_buf = {0};
    int result = 0;
    uint32_t file_sz = 0;
    read_run = true;

    fseek(f, 0, SEEK_END);
    file_sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    ESP_LOGI(TAG, "Going to read file, para:%p, file size:%ld,", param, file_sz);

    while (read_run) {
        uint32_t start_time = 0;
        do {
            start_time = (esp_random() & 0x1F);
        } while (start_time == 0);
        switch (block_size_type) {
            case 1:
                wanted_size = start_time * 70 > 4000 ? 4000 : start_time * 20;
                break;
            case 2:
                wanted_size = specific_block_size;
                break;
            default:
                break;
        }

        start_cnt = esp_clk_rtc_time();
        result = esp_gmf_block_acquire_write(bk, &blk_buf, wanted_size, portMAX_DELAY);

        total_cnt += (esp_clk_rtc_time() - start_cnt);
        if (result >= ESP_OK) {
            buf = blk_buf.buf;
        } else {
            if (result == ESP_GMF_IO_ABORT) {
                is_abort_write = true;
            }
            ESP_LOGE(TAG, "Acquire write quit,ret:%d", result);
            break;
        }
        block_pace_sleep();
        int ret = fread(buf, 1, blk_buf.buf_length, f);

        file_sz += ret;
        blk_buf.valid_size = ret;
        esp_gmf_block_release_write(bk, &blk_buf, 0);

        if (ret == 0 || (blk_buf.buf_length != ret)) {
            ESP_LOGI(TAG, "File read finished, size:%ld ret:%d", file_sz, ret);
            esp_gmf_block_done_write(bk);
            read_run = false;
        }
        if (ret != wanted_size) {
            ESP_LOGD(TAG, "W2:%ld, ret:%d,sz:%ld,%p-%d-%d", wanted_size, ret, file_sz, blk_buf.buf, blk_buf.valid_size, blk_buf.is_last);
            blk_buf.is_last = true;
        } else {
            ESP_LOGD(TAG, "W:%ld, ret:%d, file:%ld,%p-%d-%d", wanted_size, ret, file_sz, blk_buf.buf, blk_buf.valid_size, blk_buf.is_last);
        }
    }
    ESP_LOGI(TAG, "Done to acquire write, ticks:%lld us,file_sz:%ld", total_cnt, file_sz);
    fclose(f);
    read_is_done = true;
    vTaskDelete(NULL);
}

static void acquire_read_task(void *param)
{
    esp_gmf_block_handle_t bk = (esp_gmf_block_handle_t)param;
    sprintf(file2_path, "%s%x", file2_name, file2_indx);
    ESP_LOGI(TAG, "Going to write file, para:%p, path:%s", param, file2_path);
    FILE *f = fopen(file2_path, "wb+");
    if (f == NULL) {
        ESP_LOGE(TAG, "Open file failed on %s, %d", file2_path, __LINE__);
        write_is_done = true;
        vTaskDelete(NULL);
    }
    int wanted_size = 2000;
    uint8_t *buf = NULL;
    uint32_t start_cnt = 0;
    uint64_t total_cnt = 0;
    esp_gmf_data_bus_block_t blk_buf = {0};
    uint32_t file_sz = 0;
    write_run = true;
    while (write_run) {
        uint32_t start_time = 0;
        do {
            start_time = (esp_random() & 0x3F);
        } while (start_time == 0);
        switch (block_size_type) {
            case 1:
                wanted_size = (start_time * 40) > 3000 ? 3000 : start_time * 20;
                break;
            case 2:
                wanted_size = specific_block_size;
                break;
            default:
                break;
        }

        start_cnt = esp_clk_rtc_time();
        int ret = esp_gmf_block_acquire_read(bk, &blk_buf, wanted_size, portMAX_DELAY);
        total_cnt += (esp_clk_rtc_time() - start_cnt);

        block_pace_sleep();

        if (ret < ESP_OK) {
            if (ret == ESP_GMF_IO_ABORT) {
                is_abort_read = true;
            }
            ESP_LOGE(TAG, "Acquire read quit,ret:%d", ret);
            break;
        }
        file_sz += blk_buf.valid_size;
        buf = blk_buf.buf;
        ret = fwrite(buf, 1, blk_buf.valid_size, f);
        /* Source EOF, or the RAM cache cannot hold this write. */
        if (blk_buf.is_last == true || ret < (int)blk_buf.valid_size) {
            write_run = false;
        }
        // printf("%02x ", buf[0]);
        esp_gmf_block_release_read(bk, &blk_buf, 0);
        blk_buf.valid_size = 0;
        // ESP_LOGI(TAG, "R:%d, ret:%d, file:%ld, %p-%d-%d", wanted_size, ret, file_sz, blk_buf.buf, blk_buf.valid_size, blk_buf.is_last);
    }
    fclose(f);
    ESP_LOGI(TAG, "Done to acquire read, ticks:%lld us,file_sz:%ld", total_cnt, file_sz);
    write_is_done = true;
    vTaskDelete(NULL);
}

TEST_CASE("Read and write with RANDOM SIZE + NO DELAY on different task", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_BLOCK", ESP_LOG_DEBUG);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(2 * 1000, 4, &bk);
    TEST_ASSERT_NOT_NULL(bk);
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    start_cnt = 0;
    total_cnt = 0;
    block_size_type = 1;
    use_random_delay = false;


    uint32_t task_prio[3][2] = {{0, 2}, {0, 2}, {0, 5}};

    uint32_t loop_times = 12;
    for (int i = 0; i < loop_times; ++i) {
        file2_indx = i;
        printf("\r\n\r\n ---------- RANDOM SIZE + NO DELAY, %d, priority:%ld, %ld  ---------- \r\n", i, task_prio[i % 3][0], task_prio[i % 3][1]);
        start_cnt = esp_clk_rtc_time();
        read_is_done = false;
        write_is_done = false;
        read_run = false;
        write_run = false;
        xTaskCreate(acquire_write_task, "acq_write", 4096, bk, task_prio[i % 3][1], NULL);
        while (!read_run && !read_is_done) {
            vTaskDelay(1 / portTICK_PERIOD_MS);
        }
        TEST_ASSERT_TRUE_MESSAGE(read_run, "Open input file failed");
        xTaskCreate(acquire_read_task, "acq_read", 4096, bk, task_prio[i % 3][0], NULL);
        while (1) {
            vTaskDelay(1 / portTICK_PERIOD_MS);
            if (read_is_done && write_is_done) {
                total_cnt += (esp_clk_rtc_time() - start_cnt);
                break;
            }
        }
        ESP_LOGI(TAG, "Elapsed time: %ld us \r\n", total_cnt);
        TEST_ASSERT_EQUAL(verify_two_files(file_name, file2_path), ESP_OK);
        esp_gmf_block_reset(bk);
        vTaskDelay(100 / portTICK_PERIOD_MS);
    }
    esp_gmf_block_destroy(bk);
    esp_gmf_ut_release_fs();
}

TEST_CASE("Read and write with FIXED SIZE + NO DELAY on different task", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_BLOCK", ESP_LOG_DEBUG);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(2 * 1000, 4, &bk);
    TEST_ASSERT_NOT_NULL(bk);
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    start_cnt = 0;
    total_cnt = 0;
    block_size_type = 0;
    use_random_delay = false;
    ESP_GMF_MEM_SHOW(TAG);
    uint32_t task_prio[3][2] = {{5, 2}, {2, 2}, {2, 5}};
    uint32_t loop_times = 10;
    file2_indx = 0;
    for (int i = 0; i < loop_times; ++i) {
        printf("\r\n\r\n ---------- FIXED SIZE + NO DELAY, %d, priority:%ld, %ld  ---------- \r\n", i, task_prio[i % 3][0], task_prio[i % 3][1]);

        start_cnt = esp_clk_rtc_time();
        read_is_done = false;
        write_is_done = false;
        xTaskCreate(acquire_read_task, "acq_read", 4096, bk, task_prio[i % 3][0], NULL);
        xTaskCreate(acquire_write_task, "acq_write", 4096, bk, task_prio[i % 3][1], NULL);
        while (1) {
            vTaskDelay(1 / portTICK_PERIOD_MS);
            if (read_is_done && write_is_done) {
                total_cnt += (esp_clk_rtc_time() - start_cnt);
                break;
            }
        }
        ESP_LOGI(TAG, "Elapsed time: %ld us \r\n", total_cnt);
        TEST_ASSERT_EQUAL(verify_two_files(file_name, file2_path), ESP_OK);
        esp_gmf_block_reset(bk);
    }
    esp_gmf_block_destroy(bk);
    esp_gmf_ut_release_fs();
}

TEST_CASE("Read and write with RANDOM SIZE + RANDOM DELAY on different task", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_BLOCK", ESP_LOG_DEBUG);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(2 * 1000, 4, &bk);
    TEST_ASSERT_NOT_NULL(bk);
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    start_cnt = 0;
    total_cnt = 0;
    block_size_type = 1;
    use_random_delay = true;

    uint32_t task_prio[3][2] = {{5, 2}, {2, 2}, {2, 5}};

    uint32_t loop_times = 10;
    file2_indx = 0;
    /* Random chunks average about 320 B written and 640 B read. */
    block_set_pace(320, 640, loop_times, 5000);
    for (int i = 0; i < loop_times; ++i) {
        printf("\r\n\r\n ---------- RANDOM SIZE + RANDOM DELAY, %d, priority:%ld, %ld  ---------- \r\n", i, task_prio[i % 3][0], task_prio[i % 3][1]);
        start_cnt = esp_clk_rtc_time();
        read_is_done = false;
        write_is_done = false;
        xTaskCreate(acquire_read_task, "acq_read", 4096, bk, task_prio[i % 3][0], NULL);
        xTaskCreate(acquire_write_task, "acq_write", 4096, bk, task_prio[i % 3][1], NULL);
        while (1) {
            vTaskDelay(1 / portTICK_PERIOD_MS);
            if (read_is_done && write_is_done) {
                total_cnt += (esp_clk_rtc_time() - start_cnt);
                break;
            }
        }
        ESP_LOGI(TAG, "Elapsed time: %ld us \r\n", total_cnt);
        TEST_ASSERT_EQUAL(verify_two_files(file_name, file2_path), ESP_OK);
        esp_gmf_block_reset(bk);
        vTaskDelay(100 / portTICK_PERIOD_MS);
    }
    esp_gmf_block_destroy(bk);
    esp_gmf_ut_release_fs();
}

TEST_CASE("Read and write with FIXED SIZE + RANDOM DELAY", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_BLOCK", ESP_LOG_DEBUG);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(2 * 1000, 4, &bk);
    TEST_ASSERT_NOT_NULL(bk);
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    start_cnt = 0;
    total_cnt = 0;
    block_size_type = 0;
    use_random_delay = true;
    ESP_GMF_MEM_SHOW(TAG);
    uint32_t task_prio[3][2] = {{5, 2}, {2, 2}, {2, 5}};

    uint32_t loop_times = 10;
    file2_indx = 0;
    block_set_pace(2000, 2000, loop_times, 5000);
    for (int i = 0; i < loop_times; ++i) {
        printf("\r\n\r\n ---------- FIXED SIZE + RANDOM DELAY %d, priority:%ld, %ld  ---------- \r\n", i, task_prio[i % 3][0], task_prio[i % 3][1]);

        start_cnt = esp_clk_rtc_time();
        read_is_done = false;
        write_is_done = false;
        xTaskCreate(acquire_read_task, "acq_read", 4096, bk, task_prio[i % 3][0], NULL);
        xTaskCreate(acquire_write_task, "acq_write", 4096, bk, task_prio[i % 3][1], NULL);
        while (1) {
            vTaskDelay(1 / portTICK_PERIOD_MS);
            if (read_is_done && write_is_done) {
                total_cnt += (esp_clk_rtc_time() - start_cnt);
                break;
            }
        }
        ESP_LOGI(TAG, "Elapsed time: %ld us \r\n", total_cnt);
        TEST_ASSERT_EQUAL(verify_two_files(file_name, file2_path), ESP_OK);
        esp_gmf_block_reset(bk);
    }
    esp_gmf_block_destroy(bk);
    esp_gmf_ut_release_fs();
}

TEST_CASE("Read and write with SPECIFIC SIZE + NO DELAY", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    // esp_log_level_set("ESP_GMF_BLOCK", ESP_LOG_DEBUG);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(2 * 1000, 4, &bk);
    TEST_ASSERT_NOT_NULL(bk);
    uint32_t start_cnt = 0;
    uint32_t total_cnt = 0;
    start_cnt = 0;
    total_cnt = 0;
    block_size_type = 2;
    use_random_delay = false;
    ESP_GMF_MEM_SHOW(TAG);

    uint32_t task_prio[3][2] = {{5, 2}, {2, 2}, {2, 5}};
    uint32_t size_percent[10] = {1, 2, 10, 30, 50, 60, 70, 80, 99, 100};
    uint32_t loop_times = sizeof(size_percent) / sizeof(uint32_t);
    file2_indx = 0;
    for (int i = 0; i < loop_times; ++i) {
        uint32_t total_size = 0;
        esp_gmf_block_get_total_size(bk, &total_size);
        specific_block_size = total_size * size_percent[i] / 100;

        printf("\r\n\r\n ---------- SPECIFIC SIZE, %d, priority:%ld, %ld, blk_sz:%ld  ---------- \r\n",
               i, task_prio[i % 3][0], task_prio[i % 3][1], specific_block_size);

        start_cnt = esp_clk_rtc_time();
        read_is_done = false;
        write_is_done = false;
        xTaskCreate(acquire_read_task, "acq_read", 4096, bk, task_prio[i % 3][0], NULL);
        xTaskCreate(acquire_write_task, "acq_write", 4096, bk, task_prio[i % 3][1], NULL);
        while (1) {
            vTaskDelay(1 / portTICK_PERIOD_MS);
            if (read_is_done && write_is_done) {
                total_cnt += (esp_clk_rtc_time() - start_cnt);
                break;
            }
        }
        ESP_LOGI(TAG, "Elapsed time: %ld us \r\n", total_cnt);
        TEST_ASSERT_EQUAL(verify_two_files(file_name, file2_path), ESP_OK);
        esp_gmf_block_reset(bk);
    }
    esp_gmf_block_destroy(bk);
    esp_gmf_ut_release_fs();
}

TEST_CASE("Abort when read and write with FIXED SIZE + RANDOM DELAY", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("*", ESP_LOG_INFO);

    TEST_ASSERT_EQUAL(ESP_OK, esp_gmf_ut_prepare_fs());

    is_abort_read = false;
    is_abort_write = false;
    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(2 * 1000, 4, &bk);
    TEST_ASSERT_NOT_NULL(bk);
    block_size_type = 0;
    use_random_delay = true;
    ESP_GMF_MEM_SHOW(TAG);
    uint32_t task_prio[3][2] = {{5, 2}, {2, 2}, {2, 5}};

    uint32_t loop_times = 10;
    file2_indx = 0;
    /* One full copy would take ~1 s, so the 100..300 ms abort still lands mid-transfer. */
    block_set_pace(2000, 2000, 1, 1000);
    for (int i = 0; i < loop_times; ++i) {
        printf("\r\n\r\n ----------ABORT with FIXED SIZE + RANDOM DELAY %d, priority:%ld, %ld  ---------- \r\n", i, task_prio[i % 3][0], task_prio[i % 3][1]);

        read_is_done = false;
        write_is_done = false;
        is_abort_read = false;
        is_abort_write = false;
        xTaskCreate(acquire_read_task, "acq_read", 4096, bk, task_prio[i % 3][0], NULL);
        xTaskCreate(acquire_write_task, "acq_write", 4096, bk, task_prio[i % 3][1], NULL);
        int timeout_ms = 100 * ((i % 3) + 1);
        while (1) {
            vTaskDelay(10 / portTICK_PERIOD_MS);
            timeout_ms -= 10;
            if (timeout_ms == 0) {
                esp_gmf_block_abort(bk);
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
        esp_gmf_block_reset(bk);
    }
    esp_gmf_block_destroy(bk);
    esp_gmf_ut_release_fs();
}

TEST_CASE("Wrap Check", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("ESP_GMF_BLOCK", ESP_LOG_DEBUG);
    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(1000, 2, &bk); // 2000 bytes total
    esp_gmf_data_bus_block_t blk_w = {0}, blk_r = {0};

    // 1. Write 1500 bytes. p_wr = 1500.
    esp_gmf_block_acquire_write(bk, &blk_w, 1500, 0);
    memset(blk_w.buf, 'A', 1500);
    blk_w.valid_size = 1500;
    esp_gmf_block_release_write(bk, &blk_w, 0);

    // 2. Read 1200 bytes. p_rd = 1200. fill_size = 300 (NOT EMPTY!)
    esp_gmf_block_acquire_read(bk, &blk_r, 1200, 0);
    esp_gmf_block_release_read(bk, &blk_r, 0);

    // 3. Write 600 bytes. WRAPS! p_wr_end = 1500, p_wr = 600.
    esp_gmf_block_acquire_write(bk, &blk_w, 600, 0);
    memset(blk_w.buf, 'B', 600);
    blk_w.valid_size = 600;
    esp_gmf_block_release_write(bk, &blk_w, 0);

    // 4. Read remaining 300 bytes of the tail. p_rd reaches 1500 (p_wr_end).
    esp_gmf_block_acquire_read(bk, &blk_r, 300, 0);
    for (int i = 0; i < 300; i++) TEST_ASSERT_EQUAL('A', blk_r.buf[i]);
    esp_gmf_block_release_read(bk, &blk_r, 0);

    // 5. Request 100 bytes.
    esp_gmf_block_acquire_read(bk, &blk_r, 100, 0);

    for (int i = 0; i < 100; i++) {
        TEST_ASSERT_EQUAL('B', blk_r.buf[i]);
    }
    esp_gmf_block_release_read(bk, &blk_r, 0);

    esp_gmf_block_destroy(bk);
}

TEST_CASE("Write Wrap Read only Valid", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("ESP_GMF_BLOCK", ESP_LOG_DEBUG);
    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(1000, 2, &bk); // 2000 bytes total
    esp_gmf_data_bus_block_t blk_w = {0}, blk_r = {0};

    esp_gmf_block_acquire_write(bk, &blk_w, 100, 0);
    memset(blk_w.buf, 'A', 100);
    blk_w.valid_size = 100;
    esp_gmf_block_release_write(bk, &blk_w, 0);
    // 1. Write 1500 bytes of 'A'. p_wr = 1500.
    esp_gmf_block_acquire_write(bk, &blk_w, 1500, 0);
    memset(blk_w.buf, 'A', 1500);
    blk_w.valid_size = 1500;
    esp_gmf_block_release_write(bk, &blk_w, 0);

    // 2. Read 1300 bytes. p_rd = 1300. fill_size = 300.
    esp_gmf_block_acquire_read(bk, &blk_r, 1300, 0);
    esp_gmf_block_release_read(bk, &blk_r, 0);

    // 3. Write 600 bytes of 'B'. WRAPS! p_wr_end = 1500, p_wr = 600.
    esp_gmf_block_acquire_write(bk, &blk_w, 600, 0);
    memset(blk_w.buf, 'B', 600);
    blk_w.valid_size = 600;
    esp_gmf_block_release_write(bk, &blk_w, 0);

    // 4. Request 500 bytes.
    esp_gmf_block_acquire_read(bk, &blk_r, 500, 0);

    // If the fix is missing, valid_size will be 500 (incorrectly capped by buf_end instead of p_wr_end)
    TEST_ASSERT_EQUAL(300, blk_r.valid_size);
    for (int i = 0; i < blk_r.valid_size; i++) {
        TEST_ASSERT_EQUAL('A', blk_r.buf[i]);
    }
    esp_gmf_block_release_read(bk, &blk_r, 0);

    // 5. Next read should correctly jump to head and get 'B's
    esp_gmf_block_acquire_read(bk, &blk_r, 600, 0);
    TEST_ASSERT_EQUAL(600, blk_r.valid_size);
    for (int i = 0; i < 600; i++) {
        TEST_ASSERT_EQUAL('B', blk_r.buf[i]);
    }
    esp_gmf_block_release_read(bk, &blk_r, 0);

    esp_gmf_block_destroy(bk);
}

TEST_CASE("RP WP reset check", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("ESP_GMF_BLOCK", ESP_LOG_DEBUG);
    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(1000, 2, &bk); // 2000 bytes total
    esp_gmf_data_bus_block_t blk_w = {0}, blk_r = {0};

    // 1. Write 1500 bytes then read 1500 bytes.
    esp_gmf_block_acquire_write(bk, &blk_w, 1500, 0);
    blk_w.valid_size = 1500;
    esp_gmf_block_release_write(bk, &blk_w, 0);
    esp_gmf_block_acquire_read(bk, &blk_r, 1500, 0);
    esp_gmf_block_release_read(bk, &blk_r, 0);

    // 2. Buffer is empty. Request 1200 bytes.
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_acquire_write(bk, &blk_w, 1200, 100));

    esp_gmf_block_destroy(bk);
}

TEST_CASE("Abort and clear abort function", "[ESP_GMF_BLOCK]")
{
    esp_log_level_set("*", ESP_LOG_INFO);

    esp_gmf_block_handle_t bk = NULL;
    esp_gmf_block_create(64, 2, &bk);
    TEST_ASSERT_NOT_NULL(bk);
    esp_gmf_data_bus_block_t blk = {0};
    uint8_t test_data[64];
    memset(test_data, 0x11, sizeof(test_data));

    int ret = esp_gmf_block_acquire_write(bk, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    memcpy(blk.buf, test_data, sizeof(test_data));
    blk.valid_size = sizeof(test_data);
    ret = esp_gmf_block_release_write(bk, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_block_abort(bk);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_block_acquire_read(bk, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_ABORT, ret);

    ret = esp_gmf_block_acquire_write(bk, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_ABORT, ret);

    ret = esp_gmf_block_clear_abort(bk);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_block_acquire_read(bk, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);
    TEST_ASSERT_EQUAL(sizeof(test_data), blk.valid_size);

    for (int i = 0; i < sizeof(test_data); i++) {
        TEST_ASSERT_EQUAL(0x11, ((uint8_t *)blk.buf)[i]);
    }

    ret = esp_gmf_block_release_read(bk, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    ret = esp_gmf_block_acquire_write(bk, &blk, sizeof(test_data), portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    memcpy(blk.buf, test_data, sizeof(test_data));
    blk.valid_size = sizeof(test_data);
    ret = esp_gmf_block_release_write(bk, &blk, portMAX_DELAY);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, ret);

    esp_gmf_block_destroy(bk);
}

TEST_CASE("Set align rejects busy buffer and resets flags on reuse", "[ESP_GMF_BLOCK]")
{
    esp_gmf_block_handle_t bk = NULL;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_block_create(64, 2, &bk));
    TEST_ASSERT_NOT_NULL(bk);

    /* Align first so a subsequent set_align with the same alignment hits the reuse branch */
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_block_set_align(bk, 16, 16));

    esp_gmf_data_bus_block_t blk = {0};
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_acquire_write(bk, &blk, 32, 0));
    memset(blk.buf, 0x5A, 32);
    blk.valid_size = 32;
    blk.is_last = true;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_release_write(bk, &blk, 0));

    /* Buffer has unread data: reuse must not bypass fill_size != 0 */
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_INVALID_STATE, esp_gmf_block_set_align(bk, 16, 16));

    /* Drain unread data. Exact-size read leaves is_last=0: block only sets is_last when
     * fill_size < wanted_size (or empty + _is_write_done). After drain, fill_size==0 while
     * _is_write_done remains 1 until set_align reuse clears it. */
    esp_gmf_data_bus_block_t rblk = {0};
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_acquire_read(bk, &rblk, 32, 0));
    TEST_ASSERT_EQUAL(32, rblk.valid_size);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_release_read(bk, &rblk, 0));

    /* Reuse when idle must reset _is_write_done so new writes can be read normally */
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_block_set_align(bk, 16, 16));
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_acquire_write(bk, &blk, 16, 0));
    memset(blk.buf, 0xA5, 16);
    blk.valid_size = 16;
    blk.is_last = false;
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_release_write(bk, &blk, 0));

    memset(&rblk, 0, sizeof(rblk));
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_acquire_read(bk, &rblk, 16, 0));
    TEST_ASSERT_EQUAL(16, rblk.valid_size);
    TEST_ASSERT_FALSE(rblk.is_last);
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_block_release_read(bk, &rblk, 0));

    esp_gmf_block_destroy(bk);
}
