#include "ui_icons.h"

/* Everything below is designed on a 16x16 grid and scaled to the asked size. */
static int u(int value, int size)
{
    return (value * size + 8) / 16;
}

static void strip(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
}

static lv_obj_t *shape(lv_obj_t *parent, int x, int y, int w, int h, int radius, lv_color_t color)
{
    lv_obj_t *o = lv_obj_create(parent);
    strip(o);
    lv_obj_set_size(o, w > 0 ? w : 1, h > 0 ? h : 1);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_bg_color(o, color, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static lv_obj_t *outline(lv_obj_t *parent, int x, int y, int w, int h, int radius, int border,
                         lv_color_t color)
{
    lv_obj_t *o = shape(parent, x, y, w, h, radius, color);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, border, 0);
    lv_obj_set_style_border_color(o, color, 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    return o;
}

/* ------------------------------------------------------------------------- */
/* Glyphs                                                                     */
/* ------------------------------------------------------------------------- */
static void draw_chip(lv_obj_t *p, int s, lv_color_t c)
{
    const int pin = u(1, s);
    const int len = u(3, s);
    for (int i = 0; i < 3; i++) {
        const int a = u(4 + i * 3, s);
        shape(p, a, 0, pin, len, 0, c);
        shape(p, a, u(13, s), pin, len, 0, c);
        shape(p, 0, a, len, pin, 0, c);
        shape(p, u(13, s), a, len, pin, 0, c);
    }
    outline(p, u(3, s), u(3, s), u(10, s), u(10, s), u(2, s), u(2, s), c);
    shape(p, u(6, s), u(6, s), u(4, s), u(4, s), u(1, s), c);
}

static void draw_thermo(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(7, s), u(1, s), u(2, s), u(9, s), u(1, s), c);
    shape(p, u(5, s), u(9, s), u(6, s), u(6, s), LV_RADIUS_CIRCLE, c);
}

static void draw_memory(lv_obj_t *p, int s, lv_color_t c)
{
    const int pin = u(1, s);
    outline(p, u(3, s), u(4, s), u(10, s), u(8, s), u(2, s), u(2, s), c);
    shape(p, u(6, s), u(7, s), u(4, s), u(2, s), u(1, s), c);
    shape(p, 0, u(6, s), u(3, s), pin, 0, c);
    shape(p, 0, u(10, s), u(3, s), pin, 0, c);
    shape(p, u(13, s), u(6, s), u(3, s), pin, 0, c);
    shape(p, u(13, s), u(10, s), u(3, s), pin, 0, c);
}

static void draw_server(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(2, s), u(2, s), u(12, s), u(5, s), u(1, s), c);
    shape(p, u(2, s), u(9, s), u(12, s), u(5, s), u(1, s), c);
}

static void draw_signal(lv_obj_t *p, int s, lv_color_t c)
{
    const int w = u(3, s);
    shape(p, u(2, s), u(9, s), w, u(5, s), u(1, s), c);
    shape(p, u(7, s), u(6, s), w, u(8, s), u(1, s), c);
    shape(p, u(12, s), u(2, s), w, u(12, s), u(1, s), c);
}

static void draw_clock(lv_obj_t *p, int s, lv_color_t c)
{
    outline(p, u(2, s), u(2, s), u(12, s), u(12, s), LV_RADIUS_CIRCLE, u(2, s), c);
    shape(p, u(7, s), u(5, s), u(1, s), u(4, s), 0, c);
    shape(p, u(8, s), u(8, s), u(3, s), u(1, s), 0, c);
}

static void draw_sun(lv_obj_t *p, int s, lv_color_t c)
{
    const int ray = u(2, s);
    shape(p, u(7, s), 0, ray, u(3, s), u(1, s), c);
    shape(p, u(7, s), u(13, s), ray, u(3, s), u(1, s), c);
    shape(p, 0, u(7, s), u(3, s), ray, u(1, s), c);
    shape(p, u(13, s), u(7, s), u(3, s), ray, u(1, s), c);
    shape(p, u(5, s), u(5, s), u(6, s), u(6, s), LV_RADIUS_CIRCLE, c);
}

