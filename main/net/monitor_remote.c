/*
 * Optional HTTP JSON source.
 *
 * The dashboard is useful without it, so everything here is best-effort: a
 * failed poll publishes "no value" and the card greys out instead of blocking.
 */
#include "monitor_remote.h"

#include <string.h>

#include "cJSON.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "metrics.h"

static const char *TAG = "remote";

#define REMOTE_MAX_BODY 4096

typedef struct {
    char body[REMOTE_MAX_BODY];
    size_t len;
} response_t;

static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    response_t *resp = (response_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && resp != NULL) {
        size_t room = sizeof(resp->body) - 1 - resp->len;
        size_t n = (evt->data_len < (int)room) ? (size_t)evt->data_len : room;
        memcpy(resp->body + resp->len, evt->data, n);
        resp->len += n;
        resp->body[resp->len] = '\0';
    }
    return ESP_OK;
}

/* Pull the first number found under key, tolerating a nested object one level
   deep ({"host":{"cpu":12.3}}), which is what most exporters produce. */
static bool extract_number(const cJSON *root, const char *key, double *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsNumber(item)) {
        *out = item->valuedouble;
        return true;
    }

    const cJSON *child = NULL;
    cJSON_ArrayForEach(child, root) {
        if (cJSON_IsObject(child)) {
            const cJSON *nested = cJSON_GetObjectItemCaseSensitive(child, key);
            if (cJSON_IsNumber(nested)) {
                *out = nested->valuedouble;
                return true;
            }
        }
    }
    return false;
}

static void remote_task(void *arg)
{
    (void)arg;
    static response_t resp; /* 4 KB: too big for this task's stack */

    const char *label = CONFIG_MONITOR_REMOTE_KEY;
    while (true) {
        resp.len = 0;
        resp.body[0] = '\0';

        esp_http_client_config_t cfg = {
            .url = CONFIG_MONITOR_REMOTE_URL,
            .event_handler = on_http_event,
            .user_data = &resp,
            .timeout_ms = 5000,
            .crt_bundle_attach = NULL,
        };
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (client == NULL) {
            monitor_metrics_set_remote(0.0f, false, label);
            vTaskDelay(pdMS_TO_TICKS(CONFIG_MONITOR_REMOTE_PERIOD_S * 1000));
            continue;
        }

        const esp_err_t err = esp_http_client_perform(client);
        const int status = esp_http_client_get_status_code(client);
        esp_http_client_cleanup(client);

        if (err != ESP_OK || status != 200 || resp.len == 0) {
            ESP_LOGW(TAG, "poll failed (err=%s status=%d)", esp_err_to_name(err), status);
            monitor_metrics_set_remote(0.0f, false, label);
        } else {
            cJSON *root = cJSON_Parse(resp.body);
            double value = 0.0;
            if (root != NULL && extract_number(root, CONFIG_MONITOR_REMOTE_KEY, &value)) {
                monitor_metrics_set_remote((float)value, true, label);
            } else {
                monitor_metrics_set_remote(0.0f, false, label);
                ESP_LOGW(TAG, "no numeric \"%s\" in response", CONFIG_MONITOR_REMOTE_KEY);
            }
            cJSON_Delete(root);
        }

        vTaskDelay(pdMS_TO_TICKS(CONFIG_MONITOR_REMOTE_PERIOD_S * 1000));
    }
}

esp_err_t monitor_remote_start(void)
{
    if (strlen(CONFIG_MONITOR_REMOTE_URL) == 0) {
        ESP_LOGI(TAG, "no remote URL configured");
        return ESP_ERR_INVALID_STATE;
    }

    if (xTaskCreate(remote_task, "remote", 4096, NULL, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "polling %s every %d s for \"%s\"",
             CONFIG_MONITOR_REMOTE_URL, CONFIG_MONITOR_REMOTE_PERIOD_S, CONFIG_MONITOR_REMOTE_KEY);
    return ESP_OK;
}
