#include "http_service.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "app_creds.h"
#include "cam_client.h"
#include "mac_stats.h"
#include "metrics.h"
#include "token_check.h"

static const char *TAG = "http";

static httpd_handle_t s_server;

/* Embedded by main/CMakeLists.txt. EMBED_TXTFILES appends a NUL to each file.
   Symbols use the basename, not the net/certs/ path. */
extern const unsigned char ca_crt_start[] asm("_binary_ca_crt_start");
extern const unsigned char ca_crt_end[]   asm("_binary_ca_crt_end");
extern const unsigned char board_crt_start[] asm("_binary_board_crt_start");
extern const unsigned char board_crt_end[]   asm("_binary_board_crt_end");
extern const unsigned char board_key_start[] asm("_binary_board_key_start");
extern const unsigned char board_key_end[]   asm("_binary_board_key_end");

/* ------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* ------------------------------------------------------------------------- */

/* Append with vsnprintf and keep the offset in range even when the buffer fills,
   so a long chain of appends can never write past the end. */
static size_t put(char *buf, size_t cap, size_t off, const char *fmt, ...)
{
    if (off >= cap) {
        return cap;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf + off, cap - off, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return off;
    }
    const size_t next = off + (size_t)n;
    return (next < cap) ? next : cap - 1;
}

static size_t put_metric(char *buf, size_t cap, size_t off, const char *key,
                         const monitor_snapshot_t *s, metric_id_t id, int decimals)
{
    if (!s->valid[id]) {
        return put(buf, cap, off, ",\"%s\":null", key);
    }
    return put(buf, cap, off, ",\"%s\":%.*f", key, decimals, (double)s->now[id]);
}

static void reboot_task(void *arg)
{
    (void)arg;
    /* Give the HTTP response time to leave the socket before the reset. */
    vTaskDelay(pdMS_TO_TICKS(1500));
    ESP_LOGW(TAG, "rebooting into the updated image");
    esp_restart();
}

/* Same spelling on the way in and on the way out: the dashboard shell prompts
   for the token and sends this header on both /api/metrics and /update. */
#define PANEL_TOKEN_HEADER "X-Panel-Token"

/* An absent, empty or oversized token fails closed: app_creds_get() rejects an
   empty NVS record, so until a token is set the data and OTA routes refuse every
   caller. GET / is the exception: an anonymous static shell with no values or
   credentials, so a browser can load it and prompt for the token. Both buffers
   are wiped on every path. */
static bool panel_token_ok(httpd_req_t *req)
{
    char expected[APP_CRED_MAX_LEN + 1] = {0};
    char got[APP_CRED_MAX_LEN + 1] = {0};
    bool allowed = false;

    if (app_creds_get(APP_CRED_PANEL_TOKEN, expected, sizeof(expected))) {
        const size_t hdr_len = httpd_req_get_hdr_value_len(req, PANEL_TOKEN_HEADER);
        if (hdr_len > 0 && hdr_len <= APP_CRED_MAX_LEN &&
            httpd_req_get_hdr_value_str(req, PANEL_TOKEN_HEADER, got,
                                        sizeof(got)) == ESP_OK) {
            allowed = token_check_equal((const uint8_t *)expected, strlen(expected),
                                        (const uint8_t *)got, hdr_len);
        }
    }

    memset(expected, 0, sizeof(expected));
    memset(got, 0, sizeof(got));
    return allowed;
}

static bool require_panel_token(httpd_req_t *req)
{
    if (panel_token_ok(req)) {
        return true;
    }
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Bearer");
    httpd_resp_sendstr(req, "panel token required");
    ESP_LOGW(TAG, "rejected request without a valid panel token");
    return false;
}

