/*
 * On-board HTTP service.
 *
 * Three endpoints, no authentication (LAN appliance, see docs/ota.md):
 *   GET  /             dashboard page: live values + firmware upload
 *   GET  /api/metrics  the same values as JSON, also usable as a peer's REMOTE
 *                      source (point MONITOR_REMOTE_URL at it and pick a key)
 *   POST /update       raw .bin body, streamed into the inactive OTA slot
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Start the server. Needs lwIP/netif up, so call it after Wi-Fi. */
esp_err_t http_service_start(void);

/** @brief True once the listener is accepting connections. */
bool http_service_running(void);

#ifdef __cplusplus
}
#endif
