/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "unity.h"
#include "esp_log.h"

#include "esp_gmf_oal_mem.h"
#include "gmf_fake_io.h"

#define TEST_IO_ALIGN_BYTES   (32)
#define SEEK_SEQ_ENTERED_BIT  BIT(0)
#define SEEK_SEQ_RELEASE_BIT  BIT(1)
#define SEEK_SEQ_WAIT_TICKS   pdMS_TO_TICKS(2000)
#define SEEK_SEQ_4G_TARGET    ((1ULL << 32) + 4096ULL)
#define SEEK_TEST_STACK       (4096)
#define SEEK_TEST_IO_SIZE     (1024)
#define SEEK_TEST_BUF_SIZE    (2048)
#define SEEK_SEQ_STEP_COUNT   ((int)(sizeof(s_seek_seq_steps) / sizeof(s_seek_seq_steps[0])))

/**
 * @brief  One step in the async seek failure sequence test
 */
typedef struct {
    uint64_t       target;      /*!< Seek target */
    esp_gmf_err_t  driver_ret;  /*!< Injected driver return and expected seek result */
    uint64_t       expect_pos;  /*!< Expected logical file position after the step */
} seek_seq_step_t;

/**
 * @brief  Shared context for the async seek failure sequence test
 */
typedef struct {
    EventGroupHandle_t  evt;         /*!< Entered/release sync bits */
    fake_io_t          *fake;        /*!< Fake IO instance */
    uint64_t            driver_pos;  /*!< Position last passed to the seek callback */
} seek_seq_ctx_t;

static const char *TAG = "TEST_GMF_FAKE_IO";

static const seek_seq_step_t s_seek_seq_steps[] = {
    {6000, ESP_GMF_ERR_OK, 6000},
    {30000, ESP_GMF_ERR_FAIL, 6000},
    {6000, ESP_GMF_ERR_FAIL, 6000},
    {6000, ESP_GMF_ERR_OK, 6000},
    {SEEK_SEQ_4G_TARGET, ESP_GMF_ERR_OK, SEEK_SEQ_4G_TARGET},
};

static uint64_t s_wrap_pattern_offset;
static SemaphoreHandle_t s_wrap_filled_sem;
static uint64_t s_wrap_notify_at;

/* Shared test helpers */

static esp_gmf_err_io_t wrap_pattern_acquire_read(esp_gmf_io_handle_t handle, void *payload,
                                                  uint32_t wanted_size, int block_ticks)
{
    (void)handle;
    (void)block_ticks;
    esp_gmf_payload_t *pload = (esp_gmf_payload_t *)payload;
    uint8_t *dst = (uint8_t *)pload->buf;
    for (uint32_t i = 0; i < wanted_size; i++) {
        dst[i] = (uint8_t)((s_wrap_pattern_offset + i) % 251U);
    }
    s_wrap_pattern_offset += wanted_size;
    pload->valid_size = wanted_size;
    if (s_wrap_filled_sem && s_wrap_notify_at > 0 && s_wrap_pattern_offset >= s_wrap_notify_at) {
        s_wrap_notify_at = 0;
        xSemaphoreGive(s_wrap_filled_sem);
    }
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_t seek_prev_close_mark_ready(esp_gmf_io_handle_t self)
{
    fake_io_t *fake_reader = (fake_io_t *)self;
    fake_reader->seek_return = ESP_GMF_ERR_OK;
    return ESP_GMF_ERR_OK;
}

static void seek_async_fake_create(esp_gmf_io_handle_t *reader)
{
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    cfg.io_cfg.thread.stack = SEEK_TEST_STACK;
    cfg.io_cfg.thread.prio = tskIDLE_PRIORITY + 1;
    cfg.io_cfg.thread.core = xPortGetCoreID();
    cfg.io_cfg.buffer_cfg.io_size = SEEK_TEST_IO_SIZE;
    cfg.io_cfg.buffer_cfg.buffer_size = SEEK_TEST_BUF_SIZE;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, fake_io_init(&cfg, reader));
    TEST_ASSERT_NOT_NULL(*reader);
}

static void seek_async_cleanup(esp_gmf_io_handle_t reader, void *saved_cfg, EventGroupHandle_t evt,
                               UBaseType_t saved_prio)
{
    vTaskPrioritySet(NULL, saved_prio);
    if (evt != NULL) {
        xEventGroupSetBits(evt, SEEK_SEQ_RELEASE_BIT);
    }
    if (((fake_io_t *)reader)->base.task_hd != NULL) {
        esp_gmf_io_close(reader);
    }
    if (saved_cfg != NULL) {
        esp_gmf_obj_set_config(reader, saved_cfg, sizeof(fake_io_cfg_t));
    }
    esp_gmf_obj_delete(reader);
    if (evt != NULL) {
        vEventGroupDelete(evt);
    }
}

