#include "monitor_wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_event.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "wifi_creds.h"

static const char *TAG = "wifi";

#define WIFI_RETRY_DELAY_MS 5000

static esp_timer_handle_t s_retry_timer;
static SemaphoreHandle_t s_lock;       /* s_status */
static SemaphoreHandle_t s_join_lock;  /* stack_up + config + connect + off */
static monitor_wifi_status_t s_status;
static bool s_stack_up;
static bool s_started;
static unsigned s_retries;
static bool s_scanned;
static bool s_sntp_up;
/* Set by monitor_wifi_off() before it disconnects. The DISCONNECTED and
   GOT_IP events can be delivered after the call returns; this flag is what
   keeps them from re-arming a retry and re-joining a cleared network. */
static volatile bool s_off_requested;

/* ------------------------------------------------------------------------- */
/* Locks and state                                                            */
/* ------------------------------------------------------------------------- */
esp_err_t monitor_wifi_init(void)
{
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (s_join_lock == NULL) {
        s_join_lock = xSemaphoreCreateMutex();
    }
    return (s_lock != NULL && s_join_lock != NULL) ? ESP_OK : ESP_ERR_NO_MEM;
}

static void join_lock(void)
{
    if (s_join_lock != NULL) {
        xSemaphoreTake(s_join_lock, portMAX_DELAY);
    }
}

static void join_unlock(void)
{
    if (s_join_lock != NULL) {
        xSemaphoreGive(s_join_lock);
    }
}

/* s_lock is created in monitor_wifi_init(), which app_main calls before the
   console exists; the NULL checks only cover a caller that skipped init. */
static void status_lock(void)
{
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

static void status_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

static void status_set_state(monitor_wifi_state_t state)
{
    status_lock();
    s_status.state = state;
    if (state != MONITOR_WIFI_CONNECTED) {
        s_status.ip[0] = '\0';
        s_status.rssi = 0;
    }
    status_unlock();
}

static void status_set_offline(void)
{
    status_lock();
    s_status.state = MONITOR_WIFI_OFF;
    s_status.ssid[0] = '\0';
    s_status.ip[0] = '\0';
    s_status.rssi = 0;
    s_status.time_synced = false;
    status_unlock();
}

static void status_set_ssid(const char *ssid)
{
    status_lock();
    snprintf(s_status.ssid, sizeof(s_status.ssid), "%s", ssid != NULL ? ssid : "");
    status_unlock();
}

static void status_set_connected(const char *ip, int rssi)
{
    status_lock();
    s_status.state = MONITOR_WIFI_CONNECTED;
    snprintf(s_status.ip, sizeof(s_status.ip), "%s", ip != NULL ? ip : "");
    s_status.rssi = rssi;
    status_unlock();
}

static void status_set_time_synced(void)
{
    status_lock();
    s_status.time_synced = true;
    status_unlock();
}

/* ------------------------------------------------------------------------- */
/* Retry                                                                      */
/* ------------------------------------------------------------------------- */
static void reset_retry(void)
{
    s_retries = 0;
    s_scanned = false;
    if (s_retry_timer != NULL) {
        esp_timer_stop(s_retry_timer);
    }
}

/* Reconnect from a timer, never from the event loop task: a vTaskDelay() in the
   handler would stall every other event (IP, time sync) for its whole duration. */
static void retry_cb(void *arg)
{
    (void)arg;
    if (s_off_requested) {
        return;
    }
    /* The link may have come up between the arm and the fire (a join that was
       already in flight, or our own reconnect): reconnecting then would drop
       the association instead of retrying anything. */
    if (monitor_wifi_connected()) {
        return;
    }
    esp_wifi_connect();
}

static void ensure_retry_timer(void)
{
    if (s_retry_timer != NULL) {
        return;
    }
    const esp_timer_create_args_t args = {
        .callback = retry_cb,
        .name = "wifi_retry",
    };
    if (esp_timer_create(&args, &s_retry_timer) != ESP_OK) {
        s_retry_timer = NULL;
    }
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

/* ------------------------------------------------------------------------- */
/* Events                                                                     */
/* ------------------------------------------------------------------------- */
static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_off_requested) {
            return;
        }
        status_set_state(MONITOR_WIFI_CONNECTING);
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)data;
        if (s_off_requested) {
            /* `wifi clear` asked for this drop. monitor_wifi_off() owns the
               state, the driver config is already empty, and nothing may
               retry: that is the promise that the board stays offline. */
            return;
        }
        if (ev->reason == WIFI_REASON_ASSOC_LEAVE) {
            /* Our own monitor_wifi_reconnect() left the AP on purpose. The
               caller already set CONNECTING and the new join is on its way, so
               this is not a failure and needs no retry. */
            return;
        }
        /* 201 = SSID not seen (5 GHz-only AP or out of range), 15 = wrong password,
           202 = auth rejected, 205 = connection failed. Scan on the first failure
           of any kind: the AP list says whether the band is there and what
           security it asks for. */
        s_retries++;
        status_set_state(MONITOR_WIFI_FAILED);
        ESP_LOGW(TAG, "disconnected (reason %d), retry %u in %d ms",
                 ev->reason, s_retries, WIFI_RETRY_DELAY_MS);
        if (!s_scanned) {
            s_scanned = true;
            log_visible_aps();
        }
        ensure_retry_timer();
        if (s_retry_timer != NULL) {
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, WIFI_RETRY_DELAY_MS * 1000ULL);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (s_off_requested) {
            /* A join that completed as `wifi clear` ran: drop it again. */
            esp_wifi_disconnect();
            return;
        }
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        char ip[16] = {0};
        esp_ip4addr_ntoa(&event->ip_info.ip, ip, sizeof(ip));

        int rssi = 0;
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            rssi = ap.rssi;
        }
        s_retries = 0;
        if (s_retry_timer != NULL) {
            esp_timer_stop(s_retry_timer);
        }
        status_set_connected(ip, rssi);
        ESP_LOGI(TAG, "got ip %s", ip);
    }
}

