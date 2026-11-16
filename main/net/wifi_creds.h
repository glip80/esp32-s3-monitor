/*
 * Wi-Fi credentials of record: the NVS namespace `wifi`, keys `ssid`/`pass`.
 *
 * Same namespace and key names as DeskHUD, so a future migration needs no
 * translation. The build-time CONFIG_MONITOR_WIFI_SSID/_PASSWORD values are
 * only the seed for the first boot after flashing; once a credential has been
 * written here it wins, and it survives a power cycle or a Wi-Fi clear-then-set
 * cycle without reflashing.
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** NVS namespace and keys; shared with DeskHUD on purpose. */
#define WIFI_CREDS_NAMESPACE "wifi"
#define WIFI_CREDS_KEY_SSID "ssid"
#define WIFI_CREDS_KEY_PASS "pass"

/** Storage limits: 32-octet SSID and 64-octet passphrase, plus one for the NUL. */
#define WIFI_CREDS_SSID_MAX 32
#define WIFI_CREDS_PASS_MAX 64
#define WIFI_CREDS_SSID_BUF 33
#define WIFI_CREDS_PASS_BUF 65

/**
 * @brief Open the credential namespace.
 *
 * The caller has already called nvs_flash_init() (and erased on
 * NO_FREE_PAGES / NEW_VERSION_FOUND). Failure is not fatal: get() still falls
 * back to the sdkconfig seed.
 */
esp_err_t wifi_creds_init(void);

/**
 * @brief Read the credential to join with, falling back to the sdkconfig seed.
 *
 * A key that is absent from NVS falls back to CONFIG_MONITOR_WIFI_SSID or
 * CONFIG_MONITOR_WIFI_PASSWORD when that value is non-empty. An empty
 * passphrase is a legitimate open network, so only an absent key falls back.
 *
 * @param ssid  receives at most 32 characters plus NUL
 * @param pass  receives at most 64 characters plus NUL ("" is a valid result)
 * @return true when an SSID is available; false means run offline
 */
bool wifi_creds_get(char ssid[WIFI_CREDS_SSID_BUF], char pass[WIFI_CREDS_PASS_BUF]);

/**
 * @brief Store a credential and commit it.
 *
 * Rejects an empty SSID and an SSID over 32 or passphrase over 64 octets with
 * ESP_ERR_INVALID_ARG, so a stored credential is always one the driver accepts.
 * A NULL passphrase means an open network.
 */
esp_err_t wifi_creds_set(const char *ssid, const char *pass);

/** @brief Remove the stored credential (both keys) and commit. */
esp_err_t wifi_creds_clear(void);

#ifdef __cplusplus
}
#endif
