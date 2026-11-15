/*
 * AI tab: the visual half (face or orb), a transcript, three shortcuts and a
 * keyboard sheet.
 *
 * The page owns no network code. It reads ai_chat_view() under the chat lock on
 * its own 120 ms timer and redraws only when the view's revision changes, so a
 * streaming reply costs one label update per tick instead of a rebuild.
 */
#include "ui_ai.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "ai_chat.h"
#include "ui_theme.h"
#include "ui_visual.h"

#define AI_CARD_W   232
#define AI_CHAT_X   248
#define AI_CHAT_W   (UI_BODY_W - AI_CHAT_X)
#define AI_TR_H     224
#define AI_CHIP_W   160
#define AI_CHIP_H   32
#define AI_FIELD_W  376
#define AI_SEND_W   120
#define AI_ROW_H    44

static const char *k_chips[] = {"HOW ARE YOU?", "TELL ME A JOKE", "WHAT DO YOU SEE?"};
static const char *k_chip_text[] = {
    "How are you today?",
    "Tell me a joke.",
    "What can you see from where you are?",
};

static lv_obj_t *s_page;
static lv_obj_t *s_tr;         /* transcript                              */
static lv_obj_t *s_stream_row; /* row holding the live bubble, or NULL    */
static lv_obj_t *s_stream_lbl;
static lv_obj_t *s_empty;
static lv_obj_t *s_sheet;      /* input sheet overlay                     */
static lv_obj_t *s_ta;
static lv_obj_t *s_kb;

static uint32_t s_last_seq = UINT32_MAX; /* first tick must rebuild */
static uint32_t s_last_rev = UINT32_MAX;
static ai_state_t s_last_state = (ai_state_t)-1;
static ai_emotion_t s_last_emotion = AI_EMOTION_NONE;
static uint32_t s_sent_tick;
static bool s_visible = true;

/* ------------------------------------------------------------------------- */
/* Transcript                                                                */
/* ------------------------------------------------------------------------- */
static void clear_transcript(void)
{
    if (s_tr == NULL) {
        return;
    }
    lv_obj_clean(s_tr);
    s_stream_row = NULL;
    s_stream_lbl = NULL;
    s_empty = NULL;
}

static lv_obj_t *add_row(bool from_user)
{
    lv_obj_t *row = lv_obj_create(s_tr);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, AI_CHAT_W);
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, from_user ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, false);
    return row;
}

static lv_obj_t *add_bubble(lv_obj_t *row, bool from_user, const char *text)
{
    lv_obj_t *bub = lv_obj_create(row);
    lv_obj_set_width(bub, LV_SIZE_CONTENT);
    lv_obj_set_height(bub, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(bub, 380, 0);
    lv_obj_set_style_pad_hor(bub, 13, 0);
    lv_obj_set_style_pad_ver(bub, 9, 0);
    lv_obj_set_style_radius(bub, 12, 0);
    lv_obj_set_style_border_width(bub, 1, 0);
    lv_obj_set_style_bg_color(bub, from_user ? UI_ACCENT : UI_CARD, 0);
    lv_obj_set_style_bg_opa(bub, from_user ? LV_OPA_20 : LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bub, from_user ? UI_ACCENT : UI_LINE, 0);
    lv_obj_set_style_border_opa(bub, from_user ? LV_OPA_30 : LV_OPA_COVER, 0);
    lv_obj_set_scrollable(bub, false);
    lv_obj_set_clickable(bub, false);

    /* LV_LABEL_LONG_WRAP wraps at the object's width, and LV_SIZE_CONTENT has
       none -- so measure the text and clamp it to the bubble's inner width.
       Short replies stay snug, long ones wrap instead of running off the column. */
    const int inner_max = 380 - 2 * 13;
    lv_point_t measured;
    lv_txt_get_size(&measured, text, &lv_font_montserrat_16, 0, 0, LV_COORD_MAX,
                    LV_TEXT_FLAG_NONE);
    lv_obj_t *lbl = lv_label_create(bub);
    lv_obj_set_width(lbl, measured.x < inner_max ? measured.x : inner_max);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lbl, UI_TEXT, 0);
    lv_label_set_text(lbl, text);
    return lbl;
}

