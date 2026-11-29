/*
 * Host test for the NVS store in main/net/app_creds.c.
 *
 * The real module is linked against the small stand-ins in tests/stubs/, so the
 * security-critical paths execute on the host: namespace/key spelling, commits,
 * tombstones, length errors, buffer wiping and invalid state. The stubs follow
 * IDF's nvs_get_str semantics (ESP_ERR_NVS_INVALID_LENGTH plus the required
 * length when the caller's buffer is too small), which the syntax-only check
 * done earlier could not prove.
 *
 * app_creds.c holds one static handle and a ready flag, so the cases that need
 * an uninitialised module run first; reset_stubs() only clears the fake NVS
 * contents, never the module's own state.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "app_creds.h"
#include "esp_err.h"
#include "nvs.h"

#define FAKE_HANDLE 42
#define VALUE_BUF   (APP_CRED_MAX_LEN + 64)

static int s_failures;
static int s_cases;

static char s_store[APP_CRED_COUNT][VALUE_BUF];
static bool s_present[APP_CRED_COUNT];
static int s_open_count;
static int s_set_count;
static int s_commits;
static int s_invalid_length_count;
static char s_namespace[32];
static int s_open_mode = -1;
static nvs_handle_t s_last_handle;
static char s_last_key[32];
static char s_last_value[VALUE_BUF];
static size_t s_last_length_arg;
static esp_err_t s_open_err;
static esp_err_t s_set_err;
static esp_err_t s_commit_err;
static char s_log[512];

/* The keys the firmware is required to use. A different spelling simply finds
   no record in the fake NVS, so a wrong key fails the case that looks for it. */
static const char *const s_keys[APP_CRED_COUNT] = {
    "ha_token", "cam_user", "cam_pass", "ai_key", "panel_token",
};

static int key_index(const char *key)
{
    for (int i = 0; i < APP_CRED_COUNT; ++i) {
        if (strcmp(key, s_keys[i]) == 0) {
            return i;
        }
    }
    return -1;
}

/* --- stand-ins ----------------------------------------------------------- */

esp_err_t nvs_open(const char *name, int open_mode, nvs_handle_t *out_handle)
{
    ++s_open_count;
    snprintf(s_namespace, sizeof(s_namespace), "%s", name);
    s_open_mode = open_mode;
    if (out_handle != NULL) {
        *out_handle = FAKE_HANDLE;
    }
    return s_open_err;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out_value, size_t *length)
{
    s_last_handle = handle;
    snprintf(s_last_key, sizeof(s_last_key), "%s", key);
    if (length != NULL) {
        s_last_length_arg = *length;
    }

    const int idx = key_index(key);
    if (idx < 0 || !s_present[idx]) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    const size_t required = strlen(s_store[idx]) + 1;
    if (out_value == NULL || length == NULL) {
        if (length != NULL) {
            *length = required;
        }
        return ESP_OK;
    }
    if (*length < required) {
        *length = required;
        ++s_invalid_length_count;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(out_value, s_store[idx], required);
    *length = required;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    ++s_set_count;
    s_last_handle = handle;
    snprintf(s_last_key, sizeof(s_last_key), "%s", key);
    snprintf(s_last_value, sizeof(s_last_value), "%s", value != NULL ? value : "(null)");
    if (s_set_err != ESP_OK) {
        return s_set_err;
    }
    const int idx = key_index(key);
    if (idx < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(s_store[idx], sizeof(s_store[idx]), "%s", value);
    s_present[idx] = true;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    s_last_handle = handle;
    if (s_commit_err != ESP_OK) {
        return s_commit_err;
    }
    ++s_commits;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    (void)handle;
}

const char *esp_err_to_name(esp_err_t err)
{
    switch (err) {
    case ESP_OK:                     return "ESP_OK";
    case ESP_ERR_INVALID_ARG:        return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:      return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_NVS_NOT_FOUND:      return "ESP_ERR_NVS_NOT_FOUND";
    case ESP_ERR_NVS_INVALID_LENGTH: return "ESP_ERR_NVS_INVALID_LENGTH";
    default:                         return "stub_error";
    }
}

void app_creds_test_log(const char *level, const char *tag, const char *fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    snprintf(s_log + strlen(s_log), sizeof(s_log) - strlen(s_log),
             "%s %s %s\n", level, tag, msg);
}

/* --- helpers ------------------------------------------------------------- */

static void reset_stubs(void)
{
    memset(s_store, 0, sizeof(s_store));
    memset(s_present, 0, sizeof(s_present));
    s_open_count = 0;
    s_set_count = 0;
    s_commits = 0;
    s_invalid_length_count = 0;
    s_namespace[0] = '\0';
    s_open_mode = -1;
    s_last_handle = 0;
    s_last_key[0] = '\0';
    s_last_value[0] = '\0';
    s_last_length_arg = 0;
    s_open_err = ESP_OK;
    s_set_err = ESP_OK;
    s_commit_err = ESP_OK;
    s_log[0] = '\0';
}

static void check(const char *label, bool match)
{
    ++s_cases;
    printf("%s %s\n", match ? "ok  " : "FAIL", label);
    if (!match) {
        ++s_failures;
    }
}

static bool all_zero(const char *buf, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] != '\0') {
            return false;
        }
    }
    return true;
}

