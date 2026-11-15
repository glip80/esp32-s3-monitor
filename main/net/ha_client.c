#include "ha_client.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "ha";

/* The full /api/states body is a few tens of KB today and grows with every
   integration. It lives in PSRAM together with the cJSON nodes (see the hooks
   in ha_start): internal RAM is already down to ~27 KB with Wi-Fi and LVGL. */
#define HA_MAX_BODY      (192 * 1024)
#define HA_RETRY_MS      10000
#define HA_FIRST_DELAY_MS 6000

typedef struct {
    char *body;
    size_t len;
} response_t;

typedef struct {
    response_t resp;
    char url[224];
    char auth[224];
    ha_device_t *scratch; /*!< parse target, swapped in under the lock */
} task_ctx_t;

static task_ctx_t s_ctx;
static ha_device_t s_devices[HA_MAX_DEVICES];
static int s_count;
static int64_t s_last_ok_us;
static bool s_started;
static SemaphoreHandle_t s_lock;

/* ------------------------------------------------------------------------- */
/* Filtering                                                                  */
/* ------------------------------------------------------------------------- */
/*
 * "Active" means the thing is doing something a person would want to see:
 * a switch that is on, a cover that is not closed, a player that is playing,
 * a door that is open. Anything unavailable, unknown or idle is dropped, and
 * so is every domain that is housekeeping rather than a device (sun, backup,
 * update, todo, tts, select, button, person).
 */
static ha_kind_t classify(const char *domain, const char *state)
{
    if (strcmp(domain, "switch") == 0 || strcmp(domain, "light") == 0 ||
        strcmp(domain, "fan") == 0 || strcmp(domain, "input_boolean") == 0 ||
        strcmp(domain, "siren") == 0 || strcmp(domain, "humidifier") == 0) {
        return strcmp(state, "on") == 0 ? HA_KIND_LOAD : HA_KIND_NONE;
    }
    if (strcmp(domain, "cover") == 0) {
        return (strcmp(state, "open") == 0 || strcmp(state, "opening") == 0 ||
                strcmp(state, "closing") == 0)
                   ? HA_KIND_COVER
                   : HA_KIND_NONE;
    }
    if (strcmp(domain, "climate") == 0 || strcmp(domain, "water_heater") == 0) {
        return (strcmp(state, "off") == 0 || strcmp(state, "unavailable") == 0 ||
                strcmp(state, "unknown") == 0)
                   ? HA_KIND_NONE
                   : HA_KIND_CLIMATE;
    }
    if (strcmp(domain, "media_player") == 0) {
        return (strcmp(state, "playing") == 0 || strcmp(state, "paused") == 0 ||
                strcmp(state, "buffering") == 0)
                   ? HA_KIND_MEDIA
                   : HA_KIND_NONE;
    }
    if (strcmp(domain, "binary_sensor") == 0) {
        return strcmp(state, "on") == 0 ? HA_KIND_SENSOR : HA_KIND_NONE;
    }
    if (strcmp(domain, "lock") == 0) {
        return strcmp(state, "unlocked") == 0 ? HA_KIND_LOCK : HA_KIND_NONE;
    }
    if (strcmp(domain, "vacuum") == 0) {
        return (strcmp(state, "cleaning") == 0 || strcmp(state, "returning") == 0)
                   ? HA_KIND_VACUUM
                   : HA_KIND_NONE;
    }
    return HA_KIND_NONE;
}

/* Loads first, then openings, then media and climate, then sensors: the list
   reads top-down as "things I can switch", then "things that report". */
static int kind_rank(ha_kind_t kind)
{
    switch (kind) {
    case HA_KIND_LOAD:    return 0;
    case HA_KIND_COVER:   return 1;
    case HA_KIND_MEDIA:   return 2;
    case HA_KIND_CLIMATE: return 3;
    case HA_KIND_SENSOR:  return 4;
    case HA_KIND_LOCK:    return 5;
    case HA_KIND_VACUUM:  return 6;
    default:              return 7;
    }
}

