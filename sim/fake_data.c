/*
 * Synthetic data sources for the host simulator.
 *
 * The UI reads three stores under their own locks: monitor_metrics_* from
 * metrics.c, weather_* from net/weather.c and ha_* from net/ha_client.c. Here
 * the same functions are defined against in-memory data, so main/ui links
 * without FreeRTOS, lwIP or any network. Values are smooth and deterministic --
 * no rand() -- so a `--shot` run reproduces pixel for pixel.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "fake_data.h"
#include "ha_client.h"
#include "metrics.h"
#include "sdkconfig.h"
#include "sim.h"
#include "weather.h"

#define FAKE_HA_MAX 6

static pthread_mutex_t s_metrics_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_weather_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t s_ha_lock = PTHREAD_MUTEX_INITIALIZER;

static monitor_snapshot_t s_snapshot;
static weather_data_t s_weather;
static ha_device_t s_devices[FAKE_HA_MAX];
static int s_device_count;

static uint32_t s_epoch_ms;
static uint32_t s_last_sample_ms;
static bool s_wifi = true;
static bool s_hot;
static bool s_busy;
static bool s_paused;

/* ------------------------------------------------------------------------- */
/* Metrics                                                                    */
/* ------------------------------------------------------------------------- */
void monitor_metrics_lock(void)
{
    pthread_mutex_lock(&s_metrics_lock);
}

void monitor_metrics_unlock(void)
{
    pthread_mutex_unlock(&s_metrics_lock);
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

esp_err_t monitor_metrics_start(void)
{
    return ESP_OK; /* the simulator samples from its own tick */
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
    default:              return "";
    }
}

/* ------------------------------------------------------------------------- */
/* Weather                                                                    */
/* ------------------------------------------------------------------------- */
void weather_lock(void)
{
    pthread_mutex_lock(&s_weather_lock);
}

void weather_unlock(void)
{
    pthread_mutex_unlock(&s_weather_lock);
}

const weather_data_t *weather_get(void)
{
    return &s_weather;
}

esp_err_t weather_start(void)
{
    return ESP_OK;
}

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

/* ------------------------------------------------------------------------- */
/* Home Assistant                                                             */
/* ------------------------------------------------------------------------- */
void ha_lock(void)
{
    pthread_mutex_lock(&s_ha_lock);
}

void ha_unlock(void)
{
    pthread_mutex_unlock(&s_ha_lock);
}

const ha_device_t *ha_devices(void)
{
    return s_devices;
}

int ha_device_count(void)
{
    return s_device_count;
}

int ha_age_s(void)
{
    return 4;
}

bool ha_online(void)
{
    return true;
}

