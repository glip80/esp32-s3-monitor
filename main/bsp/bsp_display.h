/*
 * Display bring-up: RGB panel, GT911 touch, LVGL adapter and backlight.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    esp_lcd_panel_handle_t panel;
    bool touch_ok;
    lv_display_t *display;
    lv_indev_t *indev;
} bsp_display_t;

/**
 * @brief Power up the expander, panel, touch and the LVGL adapter.
 *
 * Leaves the backlight off; call bsp_display_backlight(true) once the first
 * frame has been rendered to avoid showing uninitialised PSRAM as noise.
 */
esp_err_t bsp_display_init(bsp_display_t *out);

/** @brief Switch the LCD backlight through CH422G EXIO2. */
esp_err_t bsp_display_backlight(bool on);

/** @brief Current backlight state. */
bool bsp_display_backlight_state(void);

/**
 * @brief FNV hash of a sample of the first framebuffer.
 *
 * Zero means no framebuffer; a stable value means LVGL is not drawing; a
 * value that changes between calls means frames are being rendered.
 */
uint32_t bsp_display_fb_checksum(void);

/** @brief First framebuffer pointer (RGB565), or NULL. */
const void *bsp_display_fb(void);

/** @brief Fill every panel framebuffer with one RGB565 colour. */
void bsp_display_clear(uint16_t rgb565);

#ifdef __cplusplus
}
#endif