/* ------------------------------------------------------------------------- */
/* GET /api/metrics                                                           */
/* ------------------------------------------------------------------------- */
static esp_err_t api_metrics_get(httpd_req_t *req)
{
    if (!require_panel_token(req)) {
        return ESP_FAIL;
    }

    static char json[1024];
    monitor_metrics_lock();
    const monitor_snapshot_t *s = monitor_metrics_snapshot();

    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    const char *version = esp_app_get_description()->version;
    const char *running_label = running != NULL ? running->label : "?";
    const char *next_label = next != NULL ? next->label : "?";
    const uint32_t slot_kb = next != NULL ? (uint32_t)(next->size / 1024) : 0;
    const char *ip = s->ip[0] != '\0' ? s->ip : "";
    const bool linked = s->wifi_connected;
    const uint32_t uptime = s->uptime_s;
    const bool remote_valid = s->valid[METRIC_REMOTE];
    char remote_host[MONITOR_HOST_MAX];
    memcpy(remote_host, s->remote_host, sizeof(remote_host));
    remote_host[sizeof(remote_host) - 1] = '\0';

    /* Mac side: copied out under its own lock so the response is built-free. */
    mac_stats_lock();
    const mac_snapshot_t *m = mac_stats_get();
    const bool mac_valid = m->valid;
    const uint32_t mac_stamp = m->stamp_ms;
    const float mac_cpu = m->cpu_pct;
    const float mac_gpu = m->gpu_pct;
    const float mac_temp = m->cpu_temp_c;
    const float mac_mem_used = m->mem.used_kb;
    const float mac_mem_total = m->mem.total_kb;
    const uint32_t mac_ok = m->poll_ok;
    const uint32_t mac_fail = m->poll_fail;
    mac_stats_unlock();

    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000ULL);
    const uint32_t mac_age = mac_stamp ? (now_ms - mac_stamp) : 0;

    /* Camera feed: counts only, so /api/metrics shows whether the panel is
       talking to the cam-dashboard without exposing camera names. */
    cam_lock();
    const int cam_total = cam_count();
    int cam_online_count = 0;
    const cam_info_t *cams = cam_infos();
    for (int i = 0; i < cam_total; i++) {
        if (cams[i].online) {
            cam_online_count++;
        }
    }
    const int cam_age = cam_age_s();
    const bool cam_feed = cam_online();
    const int cam_ready = cam_ready_count();
    const int cam_fails = cam_fail_count();
    const int cam_error = cam_last_error();
    cam_unlock();

    size_t off = 0;
    off = put(json, sizeof(json), off, "{\"version\":\"%s\"", version);
    off = put(json, sizeof(json), off, ",\"partition\":\"%s\"", running_label);
    off = put(json, sizeof(json), off, ",\"next_partition\":\"%s\"", next_label);
    off = put(json, sizeof(json), off, ",\"slot_kb\":%u", (unsigned)slot_kb);
    off = put(json, sizeof(json), off, ",\"ip\":\"%s\"", ip);
    off = put(json, sizeof(json), off, ",\"wifi\":%s", linked ? "true" : "false");
    off = put(json, sizeof(json), off, ",\"uptime_s\":%u", (unsigned)uptime);
    off = put_metric(json, sizeof(json), off, "temperature_c", s, METRIC_SOC_TEMP, 1);
    off = put_metric(json, sizeof(json), off, "heap_free_kb", s, METRIC_HEAP, 0);
    off = put_metric(json, sizeof(json), off, "psram_free_kb", s, METRIC_PSRAM, 0);
    off = put_metric(json, sizeof(json), off, "rssi_dbm", s, METRIC_RSSI, 0);
    off = put_metric(json, sizeof(json), off, "remote", s, METRIC_REMOTE, 4);
    off = put(json, sizeof(json), off, ",\"remote_host\":\"%s\"", remote_host);
    off = put(json, sizeof(json), off, ",\"remote_valid\":%s", remote_valid ? "true" : "false");
    off = put(json, sizeof(json), off, ",\"mac_valid\":%s", mac_valid ? "true" : "false");
    off = put(json, sizeof(json), off, ",\"mac_age_ms\":%u", (unsigned)mac_age);
    off = put(json, sizeof(json), off, ",\"mac_cpu_pct\":%.1f", (double)mac_cpu);
    off = put(json, sizeof(json), off, ",\"mac_gpu_pct\":%.1f", (double)mac_gpu);
    off = put(json, sizeof(json), off, ",\"mac_cpu_temp_c\":%.1f", (double)mac_temp);
    off = put(json, sizeof(json), off, ",\"mac_mem_used_kb\":%.0f", (double)mac_mem_used);
    off = put(json, sizeof(json), off, ",\"mac_mem_total_kb\":%.0f", (double)mac_mem_total);
    off = put(json, sizeof(json), off, ",\"mac_poll_ok\":%u,\"mac_poll_fail\":%u",
              (unsigned)mac_ok, (unsigned)mac_fail);
    off = put(json, sizeof(json), off,
              ",\"cam_valid\":%s,\"cam_count\":%d,\"cam_online\":%d,\"cam_age_s\":%d",
              cam_feed ? "true" : "false", cam_total, cam_online_count, cam_age);
    off = put(json, sizeof(json), off,
              ",\"cam_frames\":%d,\"cam_fails\":%d,\"cam_err\":%d",
              cam_ready, cam_fails, cam_error);
    off = put(json, sizeof(json), off, "}");

    monitor_metrics_unlock();

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, (ssize_t)off);
}

