#include "ui_cameras.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cam_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ui_icons.h"
#include "ui_theme.h"

static const char *TAG = "ui_cameras";

#define TILE_GAP 16
#define TILE_W   ((UI_BODY_W - TILE_GAP) / 2)
#define TILE_H   ((UI_BODY_H - TILE_GAP) / 2)
#define SCRIM_H  26

/* The client fetches exactly the pixels the grid shows; a mismatch would scale
   every frame in software, so let the compiler catch a layout change. */
_Static_assert(TILE_W == CAM_FRAME_W, "camera tile width must match CAM_FRAME_W");
_Static_assert(TILE_H == CAM_FRAME_H, "camera tile height must match CAM_FRAME_H");

typedef struct {
    lv_obj_t *tile;
    lv_obj_t *img;
    lv_obj_t *name;
    lv_obj_t *badge;
    lv_obj_t *glyph;
    lv_obj_t *note;
    lv_image_dsc_t dsc;
    uint16_t *pixels; /*!< UI-owned copy; the client reuses its own buffers */
    uint32_t seq;
    bool has_frame;
} cam_tile_t;

static lv_obj_t *s_page;
static lv_obj_t *s_grid;
static cam_tile_t s_tiles[CAM_MAX_CAMERAS];
static uint32_t s_signature;
static int s_count;

static uint32_t hash_name(uint32_t hash, const char *text)
{
    for (const char *p = text; p != NULL && *p != '\0'; p++) {
        hash = (hash ^ (uint32_t)(unsigned char)*p) * 16777619u;
    }
    return hash;
}

static void set_hidden(lv_obj_t *obj, bool hidden)
{
    if (obj != NULL) {
        lv_obj_set_hidden(obj, hidden);
    }
}

