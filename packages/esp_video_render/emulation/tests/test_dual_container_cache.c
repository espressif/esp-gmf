/**
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <errno.h>
#include <pthread.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_video_render.h"
#include "esp_video_render_log.h"
#include "esp_vui_container.h"
#include "esp_vui_overlay.h"
#include "esp_vui_widget.h"
#include "esp_vui_widget_default.h"
#include "sdl_backend.h"

#define DISP_W          1026
#define DISP_H          600
#define STREAM_W        320
#define STREAM_H        240
#define CONTAINER_SIZE  100
#define WIDGET_SIZE     32
#define WIDGET_GAP      4
#define DUMP_DIR        "/tmp/esp_video_render_dual_cache"

/* Same packing as esp_video_render_blend_fill_sw. */
#define RGB565_PACK(r5, g6, b5)  ((uint16_t)(((r5) << 11) | ((g6) << 5) | (b5)))

static const uint16_t COLOR_BG = RGB565_PACK(0x55 >> 3, 0x55 >> 2, 0x55 >> 3);
static const uint16_t COLOR_C0 = 0xF800;  /* red, container 0 */
static const uint16_t COLOR_C1 = 0x001F;  /* blue, container 1 */
static const uint16_t COLOR_CLEAR = 0x0000;

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cv = PTHREAD_COND_INITIALIZER;
static int s_vsync_count;
static uint8_t s_snap[DISP_W * DISP_H * 2];
static int s_failed;

static uint16_t px_at(const uint8_t *fb, int x, int y)
{
    const uint16_t *row = (const uint16_t *)(fb + (size_t)y * DISP_W * 2);
    return row[x];
}

typedef int (*copy_fb_fn)(uint8_t *dst, size_t dst_size);
static copy_fb_fn s_copy_fb;
static const char *s_mode;

/* Two panel buffers, no GRAM: same compose path as a DPI/RGB panel. */
typedef struct {
    pthread_mutex_t        lock;
    esp_video_render_fb_t  fb[2];
    int                    draw_idx;
    int                    shown_idx;
} panel2_t;

static panel2_t *s_panel;

static esp_video_render_err_t panel2_init(void *cfg, int cfg_size, esp_video_render_backend_handle_t *out)
{
    (void)cfg;
    (void)cfg_size;
    panel2_t *bk = (panel2_t *)calloc(1, sizeof(*bk));
    if (bk == NULL) {
        return ESP_VIDEO_RENDER_ERR_NO_MEM;
    }
    pthread_mutex_init(&bk->lock, NULL);
    bk->shown_idx = -1;
    for (int i = 0; i < 2; i++) {
        bk->fb[i].info.format = ESP_VIDEO_RENDER_FORMAT_RGB565;
        bk->fb[i].info.width = DISP_W;
        bk->fb[i].info.height = DISP_H;
        bk->fb[i].size = DISP_W * DISP_H * 2;
        bk->fb[i].data = (uint8_t *)calloc(1, bk->fb[i].size);
        if (bk->fb[i].data == NULL) {
            return ESP_VIDEO_RENDER_ERR_NO_MEM;
        }
    }
    s_panel = bk;
    *out = bk;
    return ESP_VIDEO_RENDER_ERR_OK;
}

static bool panel2_with_gram(esp_video_render_backend_handle_t backend)
{
    (void)backend;
    return false;
}

static esp_video_render_err_t panel2_get_display_info(esp_video_render_backend_handle_t backend,
                                                      esp_video_render_disp_info_t *info)
{
    (void)backend;
    info->format = ESP_VIDEO_RENDER_FORMAT_RGB565;
    info->width = DISP_W;
    info->height = DISP_H;
    return ESP_VIDEO_RENDER_ERR_OK;
}

