#include "ui_weather.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "lvgl.h"
#include "ui_icons.h"
#include "ui_theme.h"
#include "weather.h"

static const char *TAG = "ui_weather";

#define ICON_SIZE 52

typedef struct {
    lv_obj_t *card;
    lv_obj_t *temp;
    lv_obj_t *cond;      /*!< "Mainly clear"                            */
    lv_obj_t *humidity;  /*!< "72%"                                     */
    lv_obj_t *wind;      /*!< "12 km/h"                                 */
    lv_obj_t *sun;       /*!< group: sun disc + rays                    */
    lv_obj_t *cloud;     /*!< group: overcast body                      */
    lv_obj_t *cloud_small; /*!< group: the cloud in front of the sun    */
    lv_obj_t *precip;    /*!< group: rain/snow drops                    */
    lv_obj_t *bolt;      /*!< group: lightning                          */
} weather_ui_t;

static weather_ui_t s_wx;

/* Detail view */
static lv_obj_t *s_detail;
static lv_obj_t *s_detail_chart;
static lv_chart_series_t *s_detail_series;
static lv_obj_t *s_detail_stats;

/* ------------------------------------------------------------------------- */
/* Icon                                                                       */
/* ------------------------------------------------------------------------- */
static lv_obj_t *group(lv_obj_t *parent)
{
    lv_obj_t *g = lv_obj_create(parent);
    lv_obj_remove_style_all(g);
    lv_obj_set_size(g, ICON_SIZE, ICON_SIZE);
    lv_obj_set_pos(g, 0, 0);
    lv_obj_set_style_bg_opa(g, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollable(g, false);
    return g;
}

static lv_obj_t *blob(lv_obj_t *parent, int x, int y, int w, int h, lv_color_t color, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_bg_color(o, color, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static void build_icon(lv_obj_t *parent)
{
    /* Sun: disc plus four rays, which reads as a sun at this size. */
    s_wx.sun = group(parent);
    blob(s_wx.sun, 14, 14, 24, 24, UI_WARN, LV_RADIUS_CIRCLE);
    blob(s_wx.sun, 24, 2, 4, 9, UI_WARN, 2);
    blob(s_wx.sun, 24, 41, 4, 9, UI_WARN, 2);
    blob(s_wx.sun, 2, 24, 9, 4, UI_WARN, 2);
    blob(s_wx.sun, 41, 24, 9, 4, UI_WARN, 2);

    /* Small cloud: sits over the sun's lower-right for "mainly clear" and
       "partly cloudy". The sun stays centred -- pushing it out of the box left
       a stray ray and a quarter-disc behind the big cloud. */
    s_wx.cloud_small = group(parent);
    blob(s_wx.cloud_small, 24, 34, 26, 10, UI_MUTED, 5);
    blob(s_wx.cloud_small, 26, 28, 13, 13, UI_MUTED, LV_RADIUS_CIRCLE);
    blob(s_wx.cloud_small, 36, 31, 11, 11, UI_MUTED, LV_RADIUS_CIRCLE);

    /* Cloud: two puffs over a rounded base. */
    s_wx.cloud = group(parent);
    blob(s_wx.cloud, 6, 30, 40, 16, UI_MUTED, 8);
    blob(s_wx.cloud, 12, 20, 22, 22, UI_MUTED, LV_RADIUS_CIRCLE);
    blob(s_wx.cloud, 26, 24, 17, 17, UI_MUTED, LV_RADIUS_CIRCLE);

    /* Precipitation: three drops under the cloud. */
    s_wx.precip = group(parent);
    blob(s_wx.precip, 14, 44, 4, 8, UI_ACCENT, 2);
    blob(s_wx.precip, 24, 46, 4, 8, UI_ACCENT, 2);
    blob(s_wx.precip, 34, 44, 4, 8, UI_ACCENT, 2);

    s_wx.bolt = group(parent);
    blob(s_wx.bolt, 26, 38, 5, 10, UI_WARN, 1);
    blob(s_wx.bolt, 20, 46, 6, 6, UI_WARN, 1);
}

static void show(lv_obj_t *obj, bool visible)
{
    if (obj == NULL) {
        return;
    }
    if (visible) {
        lv_obj_set_hidden(obj, false);
    } else {
        lv_obj_set_hidden(obj, true);
    }
}

/* WMO code -> which parts of the icon are visible. */
static void set_icon(int code)
{
    const bool clear = (code == 0);
    const bool mostly = (code == 1 || code == 2);
    const bool rain = (code >= 51 && code <= 67) || (code >= 80 && code <= 82);
    const bool snow = (code >= 71 && code <= 77) || code == 85 || code == 86;
    const bool storm = (code >= 95);

    show(s_wx.sun, clear || mostly);
    show(s_wx.cloud_small, mostly);
    show(s_wx.cloud, !clear && !mostly);
    show(s_wx.precip, rain || snow);
    show(s_wx.bolt, storm);

    if (s_wx.precip != NULL) {
        /* Recolour the drops themselves: snow reads as the cloud's grey. */
        for (uint32_t i = 0; i < lv_obj_get_child_count(s_wx.precip); i++) {
            lv_obj_set_style_bg_color(lv_obj_get_child(s_wx.precip, i),
                                      snow ? UI_MUTED : UI_ACCENT, 0);
        }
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

static void on_back(lv_event_t *e)
{
    (void)e;
    close_detail();
}

static void open_detail(void)
{
    close_detail();

    s_detail = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_detail);
    lv_obj_set_size(s_detail, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(s_detail, UI_BG, 0);
    lv_obj_set_style_bg_opa(s_detail, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_detail, 0, 0);
    lv_obj_set_scrollable(s_detail, false);

    lv_obj_t *title = lv_label_create(s_detail);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(title, 1, 0);
    lv_label_set_text(title, CONFIG_MONITOR_WEATHER_LABEL);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, UI_MARGIN, UI_MARGIN);

    lv_obj_t *back = lv_button_create(s_detail);
    lv_obj_set_size(back, 104, 40);
    lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -UI_MARGIN, UI_MARGIN);
    lv_obj_set_style_bg_color(back, UI_CARD, 0);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(back, 1, 0);
    lv_obj_set_style_border_color(back, UI_LINE, 0);
    lv_obj_set_style_radius(back, 12, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_add_event_cb(back, on_back, LV_EVENT_CLICKED, NULL);
    lv_obj_t *back_label = lv_label_create(back);
    lv_label_set_text(back_label, "CLOSE");
    lv_obj_set_style_text_font(back_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(back_label, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(back_label, 1, 0);
    lv_obj_center(back_label);

    s_detail_chart = lv_chart_create(s_detail);
    lv_obj_set_size(s_detail_chart, BSP_LCD_H_RES - 2 * UI_MARGIN, BSP_LCD_V_RES - 220);
    lv_obj_set_pos(s_detail_chart, UI_MARGIN, 84);
    lv_obj_set_style_bg_color(s_detail_chart, UI_CARD, 0);
    lv_obj_set_style_bg_opa(s_detail_chart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_detail_chart, 1, 0);
    lv_obj_set_style_border_color(s_detail_chart, UI_LINE, 0);
    lv_obj_set_style_radius(s_detail_chart, 16, 0);
    lv_obj_set_style_pad_all(s_detail_chart, 16, 0);
    lv_chart_set_type(s_detail_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_div_line_count(s_detail_chart, 4, 6);
    lv_obj_set_style_line_color(s_detail_chart, UI_LINE, LV_PART_MAIN);
    lv_obj_set_style_line_opa(s_detail_chart, LV_OPA_60, LV_PART_MAIN);
    s_detail_series = lv_chart_add_series(s_detail_chart, UI_ACCENT, LV_CHART_AXIS_PRIMARY_Y);
    lv_obj_set_style_width(s_detail_chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_height(s_detail_chart, 0, LV_PART_INDICATOR);
    lv_obj_set_style_line_width(s_detail_chart, 3, LV_PART_ITEMS);

    s_detail_stats = lv_label_create(s_detail);
    lv_obj_set_style_text_font(s_detail_stats, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_detail_stats, UI_MUTED, 0);
    lv_label_set_text(s_detail_stats, "");
    lv_obj_set_pos(s_detail_stats, UI_MARGIN, BSP_LCD_V_RES - 76);

    ESP_LOGI(TAG, "weather detail open");
}

static void update_detail(void)
{
    weather_lock();
    static float temps[WEATHER_HOURS];
    const int n = weather_get()->hourly_count;
    if (n > 0) {
        memcpy(temps, weather_get()->hourly, sizeof(float) * (size_t)n);
    }
    const int code = weather_get()->code;
    const float tmax = weather_get()->tmax_c;
    const float tmin = weather_get()->tmin_c;
    weather_unlock();

    if (n < 2) {
        lv_label_set_text(s_detail_stats, "waiting for the first forecast...");
        return;
    }

    float lo = temps[0], hi = temps[0];
    for (int i = 1; i < n; i++) {
        lo = temps[i] < lo ? temps[i] : lo;
        hi = temps[i] > hi ? temps[i] : hi;
    }
    const float span = (hi - lo) < 1.0f ? 1.0f : (hi - lo);
    lv_chart_set_point_count(s_detail_chart, (uint16_t)n);
    lv_chart_set_range(s_detail_chart, LV_CHART_AXIS_PRIMARY_Y,
                       (int32_t)(lo - span * 0.15f), (int32_t)(hi + span * 0.15f));
    for (int i = 0; i < n; i++) {
        lv_chart_set_value_by_id(s_detail_chart, s_detail_series, (uint32_t)i, (int32_t)temps[i]);
    }
    lv_chart_refresh(s_detail_chart);

    char buf[128];
    snprintf(buf, sizeof(buf), "next %d h   %s   %.0f\u00b0 / %.0f\u00b0",
             n, weather_condition_text(code), (double)tmax, (double)tmin);
    lv_label_set_text(s_detail_stats, buf);
}

/* ------------------------------------------------------------------------- */
/* Card                                                                       */
/* ------------------------------------------------------------------------- */
static lv_obj_t *sub_label(lv_obj_t *parent, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(label, UI_MUTED, 0);
    lv_label_set_text(label, text);
    return label;
}

static void on_card_clicked(lv_event_t *e)
{
    (void)e;
    open_detail();
}

lv_obj_t *ui_weather_create(lv_obj_t *parent, int x, int y, int w, int h)
{
    s_wx.card = lv_obj_create(parent);
    lv_obj_set_scrollable(s_wx.card, false);
    lv_obj_set_size(s_wx.card, w, h);
    lv_obj_set_pos(s_wx.card, x, y);
    lv_obj_set_style_bg_color(s_wx.card, UI_CARD, 0);
    lv_obj_set_style_bg_opa(s_wx.card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_wx.card, 16, 0);
    lv_obj_set_style_border_width(s_wx.card, 1, 0);
    lv_obj_set_style_border_color(s_wx.card, UI_LINE, 0);
    lv_obj_set_style_pad_all(s_wx.card, 0, 0);
    lv_obj_set_clickable(s_wx.card, true);
    lv_obj_set_style_bg_color(s_wx.card, UI_CARD_TOP, LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_wx.card, on_card_clicked, LV_EVENT_CLICKED, NULL);

    lv_obj_t *label = lv_label_create(s_wx.card);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(label, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(label, 1, 0);
    lv_label_set_text(label, CONFIG_MONITOR_WEATHER_LABEL);
    lv_obj_set_pos(label, UI_PAD, UI_PAD_TOP);

    /* Condition icon in the top-right corner, drawn from primitives. */
    lv_obj_t *icon = lv_obj_create(s_wx.card);
    lv_obj_remove_style_all(icon);
    lv_obj_set_size(icon, ICON_SIZE, ICON_SIZE);
    lv_obj_set_pos(icon, w - ICON_SIZE - 14, UI_PAD_TOP - 2);
    lv_obj_set_style_bg_opa(icon, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollable(icon, false);
    build_icon(icon);
    set_icon(0);

    s_wx.temp = lv_label_create(s_wx.card);
    lv_obj_set_style_text_font(s_wx.temp, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(s_wx.temp, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(s_wx.temp, -1, 0);
    lv_label_set_text(s_wx.temp, "--");
    /* Sit on the same baseline as a metric value: sub row first, then the gap
       the mock leaves between the two. */
    const int value_h = lv_font_get_line_height(&lv_font_montserrat_36);
    lv_obj_set_pos(s_wx.temp, UI_PAD, h - UI_PAD_BOTTOM - 16 - 8 - value_h);

    /* Condition, humidity and wind on one line. The glyphs are drawn, not
       emoji: Montserrat carries no emoji and the panel has no colour font. */
    lv_obj_t *row = lv_obj_create(s_wx.card);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_pos(row, UI_PAD, h - UI_PAD_BOTTOM - 16);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(row, false);
    lv_obj_set_clickable(row, false); /* the card owns the tap */

    s_wx.cond = sub_label(row, "");
    ui_icon_create(row, UI_ICON_DROPLET, 10, UI_MUTED);
    s_wx.humidity = sub_label(row, "--");
    ui_icon_create(row, UI_ICON_WIND, 10, UI_MUTED);
    s_wx.wind = sub_label(row, "--");

    return s_wx.card;
}

void ui_weather_refresh(void)
{
    if (s_wx.card == NULL) {
        return;
    }

    weather_lock();
    const weather_data_t wx = *weather_get();
    weather_unlock();

    if (!wx.valid) {
        lv_label_set_text(s_wx.temp, "--");
        lv_label_set_text(s_wx.cond, "no data");
        lv_label_set_text(s_wx.humidity, "");
        lv_label_set_text(s_wx.wind, "");
        return;
    }

    char buf[24];
    snprintf(buf, sizeof(buf), "%.0f\u00b0", (double)wx.temp_c);
    lv_label_set_text(s_wx.temp, buf);

    lv_label_set_text(s_wx.cond, weather_condition_text(wx.code));

    snprintf(buf, sizeof(buf), "%d%%", wx.humidity);
    lv_label_set_text(s_wx.humidity, buf);

    snprintf(buf, sizeof(buf), "%.0f km/h", (double)wx.wind_kmh);
    lv_label_set_text(s_wx.wind, buf);

    set_icon(wx.code);

    if (s_detail != NULL) {
        update_detail();
    }
}
