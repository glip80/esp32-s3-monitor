/*
 * Devices tab: only the Home Assistant entities that are active right now.
 *
 * The list is rebuilt when the active set changes, not on every tick, so the
 * panel does not flicker while the poller keeps returning the same house.
 */
#include "ui_devices.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "ha_client.h"
#include "ui_theme.h"

static const char *TAG = "ui_devices";

/* The page is handed an already inset rectangle, so it adds no margin of its
   own; everything below is relative to that rectangle. */
#define HEADER_ROW 26
#define ROW_H      50
#define ROW_GAP    10
#define DOT_X      16
#define TEXT_X     40

static lv_obj_t *s_page;
static lv_obj_t *s_list;
static lv_obj_t *s_count_label;
static lv_obj_t *s_status_label;
static uint32_t s_signature;
static int s_count;

static lv_color_t kind_color(ha_kind_t kind)
{
    switch (kind) {
    case HA_KIND_LOAD:    return UI_OK;
    case HA_KIND_COVER:   return UI_WARN;
    case HA_KIND_MEDIA:   return UI_ACCENT;
    case HA_KIND_CLIMATE: return UI_WARN;
    case HA_KIND_SENSOR:  return UI_WARN;
    case HA_KIND_LOCK:    return UI_ERR;
    case HA_KIND_VACUUM:  return UI_ACCENT;
    default:              return UI_MUTED;
    }
}

/* Setting a label to the text it already shows still invalidates it, and the
   status line is rewritten twice a second: compare first. */
static void set_text(lv_obj_t *label, const char *text)
{
    const char *current = lv_label_get_text(label);
    if (current == NULL || strcmp(current, text) != 0) {
        lv_label_set_text(label, text);
    }
}

/* ------------------------------------------------------------------------- */
/* Rows                                                                       */
/* ------------------------------------------------------------------------- */
static lv_obj_t *row_create(lv_obj_t *parent, const ha_device_t *d)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, false);
    lv_obj_set_size(row, lv_pct(100), ROW_H);
    lv_obj_set_style_bg_color(row, UI_CARD, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, 12, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, UI_LINE, 0);
    lv_obj_set_style_pad_all(row, 0, 0);

    const lv_color_t color = kind_color(d->kind);

    lv_obj_t *dot = lv_obj_create(row);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, 10, 10);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, color, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_align(dot, LV_ALIGN_LEFT_MID, DOT_X, 0);

    lv_obj_t *name = lv_label_create(row);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(name, UI_TEXT, 0);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_width(name, 500);
    lv_label_set_text(name, d->name);
    lv_obj_set_pos(name, TEXT_X, 4);

    lv_obj_t *id = lv_label_create(row);
    lv_obj_set_style_text_font(id, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(id, UI_MUTED, 0);
    lv_label_set_long_mode(id, LV_LABEL_LONG_DOT);
    lv_obj_set_width(id, 500);
    lv_label_set_text(id, d->entity_id);
    lv_obj_set_pos(id, TEXT_X, 29);

    lv_obj_t *state = lv_label_create(row);
    lv_obj_set_style_text_font(state, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(state, color, 0);
    lv_obj_set_style_text_letter_space(state, 1, 0);
    char upper[HA_STATE_LEN];
    snprintf(upper, sizeof(upper), "%s", d->state);
    for (char *p = upper; *p != '\0'; p++) {
        if (*p >= 'a' && *p <= 'z') {
            *p = (char)(*p - 'a' + 'A');
        }
    }
    lv_label_set_text(state, upper);
    lv_obj_align(state, LV_ALIGN_RIGHT_MID, -18, 0);

    return row;
}

static void build_empty(const char *title, const char *hint, bool error)
{
    lv_obj_t *empty = lv_obj_create(s_list);
    lv_obj_remove_style_all(empty);
    lv_obj_set_size(empty, lv_pct(100), 150);
    lv_obj_set_scrollable(empty, false);

    lv_obj_t *t = lv_label_create(empty);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t, error ? UI_ERR : UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(t, 1, 0);
    lv_label_set_text(t, title);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 40);

    lv_obj_t *h = lv_label_create(empty);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(h, UI_MUTED, 0);
    lv_label_set_text(h, hint);
    lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 74);
}