/* ------------------------------------------------------------------------- */
/* GET /                                                                      */
/* ------------------------------------------------------------------------- */
static const char PAGE_HEAD[] =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
    "<title>";

static const char PAGE_STYLE[] =
    "</title><style>"
    ":root{color-scheme:dark}"
    "body{margin:0;background:#0e1116;color:#e6edf3;"
    "font:16px/1.5 ui-sans-serif,-apple-system,Segoe UI,Roboto,sans-serif}"
    "main{max-width:760px;margin:0 auto;padding:28px 20px 48px}"
    "header{display:flex;align-items:baseline;gap:12px;flex-wrap:wrap;"
    "border-bottom:1px solid #1f2630;padding-bottom:14px;margin-bottom:20px}"
    "h1{font-size:20px;letter-spacing:.08em;margin:0}"
    ".muted{color:#7d8a99;font-size:13px}"
    "h2{font-size:13px;letter-spacing:.12em;color:#7d8a99;"
    "text-transform:uppercase;margin:28px 0 12px}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:12px}"
    ".card{background:#171c24;border:1px solid #1f2630;border-radius:14px;padding:14px 16px}"
    ".card .k{color:#7d8a99;font-size:12px;letter-spacing:.1em}"
    ".card .v{font-size:30px;font-variant-numeric:tabular-nums;margin-top:6px}"
    ".card .u{color:#7d8a99;font-size:13px;margin-left:4px}"
    ".dot{display:inline-block;width:9px;height:9px;border-radius:50%;"
    "background:#f85149;margin-right:7px;vertical-align:middle}"
    ".dot.ok{background:#3fb950}"
    "#file{display:block;margin:10px 0 14px;color:#e6edf3}"
    "button{background:#4c9aff;color:#07121f;border:0;border-radius:10px;"
    "padding:11px 20px;font-size:15px;font-weight:600;cursor:pointer}"
    "button:disabled{background:#1f2630;color:#7d8a99;cursor:default}"
    ".bar{height:6px;background:#1f2630;border-radius:3px;overflow:hidden;margin:16px 0 10px}"
    ".bar i{display:block;height:100%;width:0;background:#4c9aff;transition:width .2s}"
    ".msg{font-size:14px;color:#7d8a99;min-height:1.5em}"
    ".msg.bad{color:#f85149}"
    ".foot{margin-top:32px;padding-top:14px;border-top:1px solid #1f2630;"
    "color:#7d8a99;font-size:13px}"
    "</style><main><header><h1>";