static void rebuild_transcript(const ai_view_t *v)
{
    clear_transcript();

    if (v->count == 0) {
        s_empty = lv_label_create(s_tr);
        lv_obj_set_style_text_font(s_empty, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(s_empty, UI_MUTED, 0);
        lv_obj_set_style_text_letter_space(s_empty, 1, 0);
        lv_label_set_text(s_empty, "ASK ME ANYTHING");
        return;
    }

    for (int i = 0; i < v->count; i++) {
        lv_obj_t *row = add_row(v->messages[i].from_user);
        add_bubble(row, v->messages[i].from_user, v->messages[i].text);
    }
    lv_obj_scroll_to_y(s_tr, LV_COORD_MAX, LV_ANIM_OFF);
}

static void ensure_stream_bubble(void)
{
    if (s_stream_row != NULL) {
        return;
    }
    s_stream_row = add_row(false);
    s_stream_lbl = add_bubble(s_stream_row, false, "");
    /* An empty string measures 0 px, and a 0 px label wraps one glyph per line:
       seed the bubble at the wrap width so the reply is visible as it streams. */
    if (s_stream_lbl != NULL) {
        lv_obj_set_width(s_stream_lbl, 380 - 2 * 13);
    }
}

static void update_stream(const ai_view_t *v)
{
    if (v->state != AI_STATE_STREAMING || v->streaming[0] == '\0') {
        return;
    }
    ensure_stream_bubble();
    if (s_stream_lbl != NULL) {
        lv_label_set_text(s_stream_lbl, v->streaming);
        lv_obj_scroll_to_y(s_tr, LV_COORD_MAX, LV_ANIM_OFF);
    }
}

/* ------------------------------------------------------------------------- */
/* Input sheet                                                               */
/* ------------------------------------------------------------------------- */
static void sheet_close(void)
{
    if (s_sheet != NULL) {
        lv_obj_set_hidden(s_sheet, true);
    }
}

static void send_text(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return;
    }
    if (ai_chat_send(text) == ESP_OK) {
        s_sent_tick = lv_tick_get();
    } else {
        /* A second send while a turn runs means "stop": the page has no other
           stop control, and ai_chat_cancel keeps the text that already arrived. */
        ai_chat_cancel();
    }
}

static void sheet_send(void)
{
    if (s_ta == NULL) {
        return;
    }
    send_text(lv_textarea_get_text(s_ta));
    lv_textarea_set_text(s_ta, "");
    sheet_close();
}

static void on_send_clicked(lv_event_t *e)
{
    (void)e;
    sheet_send();
}

static void on_close_clicked(lv_event_t *e)
{
    (void)e;
    sheet_close();
}

static void on_kb_ready(lv_event_t *e)
{
    (void)e;
    sheet_send();
}

static void on_kb_cancel(lv_event_t *e)
{
    (void)e;
    sheet_close();
}