/* ------------------------------------------------------------------------- */
/* Refresh                                                                    */
/* ------------------------------------------------------------------------- */
static uint32_t hash_device(uint32_t hash, const ha_device_t *d)
{
    for (const char *p = d->entity_id; *p != '\0'; p++) {
        hash = (hash ^ (uint32_t)(unsigned char)*p) * 16777619u;
    }
    for (const char *p = d->state; *p != '\0'; p++) {
        hash = (hash ^ (uint32_t)(unsigned char)*p) * 16777619u;
    }
    return hash;
}

void ui_devices_refresh(void)
{
    if (s_page == NULL) {
        return;
    }

    ha_lock();
    const int n = ha_device_count();
    const ha_device_t *devices = ha_devices();
    const bool online = ha_online();
    const int age = ha_age_s();

    uint32_t sig = 2166136261u;
    for (int i = 0; i < n; i++) {
        sig = hash_device(sig, &devices[i]);
    }
    sig = (sig ^ (uint32_t)n) * 16777619u;
    sig = (sig ^ (uint32_t)online) * 16777619u;

    /* Status line first: it is cheap and always current. */
    if (!online && age < 0) {
        set_text(s_status_label, "NO DATA");
        lv_obj_set_style_text_color(s_status_label, UI_ERR, 0);
    } else if (!online) {
        char buf[32];
        snprintf(buf, sizeof(buf), "OFFLINE %ds", age);
        set_text(s_status_label, buf);
        lv_obj_set_style_text_color(s_status_label, UI_ERR, 0);
    } else if (age < 0) {
        set_text(s_status_label, "SYNCING");
        lv_obj_set_style_text_color(s_status_label, UI_MUTED, 0);
    } else {
        char buf[32];
        snprintf(buf, sizeof(buf), "UPDATED %ds AGO", age);
        set_text(s_status_label, buf);
        lv_obj_set_style_text_color(s_status_label, UI_MUTED, 0);
    }

    if (sig == s_signature) {
        ha_unlock();
        return;
    }
    s_signature = sig;
    s_count = n;

    char head[32];
    snprintf(head, sizeof(head), "%d ACTIVE", n);
    set_text(s_count_label, head);

    lv_obj_clean(s_list);
    if (!online && n == 0) {
        build_empty("HOME ASSISTANT OFFLINE", "no token, wrong URL, or the host is down", true);
    } else if (n == 0) {
        build_empty("NOTHING IS ACTIVE", "switches off, doors closed, nothing playing", false);
    } else {
        for (int i = 0; i < n; i++) {
            row_create(s_list, &devices[i]);
        }
    }
    ha_unlock();

    ESP_LOGI(TAG, "rendered %d active device%s", n, n == 1 ? "" : "s");
}

int ui_devices_count(void)
{
    return s_count;
}

/* ------------------------------------------------------------------------- */
/* Build                                                                      */
/* ------------------------------------------------------------------------- */
lv_obj_t *ui_devices_create(lv_obj_t *parent, int x, int y, int w, int h)
{
    s_page = lv_obj_create(parent);
    lv_obj_remove_style_all(s_page);
    lv_obj_set_size(s_page, w, h);
    lv_obj_set_pos(s_page, x, y);
    lv_obj_set_style_bg_opa(s_page, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_page, 0, 0);
    lv_obj_set_scrollable(s_page, false);

    s_count_label = lv_label_create(s_page);
    lv_obj_set_style_text_font(s_count_label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_count_label, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(s_count_label, 1, 0);
    lv_label_set_text(s_count_label, "0 ACTIVE");
    lv_obj_set_pos(s_count_label, 0, 6);

    s_status_label = lv_label_create(s_page);
    lv_obj_set_style_text_font(s_status_label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_status_label, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(s_status_label, 1, 0);
    lv_label_set_text(s_status_label, "SYNCING");
    lv_obj_align(s_status_label, LV_ALIGN_TOP_RIGHT, 0, 6);

    s_list = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_pos(s_list, 0, HEADER_ROW);
    lv_obj_set_size(s_list, w, h - HEADER_ROW);
    lv_obj_set_style_bg_opa(s_list, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_list, ROW_GAP, 0);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_AUTO);

    s_signature = 0;
    s_count = 0;
    ui_devices_refresh();

    ESP_LOGI(TAG, "devices page built (%dx%d)", w, h);
    return s_page;
}
