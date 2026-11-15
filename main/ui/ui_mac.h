#pragma once

#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Build the btop-style Mac view.
 *
 * The root is a full-screen object that starts hidden. The dashboard hides its
 * header and footer while this view is up but keeps the tab strip on screen and
 * lifts it above the panels, so every tab - including the way back to the
 * dashboard - stays one tap away. The view takes the rest of the 480 px, which
 * is what the process table needs.
 *
 * @param parent screen to attach to
 */
lv_obj_t *ui_mac_create(lv_obj_t *parent);

/** @brief Repaint if the view is visible, at most about once a second. */
void ui_mac_refresh(void);

/** @brief True while the view is on screen. */
bool ui_mac_visible(void);

/** @brief Show or hide the view; the dashboard's tab strip drives this. */
void ui_mac_set_visible(bool on);

#ifdef __cplusplus
}
#endif
