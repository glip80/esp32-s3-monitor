#include "ha_client.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "app_creds.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "ha";

/* The full /api/states body is a few tens of KB today and grows with every
   integration. It lives in PSRAM together with the cJSON nodes (json_psram_init
   in main.c installs the hooks): internal RAM is already down to ~27 KB with
   Wi-Fi and LVGL. */
#define HA_MAX_BODY      (192 * 1024)
#define HA_RETRY_MS      10000
#define HA_FIRST_DELAY_MS 6000
#define HA_QUEUE_LEN     4
#define HA_SERVICE_LEN   24

typedef struct {
    char *body;
    size_t len;
} response_t;

typedef struct {
    char entity_id[HA_ID_LEN];
    char service[HA_SERVICE_LEN];
} ha_action_t;

typedef struct {
    response_t resp;
    char base[192]; /*!< MONITOR_HA_URL without the trailing slash    */
    char url[224];  /*!< base + /api/states                          */
    char auth[APP_CRED_MAX_LEN + sizeof("Bearer ")];
    ha_device_t *scratch; /*!< parse target, swapped in under the lock */
} task_ctx_t;

/* The header must hold the longest token the console/NVS pipeline accepts, or
   a valid 217-255 byte token would be read and then rejected at request time. */
_Static_assert(sizeof(((task_ctx_t *)0)->auth) >= 255 + sizeof("Bearer "),
               "ha auth buffer must hold a full-length NVS token");

static task_ctx_t s_ctx;
static ha_device_t s_devices[HA_MAX_DEVICES];
static int s_count;
static int s_active;
static int64_t s_last_ok_us;
static bool s_started;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;

/* Taps wait here for the poll task: four slots is more than a finger can
   produce before the next state read, and a fixed array keeps the UI task from
   allocating on every touch. */
static ha_action_t s_queue[HA_QUEUE_LEN];
static int s_queue_head;
static int s_queue_len;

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
/*
 * What kind of device the entity is. Unlike the first version this keeps idle
 * and offline entities as well: the devices tab now shows the whole house, with
 * the active half lit and the rest dimmed, so "off" is a state to draw, not a
 * reason to drop the row.
 */
static ha_kind_t classify(const char *domain)
{
    if (strcmp(domain, "switch") == 0 || strcmp(domain, "light") == 0 ||
        strcmp(domain, "fan") == 0 || strcmp(domain, "input_boolean") == 0 ||
        strcmp(domain, "siren") == 0 || strcmp(domain, "humidifier") == 0) {
        return HA_KIND_LOAD;
    }
    if (strcmp(domain, "cover") == 0) {
        return HA_KIND_COVER;
    }
    if (strcmp(domain, "climate") == 0 || strcmp(domain, "water_heater") == 0) {
        return HA_KIND_CLIMATE;
    }
    if (strcmp(domain, "media_player") == 0) {
        return HA_KIND_MEDIA;
    }
    if (strcmp(domain, "binary_sensor") == 0) {
        return HA_KIND_SENSOR;
    }
    if (strcmp(domain, "lock") == 0) {
        return HA_KIND_LOCK;
    }
    if (strcmp(domain, "vacuum") == 0) {
        return HA_KIND_VACUUM;
    }
    return HA_KIND_NONE;
}

static bool state_available(const char *state)
{
    return strcmp(state, "unavailable") != 0 && strcmp(state, "unknown") != 0;
}

/* "Active" means a person would want to see it lit: a switch that is on, a
   cover that is not closed, a player that is playing, a door that is open. */
