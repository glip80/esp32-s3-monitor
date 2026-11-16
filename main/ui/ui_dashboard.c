/*
 * Dashboard UI: a header strip, a four-tab body (six summary cards / active Home
 * Assistant devices / camera wall / Mac view) and a tap-through detail view
 * with the last 60 samples of whichever metric card was touched.
 *
 * The grid is weather, Wi-Fi and the four feed summaries from ui_sources.c; the
 * three system numbers it used to spend cards on sit in one muted footer line.
 */
#include "ui_dashboard.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board_config.h"
#include "esp_lv_adapter.h"
#include "esp_log.h"
#include "lvgl.h"
#include "metrics.h"
#include "monitor_version.h"
#include "ui_ai.h"
#include "ui_cameras.h"
#include "ui_devices.h"
#include "ui_icons.h"
#include "ui_mac.h"
#include "ui_sources.h"
#include "ui_theme.h"
#include "ui_weather.h"

static const char *TAG = "ui";

#define TITLE_W       300

typedef struct {
    metric_id_t id;
    lv_obj_t *card;
    lv_obj_t *value;
    lv_obj_t *unit;
} card_t;

static card_t s_cards[METRIC_COUNT];
static lv_obj_t *s_weather_card;
static lv_obj_t *s_clock;
static lv_obj_t *s_dot;
static lv_obj_t *s_footer_ip;
static lv_obj_t *s_footer_sys;
static lv_obj_t *s_footer_ver;
static bool s_sys_hot;
static lv_obj_t *s_hint;
static lv_obj_t *s_chrome;   /* header + footer, hidden on the MAC tab */
static lv_obj_t *s_tabs;     /* kept on screen, lifted above the MAC view */
static int s_tab_index;
static lv_obj_t *s_tab[UI_TAB_COUNT];
static lv_obj_t *s_tab_label[UI_TAB_COUNT];
static lv_obj_t *s_page[UI_TAB_COUNT];
static bool s_devices_tab;
static bool s_cameras_tab;
static bool s_ai_tab;

/* Detail view */
static lv_obj_t *s_detail;
static lv_obj_t *s_detail_stats;
static lv_obj_t *s_detail_chart;
static lv_chart_series_t *s_detail_series;
static metric_id_t s_detail_metric;

/* ------------------------------------------------------------------------- */
/* Formatting                                                                 */
/* ------------------------------------------------------------------------- */
static void to_upper(char *dst, size_t len, const char *src)
{
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < len; i++) {
        const char ch = src[i];
        dst[i] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 'a' + 'A') : ch;
    }
    dst[i] = '\0';
}

static void format_value(metric_id_t id, float value, char *out, size_t len)
{
    switch (id) {
    case METRIC_SOC_TEMP:
        snprintf(out, len, "%.1f", value);
        break;
    case METRIC_UPTIME: {
        const uint32_t total = (uint32_t)value;
        const uint32_t h = total / 3600;
        const uint32_t m = (total % 3600) / 60;
        if (h > 0) {
            snprintf(out, len, "%uh%02um", (unsigned)h, (unsigned)m);
        } else {
            snprintf(out, len, "%um%02us", (unsigned)m, (unsigned)(total % 60));
        }
        break;
    }
    case METRIC_REMOTE:
        snprintf(out, len, "%.3g", value);
        break;
    default:
        snprintf(out, len, "%.0f", value);
        break;
    }
}

static ui_icon_t icon_for(metric_id_t id)
{
    switch (id) {
    case METRIC_SOC_TEMP: return UI_ICON_THERMO;
    case METRIC_HEAP:     return UI_ICON_MEMORY;
    case METRIC_PSRAM:    return UI_ICON_SERVER;
    case METRIC_RSSI:     return UI_ICON_SIGNAL;
    case METRIC_UPTIME:   return UI_ICON_CLOCK;
    default:              return UI_ICON_CHIP;
    }
}

