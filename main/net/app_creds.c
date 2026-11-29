#include "app_creds.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "app_creds";

/* CLI-facing names are hyphenated (app_creds_name); NVS keys are underscored
   and stay here, so a change to the user-facing spelling cannot silently move
   a provisioned secret to a different key. */
static const char *const s_keys[APP_CRED_COUNT] = {
    "ha_token", "cam_user", "cam_pass", "ai_key", "panel_token",
};

/* One read/write handle opened by init() and shared by all three operations. */
static nvs_handle_t s_handle;
static bool s_ready;

static const char *key_for(app_cred_id_t id)
{
    if ((int)id < 0 || (int)id >= (int)APP_CRED_COUNT) {
        return NULL;
    }
    return s_keys[id];
}

esp_err_t app_creds_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    nvs_handle_t handle;
    const esp_err_t err = nvs_open(APP_CRED_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open \"%s\": %s", APP_CRED_NAMESPACE, esp_err_to_name(err));
        return err;
    }
    s_handle = handle;
    s_ready = true;
    ESP_LOGI(TAG, "credentials namespace \"%s\" ready", APP_CRED_NAMESPACE);
    return ESP_OK;
}

bool app_creds_get(app_cred_id_t id, char *buf, size_t cap)
{
    if (buf != NULL && cap > 0) {
        memset(buf, 0, cap);
    }
    const char *key = key_for(id);
    if (!s_ready || key == NULL || buf == NULL || cap == 0) {
        return false;
    }

    /* One spare byte beyond the longest accepted value: a 256-character
       record is read but rejected by app_creds_value_valid() below. */
    char stored[APP_CRED_MAX_LEN + 2] = {0};
    size_t len = sizeof(stored);
    const esp_err_t err = nvs_get_str(s_handle, key, stored, &len);
    bool ok = false;
    if (err == ESP_OK && app_creds_value_valid(stored)) {
        size_t value_len = 0;
        while (value_len < APP_CRED_MAX_LEN && stored[value_len] != '\0') {
            ++value_len;
        }
        /* Never hand back a truncated credential: a too-small buffer is a
           failure, not a partial value. */
        if (value_len < cap) {
            for (size_t i = 0; i < value_len; ++i) {
                buf[i] = stored[i];
            }
            buf[value_len] = '\0';
            ok = true;
        }
    }
    memset(stored, 0, sizeof(stored));
    return ok;
}

esp_err_t app_creds_set(app_cred_id_t id, const char *value)
{
    const char *key = key_for(id);
    if (key == NULL || !app_creds_value_valid(value)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = nvs_set_str(s_handle, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(s_handle);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set %s: %s", app_creds_name(id), esp_err_to_name(err));
        return err;
    }
    /* Name and length only: a log must never become a second copy of a secret. */
    size_t len = 0;
    while (len < APP_CRED_MAX_LEN && value[len] != '\0') {
        ++len;
    }
    ESP_LOGI(TAG, "stored %s (%u characters)", app_creds_name(id), (unsigned)len);
    return ESP_OK;
}

esp_err_t app_creds_clear(app_cred_id_t id)
{
    const char *key = key_for(id);
    if (key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Empty string, not nvs_erase_key(): an absent key is indistinguishable
       from "never provisioned", which would let a build-time value reappear. */
    esp_err_t err = nvs_set_str(s_handle, key, "");
    if (err == ESP_OK) {
        err = nvs_commit(s_handle);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "clear %s: %s", app_creds_name(id), esp_err_to_name(err));
    }
    return err;
}