/* Write straight into the fake NVS to model a record that predates validation
   or came from another provisioning path. */
static void force_record(app_cred_id_t id, const char *value)
{
    snprintf(s_store[id], sizeof(s_store[id]), "%s", value);
    s_present[id] = true;
}

int main(void)
{
    char buf[APP_CRED_MAX_LEN + 1];

    /* --- before init ---------------------------------------------------- */
    memset(buf, 'Z', sizeof(buf));
    check("get before init fails and wipes",
          !app_creds_get(APP_CRED_HA_TOKEN, buf, sizeof(buf)) && all_zero(buf, sizeof(buf)));
    check("set before init is invalid state",
          app_creds_set(APP_CRED_HA_TOKEN, "secret") == ESP_ERR_INVALID_STATE);
    check("clear before init is invalid state",
          app_creds_clear(APP_CRED_HA_TOKEN) == ESP_ERR_INVALID_STATE);

    /* --- failed init ---------------------------------------------------- */
    reset_stubs();
    s_open_err = ESP_ERR_NVS_NOT_FOUND;
    check("init propagates open failure", app_creds_init() == ESP_ERR_NVS_NOT_FOUND);
    memset(buf, 'Z', sizeof(buf));
    check("failed init leaves get unready",
          !app_creds_get(APP_CRED_HA_TOKEN, buf, sizeof(buf)) && all_zero(buf, sizeof(buf)));

    /* --- successful init ------------------------------------------------ */
    reset_stubs();
    check("init opens app read-write once",
          app_creds_init() == ESP_OK && s_open_count == 1 &&
          strcmp(s_namespace, "app") == 0 && s_open_mode == NVS_READWRITE);
    check("init is idempotent", app_creds_init() == ESP_OK && s_open_count == 1);

    /* --- set / get ------------------------------------------------------ */
    check("set stores ha_token and commits",
          app_creds_set(APP_CRED_HA_TOKEN, "topsecret") == ESP_OK &&
          s_set_count == 1 && s_commits == 1 &&
          strcmp(s_last_key, "ha_token") == 0 &&
          strcmp(s_last_value, "topsecret") == 0 &&
          strcmp(s_store[APP_CRED_HA_TOKEN], "topsecret") == 0 &&
          s_last_handle == FAKE_HANDLE);
    check("logs never contain the value", strstr(s_log, "topsecret") == NULL);

    memset(buf, 'Z', sizeof(buf));
    check("get returns stored value with full buffer length arg",
          app_creds_get(APP_CRED_HA_TOKEN, buf, sizeof(buf)) &&
          strcmp(buf, "topsecret") == 0 &&
          strcmp(s_last_key, "ha_token") == 0 &&
          s_last_handle == FAKE_HANDLE &&
          s_last_length_arg == APP_CRED_MAX_LEN + 2);

    /* All five ids must land on their own exact key. */
    const char *const values[APP_CRED_COUNT] = {
        "ha-1", "cam-u", "cam-p", "ai-1", "panel-1",
    };
    for (int id = 0; id < APP_CRED_COUNT; ++id) {
        reset_stubs();
        const bool ok = app_creds_set((app_cred_id_t)id, values[id]) == ESP_OK &&
                        strcmp(s_last_key, s_keys[id]) == 0;
        memset(buf, 'Z', sizeof(buf));
        check(s_keys[id], ok && app_creds_get((app_cred_id_t)id, buf, sizeof(buf)) &&
                           strcmp(buf, values[id]) == 0 &&
                           strcmp(s_last_key, s_keys[id]) == 0);
    }

    /* --- absent / empty / oversized ------------------------------------- */
    reset_stubs();
    memset(buf, 'Z', sizeof(buf));
    check("absent record fails and wipes",
          !app_creds_get(APP_CRED_HA_TOKEN, buf, sizeof(buf)) && all_zero(buf, sizeof(buf)));

    reset_stubs();
    force_record(APP_CRED_HA_TOKEN, "");
    memset(buf, 'Z', sizeof(buf));
    check("empty tombstone reads as absent",
          !app_creds_get(APP_CRED_HA_TOKEN, buf, sizeof(buf)) && all_zero(buf, sizeof(buf)));

    reset_stubs();
    char huge[APP_CRED_MAX_LEN + 50];
    memset(huge, 'x', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\0';
    force_record(APP_CRED_HA_TOKEN, huge);
    memset(buf, 'Z', sizeof(buf));
    check("oversized record rejected on INVALID_LENGTH",
          !app_creds_get(APP_CRED_HA_TOKEN, buf, sizeof(buf)) &&
          all_zero(buf, sizeof(buf)) && s_invalid_length_count == 1);

    reset_stubs();
    char too_long[APP_CRED_MAX_LEN + 2];
    memset(too_long, 'x', APP_CRED_MAX_LEN + 1);
    too_long[APP_CRED_MAX_LEN + 1] = '\0';
    force_record(APP_CRED_HA_TOKEN, too_long);
    memset(buf, 'Z', sizeof(buf));
    check("256-char record rejected by policy without length error",
          !app_creds_get(APP_CRED_HA_TOKEN, buf, sizeof(buf)) &&
          all_zero(buf, sizeof(buf)) && s_invalid_length_count == 0);

    reset_stubs();
    force_record(APP_CRED_HA_TOKEN, "abcdefgh");
    memset(buf, 'Z', sizeof(buf));
    check("small caller buffer fails and wipes only its own span",
          !app_creds_get(APP_CRED_HA_TOKEN, buf, 4) &&
          all_zero(buf, 4) && buf[4] == 'Z');

    /* --- validation and unknown ids ------------------------------------- */
    reset_stubs();
    char long_value[APP_CRED_MAX_LEN + 2];
    memset(long_value, 'v', APP_CRED_MAX_LEN + 1);
    long_value[APP_CRED_MAX_LEN + 1] = '\0';
    check("set rejects empty", app_creds_set(APP_CRED_HA_TOKEN, "") == ESP_ERR_INVALID_ARG);
    check("set rejects 256 characters", app_creds_set(APP_CRED_HA_TOKEN, long_value) == ESP_ERR_INVALID_ARG);
    check("set rejects newline", app_creds_set(APP_CRED_HA_TOKEN, "a\nb") == ESP_ERR_INVALID_ARG);
    check("set rejects NULL", app_creds_set(APP_CRED_HA_TOKEN, NULL) == ESP_ERR_INVALID_ARG);
    check("rejected values never reach NVS", s_set_count == 0 && s_commits == 0);

    memset(buf, 'Z', sizeof(buf));
    check("unknown id rejected by set/get/clear",
          app_creds_set(APP_CRED_COUNT, "x") == ESP_ERR_INVALID_ARG &&
          !app_creds_get(APP_CRED_COUNT, buf, sizeof(buf)) &&
          all_zero(buf, sizeof(buf)) &&
          app_creds_clear(APP_CRED_COUNT) == ESP_ERR_INVALID_ARG);

    /* --- clear and error propagation ------------------------------------ */
    reset_stubs();
    force_record(APP_CRED_HA_TOKEN, "oldvalue");
    check("clear writes empty tombstone and commits",
          app_creds_clear(APP_CRED_HA_TOKEN) == ESP_OK &&
          s_set_count == 1 && s_commits == 1 &&
          strcmp(s_last_key, "ha_token") == 0 &&
          strcmp(s_last_value, "") == 0 && s_store[APP_CRED_HA_TOKEN][0] == '\0');

    reset_stubs();
    s_set_err = ESP_ERR_NVS_NOT_FOUND;
    check("set failure propagates without commit",
          app_creds_set(APP_CRED_HA_TOKEN, "x") == ESP_ERR_NVS_NOT_FOUND && s_commits == 0);

    reset_stubs();
    s_commit_err = ESP_ERR_NVS_NOT_FOUND;
    check("commit failure propagates",
          app_creds_set(APP_CRED_HA_TOKEN, "x") == ESP_ERR_NVS_NOT_FOUND && s_commits == 0);

    if (s_failures != 0) {
        printf("%d app_creds_nvs case(s) failed\n", s_failures);
        return 1;
    }
    printf("app_creds_nvs: all %d cases pass\n", s_cases);
    return 0;
}