static void on_time_synced(struct timeval *tv)
{
    if (s_off_requested) {
        return;
    }
    status_set_time_synced();
    struct tm local;
    localtime_r(&tv->tv_sec, &local);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &local);
    ESP_LOGI(TAG, "time synchronised: %s (TZ=%s)", buf, CONFIG_MONITOR_TZ);
}

static void start_sntp(void)
{
    if (s_sntp_up) {
        return;
    }
    /* Without the TZ set the clock would render UTC regardless of the zone. */
    setenv("TZ", CONFIG_MONITOR_TZ, 1);
    tzset();

    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    sntp_set_time_sync_notification_cb(on_time_synced);
    esp_sntp_init();
    s_sntp_up = true;
}

/* ------------------------------------------------------------------------- */
/* Join                                                                       */
/* ------------------------------------------------------------------------- */
/* netif, event loop, driver and handlers, once. A board that booted without a
   credential reaches this the first time `wifi <ssid> [pass]` runs. The caller
   holds s_join_lock. */
static esp_err_t stack_up(void)
{
    if (s_stack_up) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif");
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    if (esp_netif_create_default_wifi_sta() == NULL) {
        ESP_LOGE(TAG, "station netif creation failed");
        return ESP_ERR_NO_MEM;
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init_cfg), TAG, "wifi init");

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL), TAG, "wifi handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, NULL), TAG, "ip handler");

    /* The credential of record is our own NVS record: keep the driver from
       keeping a second copy in its internal namespace, which would go stale
       the moment the console overwrites or clears it. */
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "mode");

    s_stack_up = true;
    return ESP_OK;
}

static esp_err_t apply_config(const char *ssid, const char *pass)
{
    wifi_config_t wifi_cfg = {0};

    /* Explicit lengths and a zeroed struct: snprintf() would silently turn a
       32-character SSID into 31 characters in the driver's fixed 32-byte
       field, so an accepted credential would join as a different network. */
    const size_t ssid_len = strnlen(ssid, sizeof(wifi_cfg.sta.ssid));
    memcpy(wifi_cfg.sta.ssid, ssid, ssid_len);
    const size_t pass_len = strnlen(pass != NULL ? pass : "", WIFI_CREDS_PASS_MAX);
    memcpy(wifi_cfg.sta.password, pass != NULL ? pass : "", pass_len);

    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wifi_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    const esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    /* Do not leave the passphrase on this task's stack. */
    memset(&wifi_cfg, 0, sizeof(wifi_cfg));
    return err;
}

esp_err_t monitor_wifi_start(void)
{
    monitor_wifi_init();

    char ssid[WIFI_CREDS_SSID_BUF];
    char pass[WIFI_CREDS_PASS_BUF];
    if (!wifi_creds_get(ssid, pass)) {
        ESP_LOGW(TAG, "no credentials in NVS, none in sdkconfig; running offline");
        status_set_offline();
        return ESP_ERR_INVALID_STATE;
    }

    join_lock();

    /* The console starts before this call and can have brought the link up
       already. Resetting CONNECTING then would overwrite a live CONNECTED with
       a state that never advances, because esp_wifi_start() below has nothing
       left to do. */
    if (monitor_wifi_connected()) {
        start_sntp();
        join_unlock();
        ESP_LOGI(TAG, "already connected; nothing to do");
        return ESP_OK;
    }

    s_off_requested = false;
    esp_err_t err = stack_up();
    if (err == ESP_OK) {
        err = apply_config(ssid, pass);
    }
    if (err != ESP_OK) {
        status_set_state(MONITOR_WIFI_FAILED);
        join_unlock();
        return err;
    }

    reset_retry();
    status_set_ssid(ssid);
    status_set_state(MONITOR_WIFI_CONNECTING);

    err = esp_wifi_start();
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        /* INVALID_STATE: the console already started the driver. */
        s_started = true;
        err = ESP_OK;
    } else {
        status_set_state(MONITOR_WIFI_FAILED);
        join_unlock();
        return err;
    }

    start_sntp();
    join_unlock();
    ESP_LOGI(TAG, "joining \"%s\"", ssid);
    return ESP_OK;
}

