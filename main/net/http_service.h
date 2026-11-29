/*
 * On-board HTTP service.
 *
 * Three endpoints:
 *   GET  /             anonymous static HTML shell: markup, style and a script
 *                      that prompts for the token and stores it in
 *                      sessionStorage. No values, addresses or credentials.
 *   GET  /api/metrics  the values as JSON, also usable as a peer's REMOTE
 *                      source (point MONITOR_REMOTE_URL at it and pick a key)
 *   POST /update       raw .bin body, streamed into the inactive OTA slot
 *
 * The data and OTA routes require the NVS panel token in an `X-Panel-Token`
 * header; a missing or wrong value gets 401 with `WWW-Authenticate: Bearer`
 * before any body is read or partition is looked up. An unset token refuses
 * both routes, and there is no build-time fallback token. GET / is ungated so
 * a first-time browser can reach the page and enter the token.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Start the server. Needs lwIP/netif up, so call it after Wi-Fi. */
esp_err_t http_service_start(void);

/** @brief Stop the TLS listener; safe to call when it was never started. */
void http_service_stop(void);

/** @brief True once the listener is accepting connections. */
bool http_service_running(void);

#ifdef __cplusplus
}
#endif
