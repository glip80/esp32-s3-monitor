#include "wifi_creds.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "wifi_nvs";

/* False until init() succeeds; get() still returns the sdkconfig seed then, so
   a board with a damaged NVS namespace comes up on the build-time values
   instead of not coming up at all. */
static bool s_ready;

/* Param arrays decay to pointers, so sizeof() is the pointer size here: the
   buffer sizes are the named constants. */
esp_err_t wifi_creds_init(void)
{
    nvs_handle_t handle;
    const esp_err_t err = nvs_open(WIFI_CREDS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open \"%s\": %s", WIFI_CREDS_NAMESPACE, esp_err_to_name(err));
        return err;
    }
    nvs_close(handle);
    s_ready = true;
    return ESP_OK;
}

bool wifi_creds_get(char ssid[WIFI_CREDS_SSID_BUF], char pass[WIFI_CREDS_PASS_BUF])
{
    if (ssid == NULL || pass == NULL) {
        return false;
    }
    memset(ssid, 0, WIFI_CREDS_SSID_BUF);
    memset(pass, 0, WIFI_CREDS_PASS_BUF);

    bool have_ssid = false;
    bool have_pass = false;

    nvs_handle_t handle;
    if (s_ready && nvs_open(WIFI_CREDS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        size_t len = WIFI_CREDS_SSID_BUF;
        if (nvs_get_str(handle, WIFI_CREDS_KEY_SSID, ssid, &len) == ESP_OK && ssid[0] != '\0') {
            have_ssid = true;
        } else {
            ssid[0] = '\0';
        }
        len = WIFI_CREDS_PASS_BUF;
        if (nvs_get_str(handle, WIFI_CREDS_KEY_PASS, pass, &len) == ESP_OK) {
            have_pass = true; /* "" is a real value: the network is open. */
        } else {
            pass[0] = '\0';
        }
        nvs_close(handle);
    }

    /* First boot after flashing, or straight after `wifi clear`: the build-time
       values are the seed, not the runtime credential. */
    if (!have_ssid) {
        snprintf(ssid, WIFI_CREDS_SSID_BUF, "%s", CONFIG_MONITOR_WIFI_SSID);
    }
    if (!have_pass) {
        snprintf(pass, WIFI_CREDS_PASS_BUF, "%s", CONFIG_MONITOR_WIFI_PASSWORD);
    }
    return ssid[0] != '\0';
}

esp_err_t wifi_creds_set(const char *ssid, const char *pass)
{
    if (ssid == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *secret = pass != NULL ? pass : "";
    const size_t ssid_len = strlen(ssid);
    if (ssid_len == 0 || ssid_len > WIFI_CREDS_SSID_MAX ||
        strlen(secret) > WIFI_CREDS_PASS_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(WIFI_CREDS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open \"%s\": %s", WIFI_CREDS_NAMESPACE, esp_err_to_name(err));
        return err;
    }
    err = nvs_set_str(handle, WIFI_CREDS_KEY_SSID, ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(handle, WIFI_CREDS_KEY_PASS, secret);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "store: %s", esp_err_to_name(err));
        return err;
    }
    /* Never the password, and the SSID only as a length: the console already
       echoes what the user typed, the log needs no copy. */
    ESP_LOGI(TAG, "stored credential for a %u-character SSID", (unsigned)ssid_len);
    return ESP_OK;
}

esp_err_t wifi_creds_clear(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(WIFI_CREDS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open \"%s\": %s", WIFI_CREDS_NAMESPACE, esp_err_to_name(err));
        return err;
    }
    esp_err_t ssid_err = nvs_erase_key(handle, WIFI_CREDS_KEY_SSID);
    if (ssid_err == ESP_ERR_NVS_NOT_FOUND) {
        ssid_err = ESP_OK;
    }
    esp_err_t pass_err = nvs_erase_key(handle, WIFI_CREDS_KEY_PASS);
    if (pass_err == ESP_ERR_NVS_NOT_FOUND) {
        pass_err = ESP_OK;
    }
    if (ssid_err == ESP_OK) {
        ssid_err = pass_err;
    }
    if (ssid_err == ESP_OK) {
        ssid_err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (ssid_err != ESP_OK) {
        ESP_LOGE(TAG, "clear: %s", esp_err_to_name(ssid_err));
    }
    return ssid_err;
}
