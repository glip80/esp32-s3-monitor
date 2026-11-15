/*
 * Card glyphs drawn from LVGL primitives.
 *
 * The panel has no icon font: the built-in Montserrat set carries the LVGL
 * symbols (Wi-Fi, warning) but no thermometer, chip or cloud. Each icon here
 * is two to eight small rectangles inside a transparent box of the requested
 * size, which costs a few hundred bytes of RAM and scales to the 14-16 px the
 * header and card labels use.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_ICON_CHIP = 0, /*!< SoC / product mark            */
    UI_ICON_THERMO,   /*!< temperature                   */
    UI_ICON_MEMORY,   /*!< internal RAM                  */
    UI_ICON_SERVER,   /*!< PSRAM / stacked store         */
    UI_ICON_SIGNAL,   /*!< Wi-Fi strength bars           */
    UI_ICON_CLOCK,    /*!< uptime                        */
    UI_ICON_SUN,      /*!< weather, clear sky            */
    UI_ICON_WIFI,     /*!< LVGL symbol, for the link pill */
    UI_ICON_DROPLET,  /*!< humidity, weather sub-row      */
    UI_ICON_WIND,     /*!< wind, weather sub-row          */
} ui_icon_t;

/**
 * @brief Draw @p kind into a transparent @p size square and return it.
 *
 * The caller positions the returned object; it has no padding and does not
 * scroll, so it can sit on a card without affecting layout.
 */
lv_obj_t *ui_icon_create(lv_obj_t *parent, ui_icon_t kind, int size, lv_color_t color);

#ifdef __cplusplus
}
#endif
