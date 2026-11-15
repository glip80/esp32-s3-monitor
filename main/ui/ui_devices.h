/*
 * Devices tab: only the Home Assistant entities that are active right now.
 *
 * The list is rebuilt when the active set changes, not on every tick, so the
 * panel does not flicker while the poller keeps returning the same house.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Build the devices page at an explicit rectangle (usually below the header). */
lv_obj_t *ui_devices_create(lv_obj_t *parent, int x, int y, int w, int h);

/** @brief Repaint the list if the active set changed. */
void ui_devices_refresh(void);

/** @brief Number of active devices in the last render, for the tab label. */
int ui_devices_count(void);

/**
 * @brief One-line status for the tab row: "6 ACTIVE · UPDATED 4S AGO",
 * "NOTHING IS ACTIVE" or "HOME ASSISTANT OFFLINE".
 */
void ui_devices_status(char *out, size_t len);

#ifdef __cplusplus
}
#endif
