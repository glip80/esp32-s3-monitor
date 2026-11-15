#include "weather.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "weather";

#define WEATHER_MAX_BODY 6144

typedef struct {
    char *body;
    size_t len;
} response_t;

static weather_data_t s_weather;
static SemaphoreHandle_t s_lock;

typedef struct {
    response_t resp;
} task_ctx_t;

/* ------------------------------------------------------------------------- */
/* Parsing                                                                    */
/* ------------------------------------------------------------------------- */
const char *weather_condition_text(int code)
{
    if (code == 0) return "Clear";
    if (code == 1) return "Mainly clear";
    if (code == 2) return "Partly cloudy";
    if (code == 3) return "Overcast";
    if (code == 45 || code == 48) return "Fog";
    if (code >= 51 && code <= 57) return "Drizzle";
    if (code >= 61 && code <= 67) return "Rain";
    if (code >= 71 && code <= 77) return "Snow";
    if (code >= 80 && code <= 82) return "Showers";
    if (code == 85 || code == 86) return "Snow showers";
    if (code == 95) return "Thunderstorm";
    if (code >= 96 && code <= 99) return "Thunder + hail";
    return "Unknown";
}

static float number_at(const cJSON *object, const char *key, int index, float fallback)
{
    const cJSON *array = cJSON_GetObjectItemCaseSensitive(object, key);
    const cJSON *item = cJSON_IsArray(array) ? cJSON_GetArrayItem(array, index) : NULL;
    return cJSON_IsNumber(item) ? (float)item->valuedouble : fallback;
}

static void parse_into(weather_data_t *out, const char *json)
{
    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGW(TAG, "response is not JSON");
        return;
    }

    const cJSON *current = cJSON_GetObjectItemCaseSensitive(root, "current");
    const cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    const cJSON *hourly = cJSON_GetObjectItemCaseSensitive(root, "hourly");
    if (!cJSON_IsObject(current)) {
        ESP_LOGW(TAG, "no \"current\" block");
        cJSON_Delete(root);
        return;
    }

    const cJSON *temp = cJSON_GetObjectItemCaseSensitive(current, "temperature_2m");
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(current, "weather_code");
    const cJSON *hum = cJSON_GetObjectItemCaseSensitive(current, "relative_humidity_2m");
    const cJSON *wind = cJSON_GetObjectItemCaseSensitive(current, "wind_speed_10m");

    out->temp_c = cJSON_IsNumber(temp) ? (float)temp->valuedouble : 0.0f;
    out->code = cJSON_IsNumber(code) ? code->valueint : -1;
    out->humidity = cJSON_IsNumber(hum) ? hum->valueint : 0;
    out->wind_kmh = cJSON_IsNumber(wind) ? (float)wind->valuedouble : 0.0f;

    out->tmax_c = number_at(daily, "temperature_2m_max", 0, out->temp_c);
    out->tmin_c = number_at(daily, "temperature_2m_min", 0, out->temp_c);

    out->hourly_count = 0;
    if (cJSON_IsObject(hourly)) {
        const cJSON *temps = cJSON_GetObjectItemCaseSensitive(hourly, "temperature_2m");
        if (cJSON_IsArray(temps)) {
            const int n = cJSON_GetArraySize(temps);
            for (int i = 0; i < n && i < WEATHER_HOURS; i++) {
                const cJSON *v = cJSON_GetArrayItem(temps, i);
                if (cJSON_IsNumber(v)) {
                    out->hourly[out->hourly_count++] = (float)v->valuedouble;
                }
            }
        }
    }

    out->valid = true;
    ESP_LOGI(TAG, "%.1f C, code %d (%s), %.0f%%, wind %.0f km/h, today %.0f/%.0f, %d hourly",
             out->temp_c, out->code, weather_condition_text(out->code),
             (double)out->humidity, (double)out->wind_kmh,
             (double)out->tmax_c, (double)out->tmin_c, out->hourly_count);

    cJSON_Delete(root);
}