static void draw_wifi(lv_obj_t *p, int s, lv_color_t c)
{
    lv_obj_t *label = lv_label_create(p);
    lv_label_set_text(label, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(label, s >= 16 ? &lv_font_montserrat_16 : &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label, c, 0);
    lv_obj_center(label);
}

/* Humidity: a round bulb with a tapered neck. */
static void draw_droplet(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(6, s), 0, u(4, s), u(8, s), u(2, s), c);
    shape(p, u(4, s), u(6, s), u(8, s), u(8, s), LV_RADIUS_CIRCLE, c);
}

/* Wind: two streaks, the longer one curling down at its end. */
static void draw_wind(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, 0, u(5, s), u(12, s), u(2, s), u(1, s), c);
    shape(p, 0, u(10, s), u(8, s), u(2, s), u(1, s), c);
    shape(p, u(11, s), u(5, s), u(2, s), u(4, s), u(1, s), c);
}
/* ---- device kinds ------------------------------------------------------- */

static void draw_plug(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(4, s), u(5, s), u(8, s), u(7, s), u(2, s), c);
    shape(p, u(5, s), u(2, s), u(2, s), u(3, s), u(1, s), c);
    shape(p, u(9, s), u(2, s), u(2, s), u(3, s), u(1, s), c);
    shape(p, u(7, s), u(12, s), u(2, s), u(3, s), u(1, s), c);
}

static void draw_bulb(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(4, s), u(1, s), u(8, s), u(8, s), LV_RADIUS_CIRCLE, c);
    shape(p, u(6, s), u(9, s), u(4, s), u(2, s), u(1, s), c);
    shape(p, u(6, s), u(12, s), u(4, s), u(2, s), u(1, s), c);
}

static void draw_fan(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(7, s), u(7, s), u(2, s), u(2, s), LV_RADIUS_CIRCLE, c);
    shape(p, u(7, s), u(1, s), u(2, s), u(5, s), u(1, s), c);
    shape(p, u(7, s), u(10, s), u(2, s), u(5, s), u(1, s), c);
    shape(p, u(1, s), u(7, s), u(5, s), u(2, s), u(1, s), c);
    shape(p, u(10, s), u(7, s), u(5, s), u(2, s), u(1, s), c);
}

static void draw_curtain(lv_obj_t *p, int s, lv_color_t c)
{
    outline(p, u(2, s), u(2, s), u(12, s), u(12, s), u(1, s), u(1, s), c);
    shape(p, u(4, s), u(4, s), u(3, s), u(8, s), u(1, s), c);
    shape(p, u(9, s), u(4, s), u(3, s), u(8, s), u(1, s), c);
}

static void draw_garage(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(7, s), u(1, s), u(2, s), u(2, s), 0, c);
    shape(p, u(5, s), u(3, s), u(6, s), u(2, s), 0, c);
    shape(p, u(3, s), u(5, s), u(10, s), u(2, s), 0, c);
    outline(p, u(4, s), u(7, s), u(8, s), u(8, s), u(1, s), u(1, s), c);
    shape(p, u(4, s), u(10, s), u(8, s), u(1, s), 0, c);
    shape(p, u(4, s), u(13, s), u(8, s), u(1, s), 0, c);
}

static void draw_tv(lv_obj_t *p, int s, lv_color_t c)
{
    outline(p, u(1, s), u(3, s), u(14, s), u(9, s), u(1, s), u(1, s), c);
    shape(p, u(6, s), u(13, s), u(4, s), u(1, s), 0, c);
    /* Stepped play triangle: reads as a triangle at 40 px, costs three rects. */
    shape(p, u(6, s), u(5, s), u(2, s), u(5, s), 0, c);
    shape(p, u(8, s), u(6, s), u(2, s), u(3, s), 0, c);
    shape(p, u(10, s), u(7, s), u(2, s), u(1, s), 0, c);
}

static void draw_flame(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(7, s), u(1, s), u(2, s), u(3, s), u(1, s), c);
    shape(p, u(5, s), u(4, s), u(6, s), u(4, s), u(2, s), c);
    shape(p, u(3, s), u(8, s), u(10, s), u(5, s), u(2, s), c);
}