static esp_video_render_err_t panel2_get_fb(esp_video_render_backend_handle_t backend, esp_video_render_fb_t *fb)
{
    panel2_t *bk = (panel2_t *)backend;
    *fb = bk->fb[bk->draw_idx];
    return ESP_VIDEO_RENDER_ERR_OK;
}

static esp_video_render_err_t panel2_lock_fb(esp_video_render_backend_handle_t backend, esp_video_render_fb_t *fb, bool lock)
{
    (void)fb;
    panel2_t *bk = (panel2_t *)backend;
    if (lock) {
        pthread_mutex_lock(&bk->lock);
    } else {
        pthread_mutex_unlock(&bk->lock);
    }
    return ESP_VIDEO_RENDER_ERR_OK;
}

static esp_video_render_err_t panel2_write_fb(esp_video_render_backend_handle_t backend, esp_video_render_fb_t *fb,
                                              const esp_video_render_rect_t *dirty_rect, const esp_video_render_pos_t *pos)
{
    (void)fb;
    (void)dirty_rect;
    (void)pos;
    panel2_t *bk = (panel2_t *)backend;
    bk->shown_idx = bk->draw_idx;
    bk->draw_idx ^= 1;
    return ESP_VIDEO_RENDER_ERR_OK;
}

static esp_video_render_err_t panel2_deinit(esp_video_render_backend_handle_t backend)
{
    panel2_t *bk = (panel2_t *)backend;
    for (int i = 0; i < 2; i++) {
        free(bk->fb[i].data);
    }
    pthread_mutex_destroy(&bk->lock);
    if (s_panel == bk) {
        s_panel = NULL;
    }
    free(bk);
    return ESP_VIDEO_RENDER_ERR_OK;
}

static const esp_video_render_backend_ops_t s_panel2_ops = {
    .init             = panel2_init,
    .with_gram        = panel2_with_gram,
    .get_display_info = panel2_get_display_info,
    .get_fb           = panel2_get_fb,
    .lock_fb          = panel2_lock_fb,
    .write_fb         = panel2_write_fb,
    .deinit           = panel2_deinit,
};

static int copy_sdl_fb(uint8_t *dst, size_t dst_size)
{
    uint16_t w = 0;
    uint16_t h = 0;
    if (sdl_backend_copy_fb(dst, dst_size, &w, &h) != 0 || w != DISP_W || h != DISP_H) {
        return -1;
    }
    return 0;
}

static int copy_panel2_fb(uint8_t *dst, size_t dst_size)
{
    if (s_panel == NULL || s_panel->shown_idx < 0 || dst_size < (size_t)DISP_W * DISP_H * 2) {
        return -1;
    }
    pthread_mutex_lock(&s_panel->lock);
    memcpy(dst, s_panel->fb[s_panel->shown_idx].data, (size_t)DISP_W * DISP_H * 2);
    pthread_mutex_unlock(&s_panel->lock);
    return 0;
}

static int on_render_event(esp_video_render_event_type_t event, void *ctx)
{
    (void)ctx;
    if (event != ESP_VIDEO_RENDER_EVENT_TYPE_VSYNC) {
        return 0;
    }
    static uint8_t frame[DISP_W * DISP_H * 2];
    if (s_copy_fb == NULL || s_copy_fb(frame, sizeof(frame)) != 0) {
        fprintf(stderr, "[dual-cache] vsync fb copy failed\n");
        s_failed = 1;
        return 0;
    }
    pthread_mutex_lock(&s_mu);
    memcpy(s_snap, frame, sizeof(s_snap));
    s_vsync_count++;
    pthread_cond_broadcast(&s_cv);
    pthread_mutex_unlock(&s_mu);
    return 0;
}

