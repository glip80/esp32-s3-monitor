#include "ai_chat.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "ai";

#define AI_PUBLISH_MS    80
/* A cold model load is 13-18 s and the socket timeout must cover it, so the
   turn deadline is derived from the same setting rather than hard-coded. */
#define AI_DEADLINE_US   ((int64_t)(CONFIG_MONITOR_AI_TIMEOUT_S + 30) * 1000 * 1000)
#define AI_HISTORY_MSGS  6

typedef struct {
    char base[160];
    char url[192];
    char auth[96];
    char model[64];
    char system[384];
} ai_ctx_t;

static ai_ctx_t s_ctx;
static ai_view_t *s_view;      /* PSRAM: the UI reads this under s_lock */
static ai_message_t *s_queue;  /* PSRAM: prompts waiting for the task   */
static int s_qhead;
static int s_qlen;
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static bool s_started;
static volatile bool s_cancel;
static ai_sse_t s_sse; /* task-private */

/* ------------------------------------------------------------------------- */
/* View helpers                                                              */
/* ------------------------------------------------------------------------- */
void ai_chat_lock(void)
{
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

void ai_chat_unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

const ai_view_t *ai_chat_view(void)
{
    return s_view;
}

static void push_message(bool from_user, const char *text)
{
    ai_view_t *v = s_view;
    if (v->count == AI_RING) {
        memmove(&v->messages[0], &v->messages[1],
                sizeof(ai_message_t) * (AI_RING - 1));
        v->count--;
    }
    ai_message_t *m = &v->messages[v->count++];
    m->from_user = from_user;
    snprintf(m->text, sizeof(m->text), "%s", text);
    v->transcript_seq++;
}

/* ------------------------------------------------------------------------- */
/* Request body                                                              */
/* ------------------------------------------------------------------------- */
static char *build_body(void)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON_AddStringToObject(root, "model", s_ctx.model);
    cJSON_AddNumberToObject(root, "max_tokens", CONFIG_MONITOR_AI_MAX_TOKENS);
    cJSON_AddNumberToObject(root, "temperature", 0.7);
    cJSON_AddBoolToObject(root, "stream", true);

    /* Qwen and friends reason before answering; on a 7" panel the reasoning
       would eat the whole token budget and leave delta.content empty. */
    cJSON *tmpl = cJSON_AddObjectToObject(root, "chat_template_kwargs");
    if (tmpl != NULL) {
        cJSON_AddBoolToObject(tmpl, "enable_thinking", false);
    }

    cJSON *msgs = cJSON_AddArrayToObject(root, "messages");
    if (msgs == NULL) {
        cJSON_Delete(root);
        return NULL;
    }

    cJSON *sys = cJSON_CreateObject();
    cJSON_AddStringToObject(sys, "role", "system");
    cJSON_AddStringToObject(sys, "content", s_ctx.system);
    cJSON_AddItemToArray(msgs, sys);

    ai_chat_lock();
    int first = (s_view->count > AI_HISTORY_MSGS) ? s_view->count - AI_HISTORY_MSGS : 0;
    while (first < s_view->count && !s_view->messages[first].from_user) {
        first++; /* a window that opens on an assistant turn confuses the model */
    }
    for (int i = first; i < s_view->count; i++) {
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "role", s_view->messages[i].from_user ? "user" : "assistant");
        cJSON_AddStringToObject(m, "content", s_view->messages[i].text);
        cJSON_AddItemToArray(msgs, m);
    }
    ai_chat_unlock();

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

/* ------------------------------------------------------------------------- */
/* Streaming                                                                 */
/* ------------------------------------------------------------------------- */
static void publish_stream(void)
{
    ai_chat_lock();
    s_view->state = AI_STATE_STREAMING;
    s_view->emotion = (s_sse.emotion == AI_EMOTION_NONE) ? s_view->emotion : s_sse.emotion;
    snprintf(s_view->streaming, sizeof(s_view->streaming), "%s", ai_sse_visible_text(&s_sse));
    s_view->revision++;
    ai_chat_unlock();
}

