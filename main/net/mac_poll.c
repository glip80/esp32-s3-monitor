/*
 * macOS metrics poller.
 *
 * Fetches one JSON document from macmon.py on the Mac and publishes it into
 * mac_stats.c. Best effort by design: the dashboard keeps working (showing the
 * last sample, then "--") when the Mac is asleep, off the network or the
 * daemon is not running.
 */
#include "mac_poll.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "mac_stats.h"

static const char *TAG = "macpoll";

#define BODY_MAX 8192
#define STACK_SIZE 4096

typedef struct {
    char *body;
    size_t len;
} response_t;

static char *s_body;          /* PSRAM when available, internal RAM otherwise */
static mac_snapshot_t *s_tmp; /* PSRAM when available, internal RAM otherwise */

static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    response_t *resp = (response_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && resp != NULL) {
        size_t room = BODY_MAX - 1 - resp->len;
        size_t n = (evt->data_len < (int)room) ? (size_t)evt->data_len : room;
        memcpy(resp->body + resp->len, evt->data, n);
        resp->len += n;
        resp->body[resp->len] = '\0';
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* JSON helpers                                                               */
/* ------------------------------------------------------------------------- */
static bool num(const cJSON *obj, const char *key, float *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    *out = (float)item->valuedouble;
    return true;
}

/* Label fonts are ASCII only, so a process name with accents would render as
   boxes; replace anything outside printable ASCII. */
static void copy_ascii(char *dst, size_t len, const char *src)
{
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < len; i++) {
        const unsigned char ch = (unsigned char)src[i];
        dst[i] = (ch >= 0x20 && ch < 0x7F) ? (char)ch : '?';
    }
    dst[i] = '\0';
}

static void str(const cJSON *obj, const char *key, char *dst, size_t len)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        copy_ascii(dst, len, item->valuestring);
    }
}

static void numbers(const cJSON *obj, const char *key, float *dst, uint8_t max, uint8_t *count)
{
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(obj, key);
    uint8_t n = 0;
    if (!cJSON_IsArray(arr)) {
        *count = 0;
        return;
    }
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, arr) {
        if (n >= max) {
            break;
        }
        if (cJSON_IsNumber(item)) {
            dst[n++] = (float)item->valuedouble;
        }
    }
    *count = n;
}

static void parse_mac(const cJSON *root, mac_snapshot_t *s)
{
    memset(s, 0, sizeof(*s));
    str(root, "host", s->host, sizeof(s->host));
    str(root, "os", s->os, sizeof(s->os));

    float v = 0.0f;
    if (num(root, "uptime_s", &v)) {
        s->uptime_s = (uint32_t)v;
    }

    const cJSON *load = cJSON_GetObjectItemCaseSensitive(root, "load");
    if (cJSON_IsArray(load)) {
        int i = 0;
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, load) {
            if (i < 3 && cJSON_IsNumber(item)) {
                s->load[i] = (float)item->valuedouble;
            }
            i++;
        }
    }

    num(root, "cpu", &s->cpu_pct);
    numbers(root, "cores", s->core_pct, MAC_CORES_MAX, &s->core_count);
    uint8_t mhz_count = 0;
    float mhz[MAC_CORES_MAX] = {0};
    numbers(root, "core_mhz", mhz, MAC_CORES_MAX, &mhz_count);
    for (uint8_t i = 0; i < MAC_CORES_MAX; i++) {
        s->core_mhz[i] = (uint16_t)mhz[i];
    }
    if (num(root, "p_count", &v)) {
        s->p_count = (uint8_t)v;
    }

    num(root, "gpu", &s->gpu_pct);
    if (num(root, "gpu_mhz", &v)) {
        s->gpu_mhz = (uint16_t)v;
    }
    num(root, "gpu_temp", &s->gpu_temp_c);
    num(root, "cpu_temp", &s->cpu_temp_c);
    if (num(root, "fan_rpm", &v)) {
        s->fan_rpm = (uint16_t)v;
    }
    num(root, "pkg_w", &s->pkg_w);

    const cJSON *mem = cJSON_GetObjectItemCaseSensitive(root, "mem");
    if (cJSON_IsObject(mem)) {
        num(mem, "total_kb", &s->mem.total_kb);
        num(mem, "used_kb", &s->mem.used_kb);
        num(mem, "app_kb", &s->mem.app_kb);
        num(mem, "cached_kb", &s->mem.cached_kb);
        num(mem, "wired_kb", &s->mem.wired_kb);
        num(mem, "compressed_kb", &s->mem.comp_kb);
        num(mem, "free_kb", &s->mem.free_kb);
        num(mem, "swap_used_kb", &s->mem.swap_used_kb);
        num(mem, "swap_total_kb", &s->mem.swap_total_kb);
        if (num(mem, "pressure", &v)) {
            s->mem.pressure = (uint8_t)v;
        }
    }

    const cJSON *disk = cJSON_GetObjectItemCaseSensitive(root, "disk");
    if (cJSON_IsObject(disk)) {
        num(disk, "total_kb", &s->disk.total_kb);
        num(disk, "free_kb", &s->disk.free_kb);
    }

    const cJSON *net = cJSON_GetObjectItemCaseSensitive(root, "net");
    if (cJSON_IsObject(net)) {
        str(net, "iface", s->net.iface, sizeof(s->net.iface));
        num(net, "rx_bps", &s->net.rx_bps);
        num(net, "tx_bps", &s->net.tx_bps);
    }

    const cJSON *procs = cJSON_GetObjectItemCaseSensitive(root, "procs");
    if (cJSON_IsArray(procs)) {
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, procs) {
            if (s->proc_count >= MAC_PROCS_MAX) {
                break;
            }
            if (!cJSON_IsObject(item)) {
                continue;
            }
            mac_proc_t *p = &s->procs[s->proc_count];
            if (num(item, "pid", &v)) {
                p->pid = (int32_t)v;
            }
            str(item, "name", p->name, sizeof(p->name));
            num(item, "cpu", &p->cpu);
            num(item, "mem_kb", &p->mem_kb);
            s->proc_count++;
        }
    }
    if (num(root, "proc_total", &v)) {
        s->proc_total = (uint16_t)v;
    }
}

