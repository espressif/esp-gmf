/**
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 *
 * Cached container must repaint pixels vacated by a moved or removed widget.
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "esp_video_render.h"
#include "esp_vui_container.h"
#include "esp_vui_overlay.h"
#include "esp_vui_widget.h"
#include "esp_vui_widget_default.h"
#include "sdl_backend.h"

#define DISP_W  320
#define DISP_H  240
#define CTR_X   8
#define CTR_Y   8
#define CTR_W   160
#define CTR_H   80
#define WIDGET  32

#define RGB565_PACK(r5, g6, b5)  ((uint16_t)(((r5) << 11) | ((g6) << 5) | (b5)))

static const uint16_t COLOR_BG = RGB565_PACK(0, 0xFF >> 2, 0);
static const uint16_t COLOR_RED = 0xF800;
static const uint16_t COLOR_BLUE = 0x001F;

static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cv = PTHREAD_COND_INITIALIZER;
static int s_vsync_count;
static uint8_t s_snap[DISP_W * DISP_H * 2];

static int on_vsync(esp_video_render_event_type_t event, void *ctx)
{
    (void)ctx;
    if (event != ESP_VIDEO_RENDER_EVENT_TYPE_VSYNC) {
        return 0;
    }
    static uint8_t frame[sizeof(s_snap)];
    uint16_t w = 0;
    uint16_t h = 0;
    if (sdl_backend_copy_fb(frame, sizeof(frame), &w, &h) != 0) {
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
    while (s_vsync_count < target) {
        if (pthread_cond_timedwait(&s_cv, &s_mu, &ts) == ETIMEDOUT) {
            pthread_mutex_unlock(&s_mu);
            fprintf(stderr, "[vacate] timeout waiting for vsync\n");
            return -1;
        }
    }
    if (out) {
        memcpy(out, s_snap, sizeof(s_snap));
    }
    pthread_mutex_unlock(&s_mu);
    return 0;
}

static uint16_t px_at(const uint8_t *fb, int x, int y)
{
    return ((const uint16_t *)fb)[y * DISP_W + x];
}

static int expect_px(const uint8_t *fb, int x, int y, uint16_t want, const char *tag)
{
    uint16_t got = px_at(fb, x, y);
    if (got == want) {
        return 0;
    }
    fprintf(stderr, "[vacate] %s (%d,%d) got 0x%04x want 0x%04x\n", tag, x, y, got, want);
    return -1;
}

static uint8_t *solid(uint16_t color)
{
    uint8_t *data = (uint8_t *)malloc((size_t)WIDGET * WIDGET * 2);
    uint16_t *px = (uint16_t *)data;
    for (int i = 0; i < WIDGET * WIDGET; i++) {
        px[i] = color;
    }
    return data;
}

static void parse_args(int argc, char **argv, esp_video_render_cfg_t *cfg)
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--fps") == 0) {
            cfg->fps = atoi(argv[i + 1]);
        }
    }
}

int main(int argc, char **argv)
{
    esp_video_render_cfg_t cfg = {.pool = NULL, .fps = 20};
    parse_args(argc, argv, &cfg);

    if (getenv("SDL_VIDEODRIVER") == NULL) {
        setenv("SDL_VIDEODRIVER", "dummy", 1);
    }

    esp_video_render_handle_t render = NULL;
    if (esp_video_render_create(&cfg, &render) != ESP_VIDEO_RENDER_ERR_OK) {
        return 1;
    }
    esp_video_render_set_event_cb(render, on_vsync, NULL);

    sdl_backend_cfg_t bk = {.format = ESP_VIDEO_RENDER_FORMAT_RGB565, .width = DISP_W, .height = DISP_H};
    esp_video_render_backend_cfg_t disp = {
        .ops = esp_video_render_get_sdl_backend(),
        .cfg = &bk,
        .cfg_size = sizeof(bk),
    };
    if (esp_video_render_set_display(render, &disp) != ESP_VIDEO_RENDER_ERR_OK) {
        return 1;
    }

    esp_video_render_stream_info_t info = {
        .info = {.format = ESP_VIDEO_RENDER_FORMAT_RGB565, .width = DISP_W, .height = DISP_H},
    };
    esp_video_render_stream_handle_t stream = NULL;
    if (esp_video_render_stream_open(render, &info, &stream) != ESP_VIDEO_RENDER_ERR_OK) {
        return 1;
    }
    esp_vui_overlay_handle_t overlay = NULL;
    if (esp_video_render_stream_get_overlay(stream, &overlay) != ESP_VIDEO_RENDER_ERR_OK ||
        esp_video_render_stream_render_async(stream) != ESP_VIDEO_RENDER_ERR_OK) {
        return 1;
    }

    esp_video_render_frame_info_t ctr_info = {
        .format = ESP_VIDEO_RENDER_FORMAT_RGB565,
        .width = CTR_W,
        .height = CTR_H,
    };
    esp_video_render_pos_t ctr_pos = {.x = CTR_X, .y = CTR_Y};
    esp_vui_container_handle_t container = NULL;
    if (esp_vui_container_create(overlay, &ctr_info, &ctr_pos, true, &container) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[vacate] container create failed\n");
        return 1;
    }
    esp_video_render_clr_t bg = {.r = 0, .g = 255, .b = 0};
    esp_vui_container_set_bg_color(container, &bg);

    uint8_t *red = solid(COLOR_RED);
    uint8_t *blue = solid(COLOR_BLUE);
    esp_video_render_img_t img_red = {
        .info = {.format = ESP_VIDEO_RENDER_FORMAT_RGB565, .width = WIDGET, .height = WIDGET},
        .data = red,
        .size = WIDGET * WIDGET * 2,
    };
    esp_video_render_img_t img_blue = img_red;
    img_blue.data = blue;

    /* A at (0,0), B overlaps it at (16,0). */
    esp_video_render_pos_t pos_a = {.x = 0, .y = 0};
    esp_video_render_pos_t pos_b = {.x = 16, .y = 0};
    esp_vui_widget_t *widget_a = esp_vui_image_widget_init(container, &img_red, &pos_a);
    esp_vui_widget_t *widget_b = esp_vui_image_widget_init(container, &img_blue, &pos_b);
    if (widget_a == NULL || widget_b == NULL) {
        fprintf(stderr, "[vacate] widget create failed\n");
        return 1;
    }

    uint8_t frame[sizeof(s_snap)];
    if (wait_vsyncs(2, frame) != 0) {
        return 1;
    }
    int bad = 0;
    bad |= expect_px(frame, CTR_X + 4, CTR_Y + 4, COLOR_RED, "initial only-A");
    bad |= expect_px(frame, CTR_X + 20, CTR_Y + 4, COLOR_BLUE, "initial overlap");
    bad |= expect_px(frame, CTR_X + 40, CTR_Y + 4, COLOR_BLUE, "initial only-B");
    if (bad != 0) {
        fprintf(stderr, "[vacate] initial frame mismatch\n");
        return 1;
    }
    printf("[vacate] initial matched\n");

    esp_video_render_pos_t moved = {.x = 0, .y = 40};
    if (esp_vui_widget_set_pos(widget_a, &moved) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[vacate] move failed\n");
        return 1;
    }
    if (wait_vsyncs(2, frame) != 0) {
        return 1;
    }
    bad = 0;
    bad |= expect_px(frame, CTR_X + 4, CTR_Y + 4, COLOR_BG, "moved vacated");
    bad |= expect_px(frame, CTR_X + 20, CTR_Y + 4, COLOR_BLUE, "moved overlap stays B");
    bad |= expect_px(frame, CTR_X + 40, CTR_Y + 4, COLOR_BLUE, "moved only-B");
    bad |= expect_px(frame, CTR_X + 4, CTR_Y + 44, COLOR_RED, "moved new A");
    if (bad != 0) {
        fprintf(stderr, "[vacate] move left stale pixels\n");
        return 1;
    }
    printf("[vacate] move matched\n");

    if (esp_vui_widget_destroy(widget_b) != ESP_VIDEO_RENDER_ERR_OK) {
        fprintf(stderr, "[vacate] remove failed\n");
        return 1;
    }
    widget_b = NULL;
    if (wait_vsyncs(2, frame) != 0) {
        return 1;
    }
    bad = 0;
    bad |= expect_px(frame, CTR_X + 20, CTR_Y + 4, COLOR_BG, "removed overlap");
    bad |= expect_px(frame, CTR_X + 40, CTR_Y + 4, COLOR_BG, "removed only-B");
    bad |= expect_px(frame, CTR_X + 4, CTR_Y + 44, COLOR_RED, "removed A stays");
    if (bad != 0) {
        fprintf(stderr, "[vacate] remove left stale pixels\n");
        return 1;
    }
    printf("[vacate] remove matched\n");

    free(red);
    free(blue);
    esp_video_render_stream_close(stream);
    esp_video_render_destroy(render);
    return 0;
}
