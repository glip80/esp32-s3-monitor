/*
 * HUD orb renderer: three segmented rings, one sweeping arc, a sphere that
 * follows the audio level, corner brackets and an 18-band equalizer.
 *
 * Sixteen LVGL objects, no canvas and no per-frame redraw: a ring is a set of
 * `lv_arc`s spun by one `lv_anim` on a shared phase, the sphere is an `lv_obj`
 * scaled by `transform_scale`, and the equalizer is an `lv_chart` fed at 20 fps.
 * The emotion is carried by colour and tempo.
 */
#include "ui_visual.h"

#include <stdio.h>
#include <math.h>

#include "audio_spectrum.h"
#include "ui_theme.h"

#define ORB_ACCENT   lv_color_hex(0x00E5FF)
#define ORB_CARD     UI_CARD
#define ORB_BRACKET  lv_color_hex(0x00E5FF)
#define ORB_TICK_MS  50

/* One arc of 0..360 degrees is a circle, and three of those on nearby radii read
   as a single thin hoop with a fan of slivers where their caps stack up. Cutting
   each radius into a few dashes with real gaps is what makes it read as a ring
   of machinery instead. */
#define ORB_SEGS    4
#define ORB_RINGS   4

typedef struct {
    lv_obj_t *seg[ORB_SEGS];
    int n;
    uint32_t period;
    bool reverse;
} orb_ring_t;

static lv_obj_t *s_card;
static lv_obj_t *s_sphere;
static lv_obj_t *s_label;
static lv_obj_t *s_rule;
static lv_obj_t *s_chart;
static lv_chart_series_t *s_series;
static lv_timer_t *s_tick;
static orb_ring_t s_rings[ORB_RINGS];
static int32_t s_phase[ORB_RINGS]; /* animated by spin(), applied by phase_cb */
static lv_color_t s_hue; /* set in ui_orb_create: lv_color_hex is not a constant expression */
static bool s_active = true;

/* ------------------------------------------------------------------------- */
/* Animation helpers                                                         */
/* ------------------------------------------------------------------------- */
static void phase_cb(void *var, int32_t v)
{
    const int idx = (int)((int32_t *)var - s_phase);
    if (idx < 0 || idx >= ORB_RINGS) {
        return;
    }
    for (int i = 0; i < s_rings[idx].n; i++) {
        lv_arc_set_rotation(s_rings[idx].seg[i], (int)(v / 10));
    }
}

static void spin(int idx, bool on)
{
    if (idx < 0 || idx >= ORB_RINGS) {
        return;
    }
    lv_anim_delete(&s_phase[idx], phase_cb);
    if (!on) {
        return;
    }

    const orb_ring_t *r = &s_rings[idx];
    lv_anim_t a;
    lv_anim_init(&a);
    /* The animated variable is the ring's phase, not an arc: one animation
       turns every dash of a ring, so the dashes cannot drift apart. */
    lv_anim_set_var(&a, &s_phase[idx]);
    /* Reverse is a direction, not a playback: 360 deg == 0 deg, so repeating
       from 3600 back to 0 is seamless and avoids the playback API entirely. */
    lv_anim_set_values(&a, r->reverse ? 3600 : 0, r->reverse ? 0 : 3600);
    lv_anim_set_duration(&a, r->period);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, phase_cb);
    lv_anim_start(&a);
}

static lv_obj_t *make_dash(lv_obj_t *parent, int dia, int cy, int width, lv_opa_t opa,
                           int start, int end)
{
    lv_obj_t *arc = lv_arc_create(parent);
    lv_obj_set_size(arc, dia, dia);
    /* lv_obj_center would centre on the card, and the rings own only its top
       half; the row is aligned instead so the equalizer keeps its height. */
    lv_obj_align(arc, LV_ALIGN_TOP_MID, 0, cy - dia / 2);
    lv_obj_set_clickable(arc, false);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(arc, 0, 0);
    lv_obj_set_style_pad_all(arc, 0, 0);
    lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, s_hue, LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(arc, opa, LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    /* The knob is drawn whether or not the arc is interactive, and at 3 px of
       arc width a 10 px blob at each cap is the loudest thing on the card. */
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_border_width(arc, 0, LV_PART_KNOB);
    lv_obj_set_style_outline_width(arc, 0, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(arc, 0, LV_PART_KNOB);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_angles(arc, start, end);
    return arc;
}

static void make_ring(lv_obj_t *parent, int idx, int dia, int cy, int width,
                      lv_opa_t opa, int segs, int span, int gap,
                      uint32_t period, bool reverse)
{
    orb_ring_t *r = &s_rings[idx];
    r->n = segs > ORB_SEGS ? ORB_SEGS : segs;
    r->period = period;
    r->reverse = reverse;
    for (int i = 0; i < r->n; i++) {
        const int start = i * (span + gap);
        r->seg[i] = make_dash(parent, dia, cy, width, opa, start, start + span);
    }
    spin(idx, s_active);
}

static void bracket(lv_obj_t *parent, lv_align_t align, int dx, int dy)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, 18, 18);
    lv_obj_align(b, align, dx, dy);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_border_color(b, ORB_BRACKET, 0);
    lv_obj_set_style_border_opa(b, LV_OPA_50, 0);

    lv_border_side_t side = LV_BORDER_SIDE_TOP;
    if (align == LV_ALIGN_TOP_LEFT) {
        side = LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_LEFT;
    } else if (align == LV_ALIGN_TOP_RIGHT) {
        side = LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_RIGHT;
    } else if (align == LV_ALIGN_BOTTOM_LEFT) {
        side = LV_BORDER_SIDE_BOTTOM | LV_BORDER_SIDE_LEFT;
    } else {
        side = LV_BORDER_SIDE_BOTTOM | LV_BORDER_SIDE_RIGHT;
    }
    lv_obj_set_style_border_side(b, side, 0);
    lv_obj_set_clickable(b, false);
}