static esp_gmf_err_io_t seek_seq_acquire_read(esp_gmf_io_handle_t handle, void *payload,
                                              uint32_t wanted_size, int block_ticks)
{
    seek_seq_ctx_t *ctx = (seek_seq_ctx_t *)OBJ_GET_CFG(handle);
    esp_gmf_payload_t *pload = (esp_gmf_payload_t *)payload;
    (void)block_ticks;
    if (ctx->fake->seek_called_count == 0) {
        xEventGroupSetBits(ctx->evt, SEEK_SEQ_ENTERED_BIT);
        xEventGroupWaitBits(ctx->evt, SEEK_SEQ_RELEASE_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
        pload->is_done = true;
    } else {
        pload->valid_size = wanted_size;
    }
    return ESP_GMF_IO_OK;
}

static esp_gmf_err_t seek_seq_prev_close(esp_gmf_io_handle_t self)
{
    xEventGroupSetBits(((seek_seq_ctx_t *)OBJ_GET_CFG(self))->evt, SEEK_SEQ_RELEASE_BIT);
    return ESP_GMF_ERR_OK;
}

static esp_gmf_err_t seek_seq_seek(esp_gmf_io_handle_t handle, uint64_t seek_byte_pos)
{
    seek_seq_ctx_t *ctx = (seek_seq_ctx_t *)OBJ_GET_CFG(handle);
    ctx->driver_pos = seek_byte_pos;
    ctx->fake->seek_called_count++;
    return ctx->fake->seek_return;
}

TEST_CASE("GMF IO read and write", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_DEBUG);

    ESP_GMF_MEM_SHOW(TAG);
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);
    ESP_GMF_MEM_SHOW(TAG);

    esp_gmf_io_set_uri(reader, "test.mp3");
    char *rd_uri = NULL;
    esp_gmf_io_get_uri(reader, &rd_uri);

    TEST_ASSERT_EQUAL_STRING_LEN("test.mp3", rd_uri, strlen("test.mp3"));
    int r_ret = esp_gmf_io_open(reader);

    ESP_GMF_MEM_SHOW(TAG);
    uint64_t reader_total_bytes = 0;
    uint64_t pos = 0;
    esp_gmf_io_get_size(reader, &reader_total_bytes);
    ESP_LOGI(TAG, "READER reader_total_bytes:%lld", reader_total_bytes);

    cfg.dir = ESP_GMF_IO_DIR_WRITER;
    esp_gmf_io_handle_t writer = NULL;
    fake_io_init(&cfg, &writer);
    TEST_ASSERT_NOT_NULL(writer);

    esp_gmf_io_set_uri(writer, "test1.mp3");
    char *wr_uri = NULL;
    esp_gmf_io_get_uri(writer, &wr_uri);
    TEST_ASSERT_EQUAL_STRING_LEN("test1.mp3", wr_uri, strlen("test1.mp3"));

    int w_ret = esp_gmf_io_open(writer);
    TEST_ASSERT_EQUAL(w_ret, ESP_GMF_ERR_OK);

    int read_len = 4 * 1024;
    int k = 0;
    uint64_t rd_start = 0;
    uint64_t wr_start = 0;
    esp_gmf_io_get_pos(reader, &rd_start);
    esp_gmf_io_get_pos(writer, &wr_start);
    int loop_count = 4;
    while (k < loop_count) {
        esp_gmf_payload_t in_load = {0};
        esp_gmf_payload_t out_load = {0};
        r_ret = esp_gmf_io_acquire_read(reader, &in_load, read_len, 0);
        if ((r_ret != ESP_GMF_IO_OK) || in_load.is_done) {
            ESP_LOGI(TAG, "Read DONE, ret:%d", r_ret);
            uint64_t total_bytes = 0;
            esp_gmf_io_get_size(reader, &total_bytes);
            ESP_LOGI(TAG, "w_total:%lld", total_bytes);
            break;
        }
        TEST_ASSERT_EQUAL(read_len, in_load.valid_size);
        w_ret = esp_gmf_io_acquire_write(writer, &out_load, in_load.valid_size, 0);
        TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, w_ret);
        out_load.valid_size = in_load.valid_size;
        TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_io_release_read(reader, &in_load, 0));
        TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_io_release_write(writer, &out_load, 0));
        k++;

        esp_gmf_io_get_pos(reader, &pos);
        ESP_LOGI(TAG, "RD pos:%lld", pos);
        TEST_ASSERT_EQUAL_UINT64(rd_start + (uint64_t)k * read_len, pos);
        esp_gmf_io_get_pos(writer, &pos);
        ESP_LOGI(TAG, "WR pos:%lld", pos);
        TEST_ASSERT_EQUAL_UINT64(wr_start + (uint64_t)k * read_len, pos);
    }
    // Expect fake io no error and done
    TEST_ASSERT_EQUAL(loop_count, k);
    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);

    esp_gmf_io_close(writer);
    esp_gmf_obj_delete(writer);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO done and clear_done without task", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_DEBUG);

    ESP_GMF_MEM_SHOW(TAG);
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);
    ESP_GMF_MEM_SHOW(TAG);

    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    ret = esp_gmf_io_done(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    esp_gmf_payload_t load = {0};
    ret = esp_gmf_io_acquire_read(reader, &load, 1024, 0);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_IO_OK);
    TEST_ASSERT_TRUE(load.is_done);

    ret = esp_gmf_io_clear_done(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    memset(&load, 0, sizeof(esp_gmf_payload_t));
    ret = esp_gmf_io_acquire_read(reader, &load, 1024, 0);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_IO_OK);
    TEST_ASSERT_FALSE(load.is_done);

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO done and clear_done with task", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_DEBUG);

    ESP_GMF_MEM_SHOW(TAG);
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);
    ESP_GMF_MEM_SHOW(TAG);

    esp_gmf_io_cfg_t io_cfg = {
        .thread = {
            .stack = 4096,
            .prio = 5,
            .core = 0,
            .stack_in_ext = false,
        },
        .buffer_cfg = {
            .io_size = 4096,
            .buffer_size = 16384,
        },
        .enable_speed_monitor = false,
    };

    fake_io_t *fake_reader = (fake_io_t *)reader;
    memcpy(&fake_reader->base.io_cfg, &io_cfg, sizeof(esp_gmf_io_cfg_t));
    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    TEST_ASSERT_NOT_NULL(fake_reader->base.data_bus);
    TEST_ASSERT_NOT_NULL(fake_reader->base.task_hd);

    vTaskDelay(100 / portTICK_PERIOD_MS);

    ret = esp_gmf_io_done(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    esp_gmf_payload_t load = {0};
    ret = esp_gmf_io_acquire_read(reader, &load, 1024, 0);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_IO_OK);
    TEST_ASSERT_TRUE(load.is_done);

    ret = esp_gmf_io_clear_done(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    memset(&load, 0, sizeof(esp_gmf_payload_t));
    ret = esp_gmf_io_acquire_read(reader, &load, 1024, 200 / portTICK_PERIOD_MS);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_IO_OK);
    TEST_ASSERT_FALSE(load.is_done);

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO abort and clear_abort without task", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_DEBUG);

    ESP_GMF_MEM_SHOW(TAG);
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);
    ESP_GMF_MEM_SHOW(TAG);

    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    ret = esp_gmf_io_abort(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    esp_gmf_payload_t load = {0};
    ret = esp_gmf_io_acquire_read(reader, &load, 1024, 0);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_IO_ABORT);

    ret = esp_gmf_io_clear_abort(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    memset(&load, 0, sizeof(esp_gmf_payload_t));
    ret = esp_gmf_io_acquire_read(reader, &load, 1024, 0);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_IO_OK);
    TEST_ASSERT_FALSE(load.is_done);

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO abort and clear_abort with task", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_DEBUG);

    ESP_GMF_MEM_SHOW(TAG);
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);
    ESP_GMF_MEM_SHOW(TAG);

    esp_gmf_io_cfg_t io_cfg = {
        .thread = {
            .stack = 4096,
            .prio = 5,
            .core = 0,
            .stack_in_ext = false,
        },
        .buffer_cfg = {
            .io_size = 4096,
            .buffer_size = 16384,
        },
        .enable_speed_monitor = false,
    };

    fake_io_t *fake_reader = (fake_io_t *)reader;
    memcpy(&fake_reader->base.io_cfg, &io_cfg, sizeof(esp_gmf_io_cfg_t));
    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    TEST_ASSERT_NOT_NULL(fake_reader->base.data_bus);
    TEST_ASSERT_NOT_NULL(fake_reader->base.task_hd);

    vTaskDelay(100 / portTICK_PERIOD_MS);

    ret = esp_gmf_io_abort(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    esp_gmf_payload_t load = {0};
    ret = esp_gmf_io_acquire_read(reader, &load, 1024, 0);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_IO_ABORT);

    ret = esp_gmf_io_clear_abort(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    memset(&load, 0, sizeof(esp_gmf_payload_t));
    ret = esp_gmf_io_acquire_read(reader, &load, 1024, 0);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_IO_OK);
    TEST_ASSERT_FALSE(load.is_done);

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO async read", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_DEBUG);
    ESP_GMF_MEM_SHOW(TAG);

    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);

    esp_gmf_io_cfg_t io_cfg = {
        .thread = {.stack = 4096, .prio = 5, .core = 0},
        .buffer_cfg = {.io_size = 4096, .buffer_size = 16384},
    };
    fake_io_t *fake_reader = (fake_io_t *)reader;
    memcpy(&fake_reader->base.io_cfg, &io_cfg, sizeof(esp_gmf_io_cfg_t));
    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);
    TEST_ASSERT_NOT_NULL(fake_reader->base.data_bus);
    TEST_ASSERT_NOT_NULL(fake_reader->base.task_hd);

    vTaskDelay(200 / portTICK_PERIOD_MS);
    int read_count = 0;
    while (read_count < 3) {
        esp_gmf_payload_t load = {0};
        esp_gmf_err_io_t io_ret = esp_gmf_io_acquire_read(reader, &load, 4096, 200 / portTICK_PERIOD_MS);
        if (io_ret != ESP_GMF_IO_OK) {
            break;
        }
        TEST_ASSERT_GREATER_THAN(0, load.valid_size);
        esp_gmf_io_release_read(reader, &load, 0);
        read_count++;
    }
    TEST_ASSERT_GREATER_THAN(0, read_count);

    uint64_t pos = 0;
    esp_gmf_io_get_pos(reader, &pos);
    ESP_LOGI(TAG, "Async reader pos after %d reads: %llu", read_count, pos);
    TEST_ASSERT_GREATER_THAN(0, pos);

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO async seek within buffer", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);

    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);

    esp_gmf_io_cfg_t io_cfg = {
        .thread = {.stack = 4096, .prio = 5, .core = 0},
        .buffer_cfg = {.io_size = 4096, .buffer_size = 16384},
    };
    fake_io_t *fake_reader = (fake_io_t *)reader;
    memcpy(&fake_reader->base.io_cfg, &io_cfg, sizeof(esp_gmf_io_cfg_t));
    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    vTaskDelay(300 / portTICK_PERIOD_MS);
    uint64_t pos = 0;
    esp_gmf_io_get_pos(reader, &pos);
    uint32_t filled_size = 0;
    esp_gmf_db_get_filled_size(fake_reader->base.data_bus, &filled_size);
    ESP_LOGI(TAG, "Before seek: pos=%llu, filled_size=%u", pos, filled_size);
    TEST_ASSERT_GREATER_THAN(0, filled_size);

    uint64_t seek_target = pos + filled_size / 2;
    fake_reader->seek_called_count = 0;
    ret = esp_gmf_io_seek(reader, seek_target);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    ESP_LOGI(TAG, "After buffer seek: seek_called_count=%u", fake_reader->seek_called_count);
    TEST_ASSERT_EQUAL(0, fake_reader->seek_called_count);

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO async seek full", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_INFO);
    ESP_GMF_MEM_SHOW(TAG);

    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);

    esp_gmf_io_cfg_t io_cfg = {
        .thread = {.stack = 4096, .prio = 5, .core = 0},
        .buffer_cfg = {.io_size = 4096, .buffer_size = 16384},
    };
    fake_io_t *fake_reader = (fake_io_t *)reader;
    memcpy(&fake_reader->base.io_cfg, &io_cfg, sizeof(esp_gmf_io_cfg_t));
    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    vTaskDelay(200 / portTICK_PERIOD_MS);
    uint64_t pos = 0;
    esp_gmf_io_get_pos(reader, &pos);
    ESP_LOGI(TAG, "Before full seek: pos=%llu", pos);

    uint64_t seek_target = pos + 30000;
    fake_reader->seek_called_count = 0;
    ret = esp_gmf_io_seek(reader, seek_target);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    ESP_LOGI(TAG, "After full seek: seek_called_count=%u", fake_reader->seek_called_count);
    TEST_ASSERT_GREATER_THAN(0, fake_reader->seek_called_count);

    esp_gmf_io_get_pos(reader, &pos);
    TEST_ASSERT_GREATER_OR_EQUAL(seek_target, pos);

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO async seek failure", "[ESP_GMF_IO]")
{
    esp_gmf_io_handle_t reader = NULL;
    seek_async_fake_create(&reader);
    void *saved_cfg = OBJ_GET_CFG(reader);
    seek_seq_ctx_t ctx = {.evt = xEventGroupCreate(), .fake = (fake_io_t *)reader};
    const EventGroupHandle_t evt = ctx.evt;
    UBaseType_t saved_prio = uxTaskPriorityGet(NULL);

    ctx.fake->base.acquire_read = seek_seq_acquire_read;
    ctx.fake->base.prev_close = seek_seq_prev_close;
    ctx.fake->base.seek = seek_seq_seek;
    esp_gmf_obj_set_config(reader, &ctx, sizeof(ctx));
    if (saved_prio <= (tskIDLE_PRIORITY + 1)) {
        vTaskPrioritySet(NULL, tskIDLE_PRIORITY + 2);
    }
    if (TEST_PROTECT()) {
        uint64_t pos = 0;
        TEST_ASSERT_NOT_NULL(ctx.evt);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_set_uri(reader, "test.mp3"));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_set_size(reader, SEEK_SEQ_4G_TARGET + 1));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_open(reader));
        TEST_ASSERT_EQUAL(SEEK_SEQ_ENTERED_BIT,
                          xEventGroupWaitBits(evt, SEEK_SEQ_ENTERED_BIT, pdFALSE, pdFALSE, SEEK_SEQ_WAIT_TICKS)
                              & SEEK_SEQ_ENTERED_BIT);
        for (int i = 0; i < SEEK_SEQ_STEP_COUNT; i++) {
            ctx.fake->seek_return = s_seek_seq_steps[i].driver_ret;
            TEST_ASSERT_EQUAL(s_seek_seq_steps[i].driver_ret, esp_gmf_io_seek(reader, s_seek_seq_steps[i].target));
            TEST_ASSERT_EQUAL_UINT32((uint32_t)(i + 1), ctx.fake->seek_called_count);
            TEST_ASSERT_EQUAL_UINT64(s_seek_seq_steps[i].target, ctx.driver_pos);
            TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_get_pos(reader, &pos));
            TEST_ASSERT_EQUAL_UINT64(s_seek_seq_steps[i].expect_pos, pos);
        }
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_close(reader));
    }
    seek_async_cleanup(reader, saved_cfg, evt, saved_prio);
}