esp_err_t monitor_wifi_reconnect(const char *ssid, const char *pass)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    monitor_wifi_init();
    join_lock();

    /* Persist first: a credential that survives a power cycle is the point of
       the command, and a failed write must not disturb the running link. This
       function owns the write, so a caller cannot leave NVS and the link out
       of step. */
    esp_err_t err = wifi_creds_set(ssid, pass);
    if (err != ESP_OK) {
        join_unlock();
        return err;
    }

    s_off_requested = false;
    reset_retry();
    status_set_ssid(ssid);
    status_set_state(MONITOR_WIFI_CONNECTING);

    const bool was_started = s_started;
    err = stack_up();
    if (err != ESP_OK) {
        status_set_state(MONITOR_WIFI_FAILED);
        join_unlock();
        return err;
    }

    if (was_started) {
        /* Leave before reconfiguring: set_config while associated keeps the old
           AP up until the link drops by itself, which reads as a stall. The
           event is reported as WIFI_REASON_ASSOC_LEAVE and ignored. */
        err = esp_wifi_disconnect();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_CONNECT) {
            ESP_LOGW(TAG, "disconnect: %s", esp_err_to_name(err));
        }
    }

    err = apply_config(ssid, pass);
    if (err != ESP_OK) {
        status_set_state(MONITOR_WIFI_FAILED);
        join_unlock();
        return err;
    }

    /* Needed when the board booted offline: SNTP was never started, and the
       clock must follow the link this command just brought up. */
    start_sntp();

    if (!was_started) {
        /* STA_START fires the first connect (see on_wifi_event). */
        err = esp_wifi_start();
        if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
            s_started = true;
            err = ESP_OK;
        }
    } else {
        err = esp_wifi_connect();
    }
    if (err != ESP_OK) {
        status_set_state(MONITOR_WIFI_FAILED);
        join_unlock();
        return err;
    }

    join_unlock();
    ESP_LOGI(TAG, "reconfigured for \"%s\"", ssid);
    return ESP_OK;
}

void monitor_wifi_off(void)
{
    monitor_wifi_init();
    join_lock();

    /* Order matters: the flag goes up before the disconnect it explains, so the
       event that arrives afterwards cannot arm a retry or rejoin. */
    s_off_requested = true;
    reset_retry();

    /* Empty the driver's RAM copy first: even a stray connect then has no
       credential to use. Not-initialised is a valid state here (offline boot). */
    wifi_config_t empty = {0};
    const esp_err_t cfg_err = esp_wifi_set_config(WIFI_IF_STA, &empty);
    if (cfg_err != ESP_OK && cfg_err != ESP_ERR_WIFI_NOT_INIT && cfg_err != ESP_ERR_WIFI_NOT_STARTED) {
        ESP_LOGW(TAG, "clear config: %s", esp_err_to_name(cfg_err));
    }

    const esp_err_t disc_err = esp_wifi_disconnect();
    if (disc_err != ESP_OK && disc_err != ESP_ERR_WIFI_NOT_INIT &&
        disc_err != ESP_ERR_WIFI_NOT_STARTED && disc_err != ESP_ERR_WIFI_NOT_CONNECT) {
        ESP_LOGW(TAG, "disconnect: %s", esp_err_to_name(disc_err));
    }

    /* Reset SNTP with the link: a later join re-initialises it, and `status`
       must not keep reporting a synced clock for a network that is gone. */
    if (s_sntp_up) {
        esp_sntp_stop();
        s_sntp_up = false;
    }

    status_set_offline();
    join_unlock();
    ESP_LOGW(TAG, "link dropped by request; running offline");
}

void monitor_wifi_status(monitor_wifi_status_t *out)
{
    if (out == NULL) {
        return;
    }
    status_lock();
    *out = s_status;
    status_unlock();

    /* RSSI moves while the struct does not: read it at the point of use rather
       than sampling it in a timer of its own. */
    if (out->state == MONITOR_WIFI_CONNECTED) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            out->rssi = ap.rssi;
        }
    }
}

bool monitor_wifi_connected(void)
{
    status_lock();
    const bool connected = (s_status.state == MONITOR_WIFI_CONNECTED);
    status_unlock();
    return connected;
}

bool monitor_wifi_started(void)
{
    status_lock();
    const bool started = s_started;
    status_unlock();
    return started;
}
