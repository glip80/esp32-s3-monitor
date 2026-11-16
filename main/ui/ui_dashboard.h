#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Tab indices, in the order the strip draws them.
 *
 * Shared so that a card can name the tab it opens instead of repeating a
 * number: ui_sources.c and the host simulator both switch tabs by these names.
 */
typedef enum {
    UI_TAB_DASHBOARD = 0,
    UI_TAB_DEVICES,
    UI_TAB_CAMERAS,
    UI_TAB_MAC,
    UI_TAB_AI,
    UI_TAB_COUNT,
} ui_tab_t;

/**
 * @brief Build the dashboard and start its refresh timer.
 *
 * Takes the LVGL adapter lock internally, so it must not be called while the
 * caller already holds it. Metrics are refreshed every 500 ms.
 */
esp_err_t ui_dashboard_create(void);

/**
 * @brief Switch to a tab by index (see ui_tab_t: 0 dashboard, 1 devices,
 *        2 cameras, 3 Mac, 4 AI).
 *
 * Exported for the host simulator, which needs to render a specific tab without
 * a finger, and for the selftest path on the board. An index outside the strip
 * is ignored.
 */
void ui_dashboard_set_tab(int index);

#ifdef __cplusplus
}
#endif