/* ------------------------------------------------------------------------- */
/* Tiles                                                                      */
/* ------------------------------------------------------------------------- */
static void tile_create(int index, const cam_info_t *info)
{
    cam_tile_t *t = &s_tiles[index];
    t->pixels = heap_caps_calloc(1, CAM_FRAME_BYTES, MALLOC_CAP_SPIRAM);
    if (t->pixels == NULL) {
        ESP_LOGE(TAG, "no PSRAM for camera %d", index);
        return;
    }
    t->seq = 0;
    t->has_frame = false;
    t->tile = lv_obj_create(s_grid);
    lv_obj_set_scrollable(t->tile, false);
    lv_obj_set_size(t->tile, TILE_W, TILE_H);
    lv_obj_set_style_bg_color(t->tile, UI_CARD, 0);
    lv_obj_set_style_bg_opa(t->tile, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(t->tile, 16, 0);
    lv_obj_set_style_border_width(t->tile, 1, 0);
    lv_obj_set_style_border_color(t->tile, UI_LINE, 0);
    lv_obj_set_style_pad_all(t->tile, 0, 0);
    lv_obj_set_style_clip_corner(t->tile, true, 0);

    t->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    t->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    t->dsc.header.w = CAM_FRAME_W;
    t->dsc.header.h = CAM_FRAME_H;
    t->dsc.header.stride = CAM_FRAME_W * 2;
    t->dsc.data_size = CAM_FRAME_BYTES;
    t->dsc.data = (const uint8_t *)t->pixels;

    t->img = lv_image_create(t->tile);
    lv_image_set_src(t->img, &t->dsc);
    lv_obj_set_pos(t->img, 0, 0);

    t->glyph = ui_icon_create(t->tile, UI_ICON_CAMERA, 40, UI_MUTED);
    lv_obj_align(t->glyph, LV_ALIGN_CENTER, 0, -14);

    t->note = lv_label_create(t->tile);
    lv_obj_set_style_text_font(t->note, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(t->note, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(t->note, 1, 0);
    lv_label_set_text(t->note, "NO SIGNAL");
    lv_obj_align(t->note, LV_ALIGN_CENTER, 0, 22);

    /* A dark strip keeps the name and the state readable over any picture. */
    lv_obj_t *scrim = lv_obj_create(t->tile);
    lv_obj_remove_style_all(scrim);
    lv_obj_set_size(scrim, TILE_W, SCRIM_H);
    lv_obj_set_pos(scrim, 0, TILE_H - SCRIM_H);
    lv_obj_set_style_bg_color(scrim, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(scrim, LV_OPA_60, 0);
    lv_obj_set_scrollable(scrim, false);

    t->name = lv_label_create(t->tile);
    lv_obj_set_style_text_font(t->name, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(t->name, UI_TEXT, 0);
    lv_obj_set_width(t->name, TILE_W - 130);
    lv_label_set_long_mode(t->name, LV_LABEL_LONG_DOT);
    lv_label_set_text(t->name, info->name);
    lv_obj_set_pos(t->name, 10, TILE_H - SCRIM_H + 6);

    t->badge = lv_label_create(t->tile);
    lv_obj_set_style_text_font(t->badge, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_letter_space(t->badge, 1, 0);
    lv_label_set_text(t->badge, "WAIT");
    lv_obj_align(t->badge, LV_ALIGN_BOTTOM_RIGHT, -10,
                 -(SCRIM_H - lv_font_get_line_height(&lv_font_montserrat_12)) / 2 - 1);
}

static void show_empty(const char *title, const char *hint)
{
    lv_obj_t *box = lv_obj_create(s_grid);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, UI_BODY_W, 220);
    lv_obj_set_scrollable(box, false);

    lv_obj_t *t = lv_label_create(box);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t, UI_MUTED, 0);
    lv_obj_set_style_text_letter_space(t, 1, 0);
    lv_label_set_text(t, title);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 60);

    lv_obj_t *h = lv_label_create(box);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(h, UI_MUTED, 0);
    lv_label_set_text(h, hint);
    lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 94);
}

static void rebuild(const cam_info_t *infos, int n)
{
    lv_obj_clean(s_grid);
    for (int i = 0; i < CAM_MAX_CAMERAS; i++) {
        if (s_tiles[i].pixels != NULL) {
            heap_caps_free(s_tiles[i].pixels);
        }
    }
    memset(s_tiles, 0, sizeof(s_tiles));
    s_count = n;

    if (n == 0) {
        if (cam_configured()) {
            show_empty("WAITING FOR CAMERAS", "polling the cam-dashboard");
        } else {
            show_empty("NO CAMERAS", "set MONITOR_CAM_URL to the cam-dashboard");
        }
        return;
    }
    for (int i = 0; i < n && i < CAM_MAX_CAMERAS; i++) {
        tile_create(i, &infos[i]);
    }
}

static void ensure_tiles(const cam_info_t *infos, int n)
{
    uint32_t sig = 2166136261u;
    for (int i = 0; i < n; i++) {
        sig = hash_name(sig, infos[i].id);
        sig = hash_name(sig, infos[i].name);
    }
    sig = (sig ^ (uint32_t)n) * 16777619u;

    if (sig != s_signature) {
        s_signature = sig;
        rebuild(infos, n);
    }
}

/* ------------------------------------------------------------------------- */
/* Refresh                                                                    */
/* ------------------------------------------------------------------------- */
void ui_cameras_refresh(void)
{
    if (s_page == NULL) {
        return;
    }

    cam_info_t infos[CAM_MAX_CAMERAS];
    int n = 0;
    bool dashboard = false;
    cam_lock();
    dashboard = cam_online();
    n = cam_count();
    if (n > CAM_MAX_CAMERAS) {
        n = CAM_MAX_CAMERAS;
    }
    memcpy(infos, cam_infos(), sizeof(cam_info_t) * (size_t)n);

    ensure_tiles(infos, n);

    /* A rebuild resets the tile's seq, so every camera is copied again and the
       wall comes back with its last frames instead of four black tiles. */
    for (int i = 0; i < n; i++) {
        uint32_t seq = 0;
        const uint16_t *src = cam_frame(i, &seq);
        cam_tile_t *t = &s_tiles[i];
        if (src == NULL || t->img == NULL || seq == 0) {
            continue;
        }
        if (t->pixels == NULL) {
            continue;
        }
        if (seq != t->seq || !t->has_frame) {
            memcpy(t->pixels, src, CAM_FRAME_BYTES);
            t->seq = seq;
            t->has_frame = true;
            lv_obj_invalidate(t->img);
        }
    }
    cam_unlock();

    for (int i = 0; i < n; i++) {
        cam_tile_t *t = &s_tiles[i];
        if (t->tile == NULL) {
            continue;
        }

        const bool online = infos[i].online && dashboard;
        const bool live = online && t->has_frame;
        const bool waiting = online && !t->has_frame;
        const char *text = "LIVE";
        lv_color_t color = UI_OK;

        if (infos[i].recording && online) {
            text = "REC";
            color = UI_ERR;
        } else if (!online) {
            text = "OFFLINE";
            color = UI_MUTED;
        } else if (waiting) {
            text = "WAIT";
            color = UI_WARN;
        }

        lv_label_set_text(t->badge, text);
        lv_obj_set_style_text_color(t->badge, color, 0);
        lv_obj_set_style_opa(t->img, online ? LV_OPA_COVER : LV_OPA_30, 0);
        set_hidden(t->glyph, live);
        set_hidden(t->note, live);
        if (!live) {
            lv_label_set_text(t->note, online ? "CONNECTING" : "NO SIGNAL");
        }
    }
}

void ui_cameras_status(char *out, size_t len)
{
    if (out == NULL || len == 0) {
        return;
    }

    int total = 0;
    int online = 0;
    int age = -1;
    bool dashboard = false;

    cam_lock();
    total = cam_count();
    const cam_info_t *infos = cam_infos();
    for (int i = 0; i < total; i++) {
        if (infos[i].online) {
            online++;
        }
    }
    age = cam_age_s();
    dashboard = cam_online();
    cam_unlock();

    if (total == 0) {
        snprintf(out, len, cam_configured() ? "CAMERAS / WAITING" : "NO CAMERAS");
    } else if (!dashboard && age < 0) {
        snprintf(out, len, "CAM DASHBOARD OFFLINE");
    } else if (!dashboard) {
        snprintf(out, len, "CAM DASHBOARD OFFLINE %dS", age);
    } else {
        snprintf(out, len, "%d OF %d ONLINE / %dS AGO", online,
                 total, age < 0 ? 0 : age);
    }
}

/* ------------------------------------------------------------------------- */
/* Build                                                                      */
/* ------------------------------------------------------------------------- */
lv_obj_t *ui_cameras_create(lv_obj_t *parent, int x, int y, int w, int h)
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
    lv_obj_set_style_pad_column(s_grid, TILE_GAP, 0);
    lv_obj_set_style_pad_row(s_grid, TILE_GAP, 0);
    lv_obj_set_flex_flow(s_grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_scroll_dir(s_grid, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_grid, LV_SCROLLBAR_MODE_AUTO);

    s_signature = 0;
    s_count = 0;
    ui_cameras_refresh();

    ESP_LOGI(TAG, "camera wall built (%dx%d, tile %dx%d)", w, h, TILE_W, TILE_H);
    return s_page;
}