static int wait_vsyncs(int n, uint8_t *out)
{
    pthread_mutex_lock(&s_mu);
    int target = s_vsync_count + n;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 3;
    while (s_vsync_count < target && !s_failed) {
        if (pthread_cond_timedwait(&s_cv, &s_mu, &ts) == ETIMEDOUT) {
            pthread_mutex_unlock(&s_mu);
            fprintf(stderr, "[dual-cache] timeout waiting for %d vsync (count=%d)\n", n, s_vsync_count);
            return -1;
        }
    }
    if (out) {
        memcpy(out, s_snap, sizeof(s_snap));
    }
    int count = s_vsync_count;
    pthread_mutex_unlock(&s_mu);
    return s_failed ? -1 : count;
}

static int write_ppm(const char *path, const uint8_t *fb)
{
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return -1;
    }
    fprintf(fp, "P6\n%d %d\n255\n", DISP_W, DISP_H);
    for (int i = 0; i < DISP_W * DISP_H; i++) {
        uint16_t p = ((const uint16_t *)fb)[i];
        uint8_t r5 = (p >> 11) & 0x1F;
        uint8_t g6 = (p >> 5) & 0x3F;
        uint8_t b5 = p & 0x1F;
        uint8_t rgb[3] = {
            (uint8_t)((r5 << 3) | (r5 >> 2)),
            (uint8_t)((g6 << 2) | (g6 >> 4)),
            (uint8_t)((b5 << 3) | (b5 >> 2)),
        };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    printf("[dual-cache] dumped %s\n", path);
    return 0;
}

static int expect_px(const uint8_t *fb, int x, int y, uint16_t want, const char *tag)
{
    uint16_t got = px_at(fb, x, y);
    if (got == want) {
        return 0;
    }
    fprintf(stderr, "[dual-cache] %s pixel (%d,%d) got 0x%04x want 0x%04x\n", tag, x, y, got, want);
    return -1;
}

static int check_scene(const uint8_t *fb, int widgets_visible, const char *tag)
{
    int bad = 0;
    /* Outside both containers. */
    bad |= expect_px(fb, 10, 10, COLOR_BG, tag);
    bad |= expect_px(fb, 470, 10, COLOR_BG, tag);
    /* Gap inside container 0, never covered by a widget. */
    bad |= expect_px(fb, 100 + WIDGET_SIZE + 1, 100 + 8, COLOR_CLEAR, tag);
    /* Gap inside container 1. */
    bad |= expect_px(fb, 200 + WIDGET_SIZE + 1, 10 + 8, COLOR_CLEAR, tag);

    const int origin[2][2] = {{100, 100}, {200, 10}};
    const uint16_t color[2] = {COLOR_C0, COLOR_C1};
    for (int c = 0; c < 2; c++) {
        for (int row = 0; row < 2; row++) {
            for (int col = 0; col < 2; col++) {
                int x = origin[c][0] + col * (WIDGET_SIZE + WIDGET_GAP) + 8;
                int y = origin[c][1] + row * (WIDGET_SIZE + WIDGET_GAP) + 8;
                uint16_t want = widgets_visible ? color[c] : COLOR_CLEAR;
                bad |= expect_px(fb, x, y, want, tag);
            }
        }
    }
    return bad;
}

static uint8_t *solid_image(uint16_t color, size_t *size)
{
    *size = (size_t)WIDGET_SIZE * WIDGET_SIZE * 2;
    uint8_t *data = (uint8_t *)malloc(*size);
    if (data == NULL) {
        return NULL;
    }
    uint16_t *px = (uint16_t *)data;
    for (int i = 0; i < WIDGET_SIZE * WIDGET_SIZE; i++) {
        px[i] = color;
    }
    return data;
}

