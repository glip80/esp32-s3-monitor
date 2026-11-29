#include "cam_client.h"

#include <stdio.h>
#include <string.h>

#include "app_creds.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

static const char *TAG = "cam";

#define CAM_OVERVIEW_MAX 8192
#define CAM_JPEG_MAX     (96 * 1024)
#define CAM_RETRY_MS     10000
#define CAM_FIRST_DELAY_MS 10000
/* user:pass and its base64 form, sized for the longest pair NVS accepts.
   mbedtls_base64_encode() needs 4*ceil(n/3) + 1 bytes for n raw bytes: the
   extra byte is the terminating NUL. */
#define CAM_AUTH_RAW_MAX (2 * APP_CRED_MAX_LEN + 2)
#define CAM_AUTH_ENC_MAX (4 * ((CAM_AUTH_RAW_MAX + 2) / 3) + 1)

typedef struct {
    char *body;
    size_t len;
} response_t;

static cam_info_t s_infos[CAM_MAX_CAMERAS];
static uint16_t *s_frames[CAM_MAX_CAMERAS];
static uint32_t s_seq[CAM_MAX_CAMERAS];
static int s_count;
static int64_t s_last_ok_us;
static int s_fail_count;
static int s_last_error;
static bool s_started;
static SemaphoreHandle_t s_lock;

static char s_base[192];
static char s_auth[sizeof("Basic ") + CAM_AUTH_ENC_MAX];
/* The header destination must match the enlarged base64 scratch buffer: the old
   192-byte buffer capped the pair at ~138 raw bytes even though NVS accepts 255.
   The required sizes below are derived from APP_CRED_MAX_LEN, not from the CAM_*
   macros, so shrinking either buffer fails `make build`. */
_Static_assert(CAM_AUTH_RAW_MAX >= 2 * APP_CRED_MAX_LEN + 2,
               "cam raw buffer must hold two full-length NVS credentials");
_Static_assert(CAM_AUTH_ENC_MAX >= 4 * ((2 * APP_CRED_MAX_LEN + 3) / 3) + 1,
               "cam base64 buffer must hold the full raw pair and its NUL");
_Static_assert(sizeof(s_auth) >= sizeof("Basic ") + 4 * ((2 * APP_CRED_MAX_LEN + 3) / 3) + 1,
               "cam auth buffer must hold the full base64 pair");
static response_t s_overview;
static uint8_t *s_jpeg;
static size_t s_jpeg_len;
static uint16_t *s_scratch;

/* ------------------------------------------------------------------------- */
/* HTTP                                                                       */
/* ------------------------------------------------------------------------- */
static esp_err_t on_http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id != HTTP_EVENT_ON_DATA || evt->data == NULL) {
        return ESP_OK;
    }

    /* The same handler serves the small overview JSON and the JPEG body; the
       cap is the larger of the two so one buffer covers both requests. */
    response_t *resp = (response_t *)evt->user_data;
    if (resp != NULL) {
        const size_t room = CAM_OVERVIEW_MAX - 1 - resp->len;
        const size_t n = (size_t)evt->data_len < room ? (size_t)evt->data_len : room;
        memcpy(resp->body + resp->len, evt->data, n);
        resp->len += n;
        resp->body[resp->len] = '\0';
        return ESP_OK;
    }

    if (s_jpeg_len >= CAM_JPEG_MAX) {
        return ESP_OK; /* truncated; the status/size check will reject it */
    }
    const size_t room = CAM_JPEG_MAX - s_jpeg_len;
    const size_t n = (size_t)evt->data_len < room ? (size_t)evt->data_len : room;
    memcpy(s_jpeg + s_jpeg_len, evt->data, n);
    s_jpeg_len += n;
    return ESP_OK;
}

/* The dashboard user and password are runtime credentials: read them from NVS
   for each request so `secret cam-user ...` / `secret cam-pass ...` sent while
   the panel is running takes effect immediately. No user means an anonymous
   request, as before. Every local copy is wiped, including the encoded form. */