static const char PAGE_BODY[] =
    "</h1>"
    "<div class=grid style=\"margin-top:18px\">"
    "<div class=card><div class=k>SOC</div><div class=v><span id=temp>--</span>"
    "<span class=u>&deg;C</span></div></div>"
    "<div class=card><div class=k>HEAP</div><div class=v><span id=heap>--</span>"
    "<span class=u>KiB</span></div></div>"
    "<div class=card><div class=k>PSRAM</div><div class=v><span id=psram>--</span>"
    "<span class=u>KiB</span></div></div>"
    "<div class=card><div class=k>WIFI</div><div class=v><span id=rssi>--</span>"
    "<span class=u>dBm</span></div></div>"
    "<div class=card><div class=k>UPTIME</div><div class=v id=uptime>--</div></div>"
    "<div class=card><div class=k>REMOTE</div><div class=v id=remote>--</div></div>"
    "</div>"
    "<h2>Firmware update</h2>"
    "<div class=card><div class=muted>Upload an application <code>.bin</code> "
    "(build/<span id=binname>esp32_s3_monitor.bin</span>). It is written to "
    "<span id=nextslot>the inactive slot</span> and the board reboots into it. "
    "An image that fails to start is rolled back automatically.</div>"
    "<input id=file type=file accept=.bin>"
    "<div class=bar><i id=bar></i></div>"
    "<button id=up>Flash and reboot</button><div class=msg id=msg></div></div>"
    "<div class=foot><span id=dot class=dot></span><span id=link>connecting</span>"
    "<span>&nbsp;&middot;&nbsp;ESP-IDF " IDF_VER "</span></div>"
    "</main><script>"
    "const $=id=>document.getElementById(id);"
    "const num=(v,d)=>v==null?'--':Number(v).toFixed(d);"
    "const hms=s=>{const h=Math.floor(s/3600),m=Math.floor(s%3600/60);"
    "return h?h+'h '+m+'m':m+'m '+(s%60)+'s'};"
    "const msg=(t,bad)=>{$('msg').textContent=t;$('msg').className='msg'+(bad?' bad':'')};"
    /* sessionStorage is cleared when the tab closes: the token never outlives
       the browser session, and a reload in the same tab does not ask again. */
    "let token=sessionStorage.getItem('panel-token')||'';"
    "let timer=0;"
    "const askToken=()=>{"
    "const t=prompt('Panel token (generate it on the hub):',token);"
    "if(t===null){msg('a panel token is required',1);return false;}"
    "token=t.trim();if(!token){msg('a panel token is required',1);return false;}"
    "sessionStorage.setItem('panel-token',token);return true;"
    "};"
    "const rejected=()=>{clearInterval(timer);"
    "sessionStorage.removeItem('panel-token');token='';"
    "msg('panel token rejected - reload and enter the token from the hub',1);"
    "$('link').textContent='token rejected';$('dot').className='dot'};"
    "async function tick(){try{"
    "const r=await fetch('/api/metrics',{cache:'no-store',"
    "headers:{'X-Panel-Token':token}});"
    "if(r.status===401){rejected();return;}"
    "if(!r.ok)throw 0;const j=await r.json();"
    "$('temp').textContent=num(j.temperature_c,1);"
    "$('heap').textContent=num(j.heap_free_kb,0);"
    "$('psram').textContent=num(j.psram_free_kb,0);"
    "$('rssi').textContent=num(j.rssi_dbm,0);"
    "$('uptime').textContent=hms(j.uptime_s);"
    "$('remote').textContent=num(j.remote,3);"
    "$('link').textContent=(j.ip||'no link')+' \\u00b7 '+j.version+' \\u00b7 '+j.partition;"
    "$('nextslot').textContent=j.next_partition+' ('+j.slot_kb+' KiB)';"
    "$('dot').className='dot'+(j.wifi?' ok':'');"
    "}catch(e){$('link').textContent='offline';$('dot').className='dot'}}"
    "if(!token)askToken();"
    "timer=setInterval(tick,2000);tick();"
    "$('up').onclick=()=>{"
    "const f=$('file').files[0];if(!f){msg('choose a firmware .bin first',1);return;}"
    "if(!token&&!askToken())return;"
    "const x=new XMLHttpRequest();x.open('POST','/update');"
    "x.setRequestHeader('Content-Type','application/octet-stream');"
    "x.setRequestHeader('X-Panel-Token',token);"
    "$('up').disabled=true;$('bar').style.width='0';"
    "x.upload.onprogress=e=>{if(e.lengthComputable){"
    "$('bar').style.width=(e.loaded/e.total*100).toFixed(0)+'%';"
    "msg('sending '+(e.loaded/1048576).toFixed(2)+' of '+(e.total/1048576).toFixed(2)+' MiB')}};"
    "x.onload=()=>{"
    "if(x.status===401){rejected();$('up').disabled=false;return;}"
    "if(x.status===200){$('bar').style.width='100%';"
    "msg('flashed, rebooting. The page reconnects on its own.');"
    "setTimeout(()=>location.reload(),12000);}"
    "else{msg('update failed ('+x.status+'): '+x.responseText,1);$('up').disabled=false}};"
    "x.onerror=()=>{$('up').disabled=false;"
    "msg('connection lost - the board may already be rebooting',1)};"
    "x.send(f)};"
    "</script>";