/* A cancelled turn is not an error: keep whatever arrived, go back to idle and
   leave `online` alone (an early cancel never reached the server at all). */
static void finish_cancelled(void)
{
    ai_chat_lock();
    if (s_sse.len > 0) {
        push_message(false, s_sse.text);
    }
    s_view->state = AI_STATE_IDLE;
    s_view->streaming[0] = '\0';
    s_view->revision++;
    ai_chat_unlock();
}

static void finish_turn(bool ok, const char *why)
{
    ai_chat_lock();
    if (ok) {
        if (s_sse.len > 0) {
            push_message(false, s_sse.text);
        }
        if (s_sse.emotion != AI_EMOTION_NONE) {
            s_view->emotion = s_sse.emotion;
        }
        s_view->state = AI_STATE_IDLE;
        s_view->online = true;
        s_view->error[0] = '\0';
    } else {
        s_view->state = AI_STATE_ERROR;
        s_view->online = false;
        snprintf(s_view->error, sizeof(s_view->error), "%s", why != NULL ? why : "failed");
    }
    s_view->streaming[0] = '\0';
    s_view->revision++;
    ai_chat_unlock();
}

static void read_stream(esp_http_client_handle_t client, int64_t t0)
{
    char line[AI_SSE_LINE_MAX];
    size_t ll = 0;
    char buf[512];
    int64_t last_pub = 0;
    bool logged_first = false;
    bool dropped = false;
    bool warned_drop = false;
    const int64_t deadline = esp_timer_get_time() + AI_DEADLINE_US;

    while (!s_cancel && esp_timer_get_time() < deadline) {
        const int n = esp_http_client_read(client, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        for (int i = 0; i < n; i++) {
            const char ch = buf[i];
            if (ch == '\n') {
                line[ll] = '\0';
                if (dropped) {
                    if (!warned_drop) {
                        warned_drop = true;
                        ESP_LOGW(TAG, "SSE line over %u bytes dropped", (unsigned)sizeof(line));
                    }
                    dropped = false;
                    ll = 0;
                    continue;
                }
                if (ai_sse_line(&s_sse, line, ll) == 1) {
                    if (!logged_first) {
                        logged_first = true;
                        ESP_LOGI(TAG, "first token %lld ms",
                                 (long long)((esp_timer_get_time() - t0) / 1000));
                    }
                    const int64_t now = esp_timer_get_time();
                    if (now - last_pub > AI_PUBLISH_MS * 1000) {
                        last_pub = now;
                        publish_stream();
                    }
                }
                ll = 0;
            } else if (ll + 1 < sizeof(line)) {
                line[ll++] = ch;
            } else {
                /* Past the buffer: drop the whole line rather than hand a
                   truncated chunk to the parser and silently lose its tail. */
                dropped = true;
            }
        }
        if (s_sse.done) {
            break;
        }
    }
    if (ll > 0) {
        line[ll] = '\0';
        ai_sse_line(&s_sse, line, ll);
    }
    ai_sse_finish(&s_sse);
    publish_stream();
}

/* ------------------------------------------------------------------------- */
/* One turn                                                                  */
/* ------------------------------------------------------------------------- */
static void run_turn(const char *prompt)
{
    (void)prompt; /* the prompt is already in the ring */

    if (s_cancel) {
        finish_cancelled();
        return;
    }

    char *body = build_body();
    if (body == NULL) {
        finish_turn(false, "out of memory");
        return;
    }

    const size_t body_len = strlen(body);
    esp_http_client_config_t cfg = {
        .url = s_ctx.url,
        .timeout_ms = CONFIG_MONITOR_AI_TIMEOUT_S * 1000,
        .buffer_size = 1024,
        .buffer_size_tx = 1024,
        /* Belt and braces: this code uses open/write/fetch_headers/read, which
           never follows a redirect, but a later refactor to perform() would
           forward the bearer header to whatever host the server names. */
        .disable_auto_redirect = true,
    };

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        cJSON_free(body);
        finish_turn(false, "no http client");
        return;
    }

    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    if (s_ctx.auth[0] != '\0') {
        esp_http_client_set_header(client, "Authorization", s_ctx.auth);
    }

    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = esp_http_client_open(client, (int)body_len);
    if (err != ESP_OK) {
        esp_http_client_cleanup(client);
        cJSON_free(body);
        finish_turn(false, "no connection");
        return;
    }

    size_t sent = 0;
    while (sent < body_len) {
        const int n = esp_http_client_write(client, body + sent, (int)(body_len - sent));
        if (n <= 0) {
            break;
        }
        sent += (size_t)n;
    }
    cJSON_free(body);

    if (sent < body_len) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        finish_turn(false, "write failed");
        return;
    }

    esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);

    if (status != 200) {
        char why[48];
        if (status == 401 || status == 403) {
            snprintf(why, sizeof(why), "key rejected (%d)", status);
        } else if (status == 404) {
            snprintf(why, sizeof(why), "no such model (%d)", status);
        } else {
            snprintf(why, sizeof(why), "HTTP %d", status);
        }
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        ESP_LOGW(TAG, "turn failed: %s", why);
        finish_turn(false, why);
        return;
    }

    ai_sse_reset(&s_sse);
    read_stream(client, t0);

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (s_cancel) {
        /* A cancelled turn keeps whatever text already arrived: the user tapped
           SEND to stop the model, not to lose the sentence on screen. */
        finish_cancelled();
    } else if (s_sse.len == 0) {
        finish_turn(false, s_sse.saw_reasoning ? "model only reasoned" : "empty reply");
    } else {
        ESP_LOGI(TAG, "reply %u chars, emotion %s", (unsigned)s_sse.len,
                 ai_emotion_name(s_sse.emotion));
        finish_turn(true, NULL);
    }
}

