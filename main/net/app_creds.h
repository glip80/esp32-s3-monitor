/*
 * Application credentials of record: NVS namespace `app`, one key per id.
 *
 * No credential is compiled into the image. Values come from the serial console
 * or a host helper, are validated with app_creds_value_valid(), and are stored
 * here. Clearing writes an empty string rather than erasing the key, so an
 * absent record can never fall back to a build-time secret.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "app_creds_common.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** NVS namespace. The key names are private to app_creds.c. */
#define APP_CRED_NAMESPACE "app"

/**
 * @brief Open the credential namespace read/write.
 *
 * Call after nvs_flash_init() (and after erasing on NO_FREE_PAGES /
 * NEW_VERSION_FOUND). Idempotent: repeated calls keep the first handle. Logs
 * the namespace only, never a value.
 */
esp_err_t app_creds_init(void);

/**
 * @brief Read one credential into buf.
 *
 * Returns false for an unknown id, an empty or absent record, a value longer
 * than APP_CRED_MAX_LEN, or a buffer too small to hold the whole value. On any
 * failure the first cap bytes of buf are zeroed: a caller never sees a stale or
 * half-written secret. buf must be non-NULL and cap non-zero.
 */
bool app_creds_get(app_cred_id_t id, char *buf, size_t cap);

/**
 * @brief Store and commit a credential.
 *
 * Rejects an unknown id or a value failing app_creds_value_valid() with
 * ESP_ERR_INVALID_ARG. Logs the name and the length, never the value.
 */
esp_err_t app_creds_set(app_cred_id_t id, const char *value);

/**
 * @brief Forget a credential by committing an empty string to its key.
 *
 * Not nvs_erase_key(): absence would look like "never provisioned" and invite a
 * build-time fallback on the next boot. The empty record is the tombstone that
 * keeps the credential unset across reboots.
 */
esp_err_t app_creds_clear(app_cred_id_t id);

#ifdef __cplusplus
}
#endif
