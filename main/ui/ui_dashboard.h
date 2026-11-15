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

#ifdef __cplusplus
}
#endif
