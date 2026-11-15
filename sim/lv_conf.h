/*
 * LVGL configuration for the host simulator.
 *
 * Only the axes that decide how the dashboard looks are set here; everything
 * else keeps LVGL 9.6's defaults, which enable every widget. The values mirror
 * the device build (sdkconfig: 16-bit color, montserrat 12..40, flex + grid,
 * 15 ms refresh period) so a frame in the window is a frame on the panel.
 *
 * Deliberate differences: SDL instead of the RGB panel, the C library allocator
 * instead of lv_mem_psram.c's PSRAM pool, and a larger heap because a Mac has
 * one.
 *
 * LV_CONF_H is required: lv_conf_internal.h checks for it to prove the file was
 * found, and warns loudly when it is missing.
 */
#ifndef LV_CONF_H
#define LV_CONF_H

/* --- same as the panel ---------------------------------------------------- */
#define LV_COLOR_FORMAT_DEFAULT     LV_COLOR_FORMAT_RGB565
#define LV_DEF_REFR_PERIOD          15

#define LV_FONT_MONTSERRAT_10       1
#define LV_FONT_MONTSERRAT_12       1
#define LV_FONT_MONTSERRAT_14       1
#define LV_FONT_MONTSERRAT_16       1
#define LV_FONT_MONTSERRAT_18       1
#define LV_FONT_MONTSERRAT_20       1
#define LV_FONT_MONTSERRAT_24       1
#define LV_FONT_MONTSERRAT_28       1
#define LV_FONT_MONTSERRAT_36       1
#define LV_FONT_MONTSERRAT_40       1
#define LV_FONT_DEFAULT             &lv_font_montserrat_14

#define LV_USE_FLEX                 1
#define LV_USE_GRID                 1
#define LV_USE_SNAPSHOT             1

/* --- host only ------------------------------------------------------------ */
#define LV_USE_STDLIB_MALLOC        LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING        LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF       LV_STDLIB_CLIB

#define LV_USE_SDL                  1
#define LV_SDL_INCLUDE_PATH         "SDL.h"
#define LV_SDL_RENDER_MODE          LV_DISPLAY_RENDER_MODE_DIRECT
#define LV_SDL_BUF_COUNT            1
#define LV_SDL_ACCELERATED          1

/* Warnings from the UI go to the terminal, like the panel's serial log. */
#define LV_USE_LOG                  1
#define LV_LOG_LEVEL                LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF               1

#endif /* LV_CONF_H */
