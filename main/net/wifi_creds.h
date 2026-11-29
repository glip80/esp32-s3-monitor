/*
 * Wi-Fi credentials of record: the NVS namespace `wifi`, keys `ssid`/`pass`.
 *
 * Same namespace and key names as DeskHUD, so a future migration needs no
 * translation. Only CONFIG_MONITOR_WIFI_SSID is a build-time seed for a board
 * whose NVS has never held an SSID; there is no password seed, so that SSID is
 * joined as an open network. Once a record exists (including the empty record
 * `wifi clear` writes) it is authoritative and survives a power cycle without
 * reflashing.
 */
#pragma once

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** NVS namespace and keys; shared with DeskHUD on purpose. */
#define WIFI_CREDS_NAMESPACE "wifi"
#define WIFI_CREDS_KEY_SSID "ssid"
#define WIFI_CREDS_KEY_PASS "pass"

/**
 * Accepted credential sizes.
 *
 * The SSID cap is what `wifi_config_t.sta.ssid[32]` accepts: 32 octets, with no
 * NUL when it is exactly full (the driver reads the fixed field, not strlen).
 * The passphrase cap is 63, the longest WPA2 passphrase: the driver field is 64
 * bytes, so one spare byte always holds the NUL.
 */
#define WIFI_CREDS_SSID_MAX 32
#define WIFI_CREDS_PASS_MAX 63
#define WIFI_CREDS_SSID_BUF 33
#define WIFI_CREDS_PASS_BUF 64

/**
 * @brief Decide the credential from NVS key presence and the sdkconfig seed.
 *
 * Pure, so sim/tests/wifi_creds_test.c proves the rule on the host:
 *
 * - `have_ssid` means the NVS record exists. It is then authoritative for both
 *   keys: an empty stored SSID is the tombstone `wifi clear` writes, so the
 *   result is "offline" and the sdkconfig seed is not used. A missing pass key
 *   next to a stored SSID means an open network, never a mixed NVS/seed pair.
 * - Without an NVS record, non-empty seed values are the first-boot credential.
 *
 * When the result is false both buffers are empty: an offline board is handed
 * no half credential.
 *
 * @param ssid  receives at most 32 characters plus NUL
 * @param pass  receives at most 63 characters plus NUL ("" is a valid result)
 * @return true when an SSID is available; false means run offline
 */
static inline bool wifi_creds_resolve(bool have_ssid, const char *stored_ssid,
                                      bool have_pass, const char *stored_pass,
                                      const char *seed_ssid, const char *seed_pass,
                                      char ssid[WIFI_CREDS_SSID_BUF],
                                      char pass[WIFI_CREDS_PASS_BUF])
{
    memset(ssid, 0, WIFI_CREDS_SSID_BUF);
    memset(pass, 0, WIFI_CREDS_PASS_BUF);

    if (have_ssid) {
        snprintf(ssid, WIFI_CREDS_SSID_BUF, "%s", stored_ssid != NULL ? stored_ssid : "");
        if (ssid[0] != '\0' && have_pass) {
            snprintf(pass, WIFI_CREDS_PASS_BUF, "%s", stored_pass != NULL ? stored_pass : "");
        }
        return ssid[0] != '\0';
    }

    snprintf(ssid, WIFI_CREDS_SSID_BUF, "%s", seed_ssid != NULL ? seed_ssid : "");
    if (ssid[0] != '\0') {
        snprintf(pass, WIFI_CREDS_PASS_BUF, "%s", seed_pass != NULL ? seed_pass : "");
    }
    return ssid[0] != '\0';
}

/**
 * @brief Open the credential namespace.
 *
 * The caller has already called nvs_flash_init() (and erased on
 * NO_FREE_PAGES / NEW_VERSION_FOUND). Failure is not fatal: get() still falls
 * back to the sdkconfig seed.
 */
esp_err_t wifi_creds_init(void);

/**
 * @brief Read the credential to join with (see wifi_creds_resolve()).
 *
 * @param ssid  receives at most 32 characters plus NUL
 * @param pass  receives at most 63 characters plus NUL ("" is a valid result)
 * @return true when an SSID is available; false means run offline
 */
bool wifi_creds_get(char ssid[WIFI_CREDS_SSID_BUF], char pass[WIFI_CREDS_PASS_BUF]);

/**
 * @brief Store a credential and commit it.
 *
 * Rejects an empty SSID, an SSID over 32 or a passphrase over 63 octets with
 * ESP_ERR_INVALID_ARG, so a stored credential is always one the driver can
 * join with. A NULL passphrase means an open network.
 */
esp_err_t wifi_creds_set(const char *ssid, const char *pass);

/**
 * @brief Forget the credential by storing two empty strings.
 *
 * Deliberately not nvs_erase_key(): an absent SSID is what "never provisioned"
 * looks like, and get() would fall back to the sdkconfig seed on the next boot.
 * The empty record is the tombstone that keeps a cleared board offline until a
 * new `wifi` command or a factory reset (which erases NVS and restores the
 * seed).
 */
esp_err_t wifi_creds_clear(void);

#ifdef __cplusplus
}
#endif