static void refresh_auth(void)
{
    char user[APP_CRED_MAX_LEN + 1] = {0};
    char pass[APP_CRED_MAX_LEN + 1] = {0};
    s_auth[0] = '\0';

    if (app_creds_get(APP_CRED_CAM_USER, user, sizeof(user))) {
        app_creds_get(APP_CRED_CAM_PASS, pass, sizeof(pass));
        char raw[CAM_AUTH_RAW_MAX];
        snprintf(raw, sizeof(raw), "%s:%s", user, pass);
        unsigned char encoded[CAM_AUTH_ENC_MAX];
        size_t encoded_len = 0;
        const int rc = mbedtls_base64_encode(encoded, sizeof(encoded), &encoded_len,
                                            (const unsigned char *)raw, strlen(raw));
        if (rc == 0 && encoded_len + sizeof("Basic ") <= sizeof(s_auth)) {
            snprintf(s_auth, sizeof(s_auth), "Basic %.*s",
                     (int)encoded_len, (char *)encoded);
        } else {
            ESP_LOGW(TAG, "dashboard credentials too long for a Basic header");
        }
        memset(encoded, 0, sizeof(encoded));
        memset(raw, 0, sizeof(raw));
    }
    memset(user, 0, sizeof(user));
    memset(pass, 0, sizeof(pass));
}

static esp_err_t http_get(const char *url, response_t *resp, int timeout_ms)
{
    if (resp != NULL) {
        resp->len = 0;
        resp->body[0] = '\0';
    } else {
        s_jpeg_len = 0;
    }
    refresh_auth();

    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = on_http_event,
        .user_data = resp,
        .timeout_ms = timeout_ms,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (s_auth[0] != '\0') {
        esp_http_client_set_header(client, "Authorization", s_auth);
    }
    const esp_err_t err = esp_http_client_perform(client);
    const int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        return err;
    }
    return status == 200 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

/* ------------------------------------------------------------------------- */
/* Parsing                                                                    */
/* ------------------------------------------------------------------------- */
static int parse_overview(const char *json, size_t len, cam_info_t *out, int max)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        ESP_LOGW(TAG, "overview is not JSON (%u B)", (unsigned)len);
        return -1;
    }
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "cameras");
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(root);
        return -1;
    }

    int n = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, list) {
        if (n >= max) {
            break;
        }
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
        const cJSON *online = cJSON_GetObjectItemCaseSensitive(item, "online");
        const cJSON *rec = cJSON_GetObjectItemCaseSensitive(item, "recording");
        if (!cJSON_IsString(id) || id->valuestring[0] == '\0') {
            continue;
        }
        cam_info_t *cam = &out[n++];
        memset(cam, 0, sizeof(*cam));
        snprintf(cam->id, sizeof(cam->id), "%s", id->valuestring);
        snprintf(cam->name, sizeof(cam->name), "%s",
                 cJSON_IsString(name) ? name->valuestring : id->valuestring);
        cam->online = cJSON_IsBool(online) && cJSON_IsTrue(online);
        if (cJSON_IsObject(rec)) {
            const cJSON *active = cJSON_GetObjectItemCaseSensitive(rec, "active");
            cam->recording = cJSON_IsBool(active) && cJSON_IsTrue(active);
        }
    }
    cJSON_Delete(root);
    return n;
}

static void store_overview(const cam_info_t *incoming, int n)
{
    cam_lock();
    for (int i = 0; i < n && i < CAM_MAX_CAMERAS; i++) {
        /* A dashboard reconfigured with a different camera at this slot gets a
           clean tile instead of the previous camera's last picture. */
        if (strcmp(s_infos[i].id, incoming[i].id) != 0) {
            s_seq[i] = 0;
            if (s_frames[i] != NULL) {
                memset(s_frames[i], 0, CAM_FRAME_BYTES);
            }
        }
        s_infos[i] = incoming[i];
    }
    for (int i = n; i < CAM_MAX_CAMERAS; i++) {
        s_infos[i].id[0] = '\0';
    }
    s_count = n;
    s_last_ok_us = esp_timer_get_time();
    cam_unlock();
}

