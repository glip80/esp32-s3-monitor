#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Bring up Wi-Fi in station mode and start SNTP.
 *
 * Returns ESP_ERR_INVALID_STATE (without failing the boot) when no credentials
 * were configured at build time, so the dashboard still runs as a local
 * instrument panel.
 */
esp_err_t monitor_wifi_start(void);

#ifdef __cplusplus
}
#endif
