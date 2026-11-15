#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start polling CONFIG_MONITOR_REMOTE_URL for CONFIG_MONITOR_REMOTE_KEY.
 *
 * Does nothing and returns ESP_ERR_INVALID_STATE when the URL is empty, which
 * is the default: the dashboard then only shows local metrics.
 */
esp_err_t monitor_remote_start(void);

#ifdef __cplusplus
}
#endif
