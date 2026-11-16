#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MONITOR_WIFI_OFF = 0,  /**< No link: no credential, or deliberately dropped. */
    MONITOR_WIFI_CONNECTING,
    MONITOR_WIFI_CONNECTED,
    MONITOR_WIFI_FAILED,   /**< The last join attempt failed; a retry is armed. */
} monitor_wifi_state_t;

/** Live link state for the console (and anything else that needs it). */
typedef struct {
    monitor_wifi_state_t state;
    char ssid[33];
    char ip[16];
    int rssi;
    bool time_synced;
} monitor_wifi_status_t;

/**
 * @brief Bring up Wi-Fi in station mode and start SNTP.
 *
 * Reads the credential of record from NVS (main/net/wifi_creds.c), falling back
 * to the build-time CONFIG_MONITOR_WIFI_SSID/_PASSWORD seed.
 *
 * Returns ESP_ERR_INVALID_STATE (without failing the boot) when no credentials
 * exist, so the dashboard still runs as a local instrument panel. A later
 * monitor_wifi_reconnect() brings the stack up from that state.
 */
esp_err_t monitor_wifi_start(void);

/**
 * @brief Join a new network and make it the credential of record.
 *
 * Writes NVS first (a failed write leaves the running link untouched), stores
 * the driver config in RAM only, leaves the current AP, applies the new config
 * and connects. Resets the retry counter, so a typo correction retries at once
 * instead of waiting out the previous backoff. Works whether or not
 * monitor_wifi_start() found a credential at boot.
 */
esp_err_t monitor_wifi_reconnect(const char *ssid, const char *pass);

/**
 * @brief Drop the link and report MONITOR_WIFI_OFF (used by `wifi clear`).
 *
 * The driver keeps its RAM config, so the board stays offline without a
 * credential until the next monitor_wifi_reconnect(); a power cycle starts
 * from NVS, which is empty.
 */
void monitor_wifi_off(void);

/** @brief Copy the current link state; rssi is refreshed while connected. */
void monitor_wifi_status(monitor_wifi_status_t *out);

/** @brief True when an IP has been obtained and the link is up. */
bool monitor_wifi_connected(void);

#ifdef __cplusplus
}
#endif
