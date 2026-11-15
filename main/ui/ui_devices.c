/*
 * Devices tab: one square tile per Home Assistant entity that is active right
 * now, with the glyph for its kind and the action that makes sense for it.
 *
 * A switch, light, player or lock gets one button; a cover gets three (open,
 * stop, close) because that is the only way to drive it. Taps go through
 * ha_call(): the tile dims, the poll task posts the service, and the next state
 * read either removes the tile (it is no longer active) or updates it.
 *
 * The grid is rebuilt only when the active set changes, so a finger on the
 * panel is never racing a redraw that runs twice a second.
 */
#include "ui_devices.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "ha_client.h"
#include "ui_icons.h"
#include "ui_theme.h"

static const char *TAG = "ui_devices";

/* 5 x 140 + 4 x 13 = 752: the grid fills the content column exactly. */
#define TILE        140
#define TILE_GAP_X  13
#define TILE_GAP_Y  12
#define ICON_SIZE   40
#define BUTTON_H    30
#define PENDING_US  (20 * 1000 * 1000LL)

/* The low three bits of an event payload are the action, the rest the device
   index: one integer instead of an allocation per button. */
enum {
    ACT_OFF = 0,
    ACT_OPEN = 1,
    ACT_STOP = 2,
    ACT_CLOSE = 3,
    ACT_PAUSE = 4,
    ACT_PLAY = 5,
    ACT_LOCK = 6,
    ACT_RETURN = 7,
    ACT_ON = 8,
    ACT_UNLOCK = 9,
    ACT_START = 10,
};

static lv_obj_t *s_page;
static lv_obj_t *s_grid;
static uint32_t s_signature;
static int s_count;

/* One action can be in flight at a time: the finger is on one tile, and the
   poll task handles the queue in order. */
static char s_pending_id[HA_ID_LEN];
static char s_pending_state[HA_STATE_LEN];
static int64_t s_pending_until;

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

static const char *service_for(int act)
{
    switch (act) {
    case ACT_OFF:    return "turn_off";
    case ACT_OPEN:   return "open_cover";
    case ACT_STOP:   return "stop_cover";
    case ACT_CLOSE:  return "close_cover";
    case ACT_PAUSE:  return "media_pause";
    case ACT_PLAY:   return "media_play";
    case ACT_LOCK:   return "lock";
    case ACT_RETURN: return "return_to_base";
    case ACT_ON:     return "turn_on";
    case ACT_UNLOCK: return "unlock";
    case ACT_START:  return "start";
    default:         return NULL;
    }
}

/* True when the cover is already at that end, so its end button is dead. */
static bool at_end(const ha_device_t *d, int act)
{
    if (act == ACT_OPEN) {
        return strcmp(d->state, "open") == 0;
    }
    if (act == ACT_CLOSE) {
        return strcmp(d->state, "closed") == 0;
    }
    return false;
}

static ui_icon_t icon_for(const ha_device_t *d)
{
    if (strcmp(d->domain, "cover") == 0) {
        if (strcmp(d->device_class, "garage") == 0 || strcmp(d->device_class, "gate") == 0 ||
            strcmp(d->device_class, "door") == 0) {
            return UI_ICON_GARAGE;
        }
        return UI_ICON_CURTAIN;
    }
    if (strcmp(d->domain, "switch") == 0 || strcmp(d->domain, "input_boolean") == 0) {
        return UI_ICON_PLUG;
    }
    if (strcmp(d->domain, "light") == 0) {
        return UI_ICON_BULB;
    }
    if (strcmp(d->domain, "fan") == 0 || strcmp(d->domain, "humidifier") == 0) {
        return UI_ICON_FAN;
    }
    if (strcmp(d->domain, "siren") == 0) {
        return UI_ICON_BELL;
    }
    if (strcmp(d->domain, "media_player") == 0) {
        return UI_ICON_TV;
    }
    if (strcmp(d->domain, "climate") == 0 || strcmp(d->domain, "water_heater") == 0) {
        return UI_ICON_FLAME;
    }
    if (strcmp(d->domain, "lock") == 0) {
        return UI_ICON_LOCK;
    }
    if (strcmp(d->domain, "vacuum") == 0) {
        return UI_ICON_VACUUM;
    }
    if (strcmp(d->domain, "binary_sensor") == 0) {
        return UI_ICON_DOOR;
    }
    return UI_ICON_CHIP;
}

