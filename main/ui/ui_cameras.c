#include "ui_cameras.h"

#include <stdbool.h>
#include <stdint.h>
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

/* The full-screen view stretches the same still to the body width, which is the
   largest it goes without a second PSRAM buffer per camera. */
#define DETAIL_W UI_BODY_W
#define DETAIL_H ((CAM_FRAME_H * DETAIL_W + CAM_FRAME_W / 2) / CAM_FRAME_W)
_Static_assert(DETAIL_W == 752 && DETAIL_H == 315, "detail image must fill the body width");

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

/* The full-screen view is a child of the screen, not of the page, so it covers
   the header, the tab strip and the footer as well as the wall. */
static int s_detail_index = -1;
static lv_obj_t *s_detail;
static lv_obj_t *s_detail_frame;
static lv_obj_t *s_detail_img;
static lv_obj_t *s_detail_glyph;
static lv_obj_t *s_detail_note;
static lv_obj_t *s_detail_state;
static uint32_t s_detail_seq;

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

/* One badge rule for the wall and the full-screen view: recording wins while the
   camera is reachable, an unreachable camera is OFFLINE even if it was recording,
   a reachable camera without a frame is WAIT, everything else is LIVE. */
static void state_badge(bool online, bool recording, bool has_frame,
                        const char **text, lv_color_t *color)
{
    if (!online) {
        *text = "OFFLINE";
        *color = UI_MUTED;
    } else if (recording) {
        *text = "REC";
        *color = UI_ERR;
    } else if (!has_frame) {
        *text = "WAIT";
        *color = UI_WARN;
    } else {
        *text = "LIVE";
        *color = UI_OK;
    }
}

/* ------------------------------------------------------------------------- */
/* Full-screen view                                                           */
/* ------------------------------------------------------------------------- */
static void close_detail(void)
{
    if (s_detail != NULL) {
        lv_obj_delete(s_detail);
    }
    s_detail = NULL;
    s_detail_frame = NULL;
    s_detail_img = NULL;
    s_detail_glyph = NULL;
    s_detail_note = NULL;
    s_detail_state = NULL;
    s_detail_index = -1;
    s_detail_seq = 0;
}

static void on_back_clicked(lv_event_t *e)
{
    (void)e;
    close_detail();
}

/* Read the open camera under the client lock and repaint the overlay from the
   same inputs as its tile, so a camera that drops while open says so. */
static void detail_sync(void)
{
    if (s_detail == NULL) {
        return;
    }

    const int index = s_detail_index;
    cam_info_t info;
    bool dashboard = false;
    bool valid = false;

    cam_lock();
    const int n = cam_count();
    dashboard = cam_online();
    if (index >= 0 && index < n && index < s_count) {
        info = cam_infos()[index];
        valid = true;
    }
    cam_unlock();

    if (!valid) {
        close_detail();
        return;
    }

    const bool online = info.online && dashboard;
    const bool live = online && s_tiles[index].has_frame;
    const char *text = NULL;
    lv_color_t color = UI_MUTED;

    state_badge(online, info.recording, s_tiles[index].has_frame, &text, &color);

    lv_label_set_text(s_detail_state, text);
    lv_obj_set_style_text_color(s_detail_state, color, 0);
    lv_obj_set_style_opa(s_detail_img, online ? LV_OPA_COVER : LV_OPA_30, 0);
    set_hidden(s_detail_glyph, live);
    set_hidden(s_detail_note, live);
    if (!live) {
        lv_label_set_text(s_detail_note, online ? "CONNECTING" : "NO SIGNAL");
    }
    if (s_tiles[index].seq != s_detail_seq) {
        lv_obj_invalidate(s_detail_img);
        s_detail_seq = s_tiles[index].seq;
    }
}