/* ------------------------------------------------------------------------- */
/* Detail view                                                                */
/* ------------------------------------------------------------------------- */
static void close_detail(void)
{
    if (s_detail != NULL) {
        lv_obj_delete(s_detail);
        s_detail = NULL;
        s_detail_chart = NULL;
        s_detail_series = NULL;
    }
}

static void on_back_clicked(lv_event_t *e)
{
    (void)e;
    close_detail();
}

static lv_obj_t *detail_surface(lv_obj_t *parent, const char *title, const char *close_text)
{
    lv_obj_t *back = lv_button_create(parent);
    lv_obj_set_size(back, 104, 40);
    lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -UI_MARGIN, UI_MARGIN);
    lv_obj_set_style_bg_color(back, UI_CARD, 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(back, 1, 0);
    lv_obj_set_style_border_color(back, UI_LINE, 0);
    lv_obj_set_style_radius(back, 12, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_add_event_cb(back, on_back_clicked, LV_EVENT_CLICKED, NULL);
    lv_obj_t *back_label = lv_label_create(back);
    lv_label_set_text(back_label, close_text);
    lv_obj_set_style_text_font(back_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(back_label, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(back_label, 1, 0);
    lv_obj_center(back_label);

    lv_obj_t *heading = lv_label_create(parent);
    lv_obj_set_style_text_font(heading, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(heading, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(heading, 1, 0);
    lv_label_set_text(heading, title);
    lv_obj_align(heading, LV_ALIGN_TOP_LEFT, UI_MARGIN, UI_MARGIN);

    return back;
}

static lv_chart_series_t *add_trend_chart(lv_obj_t *parent)
{
    lv_obj_t *chart = lv_chart_create(parent);
    lv_obj_set_size(chart, BSP_LCD_H_RES - 2 * UI_MARGIN, BSP_LCD_V_RES - 220);
    lv_obj_set_pos(chart, UI_MARGIN, 84);
    lv_obj_set_style_bg_color(chart, UI_CARD, 0);
    lv_obj_set_style_bg_opa(chart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(chart, 1, 0);
    lv_obj_set_style_border_color(chart, UI_LINE, 0);
    lv_obj_set_style_radius(chart, 16, 0);
    lv_obj_set_style_pad_all(chart, 16, 0);
    lv_chart_set_type(chart, LV_CHART_TYPE_LINE);
    lv_chart_set_div_line_count(chart, 4, 6);
    lv_obj_set_style_line_color(chart, UI_LINE, LV_PART_MAIN);
    lv_obj_set_style_line_opa(chart, LV_OPA_60, LV_PART_MAIN);
    lv_chart_series_t *series = lv_chart_add_series(chart, UI_ACCENT, LV_CHART_AXIS_PRIMARY_Y);
    lv_obj_set_style_width(chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_height(chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_line_width(chart, 3, LV_PART_ITEMS);

    s_detail_chart = chart;
    return series;
}

static void open_detail(metric_id_t id)
{
    close_detail();

    s_detail_metric = id;
    s_detail = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_detail);
    lv_obj_set_size(s_detail, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_set_pos(s_detail, 0, 0);
    lv_obj_set_style_bg_color(s_detail, UI_BG, 0);
    lv_obj_set_style_bg_opa(s_detail, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_detail, false);

    detail_surface(s_detail, monitor_metric_name(id), "CLOSE");
    s_detail_series = add_trend_chart(s_detail);

    s_detail_stats = lv_label_create(s_detail);
    lv_obj_set_style_text_font(s_detail_stats, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_detail_stats, UI_MUTED, 0);
    lv_label_set_text(s_detail_stats, "");
    lv_obj_set_pos(s_detail_stats, UI_MARGIN, BSP_LCD_V_RES - 76);

    ESP_LOGI(TAG, "detail view open for %s", monitor_metric_name(id));
}

static void update_detail(void)
{
    static float samples[MONITOR_HISTORY_LEN];
    const uint16_t n = monitor_metrics_history(s_detail_metric, samples, MONITOR_HISTORY_LEN);
    if (n < 2) {
        lv_label_set_text(s_detail_stats, "collecting samples...");
        return;
    }

    float lo = samples[0], hi = samples[0], sum = 0.0f;
    for (uint16_t i = 0; i < n; i++) {
        if (samples[i] < lo) lo = samples[i];
        if (samples[i] > hi) hi = samples[i];
        sum += samples[i];
    }
    const float avg = sum / (float)n;

    /* Keep a little headroom so a flat line still reads as a line. */
    float span = hi - lo;
    if (span < 1.0f) {
        span = 1.0f;
    }
    const int32_t y_min = (int32_t)(lo - span * 0.15f);
    const int32_t y_max = (int32_t)(hi + span * 0.15f);

    lv_chart_set_point_count(s_detail_chart, n);
    lv_chart_set_range(s_detail_chart, LV_CHART_AXIS_PRIMARY_Y, y_min, y_max);
    for (uint16_t i = 0; i < n; i++) {
        lv_chart_set_value_by_id(s_detail_chart, s_detail_series, i, (int32_t)samples[i]);
    }
    lv_chart_refresh(s_detail_chart);

    char buf[96];
    char vmin[16], vmax[16], vavg[16];
    format_value(s_detail_metric, lo, vmin, sizeof(vmin));
    format_value(s_detail_metric, hi, vmax, sizeof(vmax));
    format_value(s_detail_metric, avg, vavg, sizeof(vavg));
    snprintf(buf, sizeof(buf), "min %s%s   avg %s%s   max %s%s   (%u samples)",
             vmin, monitor_metric_unit(s_detail_metric),
             vavg, monitor_metric_unit(s_detail_metric),
             vmax, monitor_metric_unit(s_detail_metric),
             (unsigned)n);
    lv_label_set_text(s_detail_stats, buf);
}

/* ------------------------------------------------------------------------- */
/* Cards                                                                      */
/* ------------------------------------------------------------------------- */
static void on_card_clicked(lv_event_t *e)
{
    const metric_id_t id = (metric_id_t)(intptr_t)lv_event_get_user_data(e);
    open_detail(id);
}

static void create_card(lv_obj_t *parent, metric_id_t id, int col, int row)
{
    card_t *c = &s_cards[id];
    c->id = id;
    const bool active = (id == METRIC_UPTIME);

    c->card = lv_obj_create(parent);
    lv_obj_set_scrollable(c->card, false);
    lv_obj_set_size(c->card, UI_CARD_W, UI_CARD_H);
    lv_obj_set_pos(c->card, col * (UI_CARD_W + UI_GAP), row * (UI_CARD_H + UI_GAP));
    lv_obj_set_style_bg_color(c->card, active ? UI_CARD_TOP : UI_CARD, 0);
    lv_obj_set_style_bg_grad_color(c->card, UI_CARD, 0);
    lv_obj_set_style_bg_grad_dir(c->card, active ? LV_GRAD_DIR_VER : LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->card, 16, 0);
    lv_obj_set_style_border_width(c->card, 1, 0);
    lv_obj_set_style_border_color(c->card, active ? UI_ACCENT : UI_LINE, 0);
    lv_obj_set_style_pad_all(c->card, 0, 0);
    if (active) {
        /* LVGL has no box-shadow; this is the halo the mock shows around the
           highlighted card. */
        lv_obj_set_style_shadow_width(c->card, 18, 0);
        lv_obj_set_style_shadow_color(c->card, UI_ACCENT, 0);
        lv_obj_set_style_shadow_opa(c->card, 26, 0);
    }
    lv_obj_set_clickable(c->card, true);
    lv_obj_set_style_bg_color(c->card, UI_CARD_TOP, LV_STATE_PRESSED);
    lv_obj_add_event_cb(c->card, on_card_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)id);

    char name[24];
    to_upper(name, sizeof(name), monitor_metric_name(id));
    lv_obj_t *label = lv_label_create(c->card);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(label, active ? UI_ACCENT : UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(label, 1, 0);
    lv_label_set_text(label, name);
    lv_obj_set_pos(label, UI_PAD, UI_PAD_TOP);

    lv_obj_t *icon = ui_icon_create(c->card, icon_for(id), 14, UI_ACCENT);
    lv_obj_set_pos(icon, UI_CARD_W - UI_PAD - 14, UI_PAD_TOP - 1);
    lv_obj_set_style_opa(icon, LV_OPA_70, 0);

    /* Value and unit share a flex row: LVGL lays the unit out once the value's
       width is known. lv_obj_align_to() measures the label before its text has
       been laid out, which parked the unit on top of the last digit. */
    lv_obj_t *value_row = lv_obj_create(c->card);
    lv_obj_remove_style_all(value_row);
    lv_obj_set_size(value_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_pos(value_row, UI_PAD,
                   UI_CARD_H - UI_PAD_BOTTOM - lv_font_get_line_height(&lv_font_montserrat_36));
    lv_obj_set_style_pad_all(value_row, 0, 0);
    lv_obj_set_style_pad_column(value_row, UI_VALUE_GAP, 0);
    lv_obj_set_style_bg_opa(value_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(value_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(value_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_scrollable(value_row, false);
    lv_obj_set_clickable(value_row, false); /* the card owns the tap */

    c->value = lv_label_create(value_row);
    lv_obj_set_style_text_font(c->value, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(c->value, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(c->value, -1, 0);
    lv_label_set_text(c->value, "--");

    c->unit = lv_label_create(value_row);
    lv_obj_set_style_text_font(c->unit, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(c->unit, UI_MUTED, 0);
    lv_label_set_text(c->unit, monitor_metric_unit(id));
    /* Bottom-aligned boxes, not baselines: lift the small face onto the big
       one's baseline. */
    lv_obj_set_style_translate_y(c->unit, -5, 0);
}

/* ------------------------------------------------------------------------- */
/* Header, tabs, footer                                                       */
/* ------------------------------------------------------------------------- */
static void dot_opa_anim(void *obj, int32_t value)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)value, 0);
}

static void start_pulse(lv_obj_t *dot)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, dot);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_40);
    lv_anim_set_duration(&a, 1000);
    lv_anim_set_playback_duration(&a, 1000);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, dot_opa_anim);
    lv_anim_start(&a);
}

static void build_header(lv_obj_t *scr)
{
    lv_obj_t *chip = ui_icon_create(scr, UI_ICON_CHIP, 16, UI_ACCENT);
    lv_obj_set_pos(chip, UI_MARGIN, UI_HEADER_CY - 8);

    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(title, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(title, 1, 0);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title, TITLE_W);
    lv_label_set_text(title, CONFIG_MONITOR_DASHBOARD_NAME);
    lv_obj_set_pos(title, UI_MARGIN + 26,
                   UI_HEADER_CY - lv_font_get_line_height(&lv_font_montserrat_16) / 2);

    /* The clock anchors the right edge and the link dot sits beside it: the IP
       and the version live in the footer, so nothing here can collide. */
    /* The clock and the link dot share the right corner. They live in a flex row
       anchored to the margin so the dot keeps its 10 px gap when the clock text
       changes width: "--:--:--" is narrower than "12:01:01", and a label that
       grows in place slides left over the dot. */
    lv_obj_t *status = lv_obj_create(scr);
    lv_obj_remove_style_all(status);
    lv_obj_set_size(status, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(status, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(status, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(status, 10, 0);
    lv_obj_align(status, LV_ALIGN_TOP_RIGHT, -UI_MARGIN,
                 UI_HEADER_CY - lv_font_get_line_height(&lv_font_montserrat_24) / 2);

    s_dot = lv_obj_create(status);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, 8, 8);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_dot, UI_OK, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_dot, false);
    start_pulse(s_dot);

    s_clock = lv_label_create(status);
    lv_obj_set_style_text_font(s_clock, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_clock, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(s_clock, 2, 0);
    lv_label_set_text(s_clock, "--:--:--");
}

static void set_tab(int index)
{
    s_tab_index = index;
    s_devices_tab = (index == UI_TAB_DEVICES);
    s_cameras_tab = (index == UI_TAB_CAMERAS);
    s_ai_tab = (index == UI_TAB_AI);
    const bool mac = (index == UI_TAB_MAC);

    for (int i = 0; i < UI_TAB_COUNT; i++) {
        const bool on = (i == index);
        lv_obj_set_style_bg_opa(s_tab[i], on ? LV_OPA_10 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(s_tab_label[i], on ? UI_ACCENT : UI_MUTED, 0);
        if (s_page[i] != NULL) {
            lv_obj_set_hidden(s_page[i], !on);
        }
    }

    /* The Mac view needs the height that header and footer take, so those two
       step aside. The tab strip stays: it moves to the top edge and is lifted
       above the full-screen panel object, which is created after it, so every
       tab - including the way back - remains one tap away. */
    if (s_chrome != NULL) {
        lv_obj_set_hidden(s_chrome, mac);
    }
    if (s_tabs != NULL) {
        for (int i = 0; i < UI_TAB_COUNT; i++) {
            lv_obj_set_y(s_tab[i], mac ? 4 : UI_TAB_Y);
        }
        if (mac) {
            lv_obj_move_foreground(s_tabs);
        }
    }
    ui_mac_set_visible(mac);
    /* The AI page keeps its renderer idle unless it is the visible tab; the Mac
       view covers everything, so it counts as hidden too. */
    ui_ai_set_visible(!mac && s_ai_tab);

    if (mac) {
        close_detail();
        lv_label_set_text(s_hint, "");
        return;
    }

    char hint[64];
    if (s_devices_tab) {
        ui_devices_status(hint, sizeof(hint));
    } else if (s_cameras_tab) {
        ui_cameras_status(hint, sizeof(hint));
    } else if (s_ai_tab) {
        ui_ai_status(hint, sizeof(hint));
    } else {
        snprintf(hint, sizeof(hint), "TAP TO OPEN");
    }
    lv_label_set_text(s_hint, hint);

    if (s_devices_tab) {
        ui_devices_refresh();
    } else if (s_cameras_tab) {
        ui_cameras_refresh();
    }
}

static void on_tab_clicked(lv_event_t *e)
{
    set_tab((int)(intptr_t)lv_event_get_user_data(e));
}

static void build_tabs(lv_obj_t *scr)
{
    static const char *text[UI_TAB_COUNT] = {"DASHBOARD", "DEVICES", "CAMERAS", "MAC", "AI"};

    for (int i = 0; i < UI_TAB_COUNT; i++) {
        s_tab[i] = lv_button_create(scr);
        lv_obj_set_size(s_tab[i], UI_TAB_W, UI_TAB_H);
        lv_obj_set_pos(s_tab[i], UI_MARGIN + i * (UI_TAB_W + 8), UI_TAB_Y);
        lv_obj_set_style_radius(s_tab[i], UI_TAB_H / 2, 0);
        lv_obj_set_style_bg_color(s_tab[i], UI_ACCENT, 0);
        lv_obj_set_style_bg_opa(s_tab[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_tab[i], 0, 0);
        lv_obj_set_style_shadow_width(s_tab[i], 0, 0);
        lv_obj_set_style_pad_all(s_tab[i], 0, 0);
        lv_obj_add_event_cb(s_tab[i], on_tab_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        s_tab_label[i] = lv_label_create(s_tab[i]);
        lv_obj_set_style_text_font(s_tab_label[i], &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(s_tab_label[i], UI_MUTED, 0);
        lv_obj_set_style_text_letter_space(s_tab_label[i], 1, 0);
        lv_label_set_text(s_tab_label[i], text[i]);
        lv_obj_center(s_tab_label[i]);
    }

    /* Right end of the tab row: the hint for the dashboard, the Home Assistant
       freshness for the devices tab. The footer belongs to the identity line
       (IP and version) on both. */
    s_hint = lv_label_create(scr);
    lv_obj_set_style_text_font(s_hint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_hint, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(s_hint, 1, 0);
    lv_obj_set_style_text_opa(s_hint, LV_OPA_70, 0);
    lv_label_set_text(s_hint, "");
    lv_obj_align(s_hint, LV_ALIGN_TOP_RIGHT, -UI_MARGIN,
                 UI_TAB_Y + (UI_TAB_H - lv_font_get_line_height(&lv_font_montserrat_12)) / 2);
}

static void build_footer(lv_obj_t *scr)
{
    s_footer_ip = lv_label_create(scr);
    lv_obj_set_style_text_font(s_footer_ip, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_footer_ip, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(s_footer_ip, 1, 0);
    lv_label_set_text(s_footer_ip, "no link");
    lv_obj_set_pos(s_footer_ip, UI_MARGIN, UI_FOOTER_Y);

    /* The three numbers that used to own whole cards. Centred between the
       address and the build so it reads as chrome, not as a value you act on. */
    s_footer_sys = lv_label_create(scr);
    lv_obj_set_style_text_font(s_footer_sys, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_footer_sys, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(s_footer_sys, 1, 0);
    lv_label_set_text(s_footer_sys, "SYS --");
    lv_obj_align(s_footer_sys, LV_ALIGN_TOP_MID, 0, UI_FOOTER_Y);

    /* Which build is on the panel. The console prints the release at boot, but
       the panel is what you look at when the console is not attached, so the
       build number (git commit count) sits in the footer. */
    s_footer_ver = lv_label_create(scr);
    lv_obj_set_style_text_font(s_footer_ver, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_footer_ver, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(s_footer_ver, 1, 0);
    lv_label_set_text(s_footer_ver, "v" MONITOR_VERSION);
    lv_obj_align(s_footer_ver, LV_ALIGN_TOP_RIGHT, -UI_MARGIN, UI_FOOTER_Y);
}

/* ------------------------------------------------------------------------- */
/* Refresh                                                                    */
/* ------------------------------------------------------------------------- */
static void update_header(const monitor_snapshot_t *s)
{
    /* Clock: SNTP only after the link is up, so show a placeholder before that. */
    time_t now = time(NULL);
    struct tm tm_local;
    if (localtime_r(&now, &tm_local) != NULL && tm_local.tm_year > 120) {
        char buf[16];
        strftime(buf, sizeof(buf), "%H:%M:%S", &tm_local);
        lv_label_set_text(s_clock, buf);
    } else {
        lv_label_set_text(s_clock, "--:--:--");
    }

    if (s->wifi_connected) {
        lv_label_set_text(s_footer_ip, s->ip[0] ? s->ip : "link up");
        lv_obj_set_style_bg_color(s_dot, UI_OK, 0);
    } else {
        lv_label_set_text(s_footer_ip, "no link");
        lv_obj_set_style_bg_color(s_dot, UI_ERR, 0);
    }

    /* SoC temperature, free internal heap, whole days up. One line instead of
       three cards, one field at a time: a missing SoC sample must not hide the
       heap and the uptime behind it. The degree sign is an escape so this file
       stays ASCII. */
    char temp[24];
    if (s->valid[METRIC_SOC_TEMP]) {
        snprintf(temp, sizeof(temp), "%.0f\u00b0C", (double)s->now[METRIC_SOC_TEMP]);
    } else {
        snprintf(temp, sizeof(temp), "--\u00b0C");
    }
    char heap[16];
    if (s->valid[METRIC_HEAP]) {
        snprintf(heap, sizeof(heap), "%.0fK", (double)s->now[METRIC_HEAP]);
    } else {
        snprintf(heap, sizeof(heap), "--K");
    }
    char up[16];
    if (s->valid[METRIC_UPTIME]) {
        snprintf(up, sizeof(up), "%uD", (unsigned)(s->uptime_s / 86400u));
    } else {
        snprintf(up, sizeof(up), "--D");
    }
    char sys[64];
    snprintf(sys, sizeof(sys), "SYS %s %s %s", temp, heap, up);
    const char *sys_now = lv_label_get_text(s_footer_sys);
    if (sys_now == NULL || strcmp(sys_now, sys) != 0) {
        lv_label_set_text(s_footer_sys, sys);
    }

    /* The only hot-state colour left on the dashboard: the SoC card went, so the
       footer takes over its 65 C bar. */
    const bool hot = s->now[METRIC_SOC_TEMP] >= 65.0f;
    if (hot != s_sys_hot) {
        s_sys_hot = hot;
        lv_obj_set_style_text_color(s_footer_sys, hot ? UI_WARN : UI_MUTED, 0);
    }
}

static void update_cards(const monitor_snapshot_t *s)
{
    char buf[24];
    for (int i = 0; i < METRIC_COUNT; i++) {
        card_t *c = &s_cards[i];
        if (c->value == NULL) {
            continue;
        }
        const metric_id_t id = (metric_id_t)i;
        if (!s->valid[id]) {
            lv_label_set_text(c->value, "--");
            lv_obj_set_style_text_color(c->value, UI_MUTED, 0);
            continue;
        }
        format_value(id, s->now[id], buf, sizeof(buf));
        lv_label_set_text(c->value, buf);

        lv_color_t color = UI_TEXT;
        if (id == METRIC_RSSI) {
            color = (s->now[id] > -67.0f) ? UI_OK : (s->now[id] > -78.0f) ? UI_WARN : UI_ERR;
        }
        lv_obj_set_style_text_color(c->value, color, 0);
    }
}

static void on_refresh_timer(lv_timer_t *t)
{
    (void)t;
    if (s_tab_index != UI_TAB_MAC) {
        monitor_metrics_lock();
        const monitor_snapshot_t *s = monitor_metrics_snapshot();
        update_header(s);
        if (s_tab_index == UI_TAB_DASHBOARD) {
            update_cards(s);
        }
        monitor_metrics_unlock();
    }

    if (s_tab_index == UI_TAB_MAC) {
        ui_mac_refresh();
        if (s_detail != NULL) {
            update_detail();
        }
        return;
    }

    if (s_devices_tab) {
        ui_devices_refresh();
        char hint[64];
        ui_devices_status(hint, sizeof(hint));
        const char *current = lv_label_get_text(s_hint);
        if (current == NULL || strcmp(current, hint) != 0) {
            lv_label_set_text(s_hint, hint);
        }
    } else if (s_cameras_tab) {
        ui_cameras_refresh();
        char hint[64];
        ui_cameras_status(hint, sizeof(hint));
        const char *current = lv_label_get_text(s_hint);
        if (current == NULL || strcmp(current, hint) != 0) {
            lv_label_set_text(s_hint, hint);
        }
    } else if (s_ai_tab) {
        ui_ai_refresh();
        char hint[64];
        ui_ai_status(hint, sizeof(hint));
        const char *current = lv_label_get_text(s_hint);
        if (current == NULL || strcmp(current, hint) != 0) {
            lv_label_set_text(s_hint, hint);
        }
    } else {
        /* Two feeds behind their own locks: both take the metrics lock out of
           the picture, so they run after it is released. */
        ui_sources_refresh();
        ui_weather_refresh();
    }

    if (s_detail != NULL) {
        update_detail();
    }
}

/* ------------------------------------------------------------------------- */
/* Build                                                                      */
/* ------------------------------------------------------------------------- */
static lv_obj_t *build_page(lv_obj_t *scr)
{
    lv_obj_t *page = lv_obj_create(scr);
    lv_obj_remove_style_all(page);
    lv_obj_set_size(page, UI_BODY_W, UI_BODY_H);
    lv_obj_set_pos(page, UI_MARGIN, UI_BODY_Y);
    lv_obj_set_style_bg_opa(page, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(page, 0, 0);
    lv_obj_set_scrollable(page, false);
    return page;
}

static void build_screen(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_scrollable(scr, false);
    lv_obj_set_style_bg_color(scr, UI_BG, 0);
    lv_obj_set_style_bg_grad_color(scr, UI_BG_TOP, 0);
    lv_obj_set_style_bg_grad_dir(scr, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    /* Header and footer live in one container so the Mac view can hide them
       together; the tab strip gets its own, because it has to outlive the Mac
       view and be raised above it. */
    s_chrome = lv_obj_create(scr);
    lv_obj_remove_style_all(s_chrome);
    lv_obj_set_size(s_chrome, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_set_pos(s_chrome, 0, 0);
    lv_obj_set_style_bg_opa(s_chrome, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_chrome, 0, 0);
    lv_obj_set_scrollable(s_chrome, false);

    s_tabs = lv_obj_create(scr);
    lv_obj_remove_style_all(s_tabs);
    lv_obj_set_size(s_tabs, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_set_pos(s_tabs, 0, 0);
    lv_obj_set_style_bg_opa(s_tabs, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_tabs, 0, 0);
    lv_obj_set_scrollable(s_tabs, false);
    lv_obj_remove_flag(s_tabs, LV_OBJ_FLAG_CLICKABLE);

    build_header(s_chrome);
    build_tabs(s_tabs);

    s_page[UI_TAB_DASHBOARD] = build_page(scr);

    /* Row 0: weather, Wi-Fi, cameras. Row 1: devices, the Mac, the assistant.
       Each cell is positioned in page coordinates, so the column and row steps
       are the card size plus one gap. */
    lv_obj_t *dash = s_page[UI_TAB_DASHBOARD];
    const int col_step = UI_CARD_W + UI_GAP;
    const int row_step = UI_CARD_H + UI_GAP;

    s_weather_card = ui_weather_create(dash, 0, 0, UI_CARD_W, UI_CARD_H);
    create_card(dash, METRIC_RSSI, 1, 0);
    ui_sources_create(dash, UI_SOURCE_CAMERAS, 2 * col_step, 0, UI_CARD_W, UI_CARD_H);

    ui_sources_create(dash, UI_SOURCE_DEVICES, 0, row_step, UI_CARD_W, UI_CARD_H);
    ui_sources_create(dash, UI_SOURCE_MAC, col_step, row_step, UI_CARD_W, UI_CARD_H);
    ui_sources_create(dash, UI_SOURCE_AI, 2 * col_step, row_step, UI_CARD_W, UI_CARD_H);

    s_page[UI_TAB_DEVICES] = ui_devices_create(scr, UI_MARGIN, UI_BODY_Y, UI_BODY_W, UI_BODY_H);
    s_page[UI_TAB_CAMERAS] = ui_cameras_create(scr, UI_MARGIN, UI_BODY_Y, UI_BODY_W, UI_BODY_H);
    s_page[UI_TAB_AI] = ui_ai_create(scr, UI_MARGIN, UI_BODY_Y, UI_BODY_W, UI_BODY_H);

    build_footer(s_chrome);

    /* Created last so it covers the other pages; starts hidden. */
    (void)ui_mac_create(scr);

#if CONFIG_MONITOR_UI_START_MAC
    set_tab(UI_TAB_MAC);
#else
    set_tab(UI_TAB_DASHBOARD);
#endif
}

#if CONFIG_MONITOR_UI_SELFTEST
static void selftest_click(lv_timer_t *t)
{
    lv_timer_delete(t);
    ESP_LOGW(TAG, "selftest: synthetic click on the weather card");
    if (s_weather_card != NULL) {
        lv_obj_send_event(s_weather_card, LV_EVENT_CLICKED, NULL);
    }
}
#endif

void ui_dashboard_set_tab(int index)
{
    if (index >= 0 && index < UI_TAB_COUNT) {
        set_tab(index);
    }
}

esp_err_t ui_dashboard_create(void)
{
    if (esp_lv_adapter_lock(-1) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }

    build_screen();
    /* LVGL repaints only invalidated areas; without this the untouched corners of
       a fresh framebuffer keep uninitialised PSRAM (a coloured band). */
    lv_obj_invalidate(lv_screen_active());
    lv_timer_create(on_refresh_timer, 500, NULL);
#if CONFIG_MONITOR_UI_SELFTEST
    lv_timer_create(selftest_click, 4000, NULL);
#endif

    esp_lv_adapter_unlock();
    ESP_LOGI(TAG, "dashboard built");
    return ESP_OK;
}