/* ------------------------------------------------------------------------- */
/* HTTP                                                                       */
/* ------------------------------------------------------------------------- */
static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    response_t *resp = (response_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && resp != NULL) {
        const size_t room = WEATHER_MAX_BODY - 1 - resp->len;
        const size_t n = (size_t)evt->data_len < room ? (size_t)evt->data_len : room;
        memcpy(resp->body + resp->len, evt->data, n);
        resp->len += n;
        resp->body[resp->len] = '\0';
    }
    return ESP_OK;
}

/* Poll failures must not cost a full period: the first attempt usually runs
   before Wi-Fi has an address, and a TLS hiccup clears itself in seconds. */
#define WEATHER_RETRY_MS 15000
#define WEATHER_FIRST_DELAY_MS 5000

static void weather_task(void *arg)
{
    task_ctx_t *ctx = (task_ctx_t *)arg;
    vTaskDelay(pdMS_TO_TICKS(WEATHER_FIRST_DELAY_MS));

    while (true) {
        bool ok = false;
        char url[320];
        snprintf(url, sizeof(url),
                 "http://api.open-meteo.com/v1/forecast"
                 "?latitude=%s&longitude=%s"
                 "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m"
                 "&daily=temperature_2m_max,temperature_2m_min"
                 "&hourly=temperature_2m&forecast_hours=%d"
                 "&timezone=%s", /* plain HTTP: the HTTPS handshake fails against
                                    this build's cert bundle, and the feed is public. */
                 CONFIG_MONITOR_WEATHER_LAT, CONFIG_MONITOR_WEATHER_LON,
                 WEATHER_HOURS, CONFIG_MONITOR_WEATHER_TZ);

        ctx->resp.len = 0;
        ctx->resp.body[0] = '\0';

        esp_http_client_config_t cfg = {
            .url = url,
            .event_handler = on_http_event,
            .user_data = &ctx->resp,
            .timeout_ms = 10000,
            .crt_bundle_attach = esp_crt_bundle_attach,
        };
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (client != NULL) {
            const esp_err_t err = esp_http_client_perform(client);
            const int status = esp_http_client_get_status_code(client);
            const int tls_err = esp_http_client_get_errno(client); /* before cleanup */
            esp_http_client_cleanup(client);

            if (err == ESP_OK && status == 200 && ctx->resp.len > 0) {
                weather_lock();
                parse_into(&s_weather, ctx->resp.body);
                weather_unlock();
                ok = true;
            } else {
                ESP_LOGW(TAG, "poll failed (err=%s status=%d tls=%d) retrying in %d s",
                         esp_err_to_name(err), status,
                         tls_err, WEATHER_RETRY_MS / 1000);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(ok ? CONFIG_MONITOR_WEATHER_PERIOD_S * 1000 : WEATHER_RETRY_MS));
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */
void weather_lock(void)
{
    /* The UI timer starts before this module: the first repaint can arrive
       between ui_dashboard_create() and weather_start(), when the mutex does
       not exist yet. A NULL handle must not be a crash. */
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

void weather_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

const weather_data_t *weather_get(void)
{
    return &s_weather;
}

esp_err_t weather_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    snprintf(s_weather.label, sizeof(s_weather.label), "%s", CONFIG_MONITOR_WEATHER_LABEL);

    static task_ctx_t ctx;
    ctx.resp.body = heap_caps_malloc(WEATHER_MAX_BODY, MALLOC_CAP_SPIRAM);
    if (ctx.resp.body == NULL) {
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(weather_task, "weather", 8192, &ctx, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "polling %s (%.4s,%.4s) every %d s", CONFIG_MONITOR_WEATHER_LABEL,
             CONFIG_MONITOR_WEATHER_LAT, CONFIG_MONITOR_WEATHER_LON,
             CONFIG_MONITOR_WEATHER_PERIOD_S);
    return ESP_OK;
}