TEST_CASE("GMF IO close after done", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_DEBUG);
    ESP_GMF_MEM_SHOW(TAG);

    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);

    esp_gmf_io_cfg_t io_cfg = {
        .thread = {.stack = 4096, .prio = 5, .core = 0},
        .buffer_cfg = {.io_size = 4096, .buffer_size = 16384},
    };
    fake_io_t *fake_reader = (fake_io_t *)reader;
    memcpy(&fake_reader->base.io_cfg, &io_cfg, sizeof(esp_gmf_io_cfg_t));
    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    vTaskDelay(100 / portTICK_PERIOD_MS);
    ret = esp_gmf_io_done(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    ret = esp_gmf_io_close(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO reset with running task", "[ESP_GMF_IO]")
{
    esp_log_level_set("*", ESP_LOG_DEBUG);
    ESP_GMF_MEM_SHOW(TAG);

    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    fake_io_init(&cfg, &reader);
    TEST_ASSERT_NOT_NULL(reader);

    esp_gmf_io_cfg_t io_cfg = {
        .thread = {.stack = 4096, .prio = 5, .core = 0},
        .buffer_cfg = {.io_size = 4096, .buffer_size = 16384},
    };
    fake_io_t *fake_reader = (fake_io_t *)reader;
    memcpy(&fake_reader->base.io_cfg, &io_cfg, sizeof(esp_gmf_io_cfg_t));

    esp_gmf_io_set_uri(reader, "test.mp3");
    int ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    vTaskDelay(200 / portTICK_PERIOD_MS);

    uint32_t filled_size = 0;
    esp_gmf_db_get_filled_size(fake_reader->base.data_bus, &filled_size);
    TEST_ASSERT_GREATER_THAN(0, filled_size);
    ESP_LOGI(TAG, "Filled size before close: %u", filled_size);

    ret = esp_gmf_io_close(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    ret = esp_gmf_io_reset(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    ret = esp_gmf_io_open(reader);
    TEST_ASSERT_EQUAL(ret, ESP_GMF_ERR_OK);

    /* Verify data flows again after reset */
    vTaskDelay(200 / portTICK_PERIOD_MS);
    esp_gmf_db_get_filled_size(fake_reader->base.data_bus, &filled_size);
    TEST_ASSERT_GREATER_THAN(0, filled_size);
    ESP_LOGI(TAG, "Filled size after reset: %u", filled_size);

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
    ESP_GMF_MEM_SHOW(TAG);
}

TEST_CASE("GMF IO with task and buffer reports block type", "[ESP_GMF_IO]")
{
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    esp_gmf_io_handle_t reader = NULL;
    esp_gmf_io_type_t io_type = 0;

    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, fake_io_init(&cfg, &reader));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_get_type(reader, &io_type));
    TEST_ASSERT_EQUAL(ESP_GMF_IO_TYPE_BYTE, io_type);
    esp_gmf_obj_delete(reader);

    cfg.io_cfg.thread.stack = 4096;
    cfg.io_cfg.buffer_cfg.buffer_size = 0;
    cfg.io_cfg.buffer_cfg.io_size = 1024;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, fake_io_init(&cfg, &reader));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_get_type(reader, &io_type));
    TEST_ASSERT_EQUAL(ESP_GMF_IO_TYPE_BYTE, io_type);
    esp_gmf_obj_delete(reader);

    cfg.io_cfg.thread.stack = 0;
    cfg.io_cfg.buffer_cfg.buffer_size = 4096;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, fake_io_init(&cfg, &reader));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_get_type(reader, &io_type));
    TEST_ASSERT_EQUAL(ESP_GMF_IO_TYPE_BYTE, io_type);
    esp_gmf_obj_delete(reader);

    cfg.io_cfg.thread.stack = 4096;
    cfg.io_cfg.thread.prio = 5;
    cfg.io_cfg.buffer_cfg.buffer_size = 4096;
    cfg.io_cfg.buffer_cfg.io_size = 1024;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, fake_io_init(&cfg, &reader));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_get_type(reader, &io_type));
    TEST_ASSERT_EQUAL(ESP_GMF_IO_TYPE_BLOCK, io_type);

    esp_gmf_obj_delete(reader);
}