/* ------------------------------------------------------------------------- */
/* Actions                                                                    */
/* ------------------------------------------------------------------------- */
static void on_action(lv_event_t *e)
{
    const intptr_t code = (intptr_t)lv_event_get_user_data(e);
    const int idx = (int)(code >> 4);
    const int act = (int)(code & 15);

    char entity_id[HA_ID_LEN];
    char state[HA_STATE_LEN];
    ha_lock();
    if (idx < 0 || idx >= ha_device_count()) {
        ha_unlock();
        return;
    }
    snprintf(entity_id, sizeof(entity_id), "%s", ha_devices()[idx].entity_id);
    snprintf(state, sizeof(state), "%s", ha_devices()[idx].state);
    ha_unlock();

    if (strcmp(entity_id, s_pending_id) == 0) {
        return; /* already waiting for this one */
    }

    const char *service = service_for(act);
    if (service == NULL) {
        return;
    }

    if (ha_call(entity_id, service) == ESP_OK) {
        snprintf(s_pending_id, sizeof(s_pending_id), "%s", entity_id);
        snprintf(s_pending_state, sizeof(s_pending_state), "%s", state);
        s_pending_until = esp_timer_get_time() + PENDING_US;
        lv_obj_set_style_opa(lv_obj_get_parent(lv_event_get_target_obj(e)), LV_OPA_40, 0);
        ESP_LOGI(TAG, "%s -> %s", entity_id, service);
    }
}