static esp_err_t index_get(httpd_req_t *req)
{
    /* Anonymous by design: this is only the static shell (markup, style and the
       script that asks for the token). The browser must be able to load it
       before it can send X-Panel-Token. No values, addresses or credentials go
       out here; /api/metrics and /update stay behind require_panel_token(). */
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    /* The dashboard name is configured once and lands in the <title> and the
       <h1>; the version line sits at the bottom next to the IP. */
    esp_err_t err = httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    if (err == ESP_OK) {
        err = httpd_resp_sendstr_chunk(req, CONFIG_MONITOR_DASHBOARD_NAME);
    }
    if (err == ESP_OK) {
        err = httpd_resp_sendstr_chunk(req, PAGE_STYLE);
    }
    if (err == ESP_OK) {
        err = httpd_resp_sendstr_chunk(req, CONFIG_MONITOR_DASHBOARD_NAME);
    }
    if (err == ESP_OK) {
        err = httpd_resp_sendstr_chunk(req, PAGE_BODY);
    }
    if (err == ESP_OK) {
        err = httpd_resp_sendstr_chunk(req, NULL);
    }
    return err;
}

/* ------------------------------------------------------------------------- */
/* POST /update                                                               */
/* ------------------------------------------------------------------------- */
static esp_err_t ota_post(httpd_req_t *req)
{
    if (!require_panel_token(req)) {
        return ESP_FAIL;
    }

    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (target == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no OTA slot");
        return ESP_FAIL;
    }

    if (req->content_len <= 0) {
        httpd_resp_set_status(req, "411 Length Required");
        httpd_resp_sendstr(req, "send the image with a Content-Length header");
        return ESP_FAIL;
    }
    if ((size_t)req->content_len > target->size) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        httpd_resp_sendstr(req, "image is larger than the OTA slot");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "update: %d bytes -> %s (0x%lx)", req->content_len,
             target->label, (unsigned long)target->address);

    char buf[1024];
    int remaining = req->content_len;
    int timeouts = 0;

    /* Read the first chunk before esp_ota_begin() so an obviously wrong file
       (a web page, a disk image) is rejected without erasing the slot. */
    int got = 0;
    while (got <= 0 && timeouts < 5) {
        got = httpd_req_recv(req, buf, (remaining < (int)sizeof(buf)) ? remaining : (int)sizeof(buf));
        if (got == HTTPD_SOCK_ERR_TIMEOUT) {
            timeouts++;
            continue;
        }
        if (got <= 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty body");
            return ESP_FAIL;
        }
    }
    if (buf[0] != 0xE9) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "not an ESP32 application image (magic byte missing)");
        return ESP_FAIL;
    }

    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(target, (size_t)req->content_len, &ota);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ota_begin failed");
        return ESP_FAIL;
    }

    /* The chunk read for the magic check is part of the image: write it before
       receiving anything else, or the stream loses its head bytes. */
    err = esp_ota_write(ota, buf, (size_t)got);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_write failed on the header: %s", esp_err_to_name(err));
        esp_ota_abort(ota);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "flash write failed");
        return ESP_FAIL;
    }
    remaining -= got;

    while (remaining > 0) {
        const int n = httpd_req_recv(req, buf, (remaining < (int)sizeof(buf)) ? remaining : (int)sizeof(buf));
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 5) {
                ESP_LOGE(TAG, "update timed out");
                esp_ota_abort(ota);
                httpd_resp_set_status(req, "408 Request Timeout");
                httpd_resp_sendstr(req, "upload stalled");
                return ESP_FAIL;
            }
            continue;
        }
        if (n <= 0) {
            ESP_LOGE(TAG, "update aborted after %d bytes", req->content_len - remaining);
            esp_ota_abort(ota);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "upload interrupted");
            return ESP_FAIL;
        }
        timeouts = 0;
        err = esp_ota_write(ota, buf, (size_t)n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ota_write failed: %s", esp_err_to_name(err));
            esp_ota_abort(ota);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "flash write failed");
            return ESP_FAIL;
        }
        remaining -= n;
    }

    err = esp_ota_end(ota);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_end rejected the image: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "image validation failed");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(target);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_boot_partition failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "could not select the new slot");
        return ESP_FAIL;
    }

    esp_app_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    if (esp_ota_get_partition_description(target, &desc) != ESP_OK) {
        snprintf(desc.version, sizeof(desc.version), "?");
    }

    char reply[160];
    snprintf(reply, sizeof(reply),
             "{\"ok\":true,\"slot\":\"%s\",\"version\":\"%s\",\"reboot\":true}",
             target->label, desc.version);
    ESP_LOGI(TAG, "image written to %s (version %s), rebooting", target->label, desc.version);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, reply);

    if (xTaskCreate(reboot_task, "ota_reboot", 3072, NULL, 5, NULL) != pdPASS) {
        /* The image is already selected; a manual reset finishes the job. */
        ESP_LOGW(TAG, "no task for the reboot; reset the board to finish");
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* Start                                                                      */
/* ------------------------------------------------------------------------- */
esp_err_t http_service_start(void)
{
    if (s_server != NULL) {
        return ESP_OK;
    }

    /* ca.crt is the trust anchor clients install. IDF 5.x would read a
       cacert_pem assignment as a CLIENT CA and demand mTLS, so it is not given
       to the listener; keep the embedded blob referenced (and non-empty) so it
       ships in the image instead of being dropped by section GC. */
    if ((const unsigned char *)ca_crt_end <= (const unsigned char *)ca_crt_start) {
        ESP_LOGE(TAG, "embedded CA bundle is empty");
        return ESP_FAIL;
    }

    httpd_ssl_config_t cfg = HTTPD_SSL_CONFIG_DEFAULT();
    /* IDF 5.x names the secure listener port `port_secure`; httpd_ssl_start()
       copies it into httpd.server_port. `cacert_pem` is the CLIENT CA in this
       version: setting it would make the listener demand a client certificate
       from browsers and the hub. ca.crt is embedded as the trust anchor those
       clients install, not as a server-side client CA. */
    cfg.port_secure = CONFIG_MONITOR_HTTPS_PORT;
    cfg.servercert = board_crt_start;
    cfg.servercert_len = (size_t)(board_crt_end - board_crt_start);
    cfg.prvtkey_pem = board_key_start;
    cfg.prvtkey_len = (size_t)(board_key_end - board_key_start);
    cfg.httpd.max_open_sockets = 4;
    cfg.httpd.lru_purge_enable = true;
    cfg.httpd.recv_wait_timeout = 20;
    cfg.httpd.send_wait_timeout = 20;
    cfg.httpd.stack_size = 8192;
    cfg.httpd.uri_match_fn = httpd_uri_match_wildcard;

    esp_err_t err = httpd_ssl_start(&s_server, &cfg);
    if (err != ESP_OK) {
        s_server = NULL;
        ESP_LOGE(TAG, "httpd_ssl_start failed: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = index_get,
        .user_ctx = NULL,
    };
    static const httpd_uri_t api_uri = {
        .uri = "/api/metrics",
        .method = HTTP_GET,
        .handler = api_metrics_get,
        .user_ctx = NULL,
    };
    static const httpd_uri_t ota_uri = {
        .uri = "/update",
        .method = HTTP_POST,
        .handler = ota_post,
        .user_ctx = NULL,
    };
    httpd_register_uri_handler(s_server, &index_uri);
    httpd_register_uri_handler(s_server, &api_uri);
    httpd_register_uri_handler(s_server, &ota_uri);

    ESP_LOGI(TAG, "serving https://<board-ip>:%d/ (dashboard, /api/metrics, /update)",
             CONFIG_MONITOR_HTTPS_PORT);
    return ESP_OK;
}

void http_service_stop(void)
{
    if (s_server != NULL) {
        httpd_ssl_stop(s_server);
        s_server = NULL;
    }
}

bool http_service_running(void)
{
    return s_server != NULL;
}