static bool poll_overview(void)
{
    char url[256];
    snprintf(url, sizeof(url), "%s/api/overview", s_base);

    const esp_err_t err = http_get(url, &s_overview, 8000);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "overview failed (%s)", esp_err_to_name(err));
        return false;
    }

    cam_info_t parsed[CAM_MAX_CAMERAS];
    const int n = parse_overview(s_overview.body, s_overview.len, parsed,
                                 CAM_MAX_CAMERAS);
    if (n < 0) {
        return false;
    }
    store_overview(parsed, n);
    return true;
}

/* ------------------------------------------------------------------------- */
/* JPEG -> RGB565                                                             */
/* ------------------------------------------------------------------------- */
static bool decode_frame(const uint8_t *jpeg, size_t len, uint16_t *out)
{
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;

    jpeg_dec_handle_t dec = NULL;
    if (jpeg_dec_open(&config, &dec) != JPEG_ERR_OK || dec == NULL) {
        s_last_error = -1;
        return false;
    }

    jpeg_dec_io_t io = {0};
    io.inbuf = (uint8_t *)jpeg;
    io.inbuf_len = (int)len;
    jpeg_dec_header_info_t info = {0};
    jpeg_error_t err = jpeg_dec_parse_header(dec, &io, &info);
    if (err != JPEG_ERR_OK) {
        s_last_error = (int)err;
    } else if (info.width != CAM_FRAME_W || info.height != CAM_FRAME_H) {
        ESP_LOGW(TAG, "frame is %ux%u, expected %dx%d; skipped",
                 (unsigned)info.width, (unsigned)info.height,
                 CAM_FRAME_W, CAM_FRAME_H);
        s_last_error = -2;
        err = JPEG_ERR_UNSUPPORT_FMT;
    }
    if (err == JPEG_ERR_OK) {
        int out_len = 0;
        if (jpeg_dec_get_outbuf_len(dec, &out_len) != JPEG_ERR_OK ||
            out_len != CAM_FRAME_BYTES) {
            ESP_LOGW(TAG, "decoder wants %d B, buffer is %d B; skipped",
                     out_len, CAM_FRAME_BYTES);
            s_last_error = -3;
            err = JPEG_ERR_INVALID_PARAM;
        } else {
            io.outbuf = (uint8_t *)out;
            io.out_size = out_len;
            err = jpeg_dec_process(dec, &io);
            if (err != JPEG_ERR_OK) {
                s_last_error = (int)err;
            }
        }
    }

    jpeg_dec_close(dec);
    if (err == JPEG_ERR_OK) {
        s_last_error = 0;
    }
    return err == JPEG_ERR_OK;
}

static bool fetch_frame(int index, const cam_info_t *cam)
{
    char url[320];
    snprintf(url, sizeof(url),
             "%s/api/frame?cam=%s&w=%d&h=%d&t=%lu", s_base, cam->id,
             CAM_FRAME_W, CAM_FRAME_H,
             (unsigned long)(esp_timer_get_time() / 1000));

    const esp_err_t err = http_get(url, NULL, 8000);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s: frame failed (%s)", cam->id, esp_err_to_name(err));
        s_fail_count++;
        s_last_error = -1000 - (int)err;
        return false;
    }
    if (s_jpeg_len < 4 || s_jpeg[0] != 0xFF || s_jpeg[1] != 0xD8) {
        ESP_LOGW(TAG, "%s: reply is not JPEG (%u B)", cam->id, (unsigned)s_jpeg_len);
        s_fail_count++;
        s_last_error = -2001;
        return false;
    }
    if (!decode_frame(s_jpeg, s_jpeg_len, s_scratch)) {
        ESP_LOGW(TAG, "%s: decode failed (%u B)", cam->id, (unsigned)s_jpeg_len);
        s_fail_count++;
        return false;
    }

    cam_lock();
    if (s_frames[index] == NULL) {
        s_frames[index] = heap_caps_malloc(CAM_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    }
    const bool stored = s_frames[index] != NULL;
    if (stored) {
        memcpy(s_frames[index], s_scratch, CAM_FRAME_BYTES);
        s_seq[index]++;
    }
    cam_unlock();
    return stored;
}