/* ------------------------------------------------------------------------- */
/* Fetch                                                                      */
/* ------------------------------------------------------------------------- */
static bool fetch(const char *url, response_t *resp)
{
    resp->len = 0;
    resp->body[0] = '\0';

    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = on_http_event,
        .user_data = resp,
        .timeout_ms = 5000,
        .crt_bundle_attach = NULL,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return false;
    }
    const esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || status != 200 || resp->len == 0) {
        ESP_LOGW(TAG, "poll failed (err=%s status=%d)", esp_err_to_name(err), status);
        return false;
    }
    return true;
}

static void poll_task(void *arg)
{
    (void)arg;
    const char *url = CONFIG_MONITOR_MACMON_URL;
    response_t resp = {.body = s_body, .len = 0};
    bool ever_ok = false;

    while (true) {
        if (fetch(url, &resp)) {
            cJSON *root = cJSON_Parse(resp.body);
            if (root != NULL) {
                parse_mac(root, s_tmp);
                /* A payload without a CPU number is a reachable but useless
                   source (wrong URL, HTML error page): treat it as a failure. */
                if (s_tmp->cpu_pct > 0.0f || s_tmp->core_count > 0 || s_tmp->mem.total_kb > 0) {
                    s_tmp->poll_fail = 0;
                    mac_stats_publish(s_tmp);
                    ever_ok = true;
                } else {
                    ESP_LOGW(TAG, "payload has no metrics");
                    mac_stats_invalidate();
                }
                cJSON_Delete(root);
            } else {
                ESP_LOGW(TAG, "invalid JSON (%u bytes)", (unsigned)resp.len);
                mac_stats_invalidate();
            }
        } else {
            mac_stats_invalidate();
        }

        uint32_t period = CONFIG_MONITOR_MACMON_PERIOD_S;
        if (!ever_ok && period > 5) {
            period = 5;
        }
        vTaskDelay(pdMS_TO_TICKS(period * 1000));
    }
}

esp_err_t mac_poll_start(void)
{
    if (strlen(CONFIG_MONITOR_MACMON_URL) == 0) {
        ESP_LOGI(TAG, "no Mac endpoint configured");
        return ESP_ERR_INVALID_STATE;
    }
    if (mac_stats_init() != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }

    s_body = heap_caps_malloc(BODY_MAX, MALLOC_CAP_SPIRAM);
    s_tmp = heap_caps_malloc(sizeof(mac_snapshot_t), MALLOC_CAP_SPIRAM);
    if (s_body == NULL || s_tmp == NULL) {
        ESP_LOGW(TAG, "no PSRAM for the poll buffers, trying internal RAM");
        if (s_body == NULL) {
            s_body = heap_caps_malloc(BODY_MAX, MALLOC_CAP_INTERNAL);
        }
        if (s_tmp == NULL) {
            s_tmp = heap_caps_malloc(sizeof(mac_snapshot_t), MALLOC_CAP_INTERNAL);
        }
    }
    if (s_body == NULL || s_tmp == NULL) {
        ESP_LOGE(TAG, "no memory for the poll buffers (internal %u B free)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        free(s_body);
        free(s_tmp);
        s_body = NULL;
        s_tmp = NULL;
        return ESP_ERR_NO_MEM;
    }

    /* PSRAM stack: internal RAM is the scarce resource (Wi-Fi + LVGL + four
       other pollers), and the poller only touches its stack while it builds a
       request or parses JSON, so the slower memory costs nothing visible. */
    if (xTaskCreateWithCaps(poll_task, "mac_poll", STACK_SIZE, NULL, 3, NULL,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "no %u B task stack (internal heap %u B free)",
                 (unsigned)STACK_SIZE,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "polling %s every %d s", CONFIG_MONITOR_MACMON_URL,
             CONFIG_MONITOR_MACMON_PERIOD_S);
    return ESP_OK;
}