/* ------------------------------------------------------------------------- */
/* Tiles                                                                      */
/* ------------------------------------------------------------------------- */
static lv_obj_t *tile_button(lv_obj_t *parent, int x, int w, const char *text,
                             int act, int idx, lv_color_t color)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, BUTTON_H);
    lv_obj_set_pos(btn, x, 100);
    lv_obj_set_style_bg_color(btn, UI_PILL_BG, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(btn, 8, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_add_event_cb(btn, on_action, LV_EVENT_CLICKED,
                        (void *)(intptr_t)((idx << 4) | act));

    lv_obj_t *label = lv_label_create(btn);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_set_style_text_letter_space(label, 1, 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return btn;
}

static void single_action(lv_obj_t *tile, const ha_device_t *d, int idx)
{
    if (!d->available) {
        lv_obj_t *note = lv_label_create(tile);
        lv_obj_set_style_text_font(note, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(note, UI_MUTED, 0);
        lv_obj_set_style_text_letter_space(note, 1, 0);
        lv_label_set_text(note, "NO DATA");
        lv_obj_align(note, LV_ALIGN_BOTTOM_MID, 0, -18);
        return;
    }

    int act = ACT_OFF;
    const char *text = "TURN OFF";

    switch (d->kind) {
    case HA_KIND_MEDIA:
        if (strcmp(d->state, "paused") == 0) {
            act = ACT_PLAY;
            text = "PLAY";
        } else if (strcmp(d->state, "playing") == 0 ||
                   strcmp(d->state, "buffering") == 0) {
            act = ACT_PAUSE;
            text = "PAUSE";
        } else {
            act = ACT_ON;
            text = "TURN ON";
        }
        break;
    case HA_KIND_LOCK:
        if (strcmp(d->state, "locked") == 0) {
            act = ACT_UNLOCK;
            text = "UNLOCK";
        } else {
            act = ACT_LOCK;
            text = "LOCK";
        }
        break;
    case HA_KIND_VACUUM:
        if (strcmp(d->state, "docked") == 0 || strcmp(d->state, "idle") == 0 ||
            strcmp(d->state, "off") == 0) {
            act = ACT_START;
            text = "START";
        } else {
            act = ACT_RETURN;
            text = "RETURN";
        }
        break;
    case HA_KIND_SENSOR: {
        /* A door or a motion sensor has nothing to switch: say so instead of
           pretending the tile is a button. */
        lv_obj_t *note = lv_label_create(tile);
        lv_obj_set_style_text_font(note, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(note, UI_MUTED, 0);
        lv_obj_set_style_text_letter_space(note, 1, 0);
        lv_label_set_text(note, "STATUS");
        lv_obj_align(note, LV_ALIGN_BOTTOM_MID, 0, -18);
        return;
    }
    default: /* loads and climate: on / off */
        if (strcmp(d->state, "on") == 0 || strcmp(d->state, "heat") == 0 ||
            strcmp(d->state, "cool") == 0 || strcmp(d->state, "auto") == 0 ||
            strcmp(d->state, "heat_cool") == 0 || strcmp(d->state, "dry") == 0 ||
            strcmp(d->state, "fan_only") == 0) {
            act = ACT_OFF;
            text = "TURN OFF";
        } else {
            act = ACT_ON;
            text = "TURN ON";
        }
        break;
    }

    tile_button(tile, 15, 110, text, act, idx, UI_TEXT);
}

static void cover_actions(lv_obj_t *tile, const ha_device_t *d, int idx)
{
    const bool moving = strcmp(d->state, "opening") == 0 || strcmp(d->state, "closing") == 0;

    lv_obj_t *up = tile_button(tile, 17, 32, LV_SYMBOL_UP, ACT_OPEN, idx, UI_WARN);
    lv_obj_t *stop = tile_button(tile, 54, 32, LV_SYMBOL_STOP, ACT_STOP, idx, UI_MUTED);
    lv_obj_t *down = tile_button(tile, 91, 32, LV_SYMBOL_DOWN, ACT_CLOSE, idx, UI_WARN);

    if (at_end(d, ACT_OPEN)) {
        lv_obj_set_style_opa(up, LV_OPA_30, 0);
        lv_obj_set_clickable(up, false);
    }
    if (at_end(d, ACT_CLOSE)) {
        lv_obj_set_style_opa(down, LV_OPA_30, 0);
        lv_obj_set_clickable(down, false);
    }
    if (!moving) {
        lv_obj_set_style_opa(stop, LV_OPA_30, 0);
        lv_obj_set_clickable(stop, false);
    }
}

static void to_upper(char *dst, size_t len, const char *src)
{
    size_t i = 0;
    for (; src[i] != '\0' && i + 1 < len; i++) {
        const char ch = src[i];
        dst[i] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 'a' + 'A') : ch;
    }
    dst[i] = '\0';
}

static void tile_create(lv_obj_t *parent, const ha_device_t *d, int idx)
{
    /* Only a lit device wears its kind colour; an idle or offline tile is
       grey, so "on" is visible without reading the state word. */
    const lv_color_t color = (d->available && d->active) ? kind_color(d->kind) : UI_MUTED;

    lv_obj_t *tile = lv_obj_create(parent);
    lv_obj_set_scrollable(tile, false);
    lv_obj_set_clickable(tile, false); /* taps belong to the buttons */
    lv_obj_set_size(tile, TILE, TILE);
    lv_obj_set_style_bg_color(tile, UI_CARD, 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(tile, 16, 0);
    lv_obj_set_style_border_width(tile, 1, 0);
    lv_obj_set_style_border_color(tile, UI_LINE, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);

    lv_obj_t *icon = ui_icon_create(tile, icon_for(d), ICON_SIZE, color);
    lv_obj_set_pos(icon, (TILE - ICON_SIZE) / 2, 12);

    lv_obj_t *name = lv_label_create(tile);
    lv_obj_set_style_text_font(name, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(name, UI_TEXT, 0);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(name, TILE - 16);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_label_set_text(name, d->name);
    lv_obj_set_pos(name, 8, 58);

    char upper[HA_STATE_LEN];
    if (d->available) {
        to_upper(upper, sizeof(upper), d->state);
    } else {
        snprintf(upper, sizeof(upper), "NO DATA");
    }
    lv_obj_t *state = lv_label_create(tile);
    lv_obj_set_style_text_font(state, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(state, color, 0);
    lv_obj_set_style_text_letter_space(state, 1, 0);
    lv_obj_set_style_text_align(state, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(state, TILE);
    lv_label_set_text(state, upper);
    lv_obj_set_pos(state, 0, 80);

    if (d->kind == HA_KIND_COVER) {
        cover_actions(tile, d, idx);
    } else {
        single_action(tile, d, idx);
    }

    /* Lit devices are full strength; idle ones recede; a device that stopped
       reporting recedes further. A tap in flight dims its own tile. */
    if (!d->available) {
        lv_obj_set_style_opa(tile, LV_OPA_30, 0);
    } else if (!d->active) {
        lv_obj_set_style_opa(tile, LV_OPA_60, 0);
    }
    if (strcmp(d->entity_id, s_pending_id) == 0) {
        lv_obj_set_style_opa(tile, LV_OPA_40, 0);
    }
}

static void show_empty(const char *title, const char *hint, bool error)
{
    lv_obj_t *box = lv_obj_create(s_grid);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, lv_pct(100), 220);
    lv_obj_set_scrollable(box, false);

    lv_obj_t *t = lv_label_create(box);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t, error ? UI_ERR : UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(t, 1, 0);
    lv_label_set_text(t, title);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 60);

    lv_obj_t *h = lv_label_create(box);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(h, UI_MUTED, 0);
    lv_label_set_text(h, hint);
    lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 94);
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

/* A tap is finished once the poll shows a different state, the entity has left
   the active set, or twenty seconds have passed without either. */
static bool pending_settled(const ha_device_t *devices, int n)
{
    if (s_pending_id[0] == '\0') {
        return false;
    }
    if (esp_timer_get_time() > s_pending_until) {
        return true;
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(devices[i].entity_id, s_pending_id) == 0) {
            return strcmp(devices[i].state, s_pending_state) != 0;
        }
    }
    return true;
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

    if (pending_settled(devices, n)) {
        s_pending_id[0] = '\0';
        s_signature = 0; /* rebuild to drop the dimmed look */
    }

    uint32_t sig = 2166136261u;
    for (int i = 0; i < n; i++) {
        sig = hash_device(sig, &devices[i]);
    }
    sig = (sig ^ (uint32_t)n) * 16777619u;
    sig = (sig ^ (uint32_t)online) * 16777619u;
    for (const char *p = s_pending_id; *p != '\0'; p++) {
        sig = (sig ^ (uint32_t)(unsigned char)*p) * 16777619u;
    }

    s_count = n;
    if (sig == s_signature) {
        ha_unlock();
        return;
    }
    s_signature = sig;

    lv_obj_clean(s_grid);
    if (!online && n == 0) {
        show_empty("HOME ASSISTANT OFFLINE", "no token, wrong URL, or the host is down", true);
    } else if (n == 0) {
        show_empty("NO DEVICES", "check MONITOR_HA_URL and MONITOR_HA_TOKEN", false);
    } else {
        for (int i = 0; i < n; i++) {
            tile_create(s_grid, &devices[i], i);
        }
    }
    ha_unlock();

    ESP_LOGI(TAG, "rendered %d device%s", n, n == 1 ? "" : "s");
}

int ui_devices_count(void)
{
    return s_count;
}

void ui_devices_status(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }

    ha_lock();
    const int total = ha_device_count();
    const int active = ha_active_count();
    const bool online = ha_online();
    const int age = ha_age_s();
    ha_unlock();

    if (!online && age < 0) {
        snprintf(out, len, "HOME ASSISTANT OFFLINE");
    } else if (!online) {
        snprintf(out, len, "HOME ASSISTANT OFFLINE %dS", age);
    } else if (total == 0) {
        snprintf(out, len, "NO DEVICES");
    } else {
        snprintf(out, len, "%d OF %d ACTIVE \xC2\xB7 UPDATED %dS AGO", active, total,
                 age < 0 ? 0 : age);
    }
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

    s_grid = lv_obj_create(s_page);
    lv_obj_remove_style_all(s_grid);
    lv_obj_set_size(s_grid, w, h);
    lv_obj_set_pos(s_grid, 0, 0);
    lv_obj_set_style_bg_opa(s_grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_grid, 0, 0);
    lv_obj_set_style_pad_top(s_grid, 16, 0);
    lv_obj_set_style_pad_column(s_grid, TILE_GAP_X, 0);
    lv_obj_set_style_pad_row(s_grid, TILE_GAP_Y, 0);
    lv_obj_set_flex_flow(s_grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_scroll_dir(s_grid, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_grid, LV_SCROLLBAR_MODE_AUTO);

    s_signature = 0;
    s_count = 0;
    ui_devices_refresh();

    ESP_LOGI(TAG, "devices grid built (%dx%d)", w, h);
    return s_page;
}
