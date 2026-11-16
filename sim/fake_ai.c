/*
 * Simulator stand-in for net/ai_chat.c.
 *
 * The panel's chat lives behind FreeRTOS, esp_http_client and a PSRAM task;
 * none of that exists on the host. This file implements the same symbols and
 * replays a scripted reply against the simulator's virtual clock, so a
 * screenshot is reproducible and the keyboard -> send -> bubble path can be
 * asserted without a board.
 *
 * The script advances inside ai_chat_view(), which is the only call the UI
 * makes, so the fake needs no timer of its own and cannot drift from the frame
 * being rendered.
 */
#include "ai_chat.h"

#include <stdio.h>
#include <string.h>

#include "sim.h"

#define REPLY_MS 2200
#define FIRST_MS 420
#define CHAR_MS  32

typedef struct {
    const char *emotion;
    ai_emotion_t e;
    const char *text;
} scripted_t;

static const scripted_t k_replies[] = {
    {"happy", AI_EMOTION_HAPPY, "A puppy! What breed? I would love to meet one."},
    {"curious", AI_EMOTION_CURIOUS, "I see a dark room, a warm lamp and a very patient plant."},
    {"neutral", AI_EMOTION_NEUTRAL, "I am running on your Mac, a few metres away from this panel."},
};

static ai_view_t s_view;
static uint32_t s_start_ms;
static int s_turn;
static bool s_busy;
static bool s_init;

static void push(bool from_user, const char *text)
{
    if (s_view.count == AI_RING) {
        memmove(&s_view.messages[0], &s_view.messages[1],
                sizeof(ai_message_t) * (AI_RING - 1));
        s_view.count--;
    }
    ai_message_t *m = &s_view.messages[s_view.count++];
    m->from_user = from_user;
    snprintf(m->text, sizeof(m->text), "%s", text);
    s_view.transcript_seq++;
}

esp_err_t ai_chat_start(void)
{
    s_init = true;
    memset(&s_view, 0, sizeof(s_view));
    s_view.emotion = AI_EMOTION_NEUTRAL;
    s_view.state = AI_STATE_IDLE;
    s_view.online = true;
    s_view.configured = true;
    return ESP_OK;
}

esp_err_t ai_chat_send(const char *text)
{
    if (s_busy || text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    push(true, text);
    s_busy = true;
    s_start_ms = sim_now_ms();
    /* The card draws the elapsed clock from ai_view_t.started_ms against
       esp_timer_get_time(), which the host maps to sim_now_ms(); stamping it
       here is what lets the simulator catch a mismatched time base. */
    s_view.started_ms = s_start_ms;
    s_view.state = AI_STATE_WAITING;
    s_view.streaming[0] = '\0';
    s_view.revision++;
    return ESP_OK;
}

void ai_chat_cancel(void)
{
    s_busy = false;
    s_view.state = AI_STATE_IDLE;
    s_view.streaming[0] = '\0';
    s_view.revision++;
}

void ai_chat_lock(void) {}
void ai_chat_unlock(void) {}

const ai_view_t *ai_chat_view(void)
{
    if (!s_init) {
        ai_chat_start(); /* the panel calls this from main.c; the sim does not */
    }
    if (!s_busy) {
        return &s_view;
    }

    const scripted_t *r = &k_replies[s_turn % (int)(sizeof(k_replies) / sizeof(k_replies[0]))];
    const uint32_t elapsed = sim_now_ms() - s_start_ms;

    if (elapsed < FIRST_MS) {
        return &s_view;
    }

    if (elapsed >= REPLY_MS) {
        push(false, r->text);
        s_view.emotion = r->e;
        s_view.state = AI_STATE_IDLE;
        s_view.streaming[0] = '\0';
        s_view.revision++;
        s_busy = false;
        s_turn++;
        return &s_view;
    }

    const size_t len = strlen(r->text);
    size_t shown = (size_t)((elapsed - FIRST_MS) / CHAR_MS);
    if (shown > len) {
        shown = len;
    }

    /* The tag is "typed" first, then the text, so the fake exercises the same
       hold-back-then-strip path the real parser does. */
    char with_tag[AI_TEXT_MAX];
    snprintf(with_tag, sizeof(with_tag), "[%s] %s", r->emotion, r->text);
    if (shown < strlen(r->emotion) + 2) {
        snprintf(s_view.streaming, sizeof(s_view.streaming), "%.*s", (int)shown, with_tag);
    } else {
        snprintf(s_view.streaming, sizeof(s_view.streaming), "%s", r->text);
        s_view.emotion = r->e;
    }
    s_view.state = AI_STATE_STREAMING;
    s_view.revision++;
    return &s_view;
}