TEST_CASE("GMF IO set_buffer_align applies to data bus", "[ESP_GMF_IO]")
{
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    cfg.io_cfg.thread.stack = 4096;
    cfg.io_cfg.thread.prio = 5;
    cfg.io_cfg.buffer_cfg.buffer_size = 4096;
    cfg.io_cfg.buffer_cfg.io_size = 1024;

    esp_gmf_io_handle_t reader = NULL;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, fake_io_init(&cfg, &reader));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_INVALID_ARG, esp_gmf_io_set_buffer_align(NULL, TEST_IO_ALIGN_BYTES, 1));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_set_buffer_align(reader, TEST_IO_ALIGN_BYTES, 1));

    esp_gmf_io_set_uri(reader, "test.mp3");
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_open(reader));
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_INVALID_STATE, esp_gmf_io_set_buffer_align(reader, TEST_IO_ALIGN_BYTES, 1));

    vTaskDelay(50 / portTICK_PERIOD_MS);
    esp_gmf_payload_t load = {0};
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_io_acquire_read(reader, &load, 1024, 200 / portTICK_PERIOD_MS));
    TEST_ASSERT_NOT_NULL(load.buf);
    TEST_ASSERT_EQUAL(0, ((uintptr_t)load.buf) & (TEST_IO_ALIGN_BYTES - 1));
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_io_release_read(reader, &load, 0));

    esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);
}

