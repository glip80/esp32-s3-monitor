/*
 * Screenshot backend: no window, no SDL, a virtual clock.
 *
 * It creates a plain LVGL display over a heap frame buffer, runs the dashboard's
 * own refresh timer over N steps of 100 ms of virtual time so the charts fill,
 * then writes the buffer as a PPM (P6). With the clock frozen (platform.c) and
 * the zone pinned to UTC (main.c), the same command produces the same bytes on
 * any machine, so the frame can be a regression baseline.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board_config.h"
#include "esp_err.h"
#include "esp_log.h"
#include "fake_data.h"
#include "lvgl.h"
#include "sim.h"
#include "ui_dashboard.h"
#include "ui_visual.h"
#include "ai_chat.h"

#define STEP_MS 100
#define MIN_DISTINCT_COLORS 16

static const char *TAG = "sim";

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

/*
 * A frame that failed to paint (display never attached, timer never ran, buffers
 * mis-sized) is one flat colour. Count distinct RGB565 values so a broken run
 * fails instead of writing a valid-looking file.
 */
static int frame_looks_drawn(void)
{
    const uint16_t *px = (const uint16_t *)s_fb;
    bool seen[MIN_DISTINCT_COLORS * 64] = {false}; /* 1024 slots, cheap hash */
    int distinct = 0;

    for (uint32_t i = 0; i < s_w * s_h; i++) {
        const uint32_t slot = (px[i] * 2654435761u) % (sizeof(seen) / sizeof(seen[0]));
        if (!seen[slot]) {
            seen[slot] = true;
            if (++distinct >= MIN_DISTINCT_COLORS) {
                return 0;
            }
        }
    }

    return -1;
}

static int write_ppm(const char *path, const sim_opts_t *opts)
{
    /* A crop lets check.sh assert on one region: comparing whole frames means
       an animated ring makes every frame differ for reasons unrelated to what
       the assertion is about. */
    const uint32_t x0 = (opts->crop_w > 0) ? (uint32_t)opts->crop_x : 0;
    const uint32_t y0 = (opts->crop_w > 0) ? (uint32_t)opts->crop_y : 0;
    const uint32_t w = (opts->crop_w > 0) ? (uint32_t)opts->crop_w : s_w;
    const uint32_t h = (opts->crop_w > 0) ? (uint32_t)opts->crop_h : s_h;

    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        ESP_LOGE(TAG, "%s: %s", path, strerror(errno));
        return -1;
    }

    bool ok = fprintf(f, "P6\n%u %u\n255\n", w, h) > 0;
    const uint16_t *px = (const uint16_t *)s_fb;
    for (uint32_t y = 0; ok && y < h; y++) {
        for (uint32_t x = 0; ok && x < w; x++) {
            const uint16_t p = px[(y0 + y) * s_w + (x0 + x)];
            const uint8_t rgb[3] = {
                (uint8_t)(((p >> 11) & 0x1Fu) * 255u / 31u),
                (uint8_t)(((p >> 5) & 0x3Fu) * 255u / 63u),
                (uint8_t)((p & 0x1Fu) * 255u / 31u),
            };
            ok = fwrite(rgb, 1, sizeof(rgb), f) == sizeof(rgb);
        }
    }

    /* fclose flushes: a full disk fails here and nowhere else. */
    if (fclose(f) != 0) {
        ok = false;
    }

    if (!ok) {
        ESP_LOGE(TAG, "%s: short write, file is incomplete", path);
        remove(path);
        return -1;
    }

    return 0;
}

int sim_run_headless(const sim_opts_t *opts)
{
    s_w = BSP_LCD_H_RES;
    s_h = BSP_LCD_V_RES;
    s_fb = malloc((size_t)s_w * s_h * 2u);
    if (s_fb == NULL) {
        ESP_LOGE(TAG, "out of memory for a %ux%u frame buffer", s_w, s_h);
        return 1;
    }

    lv_display_t *disp = lv_display_create((int32_t)s_w, (int32_t)s_h);
    if (disp == NULL) {
        ESP_LOGE(TAG, "no display");
        free(s_fb);
        return 1;
    }
    lv_display_set_buffers(disp, s_fb, NULL, s_w * s_h * 2u, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush_cb);

    const bool tap = opts->taps > 0;
    if (tap) {
        s_touch.x = opts->tap_x[0];
        s_touch.y = opts->tap_y[0];
        lv_indev_t *indev = lv_indev_create();
        if (indev == NULL) {
            ESP_LOGE(TAG, "no indev for the synthetic tap");
            return 1;
        }
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(indev, touch_read_cb);
    }


    if (ui_dashboard_create() != ESP_OK) {
        ESP_LOGE(TAG, "ui_dashboard_create failed");
        return 1;
    }

    if (opts->tab >= 0) {
        ui_dashboard_set_tab(opts->tab);
    }
    if (opts->face >= 0) {
        ui_visual_set_emotion((ai_emotion_t)opts->face);
    }

    for (int i = 0; i < opts->frames; i++) {
        /* One 100 ms step with the finger down, released on the next: enough for
           LVGL to deliver a click, short enough not to look like a long press. */
        /* N prompts 3.5 s apart: the fake answers in 2.2 s, so each turn ends
           before the next one starts. Used to prove the transcript keeps
           updating after the 8-message ring saturates. */
        if (opts->chats > 0 && i >= 10 && (i - 10) % 35 == 0) {
            const int turn = (i - 10) / 35;
            if (turn < opts->chats) {
                char prompt[32];
                snprintf(prompt, sizeof(prompt), "prompt %d", turn + 1);
                ai_chat_send(prompt);
            }
        }
        if (tap) {
            /* Up to four taps, spread over the last two thirds of the run so
               each one lands after the previous screen has settled. */
            s_touch.pressed = false;
            for (int t = 0; t < opts->taps; t++) {
                const int at = opts->frames * (35 + 15 * t) / 100;
                if (i == at) {
                    s_touch.x = opts->tap_x[t];
                    s_touch.y = opts->tap_y[t];
                    s_touch.pressed = true;
                }
            }
        }
        sim_tick_advance(STEP_MS);
        fake_data_tick(sim_now_ms());
        lv_timer_handler();
    }

    /* One synchronous full redraw, so the last frame is complete, not partial. */
    lv_refr_now(disp);

    if (frame_looks_drawn() != 0) {
        ESP_LOGE(TAG, "frame is a flat colour: the display never painted");
        free(s_fb);
        return 3;
    }

    const int rc = write_ppm(opts->shot_path, opts);
    if (rc == 0) {
        printf("sim: wrote %s (%ux%u, %d steps)\n", opts->shot_path, s_w, s_h, opts->frames);
    }

    free(s_fb);
    s_fb = NULL;
    return rc == 0 ? 0 : 1;
}