static void on_field_clicked(lv_event_t *e)
{
    (void)e;
    if (s_sheet == NULL) {
        return;
    }
    lv_obj_set_hidden(s_sheet, false);
    lv_obj_move_foreground(s_sheet);
    if (s_kb != NULL && s_ta != NULL) {
        lv_keyboard_set_textarea(s_kb, s_ta);
        lv_keyboard_set_mode(s_kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    }
}

static void on_chip_clicked(lv_event_t *e)
{
    const int idx = (int)(intptr_t)lv_event_get_user_data(e);
    send_text(k_chip_text[idx]);
}

static lv_obj_t *flat_button(lv_obj_t *parent, const char *text, int w, int h,
                             lv_event_cb_t cb, void *user)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_bg_color(btn, UI_CARD, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, UI_LINE, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lbl, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(lbl, 1, 0);
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
    return btn;
}

static void build_sheet(lv_obj_t *page, int w, int h)
{
    s_sheet = lv_obj_create(page);
    lv_obj_remove_style_all(s_sheet);
    lv_obj_set_size(s_sheet, w, h);
    lv_obj_set_pos(s_sheet, 0, 0);
    lv_obj_set_style_bg_color(s_sheet, UI_BG, 0);
    lv_obj_set_style_bg_opa(s_sheet, LV_OPA_90, 0);
    lv_obj_set_style_pad_all(s_sheet, 0, 0);
    lv_obj_set_scrollable(s_sheet, false);
    lv_obj_set_hidden(s_sheet, true);

    s_ta = lv_textarea_create(s_sheet);
    lv_obj_set_pos(s_ta, 16, 8);
    lv_obj_set_size(s_ta, 520, 44);
    lv_textarea_set_one_line(s_ta, true);
    lv_textarea_set_max_length(s_ta, 200);
    lv_textarea_set_placeholder_text(s_ta, "ASK SOMETHING...");
    lv_obj_set_style_text_font(s_ta, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_ta, UI_TEXT, 0);
    lv_obj_set_style_bg_color(s_ta, UI_CARD, 0);
    lv_obj_set_style_border_color(s_ta, UI_LINE, 0);
    lv_obj_set_style_border_width(s_ta, 1, 0);
    lv_obj_set_style_radius(s_ta, 12, 0);

    lv_obj_t *send = lv_button_create(s_sheet);
    lv_obj_set_pos(send, 544, 8);
    lv_obj_set_size(send, 120, 44);
    lv_obj_set_style_radius(send, 12, 0);
    lv_obj_set_style_bg_color(send, UI_ACCENT, 0);
    lv_obj_set_style_bg_opa(send, LV_OPA_20, 0);
    lv_obj_set_style_border_width(send, 1, 0);
    lv_obj_set_style_border_color(send, UI_ACCENT, 0);
    lv_obj_set_style_shadow_width(send, 0, 0);
    lv_obj_add_event_cb(send, on_send_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *send_lbl = lv_label_create(send);
    lv_obj_set_style_text_font(send_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(send_lbl, UI_ACCENT, 0);
    lv_obj_set_style_text_letter_space(send_lbl, 2, 0);
    lv_label_set_text(send_lbl, "SEND");
    lv_obj_center(send_lbl);

    lv_obj_t *close = lv_button_create(s_sheet);
    lv_obj_set_pos(close, 672, 8);
    lv_obj_set_size(close, 64, 44);
    lv_obj_set_style_radius(close, 12, 0);
    lv_obj_set_style_bg_color(close, UI_CARD, 0);
    lv_obj_set_style_border_width(close, 1, 0);
    lv_obj_set_style_border_color(close, UI_LINE, 0);
    lv_obj_set_style_shadow_width(close, 0, 0);
    lv_obj_add_event_cb(close, on_close_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *close_lbl = lv_label_create(close);
    lv_obj_set_style_text_font(close_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(close_lbl, UI_MUTED, 0);
    lv_label_set_text(close_lbl, "X");
    lv_obj_center(close_lbl);

    s_kb = lv_keyboard_create(s_sheet);
    lv_obj_set_pos(s_kb, 16, 60);
    lv_obj_set_size(s_kb, 720, h - 68);
    lv_keyboard_set_textarea(s_kb, s_ta);
    lv_keyboard_set_mode(s_kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_add_event_cb(s_kb, on_kb_ready, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(s_kb, on_kb_cancel, LV_EVENT_CANCEL, NULL);
}

/* ------------------------------------------------------------------------- */
/* Refresh                                                                   */
/* ------------------------------------------------------------------------- */
static void on_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_visible) {
        return;
    }

    ai_chat_lock();
    const ai_view_t *v = ai_chat_view();
    if (v == NULL) {
        ai_chat_unlock();
        return;
    }

    const uint32_t rev = v->revision;
    const ai_state_t state = v->state;
    const ai_emotion_t emotion = v->emotion;

    if (v->transcript_seq != s_last_seq) {
        rebuild_transcript(v);
        s_last_seq = v->transcript_seq;
    }
    if (rev != s_last_rev) {
        update_stream(v);
        s_last_rev = rev;
    }
    ai_chat_unlock();

    if (state != s_last_state) {
        ui_visual_set_state(state);
        s_last_state = state;
    }
    if (emotion != s_last_emotion) {
        ui_visual_set_emotion(emotion);
        s_last_emotion = emotion;
    }

    if (state == AI_STATE_IDLE || state == AI_STATE_ERROR) {
        if (s_stream_row != NULL) {
            lv_obj_delete(s_stream_row); /* the transcript rebuild owns the rest */
        }
        s_stream_row = NULL;
        s_stream_lbl = NULL;
    }
    ui_visual_set_level(0.0f); /* phase 2 feeds the real level here */
}

/* ------------------------------------------------------------------------- */
/* Public                                                                    */
/* ------------------------------------------------------------------------- */
lv_obj_t *ui_ai_create(lv_obj_t *parent, int x, int y, int w, int h)
{
    s_page = lv_obj_create(parent);
    lv_obj_remove_style_all(s_page);
    lv_obj_set_pos(s_page, x, y);
    lv_obj_set_size(s_page, w, h);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_page, 0, 0);
    lv_obj_set_scrollable(s_page, false);

    ui_visual_create(s_page, 0, 0, AI_CARD_W, h);

    /* Chat column */
    lv_obj_t *col = lv_obj_create(s_page);
    lv_obj_remove_style_all(col);
    lv_obj_set_pos(col, AI_CHAT_X, 0);
    lv_obj_set_size(col, AI_CHAT_W, h);
    lv_obj_set_style_pad_all(col, 0, 0);
    lv_obj_set_scrollable(col, false);

    s_tr = lv_obj_create(col);
    lv_obj_remove_style_all(s_tr);
    lv_obj_set_pos(s_tr, 0, 0);
    lv_obj_set_size(s_tr, AI_CHAT_W, AI_TR_H);
    lv_obj_set_flex_flow(s_tr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_tr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(s_tr, 8, 0);
    lv_obj_set_style_pad_all(s_tr, 0, 0);
    lv_obj_set_scroll_dir(s_tr, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_tr, LV_SCROLLBAR_MODE_AUTO);

    for (int i = 0; i < 3; i++) {
        lv_obj_t *chip = flat_button(col, k_chips[i], AI_CHIP_W, AI_CHIP_H,
                                     on_chip_clicked, (void *)(intptr_t)i);
        lv_obj_set_pos(chip, i * (AI_CHIP_W + 8), AI_TR_H + 8);
    }

    lv_obj_t *field = flat_button(col, "ASK SOMETHING...", AI_FIELD_W, AI_ROW_H,
                                  on_field_clicked, NULL);
    lv_obj_set_pos(field, 0, AI_TR_H + 8 + AI_CHIP_H + 8);

    lv_obj_t *send = lv_button_create(col);
    lv_obj_set_pos(send, AI_CHAT_W - AI_SEND_W, AI_TR_H + 8 + AI_CHIP_H + 8);
    lv_obj_set_size(send, AI_SEND_W, AI_ROW_H);
    lv_obj_set_style_radius(send, 12, 0);
    lv_obj_set_style_bg_color(send, UI_ACCENT, 0);
    lv_obj_set_style_bg_opa(send, LV_OPA_20, 0);
    lv_obj_set_style_border_width(send, 1, 0);
    lv_obj_set_style_border_color(send, UI_ACCENT, 0);
    lv_obj_set_style_shadow_width(send, 0, 0);
    lv_obj_add_event_cb(send, on_field_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *send_lbl = lv_label_create(send);
    lv_obj_set_style_text_font(send_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(send_lbl, UI_ACCENT, 0);
    lv_obj_set_style_text_letter_space(send_lbl, 2, 0);
    lv_label_set_text(send_lbl, "SEND");
    lv_obj_center(send_lbl);

    build_sheet(s_page, w, h);

    lv_timer_create(on_tick, 120, NULL);
    return s_page;
}

void ui_ai_refresh(void)
{
    on_tick(NULL);
}

void ui_ai_set_visible(bool on)
{
    s_visible = on;
    ui_visual_set_active(on);
    if (on) {
        on_tick(NULL);
    }
}

void ui_ai_status(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }

    ai_chat_lock();
    const ai_view_t *v = ai_chat_view();
    const ai_state_t state = v != NULL ? v->state : AI_STATE_ERROR;
    const bool online = v != NULL && v->online;
    const bool configured = v != NULL && v->configured;
    const int count = v != NULL ? v->count : 0;
    char err[64];
    snprintf(err, sizeof(err), "%s", v != NULL ? v->error : "");
    ai_chat_unlock();

    switch (state) {
    case AI_STATE_WAITING: {
        const uint32_t secs = (lv_tick_get() - s_sent_tick) / 1000;
        if (secs >= 2) {
            snprintf(out, len, "THINKING %uS", (unsigned)secs);
        } else {
            snprintf(out, len, "THINKING");
        }
        break;
    }
    case AI_STATE_STREAMING:
        snprintf(out, len, "STREAMING");
        break;
    case AI_STATE_ERROR:
        for (char *p = err; *p != '\0'; p++) {
            *p = (char)toupper((unsigned char)*p);
        }
        snprintf(out, len, "%s", err[0] != '\0' ? err : "OFFLINE");
        break;
    default:
        snprintf(out, len, "%s",
                 (!configured) ? "OFFLINE - NO oMLX" : (online ? "READY" : "READY?"));
        break;
    }
}
