#include "monitor_wifi.h"

#include <string.h>
#include <stdlib.h>
#include <time.h>

#include "esp_event.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "wifi";

#define WIFI_RETRY_DELAY_MS 5000

static esp_timer_handle_t s_retry_timer;

/* Reconnect from a timer, never from the event loop task: a vTaskDelay() in the
   handler would stall every other event (IP, time sync) for its whole duration. */
static void retry_cb(void *arg)
{
    (void)arg;
    esp_wifi_connect();
}

/* A 5 GHz-only AP is invisible to the S3, and a typo in the SSID looks the same
   from the driver's point of view: reason 201, no AP found. Scanning once and
   printing what is actually in range separates the two. */
static void log_visible_aps(void)
{
    const wifi_scan_config_t scan = {.show_hidden = true};
    if (esp_wifi_scan_start(&scan, true) != ESP_OK) {
        ESP_LOGW(TAG, "scan failed");
        return;
    }
    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    if (count == 0) {
        ESP_LOGW(TAG, "scan sees no 2.4 GHz networks at all");
        return;
    }
    wifi_ap_record_t *recs = calloc(count, sizeof(wifi_ap_record_t));
    if (recs == NULL) {
        return;
    }
    uint16_t got = count;
    if (esp_wifi_scan_get_ap_records(&got, recs) == ESP_OK) {
        ESP_LOGW(TAG, "scan sees %u network(s):", got);
        for (uint16_t i = 0; i < got && i < 12; i++) {
            ESP_LOGW(TAG, "  \"%s\" ch%u rssi %d auth %d",
                     recs[i].ssid, recs[i].primary, recs[i].rssi, recs[i].authmode);
        }
    }
    free(recs);
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)data;
        /* 201 = SSID not seen (5 GHz-only AP or out of range), 15 = wrong password,
           202 = auth rejected, 205 = connection failed. Scan on the first failure
           of any kind: the AP list says whether the band is there and what
           security it asks for. */
        ESP_LOGW(TAG, "disconnected (reason %d), retrying in %d ms", ev->reason, WIFI_RETRY_DELAY_MS);
        static bool scanned;
        if (!scanned) {
            scanned = true;
            log_visible_aps();
        }
        if (s_retry_timer == NULL) {
            const esp_timer_create_args_t args = {
                .callback = retry_cb,
                .name = "wifi_retry",
            };
            if (esp_timer_create(&args, &s_retry_timer) != ESP_OK) {
                s_retry_timer = NULL;
                return;
            }
        }
        esp_timer_stop(s_retry_timer);
        esp_timer_start_once(s_retry_timer, WIFI_RETRY_DELAY_MS * 1000ULL);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got ip " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

static void on_time_synced(struct timeval *tv)
{
    struct tm local;
    localtime_r(&tv->tv_sec, &local);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &local);
    ESP_LOGI(TAG, "time synchronised: %s (TZ=%s)", buf, CONFIG_MONITOR_TZ);
}

static void start_sntp(void)
{
    /* Without the TZ set the clock would render UTC regardless of the zone. */
    setenv("TZ", CONFIG_MONITOR_TZ, 1);
    tzset();

    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    sntp_set_time_sync_notification_cb(on_time_synced);
    esp_sntp_init();
}

esp_err_t monitor_wifi_start(void)
{
    if (strlen(CONFIG_MONITOR_WIFI_SSID) == 0) {
        ESP_LOGW(TAG, "no credentials configured; running offline");
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_cfg), TAG, "wifi init");

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL), TAG, "wifi handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL), TAG, "ip handler");

    wifi_config_t wifi_cfg = {0};
    snprintf((char *)wifi_cfg.sta.ssid, sizeof(wifi_cfg.sta.ssid), "%s", CONFIG_MONITOR_WIFI_SSID);
    snprintf((char *)wifi_cfg.sta.password, sizeof(wifi_cfg.sta.password), "%s", CONFIG_MONITOR_WIFI_PASSWORD);
    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wifi_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg), TAG, "config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start");

    start_sntp();
    ESP_LOGI(TAG, "joining the configured network");
    return ESP_OK;
}
