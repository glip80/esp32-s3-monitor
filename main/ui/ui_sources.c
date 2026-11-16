/*
 * Dashboard source cards: cameras, Home Assistant, the Mac and the assistant,
 * four summaries that fit on one screen.
 *
 * Why these four replaced the numbers that were here: free heap, the SoC
 * temperature and uptime are diagnostics -- flat, dull, and worth one footer
 * line -- and free PSRAM is not worth a pixel at all. What earned the cards
 * instead is "three of four cameras are live", "the house is doing this", "the
 * Mac is busy" and "the assistant is up". The two cards that already earned
 * their space, weather and Wi-Fi signal, stay where they were.
 *
 * Every feed has its own mutex. A card copies the few scalars it prints under
 * that one lock and drops it before touching LVGL: no paint runs under a lock
 * and two stores are never locked at once, so a dead Mac or a stalled camera
 * poll can only make its own card say so. ui_sources_refresh() throttles itself
 * to 1 Hz and writes a label only when the text really changed, so the panel
 * repaints once a second rather than twice.
 */
#include "ui_sources.h"

#include <stdio.h>
#include <string.h>

#include "ai_chat.h"
#include "cam_client.h"
#include "esp_timer.h"
#include "ha_client.h"
#include "mac_stats.h"
#include "ui_dashboard.h"
#include "ui_icons.h"
#include "ui_theme.h"

#define REFRESH_MS    1000u /*!< the panel does not need this faster          */
#define SUB_CHARS     30    /*!< printable reply bytes the sub line reads as  */
#define MAC_LABEL_MAX 10    /*!< longer host names would slide under the icon */
#define DEVICE_NAMES  3     /*!< active names listed before the dots clip     */

typedef struct {
    lv_obj_t *card;
    lv_obj_t *label;
    lv_obj_t *value;
    lv_obj_t *unit;
    lv_obj_t *sub;
    lv_color_t tone; /*!< value colour on screen, so it is set once per change */
} source_card_t;

static source_card_t s_cards[UI_SOURCE_COUNT];
static uint32_t s_last_ms;

static const char *const k_label[] = {"CAMERAS", "DEVICES", "MAC", "AI"};
static const char *const k_unit[] = {"LIVE", "ACTIVE", "% CPU", ""};
static const ui_icon_t k_icon[] = {
    UI_ICON_CAMERA, UI_ICON_PLUG, UI_ICON_CHIP, UI_ICON_SERVER,
};
/* Where a tap lands. The tab ids come from ui_dashboard.h, so a card cannot
   drift from the strip it opens. */
static const int k_tab[] = {UI_TAB_CAMERAS, UI_TAB_DEVICES, UI_TAB_MAC, UI_TAB_AI};

/* One table per card attribute, all indexed by ui_source_t: if a source is
   added without a row here, the build says so instead of the last card quietly
   rendering another feed's label. */
_Static_assert(sizeof(k_label) / sizeof(k_label[0]) == UI_SOURCE_COUNT,
               "k_label must cover every ui_source_t");
_Static_assert(sizeof(k_unit) / sizeof(k_unit[0]) == UI_SOURCE_COUNT,
               "k_unit must cover every ui_source_t");
_Static_assert(sizeof(k_icon) / sizeof(k_icon[0]) == UI_SOURCE_COUNT,
               "k_icon must cover every ui_source_t");
_Static_assert(sizeof(k_tab) / sizeof(k_tab[0]) == UI_SOURCE_COUNT,
               "k_tab must cover every ui_source_t");