static void draw_lock(lv_obj_t *p, int s, lv_color_t c)
{
    outline(p, u(5, s), u(2, s), u(6, s), u(6, s), u(3, s), u(2, s), c);
    shape(p, u(3, s), u(7, s), u(10, s), u(7, s), u(2, s), c);
    shape(p, u(7, s), u(9, s), u(2, s), u(3, s), u(1, s), c);
}

static void draw_vacuum(lv_obj_t *p, int s, lv_color_t c)
{
    outline(p, u(2, s), u(3, s), u(12, s), u(12, s), LV_RADIUS_CIRCLE, u(2, s), c);
    shape(p, u(5, s), u(1, s), u(6, s), u(2, s), u(1, s), c);
    shape(p, u(6, s), u(7, s), u(4, s), u(4, s), LV_RADIUS_CIRCLE, c);
}

static void draw_door(lv_obj_t *p, int s, lv_color_t c)
{
    outline(p, u(4, s), u(2, s), u(8, s), u(12, s), u(1, s), u(1, s), c);
    outline(p, u(6, s), u(5, s), u(4, s), u(5, s), u(1, s), u(1, s), c);
    shape(p, u(9, s), u(8, s), u(1, s), u(1, s), LV_RADIUS_CIRCLE, c);
}

static void draw_bell(lv_obj_t *p, int s, lv_color_t c)
{
    outline(p, u(4, s), u(2, s), u(8, s), u(8, s), u(4, s), u(2, s), c);
    shape(p, u(3, s), u(9, s), u(10, s), u(2, s), u(1, s), c);
    shape(p, u(7, s), u(11, s), u(2, s), u(3, s), u(1, s), c);
}

static void draw_camera(lv_obj_t *p, int s, lv_color_t c)
{
    shape(p, u(4, s), u(1, s), u(5, s), u(3, s), u(1, s), c);
    outline(p, u(1, s), u(4, s), u(14, s), u(9, s), u(2, s), u(2, s), c);
    outline(p, u(5, s), u(6, s), u(6, s), u(5, s), LV_RADIUS_CIRCLE, u(1, s), c);
}

lv_obj_t *ui_icon_create(lv_obj_t *parent, ui_icon_t kind, int size, lv_color_t color)
{
    lv_obj_t *root = lv_obj_create(parent);
    strip(root);
    lv_obj_set_size(root, size, size);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(root, 0, 0);

    switch (kind) {
    case UI_ICON_CHIP:    draw_chip(root, size, color); break;
    case UI_ICON_THERMO:  draw_thermo(root, size, color); break;
    case UI_ICON_MEMORY:  draw_memory(root, size, color); break;
    case UI_ICON_SERVER:  draw_server(root, size, color); break;
    case UI_ICON_SIGNAL:  draw_signal(root, size, color); break;
    case UI_ICON_CLOCK:   draw_clock(root, size, color); break;
    case UI_ICON_SUN:     draw_sun(root, size, color); break;
    case UI_ICON_WIFI:    draw_wifi(root, size, color); break;
    case UI_ICON_DROPLET: draw_droplet(root, size, color); break;
    case UI_ICON_WIND:    draw_wind(root, size, color); break;
    case UI_ICON_PLUG:    draw_plug(root, size, color); break;
    case UI_ICON_BULB:    draw_bulb(root, size, color); break;
    case UI_ICON_FAN:     draw_fan(root, size, color); break;
    case UI_ICON_CURTAIN: draw_curtain(root, size, color); break;
    case UI_ICON_GARAGE:  draw_garage(root, size, color); break;
    case UI_ICON_TV:      draw_tv(root, size, color); break;
    case UI_ICON_FLAME:   draw_flame(root, size, color); break;
    case UI_ICON_LOCK:    draw_lock(root, size, color); break;
    case UI_ICON_VACUUM:  draw_vacuum(root, size, color); break;
    case UI_ICON_DOOR:    draw_door(root, size, color); break;
    case UI_ICON_BELL:    draw_bell(root, size, color); break;
    case UI_ICON_CAMERA:  draw_camera(root, size, color); break;
    default:              break;
    }
    return root;
}