static bool dequeue(char *out, size_t len)
{
    bool got = false;
    ai_chat_lock();
    if (s_qlen > 0) {
        snprintf(out, len, "%s", s_queue[s_qhead].text);
        s_qhead = (s_qhead + 1) % AI_QUEUE;
        s_qlen--;
        got = true;
    }
    ai_chat_unlock();
    return got;
}

static void ai_task(void *arg)
{
    (void)arg;
    char prompt[AI_MSG_MAX];

    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (dequeue(prompt, sizeof(prompt))) {
            run_turn(prompt);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */
void ai_chat_cancel(void)
{
    s_cancel = true;
}

esp_err_t ai_chat_send(const char *text)
{
    if (!s_started || text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }

    ai_chat_lock();
    if (s_view->state == AI_STATE_WAITING || s_view->state == AI_STATE_STREAMING) {
        ai_chat_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_qlen >= AI_QUEUE) {
        ai_chat_unlock();
        return ESP_ERR_NO_MEM;
    }

    push_message(true, text);
    snprintf(s_queue[(s_qhead + s_qlen) % AI_QUEUE].text, AI_MSG_MAX, "%s", text);
    s_queue[(s_qhead + s_qlen) % AI_QUEUE].from_user = true;
    s_qlen++;

    /* Cleared here, not in the task: a tap between this call and the task
       waking must survive, because that is exactly the cold-load window. */
    s_cancel = false;
    s_view->state = AI_STATE_WAITING;
    s_view->started_ms = (uint32_t)(esp_timer_get_time() / 1000);
    s_view->streaming[0] = '\0';
    s_view->error[0] = '\0';
    s_view->revision++;
    ai_chat_unlock();

    xTaskNotifyGive(s_task);
    return ESP_OK;
}

#if CONFIG_MONITOR_AI_SELFTEST
static void selftest_fire(void *arg)
{
    (void)arg;
    ESP_LOGW(TAG, "selftest: sending one prompt");
    ai_chat_send("How are you today?");
}
#endif

static void *json_alloc(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

static void json_free(void *ptr)
{
    heap_caps_free(ptr);
}

esp_err_t ai_chat_start(void)
{
    if (s_started) {
        return ESP_OK;
    }

    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    /* Allocated once: an empty URL or key returns early below and leaves the
       store in place for the UI, and a retry must not allocate a second copy. */
    if (s_view == NULL) {
        s_view = heap_caps_calloc(1, sizeof(ai_view_t), MALLOC_CAP_SPIRAM);
        s_queue = heap_caps_calloc(AI_QUEUE, sizeof(ai_message_t), MALLOC_CAP_SPIRAM);
        if (s_view == NULL || s_queue == NULL) {
            ESP_LOGE(TAG, "no PSRAM for the chat store");
            heap_caps_free(s_view);
            heap_caps_free(s_queue);
            s_view = NULL;
            s_queue = NULL;
            return ESP_ERR_NO_MEM;
        }
        s_view->state = AI_STATE_IDLE;
        s_view->emotion = AI_EMOTION_NEUTRAL;
    }

    snprintf(s_ctx.base, sizeof(s_ctx.base), "%s", CONFIG_MONITOR_AI_URL);
    size_t base_len = strlen(s_ctx.base);
    while (base_len > 0 && s_ctx.base[base_len - 1] == '/') {
        s_ctx.base[--base_len] = '\0';
    }
    snprintf(s_ctx.url, sizeof(s_ctx.url), "%s/v1/chat/completions", s_ctx.base);
    snprintf(s_ctx.model, sizeof(s_ctx.model), "%s", CONFIG_MONITOR_AI_MODEL);
    snprintf(s_ctx.system, sizeof(s_ctx.system),
             "You are %s. Answer in at most two short sentences, under 240 characters. "
             "Start every reply with exactly one emotion tag from this list: "
             "[neutral] [happy] [curious] [sad] [angry] [surprised] [sleepy], then a space, "
             "then the reply. Never explain or repeat the tag.",
             CONFIG_MONITOR_AI_PERSONA);

    if (CONFIG_MONITOR_AI_KEY[0] != '\0') {
        if (strlen(CONFIG_MONITOR_AI_KEY) + 8 > sizeof(s_ctx.auth)) {
            ESP_LOGE(TAG, "MONITOR_AI_KEY is %u chars, the buffer holds %u: it will be truncated",
                     (unsigned)strlen(CONFIG_MONITOR_AI_KEY),
                     (unsigned)(sizeof(s_ctx.auth) - 8));
        }
        snprintf(s_ctx.auth, sizeof(s_ctx.auth), "Bearer %s", CONFIG_MONITOR_AI_KEY);
    }

    /* Every cJSON allocation from here on comes from PSRAM. ha_client installs
       the same hooks; doing it twice with the same pair is harmless. */
    cJSON_Hooks hooks = {.malloc_fn = json_alloc, .free_fn = json_free};
    cJSON_InitHooks(&hooks);

    if (s_ctx.base[0] == '\0' || s_ctx.auth[0] == '\0') {
        ESP_LOGW(TAG, "no %s in MONITOR_AI_%s: the AI tab stays offline",
                 s_ctx.base[0] == '\0' ? "URL" : "key",
                 s_ctx.base[0] == '\0' ? "URL" : "KEY");
        return ESP_ERR_INVALID_STATE;
    }

    if (xTaskCreateWithCaps(ai_task, "ai_chat", 8192, NULL, 3, &s_task,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "no task");
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    s_view->configured = true;
    ESP_LOGI(TAG, "%s model=%s", s_ctx.url, s_ctx.model);

#if CONFIG_MONITOR_AI_SELFTEST
    /* One prompt after the link is up, so a headless board proves the whole
       path: request, stream, tag, emotion. The reply shows in the log. */
    esp_timer_create_args_t args = {
        .callback = selftest_fire,
        .name = "ai_selftest",
    };
    esp_timer_handle_t timer = NULL;
    if (esp_timer_create(&args, &timer) == ESP_OK) {
        esp_timer_start_once(timer, 6000 * 1000);
    }
#endif

    return ESP_OK;
}