static void fetch_frames(void)
{
    cam_info_t list[CAM_MAX_CAMERAS];
    int n = 0;
    cam_lock();
    n = s_count;
    memcpy(list, s_infos, sizeof(cam_info_t) * (size_t)n);
    cam_unlock();

    int shown = 0;
    for (int i = 0; i < n; i++) {
        if (!list[i].online) {
            continue;
        }
        if (fetch_frame(i, &list[i])) {
            shown++;
        }
        /* One camera at a time; the dashboard has a single ffmpeg grab per
           camera and the panel does not need a burst of four. */
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (n > 0) {
        ESP_LOGI(TAG, "%d of %d camera%s updated", shown, n, n == 1 ? "" : "s");
    }
}

/* ------------------------------------------------------------------------- */
/* Task                                                                       */
/* ------------------------------------------------------------------------- */
static void cam_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(CAM_FIRST_DELAY_MS));

    while (true) {
        const bool ok = poll_overview();
        if (ok) {
            fetch_frames();
        }
        vTaskDelay(pdMS_TO_TICKS(ok ? CONFIG_MONITOR_CAM_PERIOD_S * 1000
                                    : CAM_RETRY_MS));
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */
void cam_lock(void)
{
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

void cam_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

const cam_info_t *cam_infos(void)
{
    return s_infos;
}

int cam_count(void)
{
    return s_count;
}

const uint16_t *cam_frame(int index, uint32_t *seq)
{
    if (index < 0 || index >= CAM_MAX_CAMERAS) {
        return NULL;
    }
    if (seq != NULL) {
        *seq = s_seq[index];
    }
    return s_frames[index];
}

int cam_ready_count(void)
{
    int ready = 0;
    for (int i = 0; i < CAM_MAX_CAMERAS; i++) {
        if (s_seq[i] > 0) {
            ready++;
        }
    }
    return ready;
}

int cam_fail_count(void)
{
    return s_fail_count;
}

int cam_last_error(void)
{
    return s_last_error;
}

int cam_age_s(void)
{
    if (s_last_ok_us == 0) {
        return -1;
    }
    return (int)((esp_timer_get_time() - s_last_ok_us) / 1000000);
}

bool cam_configured(void)
{
    return CONFIG_MONITOR_CAM_URL[0] != '\0';
}

bool cam_online(void)
{
    return s_started && s_last_ok_us != 0 &&
           cam_age_s() < CONFIG_MONITOR_CAM_PERIOD_S * 3;
}

esp_err_t cam_start(void)
{
    if (s_started) {
        return ESP_OK;
    }
    if (CONFIG_MONITOR_CAM_URL[0] == '\0') {
        ESP_LOGW(TAG, "no MONITOR_CAM_URL: the cameras tab stays empty");
        return ESP_ERR_INVALID_STATE;
    }

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    snprintf(s_base, sizeof(s_base), "%s", CONFIG_MONITOR_CAM_URL);
    size_t n = strlen(s_base);
    while (n > 0 && s_base[n - 1] == '/') {
        s_base[--n] = '\0';
    }

    /* The header is rebuilt from NVS on every request by http_get(). Keeping
       s_auth empty until then avoids a build-time copy of the credentials. */
    s_auth[0] = '\0';

    s_overview.body = heap_caps_malloc(CAM_OVERVIEW_MAX, MALLOC_CAP_SPIRAM);
    s_jpeg = heap_caps_malloc(CAM_JPEG_MAX, MALLOC_CAP_SPIRAM);
    s_scratch = heap_caps_aligned_alloc(16, CAM_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    if (s_overview.body == NULL || s_jpeg == NULL || s_scratch == NULL) {
        ESP_LOGE(TAG, "not enough PSRAM for the camera feed");
        return ESP_ERR_NO_MEM;
    }

    /* JPEG decode and HTTP both want stack, and internal RAM is the scarce
       pool: this task's 8 KB lives in PSRAM. It never touches flash, so it is
       safe there (CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY). */
    if (xTaskCreateWithCaps(cam_task, "cam_poll", 8192, NULL, 3, NULL,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;
    s_fail_count = 0;
    s_last_error = 0;

    ESP_LOGI(TAG, "polling %s every %d s", s_base, CONFIG_MONITOR_CAM_PERIOD_S);
    return ESP_OK;
}