/* ------------------------------------------------------------------------- */
/* Equalizer                                                                 */
/* ------------------------------------------------------------------------- */
static void tick_cb(lv_timer_t *t)
{
    (void)t;
    if (s_chart == NULL || s_series == NULL) {
        return;
    }
    float bands[AUDIO_SPECTRUM_BANDS];
    audio_spectrum_fake(bands, AUDIO_SPECTRUM_BANDS, lv_tick_get());
    for (int i = 0; i < AUDIO_SPECTRUM_BANDS; i++) {
        /* A 4 % floor keeps every bar visible: a silent band then reads as a
           quiet bar, not a gap in the equalizer. The square root is the display
           curve: a linear map spends the chart on the two peaks and leaves the
           rest as dots, while the ear already hears level logarithmically. */
        float v = bands[i];
        if (v < 0.0f) {
            v = 0.0f;
        }
        lv_chart_set_value_by_id(s_chart, s_series, i, 4 + (int32_t)(sqrtf(v) * 96.0f));
    }
    lv_chart_refresh(s_chart);
}

/* ------------------------------------------------------------------------- */
/* Public                                                                    */
/* ------------------------------------------------------------------------- */
lv_obj_t *ui_orb_create(lv_obj_t *parent, int x, int y, int w, int h)
{
    s_hue = ORB_ACCENT;
    s_card = lv_obj_create(parent);
    lv_obj_set_pos(s_card, x, y);
    lv_obj_set_size(s_card, w, h);
    lv_obj_set_style_bg_color(s_card, ORB_CARD, 0);
    lv_obj_set_style_bg_opa(s_card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_card, 16, 0);
    lv_obj_set_style_border_width(s_card, 1, 0);
    lv_obj_set_style_border_color(s_card, UI_LINE, 0);
    lv_obj_set_style_pad_all(s_card, 0, 0);
    lv_obj_set_scrollable(s_card, false);
    lv_obj_set_clickable(s_card, false);

    /* The card is 232x324 and the three rows are laid out from it rather than
       guessed: the spectrum keeps a fixed height at the bottom, the state label
       sits under it, and the rings get every pixel that is left. A square ring
       stack in the top ~2/3 is what balances a tall card. */
    const int eq_h = 68;    /* a 44 px chart reads as a barcode, not a spectrum */
    const int eq_gap = 13;  /* the bars stand on the rule, not in mid-air */
    const int label_h = 14;
    const int band = h - (eq_h + eq_gap + label_h + 14);
    const int dia = (w - 36 < band - 8) ? w - 36 : band - 8;
    const int cy = band / 2 + 2;

    make_ring(s_card, 0, dia, cy, 2, LV_OPA_70, 4, 64, 26, 30000, false);
    make_ring(s_card, 1, dia * 78 / 100, cy, 3, LV_OPA_COVER, 3, 90, 30, 16000, true);
    make_ring(s_card, 2, dia * 59 / 100, cy, 2, LV_OPA_60, 2, 130, 50, 9000, false);
    make_ring(s_card, 3, dia * 42 / 100, cy, 3, LV_OPA_COVER, 1, 200, 0, 4500, true);

    s_sphere = lv_obj_create(s_card);
    lv_obj_remove_style_all(s_sphere);
    lv_obj_set_size(s_sphere, 46, 46);
    lv_obj_align(s_sphere, LV_ALIGN_TOP_MID, 0, cy - 23);
    lv_obj_set_style_radius(s_sphere, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_sphere, s_hue, 0);
    lv_obj_set_style_bg_opa(s_sphere, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_sphere, 20, 0);
    lv_obj_set_style_shadow_color(s_sphere, s_hue, 0);
    lv_obj_set_style_shadow_opa(s_sphere, 120, 0);
    lv_obj_set_clickable(s_sphere, false);

    /* Only the top corners are bracketed: a bracket at the bottom would sit on
       top of the first and last bar, and the rule below the spectrum already
       closes the card. */
    bracket(s_card, LV_ALIGN_TOP_LEFT, 8, 8);
    bracket(s_card, LV_ALIGN_TOP_RIGHT, -8, 8);

    s_label = lv_label_create(s_card);
    lv_obj_set_style_text_font(s_label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_label, s_hue, 0);
    lv_obj_set_style_text_letter_space(s_label, 3, 0);
    lv_label_set_text(s_label, "[ IDLE ]");
    lv_obj_align(s_label, LV_ALIGN_TOP_MID, 0, band + 2);

    s_rule = lv_obj_create(s_card);
    lv_obj_remove_style_all(s_rule);
    lv_obj_set_size(s_rule, w - 20, 1);
    lv_obj_align(s_rule, LV_ALIGN_BOTTOM_MID, 0, -11);
    lv_obj_set_style_bg_color(s_rule, s_hue, 0);
    lv_obj_set_style_bg_opa(s_rule, LV_OPA_30, 0);
    lv_obj_set_clickable(s_rule, false);

    s_chart = lv_chart_create(s_card);
    lv_obj_set_size(s_chart, w - 20, eq_h);
    lv_obj_align(s_chart, LV_ALIGN_BOTTOM_MID, 0, -eq_gap);
    lv_obj_set_style_bg_opa(s_chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_chart, 0, 0);
    lv_obj_set_style_pad_all(s_chart, 0, 0);
    lv_obj_set_style_line_width(s_chart, 0, LV_PART_MAIN);
    lv_chart_set_type(s_chart, LV_CHART_TYPE_BAR);
    lv_chart_set_point_count(s_chart, AUDIO_SPECTRUM_BANDS);
    lv_chart_set_div_line_count(s_chart, 0, 0);
    lv_chart_set_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    s_series = lv_chart_add_series(s_chart, s_hue, LV_CHART_AXIS_PRIMARY_Y);
    lv_obj_set_style_bg_color(s_chart, s_hue, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(s_chart, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_radius(s_chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_pad_column(s_chart, 2, LV_PART_ITEMS);

    s_tick = lv_timer_create(tick_cb, ORB_TICK_MS, NULL);
    return s_card;
}

static void apply_hue(lv_color_t hue)
{
    s_hue = hue;
    if (s_sphere != NULL) {
        lv_obj_set_style_bg_color(s_sphere, hue, 0);
        lv_obj_set_style_shadow_color(s_sphere, hue, 0);
    }
    if (s_label != NULL) {
        lv_obj_set_style_text_color(s_label, hue, 0);
    }
    if (s_chart != NULL) {
        lv_obj_set_style_bg_color(s_chart, hue, LV_PART_ITEMS);
    }
    if (s_rule != NULL) {
        lv_obj_set_style_bg_color(s_rule, hue, 0);
    }
    /* The rings are the largest thing on the card: leaving them on the idle
       accent would make the emotion read as a tint on the sphere alone. */
    for (int i = 0; i < ORB_RINGS; i++) {
        for (int j = 0; j < s_rings[i].n; j++) {
            lv_obj_set_style_arc_color(s_rings[i].seg[j], hue, LV_PART_INDICATOR);
        }
    }
}

void ui_orb_set_emotion(ai_emotion_t e)
{
    switch (e) {
    case AI_EMOTION_HAPPY:     apply_hue(lv_color_hex(0x00FF88)); break;
    case AI_EMOTION_SAD:       apply_hue(lv_color_hex(0x5A8CFF)); break;
    case AI_EMOTION_ANGRY:     apply_hue(lv_color_hex(0xFF5A5F)); break;
    case AI_EMOTION_SURPRISED: apply_hue(lv_color_hex(0xFFB800)); break;
    case AI_EMOTION_SLEEPY:    apply_hue(lv_color_hex(0x9B8CFF)); break;
    default:                   apply_hue(ORB_ACCENT); break;
    }
}

void ui_orb_set_state(ai_state_t s)
{
    if (s_label == NULL) {
        return;
    }
    switch (s) {
    case AI_STATE_WAITING:   lv_label_set_text(s_label, "[ THINKING ]"); break;
    case AI_STATE_STREAMING: lv_label_set_text(s_label, "[ SPEAKING ]"); break;
    case AI_STATE_ERROR:     lv_label_set_text(s_label, "[ OFFLINE ]"); break;
    case AI_STATE_LISTENING: lv_label_set_text(s_label, "[ LISTENING ]"); break;
    default:                 lv_label_set_text(s_label, "[ IDLE ]"); break;
    }
}

void ui_orb_set_active(bool on)
{
    s_active = on;
    if (s_tick != NULL) {
        if (on) {
            lv_timer_resume(s_tick);
        } else {
            lv_timer_pause(s_tick);
        }
    }
    /* The rings are `lv_anim`, not the timer: a hidden tab must stop them too. */
    for (int i = 0; i < ORB_RINGS; i++) {
        spin(i, on);
    }
}

void ui_orb_set_level(float level)
{
    if (s_sphere == NULL) {
        return;
    }
    if (level < 0.0f) {
        level = 0.0f;
    }
    if (level > 1.0f) {
        level = 1.0f;
    }
    /* 256 = 1.0x: the sphere sits at its nominal size when silent and grows
       with the voice; 200 would shrink it below nominal at rest. */
    lv_obj_set_style_transform_scale(s_sphere, 256 + (int32_t)(level * 140.0f), 0);
    lv_obj_set_style_shadow_width(s_sphere, 8 + (int32_t)(level * 28.0f), 0);
}