static void sort_devices(ha_device_t *list, int n)
{
    for (int i = 1; i < n; i++) {
        const ha_device_t tmp = list[i];
        int j = i - 1;
        while (j >= 0 &&
               (kind_rank(list[j].kind) > kind_rank(tmp.kind) ||
                (kind_rank(list[j].kind) == kind_rank(tmp.kind) &&
                 strcasecmp(list[j].name, tmp.name) > 0))) {
            list[j + 1] = list[j];
            j--;
        }
        list[j + 1] = tmp;
    }
}

static void copy_str(char *dst, size_t len, const char *src)
{
    snprintf(dst, len, "%s", src != NULL ? src : "");
}

/* ------------------------------------------------------------------------- */
/* Parsing                                                                    */
/* ------------------------------------------------------------------------- */
static int parse_states(const char *json, size_t len, ha_device_t *out, int max)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        ESP_LOGW(TAG, "states body is not JSON (%u B)", (unsigned)len);
        return -1;
    }
    if (!cJSON_IsArray(root)) {
        ESP_LOGW(TAG, "states body is not an array");
        cJSON_Delete(root);
        return -1;
    }

    int n = 0;
    int seen = 0;
    const cJSON *state = NULL;
    cJSON_ArrayForEach(state, root) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(state, "entity_id");
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(state, "state");
        if (!cJSON_IsString(id) || !cJSON_IsString(value)) {
            continue;
        }
        seen++;

        const char *dot = strchr(id->valuestring, '.');
        if (dot == NULL || (size_t)(dot - id->valuestring) >= 24) {
            continue;
        }
        char domain[24];
        const size_t domain_len = (size_t)(dot - id->valuestring);
        memcpy(domain, id->valuestring, domain_len);
        domain[domain_len] = '\0';

        const ha_kind_t kind = classify(domain, value->valuestring);
        if (kind == HA_KIND_NONE) {
            continue;
        }
        if (n >= max) {
            ESP_LOGW(TAG, "more than %d active devices, list truncated", max);
            break;
        }

        ha_device_t *d = &out[n++];
        copy_str(d->entity_id, sizeof(d->entity_id), id->valuestring);
        copy_str(d->state, sizeof(d->state), value->valuestring);
        d->kind = kind;

        const cJSON *attrs = cJSON_GetObjectItemCaseSensitive(state, "attributes");
        const cJSON *friendly = attrs != NULL
                                    ? cJSON_GetObjectItemCaseSensitive(attrs, "friendly_name")
                                    : NULL;
        if (cJSON_IsString(friendly) && friendly->valuestring[0] != '\0') {
            copy_str(d->name, sizeof(d->name), friendly->valuestring);
        } else {
            copy_str(d->name, sizeof(d->name), id->valuestring);
        }
    }

    cJSON_Delete(root);
    sort_devices(out, n);
    ESP_LOGD(TAG, "%d of %d entities are active", n, seen);
    return n;
}

/* ------------------------------------------------------------------------- */
/* JSON allocator                                                             */
/* ------------------------------------------------------------------------- */
static void *ha_json_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

static void ha_json_free(void *ptr)
{
    heap_caps_free(ptr);
}

/* ------------------------------------------------------------------------- */
/* HTTP                                                                       */
/* ------------------------------------------------------------------------- */
static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    response_t *resp = (response_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && resp != NULL) {
        const size_t room = HA_MAX_BODY - 1 - resp->len;
        const size_t n = (size_t)evt->data_len < room ? (size_t)evt->data_len : room;
        memcpy(resp->body + resp->len, evt->data, n);
        resp->len += n;
        resp->body[resp->len] = '\0';
    }
    return ESP_OK;
}

