/*
 * Weather card and its detail view.
 *
 * Kept separate from ui_dashboard.c so the card can be laid out, restyled or
 * swapped without touching the metric grid.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Build the weather card at an explicit rectangle. */
lv_obj_t *ui_weather_create(lv_obj_t *parent, int x, int y, int w, int h);

/** @brief Refresh values and the condition icon from the latest poll. */
void ui_weather_refresh(void);

#ifdef __cplusplus
}
#endif