TEST_CASE("GMF IO async seek within buffer across ring wrap", "[ESP_GMF_IO]")
{
    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    cfg.io_cfg.thread.stack = 4096;
    cfg.io_cfg.thread.prio = 5;
    cfg.io_cfg.buffer_cfg.io_size = 2048;
    cfg.io_cfg.buffer_cfg.buffer_size = 8192;

    s_wrap_filled_sem = xSemaphoreCreateBinary();
    TEST_ASSERT_NOT_NULL(s_wrap_filled_sem);
    s_wrap_pattern_offset = 0;
    s_wrap_notify_at = 0;

    esp_gmf_io_handle_t reader = NULL;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, fake_io_init(&cfg, &reader));
    fake_io_t *fake_reader = (fake_io_t *)reader;
    fake_reader->base.acquire_read = wrap_pattern_acquire_read;

    esp_gmf_io_set_uri(reader, "wrap.bin");
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_open(reader));

    /* Advance read pointer to 6144 (only 2048 bytes left before the 8192-byte end) */
    uint64_t read_total = 0;
    while (read_total < 6144) {
        esp_gmf_payload_t load = {0};
        uint32_t want = (uint32_t)(6144 - read_total);
        if (want > 2048) {
            want = 2048;
        }
        TEST_ASSERT_EQUAL(ESP_GMF_IO_OK,
                          esp_gmf_io_acquire_read(reader, &load, want, pdMS_TO_TICKS(500)));
        TEST_ASSERT_GREATER_THAN(0, load.valid_size);
        for (int i = 0; i < load.valid_size; i++) {
            TEST_ASSERT_EQUAL_UINT8((uint8_t)((read_total + (uint64_t)i) % 251U), load.buf[i]);
        }
        read_total += (uint64_t)load.valid_size;
        s_wrap_notify_at = (read_total == 6144) ? (6144 + 8192) : 0;
        TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_io_release_read(reader, &load, 0));
    }

    /* Wait until the IO task refills the wrapped ring (2048 B at tail + 6144 B at head) */
    if (s_wrap_pattern_offset < 6144 + 8192) {
        TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(s_wrap_filled_sem, pdMS_TO_TICKS(1000)));
    }
    uint32_t filled_size = 0;
    esp_gmf_io_get_db_filled_size(reader, &filled_size);
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(1000);
    while (filled_size < 6144 && (int32_t)(xTaskGetTickCount() - deadline) < 0) {
        vTaskDelay(1);
        esp_gmf_io_get_db_filled_size(reader, &filled_size);
    }
    if (filled_size < 6144) {
        esp_gmf_io_close(reader);
        esp_gmf_obj_delete(reader);
        vSemaphoreDelete(s_wrap_filled_sem);
        s_wrap_filled_sem = NULL;
        TEST_FAIL_MESSAGE("Timed out waiting for wrapped ring buffer refill");
    }

    /* Drop 3500 bytes (> 2048 tail bytes), forcing seek_in_cache across buf_end */
    const uint64_t seek_target = 6144 + 3500;
    fake_reader->seek_called_count = 0;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_seek(reader, seek_target));
    TEST_ASSERT_EQUAL_UINT32(0, fake_reader->seek_called_count);

    uint64_t pos = 0;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_get_pos(reader, &pos));
    TEST_ASSERT_EQUAL_UINT64(seek_target, pos);

    esp_gmf_payload_t post_seek = {0};
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK,
                      esp_gmf_io_acquire_read(reader, &post_seek, 1024, pdMS_TO_TICKS(500)));
    TEST_ASSERT_GREATER_THAN(0, post_seek.valid_size);
    for (int i = 0; i < post_seek.valid_size; i++) {
        TEST_ASSERT_EQUAL_UINT8((uint8_t)((seek_target + (uint64_t)i) % 251U), post_seek.buf[i]);
    }
    TEST_ASSERT_EQUAL(ESP_GMF_IO_OK, esp_gmf_io_release_read(reader, &post_seek, 0));

    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_close(reader));
    esp_gmf_obj_delete(reader);
    vSemaphoreDelete(s_wrap_filled_sem);
    s_wrap_filled_sem = NULL;
}

