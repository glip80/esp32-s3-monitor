#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start polling the Mac metrics endpoint.
 *
 * Returns ESP_ERR_INVALID_STATE when CONFIG_MONITOR_MACMON_URL is empty, which
 * is a valid configuration: the MAC tab then shows "--" until a URL is set.
 */
esp_err_t mac_poll_start(void);

#ifdef __cplusplus
}
#endif