static bool is_active(ha_kind_t kind, const char *state)
{
    switch (kind) {
    case HA_KIND_LOAD:
        return strcmp(state, "on") == 0;
    case HA_KIND_COVER:
        return strcmp(state, "open") == 0 || strcmp(state, "opening") == 0 ||
               strcmp(state, "closing") == 0;
    case HA_KIND_CLIMATE:
        return strcmp(state, "off") != 0;
    case HA_KIND_MEDIA:
        return strcmp(state, "playing") == 0 || strcmp(state, "paused") == 0 ||
               strcmp(state, "buffering") == 0;
    case HA_KIND_SENSOR:
        return strcmp(state, "on") == 0;
    case HA_KIND_LOCK:
        return strcmp(state, "unlocked") == 0;
    case HA_KIND_VACUUM:
        return strcmp(state, "cleaning") == 0 || strcmp(state, "returning") == 0;
    default:
        return false;
    }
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

static int state_rank(const ha_device_t *d)
{
    if (!d->available) {
        return 2;
    }
    return d->active ? 0 : 1;
}

/* Lit devices first, then idle ones, then the ones that stopped reporting;
   inside a band the same loads -> openings -> media -> climate order. */
static void sort_devices(ha_device_t *list, int n)
{
    for (int i = 1; i < n; i++) {
        const ha_device_t tmp = list[i];
        int j = i - 1;
        while (j >= 0 &&
               (state_rank(&list[j]) > state_rank(&tmp) ||
                (state_rank(&list[j]) == state_rank(&tmp) &&
                 (kind_rank(list[j].kind) > kind_rank(tmp.kind) ||
                  (kind_rank(list[j].kind) == kind_rank(tmp.kind) &&
                   strcasecmp(list[j].name, tmp.name) > 0))))) {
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

/*
 * Housekeeping entities carry the same states as devices: a Tuya child lock is
 * a switch that is usually on, a display update is a binary sensor that reads
 * on, the curtain module exposes its backlight. /api/states does not send
 * entity_category, so the entity id suffix is the reliable signal that the
 * thing is a setting rather than a device.
 */
static bool is_housekeeping(const char *entity_id)
{
    static const char *const suffix[] = {
        "_child_lock", "_backlight", "_update", "_pre_release", "_do_not_disturb",
    };
    const size_t len = strlen(entity_id);
    for (size_t i = 0; i < sizeof(suffix) / sizeof(suffix[0]); i++) {
        const size_t n = strlen(suffix[i]);
        if (len > n && strcmp(entity_id + len - n, suffix[i]) == 0) {
            return true;
        }
    }
    return false;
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

        if (is_housekeeping(id->valuestring)) {
            continue;
        }

        const char *dot = strchr(id->valuestring, '.');
        if (dot == NULL || (size_t)(dot - id->valuestring) >= HA_DOMAIN_LEN) {
            continue;
        }
        char domain[HA_DOMAIN_LEN];
        const size_t domain_len = (size_t)(dot - id->valuestring);
        memcpy(domain, id->valuestring, domain_len);
        domain[domain_len] = '\0';

        const ha_kind_t kind = classify(domain);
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
        copy_str(d->domain, sizeof(d->domain), domain);
        d->kind = kind;
        d->available = state_available(value->valuestring);
        d->active = d->available && is_active(kind, value->valuestring);

        const cJSON *attrs = cJSON_GetObjectItemCaseSensitive(state, "attributes");
        const cJSON *friendly = attrs != NULL
                                    ? cJSON_GetObjectItemCaseSensitive(attrs, "friendly_name")
                                    : NULL;
        if (cJSON_IsString(friendly) && friendly->valuestring[0] != '\0') {
            copy_str(d->name, sizeof(d->name), friendly->valuestring);
        } else {
            copy_str(d->name, sizeof(d->name), id->valuestring);
        }

        const cJSON *klass = attrs != NULL
                                 ? cJSON_GetObjectItemCaseSensitive(attrs, "device_class")
                                 : NULL;
        if (cJSON_IsString(klass)) {
            copy_str(d->device_class, sizeof(d->device_class), klass->valuestring);
        }
    }

    cJSON_Delete(root);
    sort_devices(out, n);
    ESP_LOGD(TAG, "%d of %d entities are active", n, seen);
    return n;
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

/* The token is a runtime credential, not a Kconfig string: read it from NVS for
   each request so `secret ha-token ...` sent while the panel is running takes
   effect immediately. The local copy is wiped on every path, success or not. */
static bool refresh_auth(void)
{
    char token[APP_CRED_MAX_LEN + 1] = {0};
    bool ok = false;
    if (app_creds_get(APP_CRED_HA_TOKEN, token, sizeof(token))) {
        const size_t len = strlen(token);
        if (len + sizeof("Bearer ") <= sizeof(s_ctx.auth)) {
            snprintf(s_ctx.auth, sizeof(s_ctx.auth), "Bearer %s", token);
            ok = true;
        } else {
            s_ctx.auth[0] = '\0';
            ESP_LOGE(TAG, "ha-token is %u chars, the header buffer holds %u",
                     (unsigned)len,
                     (unsigned)(sizeof(s_ctx.auth) - sizeof("Bearer ")));
        }
    } else {
        s_ctx.auth[0] = '\0';
    }
    memset(token, 0, sizeof(token));
    return ok;
}

static bool poll_once(task_ctx_t *ctx)
{
    ctx->resp.len = 0;
    ctx->resp.body[0] = '\0';

    if (!refresh_auth()) {
        ESP_LOGW(TAG, "no ha-token credential: skipping poll");
        return false;
    }

    esp_http_client_config_t cfg = {
        .url = ctx->url,
        .event_handler = on_http_event,
        .user_data = &ctx->resp,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return false;
    }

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
            s_active = 0;
            for (int i = 0; i < n; i++) {
                if (s_devices[i].active) {
                    s_active++;
                }
            }
            const int active = s_active;
            s_last_ok_us = esp_timer_get_time();
            ha_unlock();
            ESP_LOGI(TAG, "%d device%s, %d active (%u B states)",
                     n, n == 1 ? "" : "s", active, (unsigned)ctx->resp.len);
            return true;
        }
        return false;
    }

    if (status == 401 || status == 403) {
        ESP_LOGE(TAG, "token rejected (%d): check ha-token on the console", status);
    } else {
        ESP_LOGW(TAG, "poll failed (err=%s status=%d) retrying in %d s",
                 esp_err_to_name(err), status, HA_RETRY_MS / 1000);
    }
    return false;
}

/*
 * One service call. The domain comes from the entity id, so the UI only names
 * the action ("turn_off", "open_cover", "media_pause"). The reply is a list of
 * changed states; it is smaller than /api/states and immediately stale, so it
 * is discarded and the poll that follows reads the truth.
 */
static void post_service(task_ctx_t *ctx, const ha_action_t *action)
{
    const char *dot = strchr(action->entity_id, '.');
    if (dot == NULL) {
        return;
    }
    if (!refresh_auth()) {
        ESP_LOGW(TAG, "no ha-token credential: %s dropped", action->entity_id);
        return;
    }

    char url[256];
    snprintf(url, sizeof(url), "%s/api/services/%.*s/%s", ctx->base,
             (int)(dot - action->entity_id), action->entity_id, action->service);

    char body[96];
    snprintf(body, sizeof(body), "{\"entity_id\":\"%s\"}", action->entity_id);

    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 8000,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return;
    }

    esp_http_client_set_header(client, "Authorization", ctx->auth);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_post_field(client, body, (int)strlen(body));
    const esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err == ESP_OK && status >= 200 && status < 300) {
        ESP_LOGI(TAG, "%s %s -> %d", action->entity_id, action->service, status);
    } else {
        ESP_LOGW(TAG, "%s %s failed (err=%s status=%d)", action->entity_id,
                 action->service, esp_err_to_name(err), status);
    }
}