static void open_detail(int index)
{
    if (index < 0 || index >= s_count) {
        return;
    }
    cam_tile_t *t = &s_tiles[index];
    if (t->tile == NULL || t->pixels == NULL) {
        return;
    }

    close_detail();
    s_detail_index = index;

    /* The overlay outlives the snapshot the wall was built from. */
    char name[CAM_NAME_LEN] = "";
    cam_lock();
    if (index < cam_count()) {
        snprintf(name, sizeof(name), "%s", cam_infos()[index].name);
    }
    cam_unlock();

    s_detail = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_detail);
    lv_obj_set_size(s_detail, BSP_LCD_H_RES, BSP_LCD_V_RES);
    lv_obj_set_pos(s_detail, 0, 0);
    lv_obj_set_style_bg_color(s_detail, UI_BG, 0);
    lv_obj_set_style_bg_grad_color(s_detail, UI_BG_TOP, 0);
    lv_obj_set_style_bg_grad_dir(s_detail, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(s_detail, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_detail, false);
    /* Absorb every tap that misses a child, so a press on the background can
       never reach the wall or the tab strip underneath. */
    lv_obj_set_clickable(s_detail, true);

    lv_obj_t *title = lv_label_create(s_detail);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title, UI_TEXT, 0);
    lv_obj_set_width(title, BSP_LCD_H_RES - 2 * UI_MARGIN - 128);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text(title, name);
    lv_obj_set_pos(title, UI_MARGIN, UI_MARGIN);

    s_detail_state = lv_label_create(s_detail);
    lv_obj_set_style_text_font(s_detail_state, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_letter_space(s_detail_state, 1, 0);
    lv_label_set_text(s_detail_state, "");
    lv_obj_set_pos(s_detail_state, UI_MARGIN, UI_MARGIN + 34);

    lv_obj_t *back = lv_button_create(s_detail);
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
    lv_label_set_text(back_label, "BACK");
    lv_obj_set_style_text_font(back_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(back_label, UI_TEXT, 0);
    lv_obj_set_style_text_letter_space(back_label, 1, 0);
    lv_obj_center(back_label);

    /* The frame clips the picture to its rounded corners and draws nothing of
       its own. The image is one pixel oversized on every side because
       LV_IMAGE_ALIGN_STRETCH truncates the scale, which otherwise left a gap
       against the right and bottom edges; the clip trims the overflow. */
    s_detail_frame = lv_obj_create(s_detail);
    lv_obj_remove_style_all(s_detail_frame);
    lv_obj_set_size(s_detail_frame, DETAIL_W, DETAIL_H);
    lv_obj_align(s_detail_frame, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_pad_all(s_detail_frame, 0, 0);
    lv_obj_set_scrollable(s_detail_frame, false);
    lv_obj_set_style_radius(s_detail_frame, 16, 0);
    lv_obj_set_style_clip_corner(s_detail_frame, true, 0);

    s_detail_img = lv_image_create(s_detail_frame);
    lv_image_set_src(s_detail_img, &t->dsc);
    lv_obj_set_size(s_detail_img, DETAIL_W + 2, DETAIL_H + 2);
    lv_obj_set_pos(s_detail_img, -1, -1);
    lv_image_set_inner_align(s_detail_img, LV_IMAGE_ALIGN_STRETCH);
    lv_image_set_antialias(s_detail_img, true);

    /* Drawn after the picture, so the 1 px ring is uniform on all four sides
       instead of being covered by the image. */
    lv_obj_t *outline = lv_obj_create(s_detail);
    lv_obj_remove_style_all(outline);
    lv_obj_set_size(outline, DETAIL_W, DETAIL_H);
    lv_obj_align(outline, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_radius(outline, 16, 0);
    lv_obj_set_style_border_width(outline, 1, 0);
    lv_obj_set_style_border_color(outline, UI_LINE, 0);
    lv_obj_set_clickable(outline, false);

    s_detail_glyph = ui_icon_create(s_detail, UI_ICON_CAMERA, 64, UI_MUTED);
    lv_obj_align(s_detail_glyph, LV_ALIGN_CENTER, 0, -10);

    s_detail_note = lv_label_create(s_detail);
    lv_obj_set_style_text_font(s_detail_note, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_detail_note, UI_MUTED, 0);
    lv_label_set_text(s_detail_note, "NO SIGNAL");
    lv_obj_align(s_detail_note, LV_ALIGN_CENTER, 0, 48);

    detail_sync();
}

static void on_tile_clicked(lv_event_t *e)
{
    open_detail((int)(intptr_t)lv_event_get_user_data(e));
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

    /* The tile owns the tap. Every child that would take it first is disabled,
       so a press on the picture, the scrim or a label opens the camera. */
    lv_obj_set_clickable(t->tile, true);
    lv_obj_add_event_cb(t->tile, on_tile_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    lv_obj_set_clickable(t->img, false);
    lv_obj_set_clickable(t->glyph, false);
    lv_obj_set_clickable(t->note, false);
    lv_obj_set_clickable(scrim, false);
    lv_obj_set_clickable(t->name, false);
    lv_obj_set_clickable(t->badge, false);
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
    close_detail();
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
        const char *text = NULL;
        lv_color_t color = UI_MUTED;

        state_badge(online, infos[i].recording, t->has_frame, &text, &color);

        lv_label_set_text(t->badge, text);
        lv_obj_set_style_text_color(t->badge, color, 0);
        lv_obj_set_style_opa(t->img, online ? LV_OPA_COVER : LV_OPA_30, 0);
        set_hidden(t->glyph, live);
        set_hidden(t->note, live);
        if (!live) {
            lv_label_set_text(t->note, online ? "CONNECTING" : "NO SIGNAL");
        }
    }

    if (s_detail != NULL) {
        detail_sync();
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
