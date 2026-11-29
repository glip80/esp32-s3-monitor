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

    /* Local copies, not the caller's buffers: a failed read must not leave a
       half-written credential, and the passphrase is wiped before returning. */
    char stored_ssid[WIFI_CREDS_SSID_BUF] = {0};
    char stored_pass[WIFI_CREDS_PASS_BUF] = {0};
    bool have_ssid = false;
    bool have_pass = false;

    if (s_ready) {
        nvs_handle_t handle;
        if (nvs_open(WIFI_CREDS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
            size_t len = sizeof(stored_ssid);
            have_ssid = (nvs_get_str(handle, WIFI_CREDS_KEY_SSID, stored_ssid, &len) == ESP_OK);
            if (have_ssid) {
                /* Only a record that exists is readable as a pair; a stored
                   SSID is authoritative, so a stray pass alone is ignored. */
                len = sizeof(stored_pass);
                have_pass = (nvs_get_str(handle, WIFI_CREDS_KEY_PASS, stored_pass, &len) == ESP_OK);
            }
            nvs_close(handle);
        }
    }

    /* Only the SSID is a build-time seed. The passphrase is a console value in
       NVS: an unprovisioned board joins the seed SSID as an open network, never
       with a password compiled into the image. */
    const bool ok = wifi_creds_resolve(have_ssid, stored_ssid, have_pass, stored_pass,
                                       CONFIG_MONITOR_WIFI_SSID, "",
                                       ssid, pass);
    memset(stored_pass, 0, sizeof(stored_pass));
    return ok;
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
    /* Two empty strings, not nvs_erase_key(): absence means "never
       provisioned" and would bring the sdkconfig seed back on the next boot,
       which is exactly what `wifi clear` promises not to do. */
    nvs_handle_t handle;
    esp_err_t err = nvs_open(WIFI_CREDS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "open \"%s\": %s", WIFI_CREDS_NAMESPACE, esp_err_to_name(err));
        return err;
    }
    err = nvs_set_str(handle, WIFI_CREDS_KEY_SSID, "");
    if (err == ESP_OK) {
        err = nvs_set_str(handle, WIFI_CREDS_KEY_PASS, "");
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "clear: %s", esp_err_to_name(err));
    }
    return err;
}