TEST_CASE("GMF IO async seek - preempting worker: waits for prev_close", "[ESP_GMF_IO]")
{
    const uint32_t buf_size = 1024;
    const uint32_t io_size = 1024;
    const uint32_t read_size = io_size / 2;
    const uint64_t seek_target = 6000;
    const int read_wait_ticks = pdMS_TO_TICKS(1000);

    fake_io_cfg_t cfg = FAKE_IO_CFG_DEFAULT();
    cfg.dir = ESP_GMF_IO_DIR_READER;
    cfg.io_cfg.thread.stack = 4096;
    /* Same core and IO priority +1 so db_abort preempts the caller before prev_close. */
    cfg.io_cfg.thread.prio = uxTaskPriorityGet(NULL) + 1;
    cfg.io_cfg.thread.core = xPortGetCoreID();
    cfg.io_cfg.buffer_cfg.io_size = io_size;
    cfg.io_cfg.buffer_cfg.buffer_size = buf_size;

    esp_gmf_io_handle_t reader = NULL;
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, fake_io_init(&cfg, &reader));
    TEST_ASSERT_NOT_NULL(reader);

    fake_io_t *fake_reader = (fake_io_t *)reader;
    fake_reader->base.prev_close = seek_prev_close_mark_ready;
    fake_reader->seek_return = ESP_GMF_ERR_FAIL;

    esp_gmf_err_t open_ret = esp_gmf_io_open(reader);
    if (open_ret != ESP_GMF_ERR_OK) {
        esp_gmf_obj_delete(reader);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, open_ret);
    }

    esp_gmf_payload_t load = {0};
    esp_gmf_err_io_t acquire_ret = esp_gmf_io_acquire_read(reader, &load, read_size, read_wait_ticks);
    int valid_size = load.valid_size;
    esp_gmf_err_io_t release_ret = ESP_GMF_IO_FAIL;
    if (acquire_ret == ESP_GMF_IO_OK) {
        release_ret = esp_gmf_io_release_read(reader, &load, 0);
    }

    uint64_t pos_after_read = 0;
    esp_gmf_err_t pos_read_ret = esp_gmf_io_get_pos(reader, &pos_after_read);
    int read_ok = (acquire_ret == ESP_GMF_IO_OK) && (valid_size == (int)read_size)
                  && (release_ret == ESP_GMF_IO_OK) && (pos_read_ret == ESP_GMF_ERR_OK)
                  && (pos_after_read == read_size);

    esp_gmf_err_t seek_ret = ESP_GMF_ERR_FAIL;
    uint32_t seek_called_count = 0;
    uint64_t pos_after_seek = 0;
    esp_gmf_err_t pos_seek_ret = ESP_GMF_ERR_FAIL;
    if (read_ok) {
        seek_ret = esp_gmf_io_seek(reader, seek_target);
        seek_called_count = fake_reader->seek_called_count;
        pos_seek_ret = esp_gmf_io_get_pos(reader, &pos_after_seek);
    }

    esp_gmf_err_t close_ret = esp_gmf_io_close(reader);
    esp_gmf_obj_delete(reader);

    TEST_ASSERT_TRUE(read_ok);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, seek_ret);
    TEST_ASSERT_EQUAL_UINT32(1, seek_called_count);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, pos_seek_ret);
    TEST_ASSERT_EQUAL_UINT64(seek_target, pos_after_seek);
    TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, close_ret);
}

