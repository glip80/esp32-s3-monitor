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
 * @brief Create the internal locks. Call once from app_main before the console.
 *
 * Idempotent. monitor_wifi_start() (boot task) and monitor_wifi_reconnect()
 * (console task) must serialise against each other, so the lock has to exist
 * before either can run: app_main calls this before console_start().
 */
esp_err_t monitor_wifi_init(void);

/**
 * @brief Bring up Wi-Fi in station mode and start SNTP.
 *
 * Reads the credential of record from NVS (main/net/wifi_creds.c), falling back
 * to the build-time CONFIG_MONITOR_WIFI_SSID seed when NVS has never held an
 * SSID. No password is compiled in: that seed is joined as an open network.
 *
 * Returns ESP_ERR_INVALID_STATE (without failing the boot) when no credentials
 * exist, so the dashboard still runs as a local instrument panel. A later
 * monitor_wifi_reconnect() brings the stack up from that state. When the
 * console has already connected (it starts first), the live state is preserved
 * and this only makes sure SNTP is running.
 */
esp_err_t monitor_wifi_start(void);

/**
 * @brief Join a new network and make it the credential of record.
 *
 * Writes NVS first (a failed write leaves the running link untouched and the
 * caller needs no separate store), stores the driver config in RAM only, leaves
 * the current AP, applies the new config and connects. Resets the retry
 * counter, so a typo correction retries at once instead of waiting out the
 * previous backoff. Works whether or not monitor_wifi_start() found a
 * credential at boot. Serialised with monitor_wifi_start() and
 * monitor_wifi_off().
 */
esp_err_t monitor_wifi_reconnect(const char *ssid, const char *pass);

/**
 * @brief Drop the link and report MONITOR_WIFI_OFF (used by `wifi clear`).
 *
 * Owns the whole drop: records the intent so the disconnect event does not arm
 * a retry, empties the driver's RAM config so a stray connect cannot rejoin,
 * stops SNTP and clears the reported ssid/ip/rssi/time. The board stays offline
 * without a credential until the next monitor_wifi_reconnect(); a power cycle
 * starts from NVS, whose record is empty.
 */
void monitor_wifi_off(void);

/** @brief Copy the current link state; rssi is refreshed while connected. */
void monitor_wifi_status(monitor_wifi_status_t *out);

/** @brief True when an IP has been obtained and the link is up. */
bool monitor_wifi_connected(void);

/**
 * @brief True once the station driver has been started in this boot.
 *
 * False means the boot path never reached monitor_wifi_start()'s bring-up (no
 * credential at boot): the network feeds that start after it are not running,
 * and a console-driven join needs a reboot to start them.
 */
bool monitor_wifi_started(void);

#ifdef __cplusplus
}
#endif
