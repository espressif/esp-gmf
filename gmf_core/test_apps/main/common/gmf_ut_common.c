/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO., LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include "unity.h"
#include "esp_log.h"
#include "esp_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_gmf_oal_mem.h"

static const char *TAG = "ESP_GMF_UT_COM";

#define UT_FS_BASE       "/sdcard"
#define UT_FS_TRY_BYTES  (2 * 1024 * 1024)
#define UT_FS_MIN_BYTES  (16 * 1024)
#define UT_FS_FD_MAX     4

typedef struct {
    bool    in_use;
    bool    is_source;
    size_t  pos;
} ut_fd_t;

static uint8_t *s_src;
static uint8_t *s_dst;
static size_t s_src_size;
static size_t s_dst_size;
static size_t s_cache_bytes;
static char s_dst_path[64];
static ut_fd_t s_fds[UT_FS_FD_MAX];
static SemaphoreHandle_t s_lock;
static bool s_mounted;

static bool ut_is_source(const char *path)
{
    return strcmp(path, "/gmf_ut_test.mp3") == 0 || strcmp(path, "/gmf_ut_test2.mp3") == 0;
}

static int ut_open(const char *path, int flags, int mode)
{
    (void)mode;
    bool source = ut_is_source(path);
    int acc = flags & O_ACCMODE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (source) {
        if (acc != O_RDONLY) {
            xSemaphoreGive(s_lock);
            errno = EACCES;
            return -1;
        }
    } else if (acc == O_RDONLY) {
        if (s_dst_path[0] == '\0' || strcmp(path, s_dst_path) != 0) {
            xSemaphoreGive(s_lock);
            errno = ENOENT;
            return -1;
        }
    } else {
        strncpy(s_dst_path, path, sizeof(s_dst_path) - 1);
        s_dst_path[sizeof(s_dst_path) - 1] = '\0';
        if (flags & O_TRUNC) {
            s_dst_size = 0;
        }
    }

    int fd = -1;
    for (int i = 0; i < UT_FS_FD_MAX; i++) {
        if (!s_fds[i].in_use) {
            s_fds[i].in_use = true;
            s_fds[i].is_source = source;
            s_fds[i].pos = 0;
            fd = i;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    if (fd < 0) {
        errno = EMFILE;
        return -1;
    }
    return fd;
}

static int ut_close(int fd)
{
    if (fd < 0 || fd >= UT_FS_FD_MAX || !s_fds[fd].in_use) {
        errno = EBADF;
        return -1;
    }
    s_fds[fd].in_use = false;
    return 0;
}

static ssize_t ut_read(int fd, void *dst, size_t size)
{
    if (fd < 0 || fd >= UT_FS_FD_MAX || !s_fds[fd].in_use) {
        errno = EBADF;
        return -1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t *base = s_fds[fd].is_source ? s_src : s_dst;
    size_t len = s_fds[fd].is_source ? s_src_size : s_dst_size;
    size_t pos = s_fds[fd].pos;
    size_t n = 0;
    if (pos < len) {
        n = size;
        if (pos + n > len) {
            n = len - pos;
        }
        memcpy(dst, base + pos, n);
        s_fds[fd].pos = pos + n;
    }
    xSemaphoreGive(s_lock);
    return (ssize_t)n;
}

static ssize_t ut_write(int fd, const void *data, size_t size)
{
    if (fd < 0 || fd >= UT_FS_FD_MAX || !s_fds[fd].in_use) {
        errno = EBADF;
        return -1;
    }
    if (s_fds[fd].is_source) {
        errno = EACCES;
        return -1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t pos = s_fds[fd].pos;
    /* No room for the next write: the caller treats a short write as done. */
    if (pos >= s_cache_bytes || size == 0) {
        xSemaphoreGive(s_lock);
        return 0;
    }
    size_t n = size;
    if (n > s_cache_bytes - pos) {
        n = s_cache_bytes - pos;
    }
    memcpy(s_dst + pos, data, n);
    pos += n;
    s_fds[fd].pos = pos;
    if (pos > s_dst_size) {
        s_dst_size = pos;
    }
    xSemaphoreGive(s_lock);
    return (ssize_t)n;
}

static off_t ut_lseek(int fd, off_t offset, int whence)
{
    if (fd < 0 || fd >= UT_FS_FD_MAX || !s_fds[fd].in_use) {
        errno = EBADF;
        return -1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t len = s_fds[fd].is_source ? s_src_size : s_dst_size;
    off_t next = -1;
    if (whence == SEEK_SET) {
        next = offset;
    } else if (whence == SEEK_CUR) {
        next = (off_t)s_fds[fd].pos + offset;
    } else if (whence == SEEK_END) {
        next = (off_t)len + offset;
    }
    if (next < 0 || (size_t)next > s_cache_bytes) {
        xSemaphoreGive(s_lock);
        errno = EINVAL;
        return -1;
    }
    s_fds[fd].pos = (size_t)next;
    xSemaphoreGive(s_lock);
    return next;
}

static int ut_fill_stat(bool source, struct stat *st)
{
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFREG;
    st->st_size = source ? (off_t)s_src_size : (off_t)s_dst_size;
    return 0;
}

static int ut_fstat(int fd, struct stat *st)
{
    if (fd < 0 || fd >= UT_FS_FD_MAX || !s_fds[fd].in_use) {
        errno = EBADF;
        return -1;
    }
    return ut_fill_stat(s_fds[fd].is_source, st);
}

static int ut_stat(const char *path, struct stat *st)
{
    if (ut_is_source(path)) {
        return ut_fill_stat(true, st);
    }
    if (s_dst_path[0] != '\0' && strcmp(path, s_dst_path) == 0) {
        return ut_fill_stat(false, st);
    }
    errno = ENOENT;
    return -1;
}

static int ut_unlink(const char *path)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int rc = -1;
    if (s_dst_path[0] != '\0' && strcmp(path, s_dst_path) == 0) {
        s_dst_size = 0;
        s_dst_path[0] = '\0';
        rc = 0;
    } else {
        errno = ENOENT;
    }
    xSemaphoreGive(s_lock);
    return rc;
}

static int ut_fsync(int fd)
{
    if (fd < 0 || fd >= UT_FS_FD_MAX || !s_fds[fd].in_use) {
        errno = EBADF;
        return -1;
    }
    return 0;
}

static const esp_vfs_t s_ut_vfs = {
    .open   = ut_open,
    .close  = ut_close,
    .read   = ut_read,
    .write  = ut_write,
    .lseek  = ut_lseek,
    .fstat  = ut_fstat,
    .stat   = ut_stat,
    .unlink = ut_unlink,
    .fsync  = ut_fsync,
};

static size_t ut_alloc_cache(void)
{
    size_t bytes = UT_FS_TRY_BYTES;
    while (bytes >= UT_FS_MIN_BYTES) {
        s_src = esp_gmf_oal_malloc(bytes);
        s_dst = esp_gmf_oal_malloc(bytes);
        if (s_src != NULL && s_dst != NULL) {
            return bytes;
        }
        esp_gmf_oal_free(s_src);
        esp_gmf_oal_free(s_dst);
        s_src = NULL;
        s_dst = NULL;
        bytes /= 2;
    }
    return 0;
}

esp_err_t esp_gmf_ut_prepare_fs(void)
{
    if (s_mounted) {
        return ESP_OK;
    }
    size_t bytes = ut_alloc_cache();
    if (bytes == 0) {
        ESP_LOGE(TAG, "No memory for the RAM file cache");
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < bytes; i++) {
        s_src[i] = (uint8_t)((i * 131u) + 17u);
    }
    s_src_size = bytes;
    s_dst_size = 0;
    s_cache_bytes = bytes;
    s_dst_path[0] = '\0';
    memset(s_fds, 0, sizeof(s_fds));
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            esp_gmf_oal_free(s_src);
            esp_gmf_oal_free(s_dst);
            s_src = NULL;
            s_dst = NULL;
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t err = esp_vfs_register(UT_FS_BASE, &s_ut_vfs, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Register RAM VFS failed: %d", err);
        esp_gmf_oal_free(s_src);
        esp_gmf_oal_free(s_dst);
        s_src = NULL;
        s_dst = NULL;
        return err;
    }
    s_mounted = true;
    ESP_LOGI(TAG, "RAM VFS ready at %s, cache %u bytes x 2", UT_FS_BASE, (unsigned)bytes);
    return ESP_OK;
}

void esp_gmf_ut_release_fs(void)
{
    if (!s_mounted) {
        return;
    }
    esp_vfs_unregister(UT_FS_BASE);
    s_mounted = false;
    esp_gmf_oal_free(s_src);
    esp_gmf_oal_free(s_dst);
    s_src = NULL;
    s_dst = NULL;
    s_src_size = 0;
    s_dst_size = 0;
    s_cache_bytes = 0;
    s_dst_path[0] = '\0';
    if (s_lock != NULL) {
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
    }
}

int verify_two_files(const char *src_path, const char *dest_path)
{
    int len = 4096;
    struct stat src_siz = {0};
    int result = ESP_OK;
    stat(src_path, &src_siz);
    FILE *src_file = fopen(src_path, "rb");
    TEST_ASSERT_NOT_NULL(src_file);
    char *src_buf = esp_gmf_oal_calloc(1, len);
    TEST_ASSERT_NOT_NULL(src_buf);
    ESP_LOGI(TAG, "The source file size is %ld, path:%s", src_siz.st_size, src_path);

    FILE *dest_file = fopen(dest_path, "rb");
    TEST_ASSERT_NOT_NULL(dest_file);
    struct stat dest_siz = {0};
    char *dest_buf = esp_gmf_oal_calloc(1, len);
    TEST_ASSERT_NOT_NULL(dest_buf);
    stat(dest_path, &dest_siz);
    ESP_LOGI(TAG, "The destination file size is %ld, path:%s", dest_siz.st_size, dest_path);

    TEST_ASSERT_EQUAL(src_siz.st_size, dest_siz.st_size);
    if (src_siz.st_size == 0 || dest_siz.st_size == 0) {
        ESP_LOGE(TAG, "The source file size is %ld or destination file size is %ld", src_siz.st_size, dest_siz.st_size);
        result = ESP_FAIL;
        goto verify_two_files_err;
    }
    uint32_t pos = 0;
    uint32_t max_len = (dest_siz.st_size > src_siz.st_size ? dest_siz.st_size : src_siz.st_size);
    while (pos < max_len && result == ESP_OK) {
        uint32_t chunk = max_len - pos;
        if (chunk > (uint32_t)len) {
            chunk = len;
        }
        if (fread(src_buf, 1, chunk, src_file) != chunk
            || fread(dest_buf, 1, chunk, dest_file) != chunk) {
            ESP_LOGE(TAG, "Short read at:%ld, chunk:%ld", pos, chunk);
            result = ESP_FAIL;
            break;
        }
        for (uint32_t i = 0; i < chunk; ++i) {
            if (src_buf[i] != dest_buf[i]) {
                ESP_LOGE(TAG, "Unexepect data at:%ld, src:%x, dest:%x, max_len:%ld", pos, src_buf[i], dest_buf[i], max_len);
                result = ESP_FAIL;
                break;
            }
            pos++;
        }
    }
verify_two_files_err:

    fclose(src_file);
    fclose(dest_file);
    esp_gmf_oal_free(src_buf);
    esp_gmf_oal_free(dest_buf);
    remove(dest_path);
    ESP_LOGI(TAG, "Verify two files done, result:%d", result);
    return result;
}