static int build_widgets(esp_vui_container_handle_t container, uint8_t *img, esp_vui_widget_t *out[4])
{
    esp_video_render_img_t image = {
        .info = {
            .format = ESP_VIDEO_RENDER_FORMAT_RGB565,
            .width = WIDGET_SIZE,
            .height = WIDGET_SIZE,
        },
        .data = img,
        .size = (uint32_t)(WIDGET_SIZE * WIDGET_SIZE * 2),
    };
    int n = 0;
    for (int row = 0; row < 2; row++) {
        for (int col = 0; col < 2; col++) {
            esp_video_render_pos_t pos = {
                .x = (uint16_t)(col * (WIDGET_SIZE + WIDGET_GAP)),
                .y = (uint16_t)(row * (WIDGET_SIZE + WIDGET_GAP)),
            };
            out[n] = esp_vui_image_widget_init(container, &image, &pos);
            if (out[n] == NULL) {
                fprintf(stderr, "[dual-cache] widget %d create failed\n", n);
                return -1;
            }
            n++;
        }
    }
    return 0;
}

static void set_all_visible(esp_vui_widget_t *widgets[2][4], bool visible)
{
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < 4; i++) {
            esp_vui_widget_set_visible(widgets[c][i], visible);
        }
    }
}

static int run_scene(const char *mode, const esp_video_render_backend_ops_t *ops, void *bk_cfg, int cfg_size, copy_fb_fn copy_fb)
{
    s_mode = mode;
    s_copy_fb = copy_fb;
    s_failed = 0;
    s_vsync_count = 0;
    printf("[dual-cache] ---- %s ----\n", mode);

    esp_video_render_cfg_t cfg = {.pool = NULL, .fps = 20};
    esp_video_render_handle_t render = NULL;
    if (esp_video_render_create(&cfg, &render) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] create failed\n");
        return 1;
    }
    if (esp_video_render_set_event_cb(render, on_render_event, NULL) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] set event cb failed\n");
        return 1;
    }

    esp_video_render_backend_cfg_t disp = {
        .ops = ops,
        .cfg = bk_cfg,
        .cfg_size = cfg_size,
    };
    if (esp_video_render_set_display(render, &disp) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] set display failed\n");
        return 1;
    }
    esp_video_render_clr_t bg = {.r = 0x55, .g = 0x55, .b = 0x55};
    if (esp_video_render_set_bg_color(render, &bg) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] set bg failed\n");
        return 1;
    }

    esp_video_render_stream_info_t stream_info = {
        .info = {
            .format = ESP_VIDEO_RENDER_FORMAT_RGB565,
            .width = STREAM_W,
            .height = STREAM_H,
        },
        .cached = false,
    };
    esp_video_render_stream_handle_t stream = NULL;
    if (esp_video_render_stream_open(render, &stream_info, &stream) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] stream open failed\n");
        return 1;
    }
    esp_vui_overlay_handle_t overlay = NULL;
    if (esp_video_render_stream_get_overlay(stream, &overlay) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] overlay failed\n");
        return 1;
    }
    if (esp_video_render_stream_render_async(stream) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] render_async failed\n");
        return 1;
    }
    esp_video_render_rect_t stream_rect = {.x = 0, .y = 0, .width = STREAM_W, .height = STREAM_H};
    esp_video_render_stream_set_disp_rect(stream, &stream_rect);

    esp_video_render_frame_info_t container_info = {
        .format = ESP_VIDEO_RENDER_FORMAT_RGB565,
        .width = CONTAINER_SIZE,
        .height = CONTAINER_SIZE,
    };
    esp_vui_container_handle_t container[2] = {NULL, NULL};
    esp_video_render_pos_t pos = {.x = 100, .y = 100};
    if (esp_vui_container_create(overlay, &container_info, &pos, true, &container[0]) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] container 0 failed\n");
        return 1;
    }
    pos.x = 200;
    pos.y = 200;
    if (esp_vui_container_create(overlay, &container_info, &pos, true, &container[1]) != ESP_VIDEO_RENDER_ERR_INVALID_ARG) {
        fprintf(stderr, "[dual-cache] container past stream height was accepted\n");
        return 1;
    }
    pos.y = 10;
    if (esp_vui_container_create(overlay, &container_info, &pos, true, &container[1]) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[dual-cache] container 1 failed\n");
        return 1;
    }

    size_t img_size = 0;
    uint8_t *img0 = solid_image(COLOR_C0, &img_size);
    uint8_t *img1 = solid_image(COLOR_C1, &img_size);
    esp_vui_widget_t *widgets[2][4] = {{0}};
    if (img0 == NULL || img1 == NULL ||
        build_widgets(container[0], img0, widgets[0]) != 0 ||
        build_widgets(container[1], img1, widgets[1]) != 0) {
        fprintf(stderr, "[dual-cache] widgets failed\n");
        return 1;
    }

    static uint8_t frame[sizeof(s_snap)];
    const char *steps[] = {"shown", "hidden", "shown_again"};
    const int visible[] = {1, 0, 1};
    int rc = 0;
    for (int step = 0; step < 3; step++) {
        if (step > 0) {
            set_all_visible(widgets, visible[step]);
        }
        if (wait_vsyncs(2, frame) < 0) {
            rc = 1;
            break;
        }
        char path[256];
        snprintf(path, sizeof(path), "%s/%s_%02d_%s.ppm", DUMP_DIR, s_mode, step + 1, steps[step]);
        write_ppm(path, frame);
        if (check_scene(frame, visible[step], steps[step]) != 0) {
            fprintf(stderr, "[dual-cache] %s mismatch, enabling debug and capturing one more frame\n", steps[step]);
            esp_video_render_set_log_level(ESP_VIDEO_RENDER_LOG_LEVEL_DEBUG);
            if (wait_vsyncs(1, frame) >= 0) {
                snprintf(path, sizeof(path), "%s/%s_%02d_%s_debug.ppm", DUMP_DIR, s_mode, step + 1, steps[step]);
                write_ppm(path, frame);
                check_scene(frame, visible[step], "debug");
            }
            rc = 1;
            break;
        }
        printf("[dual-cache] %s matched\n", steps[step]);
    }

    /* Second container is at (200, 10). After close those pixels must be background. */
    if (rc == 0) {
        esp_video_render_stream_close(stream);
        stream = NULL;
        pthread_mutex_lock(&s_mu);
        memcpy(frame, s_snap, sizeof(s_snap));
        pthread_mutex_unlock(&s_mu);
        char path[256];
        snprintf(path, sizeof(path), "%s/%s_04_closed.ppm", DUMP_DIR, s_mode);
        write_ppm(path, frame);
        int bad = 0;
        bad |= expect_px(frame, 208, 18, COLOR_BG, "closed");
        bad |= expect_px(frame, 250, 50, COLOR_BG, "closed");
        bad |= expect_px(frame, 108, 108, COLOR_BG, "closed");
        if (bad != 0) {
            fprintf(stderr, "[dual-cache] stream close left the second container bottom unfilled\n");
            rc = 1;
        } else {
            printf("[dual-cache] closed matched\n");
        }
    }

    free(img0);
    free(img1);
    if (stream) {
        esp_video_render_stream_close(stream);
    }
    esp_video_render_destroy(render);
    return rc;
}

int main(void)
{
    const char *env_driver = getenv("SDL_VIDEODRIVER");
    if (env_driver == NULL) {
        setenv("SDL_VIDEODRIVER", "dummy", 1);
        printf("[dual-cache] SDL_VIDEODRIVER=dummy (set it to see a window)\n");
    }
    mkdir(DUMP_DIR, 0755);

    sdl_backend_cfg_t sdl_cfg = {
        .format = ESP_VIDEO_RENDER_FORMAT_RGB565,
        .width = DISP_W,
        .height = DISP_H,
    };
    int rc = run_scene("sdl", esp_video_render_get_sdl_backend(), &sdl_cfg, sizeof(sdl_cfg), copy_sdl_fb);
    int rc2 = run_scene("panel2", &s_panel2_ops, &sdl_cfg, sizeof(sdl_cfg), copy_panel2_fb);
    return rc || rc2;
}
