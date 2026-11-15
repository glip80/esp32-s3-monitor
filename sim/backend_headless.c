/*
 * Screenshot backend: no window, no SDL, a virtual clock.
 *
 * It creates a plain LVGL display over a heap frame buffer, runs the dashboard's
 * own refresh timer over N steps of 100 ms of virtual time so the charts fill,
 * then writes the buffer as a PPM (P6). `sips -s format png` or ImageMagick
 * converts it; the point is a deterministic frame for a diff or a review.
 */
#include <stdio.h>
#include <stdlib.h>

#include "board_config.h"
#include "esp_err.h"
#include "fake_data.h"
#include "lvgl.h"
#include "sim.h"
#include "ui_dashboard.h"

#define STEP_MS 100

static uint8_t *s_fb;
static uint32_t s_w;
static uint32_t s_h;

/* Synthetic finger for --tap: LVGL reads this like a GT911 report. */
static struct {
    int x;
    int y;
    bool pressed;
} s_touch;

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)area;
    (void)px_map; /* direct mode: LVGL already drew into s_fb */
    lv_display_flush_ready(disp);
}

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point.x = s_touch.x;
    data->point.y = s_touch.y;
    data->state = s_touch.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static int write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        perror(path);
        return -1;
    }

    fprintf(f, "P6\n%u %u\n255\n", s_w, s_h);
    const uint16_t *px = (const uint16_t *)s_fb;
    for (uint32_t i = 0; i < s_w * s_h; i++) {
        const uint8_t rgb[3] = {
            (uint8_t)(((px[i] >> 11) & 0x1Fu) * 255u / 31u),
            (uint8_t)(((px[i] >> 5) & 0x3Fu) * 255u / 63u),
            (uint8_t)((px[i] & 0x1Fu) * 255u / 31u),
        };
        fwrite(rgb, 1, sizeof(rgb), f);
    }

    fclose(f);
    return 0;
}

int sim_run_headless(const sim_opts_t *opts)
{
    s_w = BSP_LCD_H_RES;
    s_h = BSP_LCD_V_RES;
    s_fb = malloc((size_t)s_w * s_h * 2u);
    if (s_fb == NULL) {
        fprintf(stderr, "sim: out of memory for a %ux%u frame buffer\n", s_w, s_h);
        return 1;
    }

    lv_display_t *disp = lv_display_create((int32_t)s_w, (int32_t)s_h);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_fb, NULL, s_w * s_h * 2u, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush_cb);

    const bool tap = opts->tap_x >= 0 && opts->tap_y >= 0;
    if (tap) {
        s_touch.x = opts->tap_x;
        s_touch.y = opts->tap_y;
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, touch_read_cb);
    }

    if (ui_dashboard_create() != ESP_OK) {
        fprintf(stderr, "sim: ui_dashboard_create failed\n");
        return 1;
    }

    for (int i = 0; i < opts->frames; i++) {
        /* Press at half time, release two steps later: a tap LVGL can see. */
        if (tap) {
            s_touch.pressed = (i == opts->frames / 2);
        }
        sim_tick_advance(STEP_MS);
        fake_data_tick(sim_now_ms());
        lv_timer_handler();
    }

    /* One synchronous full redraw, so the last frame is complete, not partial. */
    lv_refr_now(disp);

    const int rc = write_ppm(opts->shot_path);
    if (rc == 0) {
        printf("sim: wrote %s (%ux%u, %d steps)\n", opts->shot_path, s_w, s_h, opts->frames);
    }

    free(s_fb);
    s_fb = NULL;
    return rc == 0 ? 0 : 1;
}
