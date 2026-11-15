#include "metrics.h"

#include <stdio.h>
#include <string.h>

#include "driver/temperature_sensor.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "metrics";

static monitor_snapshot_t s_snapshot;
static SemaphoreHandle_t s_lock;
static temperature_sensor_handle_t s_temp_sensor;

/* ------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* ------------------------------------------------------------------------- */
static void refresh_network_fields(monitor_snapshot_t *s)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        s->wifi_connected = true;
        s->now[METRIC_RSSI] = ap.rssi;
        s->valid[METRIC_RSSI] = true;
    } else {
        s->wifi_connected = false;
        s->valid[METRIC_RSSI] = false;
    }

    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif != NULL) {
        esp_netif_ip_info_t ip_info;
        if (esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
            snprintf(s->ip, sizeof(s->ip), IPSTR, IP2STR(&ip_info.ip));
        }
    }
}

static void push_history(monitor_snapshot_t *s, metric_id_t id)
{
    s->history[id][s->history_head] = s->now[id];
}

/* ------------------------------------------------------------------------- */
/* Sampler                                                                    */
/* ------------------------------------------------------------------------- */
static void sampler_task(void *arg)
{
    (void)arg;
    const TickType_t period = pdMS_TO_TICKS(MONITOR_SAMPLE_PERIOD_MS);
    TickType_t last_wake = xTaskGetTickCount();

    while (true) {
        float celsius = 0.0f;
        const bool have_temp = (s_temp_sensor != NULL) &&
                               (temperature_sensor_get_celsius(s_temp_sensor, &celsius) == ESP_OK);

        monitor_metrics_lock();

        s_snapshot.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
        s_snapshot.now[METRIC_UPTIME] = (float)s_snapshot.uptime_s;
        s_snapshot.valid[METRIC_UPTIME] = true;

        if (have_temp) {
            s_snapshot.now[METRIC_SOC_TEMP] = celsius;
            s_snapshot.valid[METRIC_SOC_TEMP] = true;
        }

        const size_t heap_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        s_snapshot.now[METRIC_HEAP] = (float)heap_free / 1024.0f;
        s_snapshot.valid[METRIC_HEAP] = true;

        const size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        if (psram_free > 0) {
            s_snapshot.now[METRIC_PSRAM] = (float)psram_free / 1024.0f;
            s_snapshot.valid[METRIC_PSRAM] = true;
        }

        refresh_network_fields(&s_snapshot);

        for (int id = 0; id < METRIC_COUNT; id++) {
            push_history(&s_snapshot, (metric_id_t)id);
        }
        s_snapshot.history_head = (uint16_t)((s_snapshot.history_head + 1) % MONITOR_HISTORY_LEN);
        if (s_snapshot.history_count < MONITOR_HISTORY_LEN) {
            s_snapshot.history_count++;
        }

        monitor_metrics_unlock();

        vTaskDelayUntil(&last_wake, period);
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */
void monitor_metrics_lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

void monitor_metrics_unlock(void)
{
    xSemaphoreGive(s_lock);
}

const monitor_snapshot_t *monitor_metrics_snapshot(void)
{
    return &s_snapshot;
}

uint16_t monitor_metrics_history(metric_id_t id, float *out, uint16_t max)
{
    if (id >= METRIC_COUNT || out == NULL || max == 0) {
        return 0;
    }

    uint16_t n = 0;
    monitor_metrics_lock();
    const uint16_t count = s_snapshot.history_count;
    const uint16_t head = s_snapshot.history_head;
    /* Oldest sample sits at head when the ring is full, at 0 otherwise. */
    const uint16_t start = (count == MONITOR_HISTORY_LEN) ? head : 0;
    for (uint16_t i = 0; i < count && n < max; i++) {
        out[n++] = s_snapshot.history[id][(start + i) % MONITOR_HISTORY_LEN];
    }
    monitor_metrics_unlock();
    return n;
}

void monitor_metrics_set_remote(float value, bool valid, const char *label)
{
    monitor_metrics_lock();
    s_snapshot.now[METRIC_REMOTE] = value;
    s_snapshot.valid[METRIC_REMOTE] = valid;
    if (label != NULL) {
        snprintf(s_snapshot.remote_host, sizeof(s_snapshot.remote_host), "%s", label);
    }
    monitor_metrics_unlock();
}

const char *monitor_metric_name(metric_id_t id)
{
    switch (id) {
    case METRIC_SOC_TEMP: return "SOC";
    case METRIC_HEAP:     return "HEAP";
    case METRIC_PSRAM:    return "PSRAM";
    case METRIC_RSSI:     return "WIFI SIGNAL";
    case METRIC_UPTIME:   return "UPTIME";
    case METRIC_REMOTE:   return "REMOTE";
    default:              return "?";
    }
}

const char *monitor_metric_unit(metric_id_t id)
{
    switch (id) {
    case METRIC_SOC_TEMP: return "\u00b0C";
    case METRIC_HEAP:     return "KiB";
    case METRIC_PSRAM:    return "KiB";
    case METRIC_RSSI:     return "dBm";
    case METRIC_UPTIME:   return "";
    case METRIC_REMOTE:   return "";
    default:              return "";
    }
}

esp_err_t monitor_metrics_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /* The SoC sensor is optional: some boards report garbage rather than
       failing, and the UI copes with a missing value. */
    temperature_sensor_config_t tsens_cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&tsens_cfg, &s_temp_sensor) == ESP_OK) {
        if (temperature_sensor_enable(s_temp_sensor) != ESP_OK) {
            ESP_LOGW(TAG, "SoC temperature sensor unavailable");
            temperature_sensor_uninstall(s_temp_sensor);
            s_temp_sensor = NULL;
        }
    } else {
        s_temp_sensor = NULL;
    }

    snprintf(s_snapshot.remote_host, sizeof(s_snapshot.remote_host), "unset");

    if (xTaskCreate(sampler_task, "metrics", 4096, NULL, 4, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "sampler running every %d ms", MONITOR_SAMPLE_PERIOD_MS);
    return ESP_OK;
}