/* ------------------------------------------------------------------------- */
/* Label helpers                                                              */
/* ------------------------------------------------------------------------- */
static void set_text(lv_obj_t *label, const char *text)
{
    if (label == NULL) {
        return;
    }
    const char *current = lv_label_get_text(label);
    if (current == NULL || strcmp(current, text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void set_tone(source_card_t *c, lv_color_t tone)
{
    if (c->value == NULL) {
        return;
    }
    if (!lv_color_eq(c->tone, tone)) {
        c->tone = tone;
        lv_obj_set_style_text_color(c->value, tone, 0);
    }
}

static void to_upper(char *text)
{
    for (char *p = text; *p != '\0'; p++) {
        if (*p >= 'a' && *p <= 'z') {
            *p = (char)(*p - 'a' + 'A');
        }
    }
}

/*
 * A reply as the card can show it: uppercase, printable ASCII, and stopped at
 * ~30 bytes. A byte >= 0x80 ends the copy instead of being dropped in the middle
 * of a sequence, which would print the tail of a UTF-8 character as mojibake;
 * the panel's Montserrat faces have no glyph for it anyway.
 */
static void copy_reply(char *dst, size_t len, const char *src)
{
    size_t i = 0;
    for (; src[i] != '\0' && i < SUB_CHARS && i + 1 < len; i++) {
        const unsigned char ch = (unsigned char)src[i];
        if (ch < 0x20 || ch > 0x7E) {
            break;
        }
        dst[i] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 'a' + 'A') : (char)ch;
    }
    /* A space where the cut happened reads as a stray gap under the dots. */
    while (i > 0 && dst[i - 1] == ' ') {
        i--;
    }
    dst[i] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Feeds                                                                      */
/* ------------------------------------------------------------------------- */
static void refresh_cameras(source_card_t *c)
{
    int total = 0;
    int online = 0;
    int age = -1;
    bool feed = false;

    cam_lock();
    total = cam_count();
    const cam_info_t *infos = cam_infos();
    for (int i = 0; infos != NULL && i < total; i++) {
        if (infos[i].online) {
            online++;
        }
    }
    age = cam_age_s();
    feed = cam_online();
    cam_unlock();

    char value[24]; /* "%d/%d" with two ints at full width */
    char sub[24];
    if (total <= 0) {
        /* No cameras on the dashboard: a count of nothing is not a number. Say
           the same thing the CAMERAS tab says, so the two cannot disagree. */
        snprintf(value, sizeof(value), "--");
        snprintf(sub, sizeof(sub), "%s", cam_configured() ? "WAITING" : "NO CAMERAS");
    } else {
        snprintf(value, sizeof(value), "%d/%d", online, total);
        if (!feed || age < 0) {
            snprintf(sub, sizeof(sub), "OFFLINE");
        } else {
            snprintf(sub, sizeof(sub), "%dS AGO", age);
        }
    }

    set_text(c->value, value);
    set_text(c->unit, total <= 0 ? "" : k_unit[UI_SOURCE_CAMERAS]);
    set_text(c->sub, sub);
    /* Green is a promise that something is live: a stale feed keeps whatever
       count it last saw, so it must not be green. */
    set_tone(c, (feed && online > 0) ? UI_OK : UI_MUTED);
}

static void refresh_devices(source_card_t *c)
{
    int active = 0;
    bool feed = false;
    char sub[DEVICE_NAMES * HA_NAME_LEN + 8] = "";

    ha_lock();
    feed = ha_online();
    active = ha_active_count();
    if (active > 0) {
        /* Only the names that are printed are copied: the device array is 32
           entries and 4 KiB, which the LVGL task stack cannot spare. */
        const ha_device_t *devs = ha_devices();
        const int n = ha_device_count();
        int shown = 0;
        for (int i = 0; devs != NULL && i < n && shown < DEVICE_NAMES; i++) {
            if (!devs[i].active) {
                continue;
            }
            char name[HA_NAME_LEN];
            snprintf(name, sizeof(name), "%s", devs[i].name);
            to_upper(name);
            const size_t used = strlen(sub);
            snprintf(sub + used, sizeof(sub) - used, "%s%s", shown > 0 ? ", " : "", name);
            shown++;
        }
    }
    ha_unlock();

    if (!feed) {
        snprintf(sub, sizeof(sub), "HA OFFLINE");
    } else if (active == 0) {
        snprintf(sub, sizeof(sub), "ALL QUIET");
    }

    char value[16];
    snprintf(value, sizeof(value), "%d", active);

    set_text(c->value, value);
    set_text(c->sub, sub);
    /* A stale count is muted even when it is non-zero: the accent promises the
       feed is live, and offline it is not. */
    set_tone(c, (feed && active > 0) ? UI_ACCENT : UI_MUTED);
}

static void refresh_mac(source_card_t *c)
{
    bool valid = false;
    char host[24] = ""; /* same width as mac_snapshot_t.host */
    float cpu = 0.0f;
    float gpu = 0.0f;
    float mem = 0.0f;

    mac_stats_lock();
    const mac_snapshot_t *m = mac_stats_get();
    if (m != NULL) {
        snprintf(host, sizeof(host), "%s", m->host);
        valid = m->valid;
        cpu = m->cpu_pct;
        gpu = m->gpu_pct;
        if (m->mem.total_kb > 0.0f) {
            mem = m->mem.used_kb * 100.0f / m->mem.total_kb;
        }
    }
    mac_stats_unlock();

    /* The host name is the better label, but only while it fits between the
       card edge and the glyph: MAC means "the feed", a truncated name does not. */
    to_upper(host);
    set_text(c->label, (host[0] != '\0' && strlen(host) <= MAC_LABEL_MAX) ? host : "MAC");

    char value[24];
    char sub[48];
    if (valid) {
        snprintf(value, sizeof(value), "%.0f", (double)cpu);
        /* Two spaces, not a middle dot: the panel font has no U+00B7. */
        snprintf(sub, sizeof(sub), "GPU %.0f%%  MEM %.0f%%", (double)gpu, (double)mem);
    } else {
        snprintf(value, sizeof(value), "--");
        snprintf(sub, sizeof(sub), "NO MAC FEED");
    }

    set_text(c->value, value);
    set_text(c->sub, sub);
    set_tone(c, valid ? UI_TEXT : UI_MUTED);
}

static void refresh_ai(source_card_t *c)
{
    ai_state_t state = AI_STATE_ERROR;
    bool configured = false;
    bool online = false;
    uint32_t started = 0;
    char reply[SUB_CHARS + 1] = "";

    ai_chat_lock();
    const ai_view_t *v = ai_chat_view();
    if (v != NULL) {
        state = v->state;
        configured = v->configured;
        online = v->online;
        started = v->started_ms;
        int n = v->count;
        if (n > AI_RING) {
            n = AI_RING;
        }
        for (int i = n - 1; i >= 0; i--) {
            if (!v->messages[i].from_user) {
                copy_reply(reply, sizeof(reply), v->messages[i].text);
                break;
            }
        }
    }
    ai_chat_unlock();

    const char *word = online ? "READY" : "READY?";
    lv_color_t tone = online ? UI_TEXT : UI_MUTED;
    if (!configured) {
        word = "OFFLINE";
        tone = UI_MUTED;
    } else if (state == AI_STATE_ERROR) {
        word = "ERROR";
        tone = UI_ERR;
    } else if (state == AI_STATE_WAITING) {
        word = "THINKING";
        tone = UI_ACCENT;
    } else if (state == AI_STATE_STREAMING) {
        word = "STREAM";
        tone = UI_ACCENT;
    }

    char sub[SUB_CHARS + 12];
    if (configured && (state == AI_STATE_WAITING || state == AI_STATE_STREAMING)) {
        /* The elapsed clock matters more than the last answer while a turn
           runs: it is the only sign the panel is not stuck. Both sides are
           esp_timer microseconds: ai_chat.c stamps started_ms from the same
           clock, while lv_tick_get() counts from LVGL init and would be short by
           the boot-to-init delay (and negative for the first moments of a turn). */
        const int64_t elapsed_ms = esp_timer_get_time() / 1000 - (int64_t)started;
        const uint32_t secs = elapsed_ms > 0 ? (uint32_t)(elapsed_ms / 1000) : 0;
        snprintf(sub, sizeof(sub), "%uS", (unsigned)secs);
    } else if (reply[0] != '\0') {
        snprintf(sub, sizeof(sub), "%s", reply);
    } else {
        snprintf(sub, sizeof(sub), "NO TURNS YET");
    }

    set_text(c->value, word);
    set_text(c->sub, sub);
    set_tone(c, tone);
}

/* ------------------------------------------------------------------------- */
/* Public                                                                     */
/* ------------------------------------------------------------------------- */
void ui_sources_refresh(void)
{
    if (s_cards[0].card == NULL) {
        return; /* nothing built yet */
    }

    const uint32_t now = lv_tick_get();
    if (now - s_last_ms < REFRESH_MS) {
        return;
    }
    s_last_ms = now;

    refresh_cameras(&s_cards[UI_SOURCE_CAMERAS]);
    refresh_devices(&s_cards[UI_SOURCE_DEVICES]);
    refresh_mac(&s_cards[UI_SOURCE_MAC]);
    refresh_ai(&s_cards[UI_SOURCE_AI]);
}

static void on_card_clicked(lv_event_t *e)
{
    const int kind = (int)(intptr_t)lv_event_get_user_data(e);
    ui_dashboard_set_tab(k_tab[kind]);
}

lv_obj_t *ui_sources_create(lv_obj_t *parent, ui_source_t kind, int x, int y, int w, int h)
{
    const int index = (int)kind;
    if (index < 0 || index >= UI_SOURCE_COUNT) {
        return NULL;
    }
    source_card_t *c = &s_cards[index];

    c->card = lv_obj_create(parent);
    lv_obj_set_scrollable(c->card, false);
    lv_obj_set_size(c->card, w, h);
    lv_obj_set_pos(c->card, x, y);
    lv_obj_set_style_bg_color(c->card, UI_CARD, 0);
    lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->card, 16, 0);
    lv_obj_set_style_border_width(c->card, 1, 0);
    lv_obj_set_style_border_color(c->card, UI_LINE, 0);
    lv_obj_set_style_pad_all(c->card, 0, 0);
    lv_obj_set_clickable(c->card, true);
    lv_obj_set_style_bg_color(c->card, UI_CARD_TOP, LV_STATE_PRESSED);
    lv_obj_add_event_cb(c->card, on_card_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index);

    c->label = lv_label_create(c->card);
    lv_obj_set_style_text_font(c->label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(c->label, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(c->label, 1, 0);
    lv_label_set_text(c->label, k_label[index]);
    lv_obj_set_pos(c->label, UI_PAD, UI_PAD_TOP);

    lv_obj_t *icon = ui_icon_create(c->card, k_icon[index], 14, UI_ACCENT);
    lv_obj_set_pos(icon, w - UI_PAD - 14, UI_PAD_TOP - 1);
    lv_obj_set_style_opa(icon, LV_OPA_70, 0);

    /* The detail line. Dots mode is not cosmetic: a device list or a reply can
       be wider than the card, and an unbounded label would run under the icon
       and off the rounded corner. The height is one line on purpose -- without
       it LVGL wraps the text and the dots never appear. */
    c->sub = lv_label_create(c->card);
    lv_obj_set_style_text_font(c->sub, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(c->sub, UI_MUTED, 0);
    lv_label_set_long_mode(c->sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(c->sub, w - 2 * UI_PAD);
    lv_obj_set_height(c->sub, lv_font_get_line_height(&lv_font_montserrat_12));
    lv_label_set_text(c->sub, "");
    lv_obj_set_pos(c->sub, UI_PAD, UI_PAD_TOP + 22);

    /* Value and unit share a flex row: LVGL lays the unit out once the value's
       width is known. lv_obj_align_to() measures the label before its text has
       been laid out, which parked the unit on top of the last digit. */
    lv_obj_t *value_row = lv_obj_create(c->card);
    lv_obj_remove_style_all(value_row);
    lv_obj_set_size(value_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_pos(value_row, UI_PAD,
                   h - UI_PAD_BOTTOM - lv_font_get_line_height(&lv_font_montserrat_36));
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
    lv_label_set_text(c->unit, k_unit[index]);
    /* Bottom-aligned boxes, not baselines: lift the small face onto the big
       one's baseline. */
    lv_obj_set_style_translate_y(c->unit, -5, 0);

    c->tone = UI_TEXT;
    return c->card;
}