esp_err_t ha_start(void)
{
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* Scenario                                                                   */
/* ------------------------------------------------------------------------- */
static void set_device(int i, const char *entity, const char *name, const char *state, ha_kind_t kind)
{
    snprintf(s_devices[i].entity_id, sizeof(s_devices[i].entity_id), "%s", entity);
    snprintf(s_devices[i].name, sizeof(s_devices[i].name), "%s", name);
    snprintf(s_devices[i].state, sizeof(s_devices[i].state), "%s", state);
    s_devices[i].kind = kind;
    s_devices[i].available = true;
    s_devices[i].active = (strcmp(state, "off") != 0 && strcmp(state, "closed") != 0 &&
                           strcmp(state, "idle") != 0 && strcmp(state, "locked") != 0);
}

int ha_active_count(void)
{
    int n = 0;
    for (int i = 0; i < s_device_count; i++) {
        if (s_devices[i].active) {
            n++;
        }
    }
    return n;
}

esp_err_t ha_call(const char *entity_id, const char *service)
{
    if (entity_id == NULL || service == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < s_device_count; i++) {
        ha_device_t *d = &s_devices[i];
        if (strcmp(d->entity_id, entity_id) != 0) {
            continue;
        }
        const bool off = strstr(service, "off") != NULL || strstr(service, "close") != NULL ||
                         strstr(service, "stop") != NULL || strstr(service, "lock") != NULL;
        const char *state = off ? "off" : "on";
        if (d->kind == HA_KIND_COVER) {
            state = off ? "closed" : "open";
        } else if (d->kind == HA_KIND_MEDIA) {
            state = off ? "idle" : "playing";
        }
        snprintf(d->state, sizeof(d->state), "%s", state);
        d->active = !off;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

void fake_data_init(uint32_t now_ms)
{
    s_epoch_ms = now_ms;
    s_last_sample_ms = now_ms;

    s_snapshot.wifi_connected = true;
    snprintf(s_snapshot.ip, sizeof(s_snapshot.ip), "192.168.1.42");
    snprintf(s_snapshot.remote_host, sizeof(s_snapshot.remote_host), "nas:9100");

    weather_lock();
    s_weather.valid = true;
    s_weather.temp_c = 24.6f;
    s_weather.tmax_c = 29.4f;
    s_weather.tmin_c = 19.8f;
    s_weather.humidity = 61;
    s_weather.wind_kmh = 12.4f;
    s_weather.code = 2;
    s_weather.hourly_count = WEATHER_HOURS;
    snprintf(s_weather.label, sizeof(s_weather.label), "%s", CONFIG_MONITOR_WEATHER_LABEL);
    weather_unlock();

    ha_lock();
    s_device_count = 4;
    set_device(0, "switch.boiler", "Boiler", "on", HA_KIND_CLIMATE);
    set_device(1, "light.desk", "Desk lamp", "on", HA_KIND_LOAD);
    set_device(2, "cover.garage", "Garage door", "open", HA_KIND_COVER);
    set_device(3, "media_player.tv", "Living room TV", "playing", HA_KIND_MEDIA);
    ha_unlock();

    fake_data_preset(0);
}

void fake_data_preset(int preset)
{
    switch (preset) {
    case 1: /* hot afternoon, internal heap squeezed */
        s_hot = true;
        s_busy = false;
        break;
    case 2: /* link lost: RSSI and weather go stale */
        s_hot = false;
        s_busy = false;
        s_wifi = false;
        break;
    case 3: /* house doing things, weather turns */
        s_hot = false;
        s_busy = true;
        s_wifi = true;
        break;
    default:
        s_hot = false;
        s_busy = false;
        s_wifi = true;
        break;
    }

    ha_lock();
    s_device_count = s_busy ? FAKE_HA_MAX : 4;
    if (s_busy) {
        set_device(4, "lock.front", "Front door", "unlocked", HA_KIND_LOCK);
        set_device(5, "vacuum.robot", "Robot vacuum", "cleaning", HA_KIND_VACUUM);
    }
    ha_unlock();

    weather_lock();
    s_weather.code = s_busy ? 61 : 2;
    if (s_busy) {
        s_weather.temp_c = 21.2f;
        s_weather.humidity = 84;
        s_weather.wind_kmh = 26.0f;
    } else {
        s_weather.temp_c = 24.6f;
        s_weather.humidity = 61;
        s_weather.wind_kmh = 12.4f;
    }
    weather_unlock();

    monitor_metrics_lock();
    s_snapshot.wifi_connected = s_wifi;
    monitor_metrics_unlock();
}

void fake_data_toggle_wifi(void)
{
    s_wifi = !s_wifi;
    monitor_metrics_lock();
    s_snapshot.wifi_connected = s_wifi;
    monitor_metrics_unlock();
}

void fake_data_toggle_pause(void)
{
    s_paused = !s_paused;
}

void fake_data_tick(uint32_t now_ms)
{
    if (s_paused) {
        return;
    }

    const float t = (float)(now_ms - s_epoch_ms) / 1000.0f;

    monitor_metrics_lock();
    s_snapshot.now[METRIC_SOC_TEMP] = 44.5f + 2.5f * sinf(t / 23.0f) + (s_hot ? 14.0f : 0.0f);
    s_snapshot.now[METRIC_HEAP] = (s_hot ? 19.0f : 27.0f) + 1.2f * sinf(t / 7.0f);
    s_snapshot.now[METRIC_PSRAM] = 13400.0f + 260.0f * sinf(t / 31.0f);
    s_snapshot.now[METRIC_RSSI] = s_wifi ? -54.0f + 6.0f * sinf(t / 11.0f) : -127.0f;
    s_snapshot.now[METRIC_UPTIME] = t;
    s_snapshot.now[METRIC_REMOTE] = 42.5f + 3.0f * sinf(t / 17.0f);

    s_snapshot.valid[METRIC_SOC_TEMP] = true;
    s_snapshot.valid[METRIC_HEAP] = true;
    s_snapshot.valid[METRIC_PSRAM] = true;
    s_snapshot.valid[METRIC_RSSI] = s_wifi;
    s_snapshot.valid[METRIC_UPTIME] = true;
    s_snapshot.valid[METRIC_REMOTE] = true;
    s_snapshot.wifi_connected = s_wifi;
    s_snapshot.uptime_s = (uint32_t)t;

    /* One history sample per simulated second, like the panel's sampler. */
    while (now_ms - s_last_sample_ms >= 1000u) {
        s_last_sample_ms += 1000u;
        for (int id = 0; id < METRIC_COUNT; id++) {
            s_snapshot.history[id][s_snapshot.history_head] = s_snapshot.now[id];
        }
        s_snapshot.history_head = (uint16_t)((s_snapshot.history_head + 1) % MONITOR_HISTORY_LEN);
        if (s_snapshot.history_count < MONITOR_HISTORY_LEN) {
            s_snapshot.history_count++;
        }
    }
    monitor_metrics_unlock();

    weather_lock();
    s_weather.temp_c = (s_busy ? 21.2f : 24.6f) + 0.6f * sinf(t / 97.0f);
    for (int i = 0; i < WEATHER_HOURS; i++) {
        const float hour = (float)i;
        s_weather.hourly[i] = 20.0f + 6.0f * sinf((hour - 6.0f) / 24.0f * 6.2831853f);
    }
    weather_unlock();
}