static void drain_actions(task_ctx_t *ctx)
{
    while (true) {
        ha_action_t action;
        ha_lock();
        if (s_queue_len == 0) {
            ha_unlock();
            return;
        }
        action = s_queue[s_queue_head];
        s_queue_head = (s_queue_head + 1) % HA_QUEUE_LEN;
        s_queue_len--;
        ha_unlock();

        post_service(ctx, &action);
    }
}

static void ha_task(void *arg)
{
    task_ctx_t *ctx = (task_ctx_t *)arg;
    vTaskDelay(pdMS_TO_TICKS(HA_FIRST_DELAY_MS));

    while (true) {
        /* A tap wakes the task early: run the call, then read the states again
           so the tile shows the result without waiting a whole period. */
        drain_actions(ctx);
        const bool ok = poll_once(ctx);
        ulTaskNotifyTake(pdTRUE,
                         pdMS_TO_TICKS(ok ? CONFIG_MONITOR_HA_PERIOD_S * 1000 : HA_RETRY_MS));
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

int ha_active_count(void)
{
    return s_active;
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

    /* The URL is a compile-time Kconfig string; the token is an NVS credential.
       Say so once and stay quiet, like remote, macpoll and cam, instead of
       polling an empty host forever. */
    if (CONFIG_MONITOR_HA_URL[0] == '\0') {
        ESP_LOGW(TAG, "no MONITOR_HA_URL: the devices tab stays empty");
        return ESP_ERR_INVALID_STATE;
    }
    if (!refresh_auth()) {
        ESP_LOGW(TAG, "no ha-token credential: the devices tab stays empty");
        return ESP_ERR_INVALID_STATE;
    }

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    snprintf(s_ctx.base, sizeof(s_ctx.base), "%s", CONFIG_MONITOR_HA_URL);
    size_t base_len = strlen(s_ctx.base);
    while (base_len > 0 && s_ctx.base[base_len - 1] == '/') {
        s_ctx.base[--base_len] = '\0'; /* one slash in the built URLs, never two */
    }
    snprintf(s_ctx.url, sizeof(s_ctx.url), "%s/api/states", s_ctx.base);

    s_ctx.resp.body = heap_caps_malloc(HA_MAX_BODY, MALLOC_CAP_SPIRAM);
    s_ctx.scratch = heap_caps_malloc(sizeof(ha_device_t) * HA_MAX_DEVICES, MALLOC_CAP_SPIRAM);
    if (s_ctx.resp.body == NULL || s_ctx.scratch == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /* The cJSON hooks come from json_psram_init() at boot and this component
       must not install them again: a poll that is already running would be
       switched to a different allocator mid-parse. */
    /* Stack in PSRAM: the parse target and the 192 KB body already are, and
       internal RAM has to serve Wi-Fi, LVGL and the other pollers. */
    if (xTaskCreateWithCaps(ha_task, "ha_poll", 8192, &s_ctx, 3, &s_task,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;

    ESP_LOGI(TAG, "polling %s every %d s", s_ctx.url, CONFIG_MONITOR_HA_PERIOD_S);
    return ESP_OK;
}

esp_err_t ha_call(const char *entity_id, const char *service)
{
    if (!s_started || s_task == NULL || entity_id == NULL || service == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    ha_lock();
    if (s_queue_len >= HA_QUEUE_LEN) {
        ha_unlock();
        ESP_LOGW(TAG, "action queue full, %s dropped", entity_id);
        return ESP_ERR_NO_MEM;
    }
    ha_action_t *slot = &s_queue[(s_queue_head + s_queue_len) % HA_QUEUE_LEN];
    copy_str(slot->entity_id, sizeof(slot->entity_id), entity_id);
    copy_str(slot->service, sizeof(slot->service), service);
    s_queue_len++;
    ha_unlock();

    xTaskNotifyGive(s_task);
    return ESP_OK;
}