TEST_CASE("GMF IO async seek - restart timeout: reject until close/open", "[ESP_GMF_IO]")
{
    esp_gmf_io_handle_t reader = NULL;
    seek_async_fake_create(&reader);
    fake_io_t *fake = (fake_io_t *)reader;
    UBaseType_t saved_prio = uxTaskPriorityGet(NULL);
    uint64_t pos = 0;

    fake->seek_return = ESP_GMF_ERR_FAIL;
    if (saved_prio <= (tskIDLE_PRIORITY + 1)) {
        vTaskPrioritySet(NULL, tskIDLE_PRIORITY + 2);
    }
    if (TEST_PROTECT()) {
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_set_uri(reader, "test.mp3"));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_open(reader));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_FAIL, esp_gmf_io_seek(reader, 30000));
        TEST_ASSERT_EQUAL_UINT32(1, fake->seek_called_count);
        /* Same-core IO stays at tskIDLE_PRIORITY+1; a 0-tick task_run wait times out before the worker starts. */
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_task_set_timeout(fake->base.task_hd, 0));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_TIMEOUT, esp_gmf_io_seek(reader, 6000));
        TEST_ASSERT_EQUAL_UINT32(1, fake->seek_called_count);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_INVALID_STATE, esp_gmf_io_seek(reader, 6000));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_INVALID_STATE, esp_gmf_io_reset(reader));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_INVALID_STATE, esp_gmf_io_reload(reader, "test.mp3"));
        TEST_ASSERT_EQUAL_UINT32(1, fake->seek_called_count);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_close(reader));
        TEST_ASSERT_EQUAL_UINT32(1, fake->seek_called_count);
        fake->seek_return = ESP_GMF_ERR_OK;
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_open(reader));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_seek(reader, 6000));
        TEST_ASSERT_EQUAL_UINT32(2, fake->seek_called_count);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_get_pos(reader, &pos));
        TEST_ASSERT_EQUAL_UINT64(6000, pos);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_close(reader));
    }
    seek_async_cleanup(reader, NULL, NULL, saved_prio);
}

TEST_CASE("GMF IO async seek - UINT64_MAX target: returns OUT_OF_RANGE", "[ESP_GMF_IO]")
{
    esp_gmf_io_handle_t reader = NULL;
    seek_async_fake_create(&reader);
    fake_io_t *fake = (fake_io_t *)reader;
    UBaseType_t saved_prio = uxTaskPriorityGet(NULL);

    if (TEST_PROTECT()) {
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_set_uri(reader, "test.mp3"));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_open(reader));
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OUT_OF_RANGE, esp_gmf_io_seek(reader, UINT64_MAX));
        TEST_ASSERT_EQUAL_UINT32(0, fake->seek_called_count);
        TEST_ASSERT_EQUAL(ESP_GMF_ERR_OK, esp_gmf_io_close(reader));
    }
    seek_async_cleanup(reader, NULL, NULL, saved_prio);
}
