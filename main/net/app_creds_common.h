/*
 * Pure policy shared by the device store and every provisioning caller.
 *
 * Names are the hyphenated spellings a person types at the serial console or
 * passes to a host helper. The NVS keys are a separate, underscore-spelled set
 * kept private to app_creds.c: an NVS key is an implementation detail, while
 * these names are the stable interface later tasks parse.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_CRED_HA_TOKEN,
    APP_CRED_CAM_USER,
    APP_CRED_CAM_PASS,
    APP_CRED_AI_KEY,
    APP_CRED_PANEL_TOKEN,
    APP_CRED_COUNT,
} app_cred_id_t;

/** Longest value accepted by the store (and by app_creds_value_valid). */
#define APP_CRED_MAX_LEN 255

/** @brief The stable, hyphenated name of a credential, or NULL for a bad id. */
static inline const char *app_creds_name(app_cred_id_t id)
{
    static const char *const names[APP_CRED_COUNT] = {
        "ha-token", "cam-user", "cam-pass", "ai-key", "panel-token",
    };
    if ((int)id < 0 || (int)id >= (int)APP_CRED_COUNT) {
        return NULL;
    }
    return names[id];
}

/**
 * @brief Parse a name into an id.
 *
 * On failure *out is APP_CRED_COUNT, so a caller can never mistake a rejected
 * name for a real credential. The comparison is bounded, so a hostile input
 * cannot make it walk past APP_CRED_MAX_LEN.
 */
static inline bool app_creds_from_name(const char *name, app_cred_id_t *out)
{
    if (out == NULL) {
        return false;
    }
    *out = APP_CRED_COUNT;
    if (name == NULL) {
        return false;
    }

    for (app_cred_id_t id = 0; id < APP_CRED_COUNT; ++id) {
        const char *candidate = app_creds_name(id);
        size_t i = 0;
        while (i < APP_CRED_MAX_LEN && name[i] != '\0' && name[i] == candidate[i]) {
            ++i;
        }
        if (name[i] == '\0' && candidate[i] == '\0') {
            *out = id;
            return true;
        }
    }
    return false;
}

/**
 * @brief Reject values that cannot be carried safely by NVS or a serial line.
 *
 * A value must be 1..APP_CRED_MAX_LEN characters and contain no CR or LF: an
 * embedded line break would split a console argument and let a second command
 * hide inside what looks like one value. The scan is bounded independently of
 * the input's length, so an unterminated or enormous buffer cannot run away.
 */
static inline bool app_creds_value_valid(const char *value)
{
    if (value == NULL) {
        return false;
    }
    size_t len = 0;
    while (len <= APP_CRED_MAX_LEN && value[len] != '\0') {
        if (value[len] == '\r' || value[len] == '\n') {
            return false;
        }
        ++len;
    }
    return len >= 1 && len <= APP_CRED_MAX_LEN;
}

#ifdef __cplusplus
}
#endif
