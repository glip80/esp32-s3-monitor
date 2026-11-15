/*
 * Cameras tab: a 2x2 wall of stills from the cam-dashboard service.
 *
 * Each tile is one 368x154 camera frame with its name and state over a dark
 * strip: LIVE, REC (while the dashboard is recording), WAIT (online but no
 * frame yet) or OFFLINE. A camera that has never produced a frame shows the
 * camera glyph instead of black pixels.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Build the camera wall at an explicit rectangle. */
lv_obj_t *ui_cameras_create(lv_obj_t *parent, int x, int y, int w, int h);

/** @brief Copy new frames in and update the badges. */
void ui_cameras_refresh(void);

/** @brief Right-hand tab hint ("3 OF 4 ONLINE / 6S AGO"). */
void ui_cameras_status(char *out, size_t len);

#ifdef __cplusplus
}
#endif