static void ha_task(void *arg)
{
    task_ctx_t *ctx = (task_ctx_t *)arg;
    vTaskDelay(pdMS_TO_TICKS(HA_FIRST_DELAY_MS));

    while (true) {
        bool ok = false;
        ctx->resp.len = 0;
        ctx->resp.body[0] = '\0';

        esp_http_client_config_t cfg = {
            .url = ctx->url,
            .event_handler = on_http_event,
            .user_data = &ctx->resp,
            .timeout_ms = 15000,
            .crt_bundle_attach = esp_crt_bundle_attach,
        };
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (client != NULL) {
            esp_http_client_set_header(client, "Authorization", ctx->auth);
            const esp_err_t err = esp_http_client_perform(client);
            const int status = esp_http_client_get_status_code(client);
            esp_http_client_cleanup(client);

            if (err == ESP_OK && status == 200 && ctx->resp.len > 0) {
                const int n = parse_states(ctx->resp.body, ctx->resp.len, ctx->scratch,
                                           HA_MAX_DEVICES);
                if (n >= 0) {
                    ha_lock();
                    memcpy(s_devices, ctx->scratch, sizeof(ha_device_t) * (size_t)n);
                    s_count = n;
                    s_last_ok_us = esp_timer_get_time();
                    ha_unlock();
                    ok = true;
                    ESP_LOGI(TAG, "%d active device%s (%u B states)",
                             n, n == 1 ? "" : "s", (unsigned)ctx->resp.len);
                }
            } else if (status == 401 || status == 403) {
                ESP_LOGE(TAG, "token rejected (%d): check MONITOR_HA_TOKEN", status);
            } else {
                ESP_LOGW(TAG, "poll failed (err=%s status=%d) retrying in %d s",
                         esp_err_to_name(err), status, HA_RETRY_MS / 1000);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(ok ? CONFIG_MONITOR_HA_PERIOD_S * 1000 : HA_RETRY_MS));
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */
void ha_lock(void)
{
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

void ha_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

const ha_device_t *ha_devices(void)
{
    return s_devices;
}

int ha_device_count(void)
{
    return s_count;
}

int ha_age_s(void)
{
    if (s_last_ok_us == 0) {
        return -1;
    }
    return (int)((esp_timer_get_time() - s_last_ok_us) / 1000000);
}

bool ha_online(void)
{
    if (!s_started || s_last_ok_us == 0) {
        return false;
    }
    /* Two missed polls in a row is a link problem, not a slow house. */
    return ha_age_s() < CONFIG_MONITOR_HA_PERIOD_S * 3;
}

esp_err_t ha_start(void)
{
    if (s_started) {
        return ESP_OK;
    }

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    if (CONFIG_MONITOR_HA_TOKEN[0] == '\0') {
        ESP_LOGW(TAG, "no token in MONITOR_HA_TOKEN: the devices tab stays empty");
        return ESP_ERR_INVALID_STATE;
    }

    /* Every cJSON allocation from here on comes from PSRAM. The weather and
       remote polls parse in the same process, so their small bodies simply
       move to PSRAM too -- no behaviour change, no internal-RAM pressure. */
    cJSON_Hooks hooks = {.malloc_fn = ha_json_alloc, .free_fn = ha_json_free};

    snprintf(s_ctx.url, sizeof(s_ctx.url), "%s/api/states", CONFIG_MONITOR_HA_URL);
    snprintf(s_ctx.auth, sizeof(s_ctx.auth), "Bearer %s", CONFIG_MONITOR_HA_TOKEN);

    s_ctx.resp.body = heap_caps_malloc(HA_MAX_BODY, MALLOC_CAP_SPIRAM);
    s_ctx.scratch = heap_caps_malloc(sizeof(ha_device_t) * HA_MAX_DEVICES, MALLOC_CAP_SPIRAM);
    if (s_ctx.resp.body == NULL || s_ctx.scratch == NULL) {
        return ESP_ERR_NO_MEM;
    }

    cJSON_InitHooks(&hooks);

    if (xTaskCreate(ha_task, "ha_poll", 8192, &s_ctx, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;

    ESP_LOGI(TAG, "polling %s every %d s", s_ctx.url, CONFIG_MONITOR_HA_PERIOD_S);
    return ESP_OK;
}
