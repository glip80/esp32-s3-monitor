#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Build the dashboard and start its refresh timer.
 *
 * Takes the LVGL adapter lock internally, so it must not be called while the
 * caller already holds it. Metrics are refreshed every 500 ms.
 */
esp_err_t ui_dashboard_create(void);

/**
 * @brief Switch to a tab by index (0 dashboard, 1 devices, 2 AI).
 *
 * Exported for the host simulator, which needs to render a specific tab without
 * a finger, and for the selftest path on the board.
 */
void ui_dashboard_set_tab(int index);

#ifdef __cplusplus
}
#endif
