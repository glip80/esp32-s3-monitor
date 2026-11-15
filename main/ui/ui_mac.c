/*
 * btop-style Mac dashboard.
 *
 * One full-screen object draws every panel itself in LV_EVENT_DRAW_MAIN:
 * borders, bars, graphs and text.  A widget per bar or per table cell would
 * cost 20+ KB of the ~25 KB of internal heap this board has free, while the
 * draw callback costs nothing between frames and gives exact control over the
 * layout.  Text still goes through lv_draw_label with the bundled Montserrat
 * faces, and every bar and graph is a plain rect or line, because the unscii
 * fonts only cover ASCII 0x20-0x7F (no braille, no box-drawing glyphs).
 *
 * The view is read-only: it never polls, it renders whatever mac_stats holds.
 */
#include "ui_mac.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_lv_adapter.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "mac_stats.h"

/* btop palette: black canvas, muted chrome, one hue per panel. */
#define C_BG      lv_color_hex(0x000000)
#define C_PANEL   lv_color_hex(0x090B0E)
#define C_LINE    lv_color_hex(0x30363D)
#define C_TRACK   lv_color_hex(0x21262D)
#define C_TEXT    lv_color_hex(0xE6EDF3)
#define C_MUTED   lv_color_hex(0x8B949E)
#define C_FAINT   lv_color_hex(0x545D68)
#define C_CPU     lv_color_hex(0xFF7B72)
#define C_MEM     lv_color_hex(0x7EE787)
#define C_GPU     lv_color_hex(0xD2A8FF)
#define C_NET     lv_color_hex(0x79C0FF)
#define C_DSK     lv_color_hex(0xFFA657)
#define C_PROC    lv_color_hex(0xFFA657)
#define C_CACHE   lv_color_hex(0x2F4F66)
#define C_PROC_BAR lv_color_hex(0x3D2A18)
#define C_OK      lv_color_hex(0x3FB950)
#define C_WARN    lv_color_hex(0xD29922)
#define C_ERR     lv_color_hex(0xF85149)

#define SCR_W 800
#define SCR_H 480

/* Panel geometry, in screen pixels.
 *
 * Left side: CPU over memory over the process table. Right side: one column
 * with GPU, network and disk, which keeps the wide panels wide and gives the
 * narrow ones a full-width row per figure. */
#define CPU_X 6
#define CPU_Y 34
#define CPU_W 552
#define CPU_H 150
#define MEM_X 6
#define MEM_Y 188
#define MEM_W 552
#define MEM_H 112
#define PRC_X 6
#define PRC_Y 304
#define PRC_W 552
#define PRC_H 170
#define PRC_ROWS 7
#define GPU_X 562
#define GPU_Y 34
#define GPU_W 232
#define GPU_H 142
#define NET_X 562
#define NET_Y 180
#define NET_W 232
#define NET_H 142
#define DSK_X 562
#define DSK_Y 326
#define DSK_W 232
#define DSK_H 148

static lv_obj_t *s_root;
static uint32_t s_last_ms;
static bool s_visible;

/* ------------------------------------------------------------------------- */
/* Primitives                                                                 */
/* ------------------------------------------------------------------------- */
static void rect(lv_layer_t *l, int x, int y, int w, int h, lv_color_t color, int radius)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    lv_area_t a = {.x1 = x, .y1 = y, .x2 = x + w - 1, .y2 = y + h - 1};
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = color;
    d.bg_opa = LV_OPA_COVER;
    d.radius = radius;
    lv_draw_rect(l, &d, &a);
}

static void box(lv_layer_t *l, int x, int y, int w, int h)
{
    lv_area_t a = {.x1 = x, .y1 = y, .x2 = x + w - 1, .y2 = y + h - 1};
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_width = 1;
    d.border_opa = LV_OPA_COVER;
    d.border_color = C_LINE;
    lv_draw_rect(l, &d, &a);
}

static void text(lv_layer_t *l, const lv_font_t *font, lv_color_t color, int x, int y,
                 int w, const char *s, lv_text_align_t align)
{
    if (s == NULL || s[0] == '\0' || w <= 0) {
        return;
    }
    lv_area_t a = {.x1 = x, .y1 = y, .x2 = x + w - 1, .y2 = y + lv_font_get_line_height(font) - 1};
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.font = font;
    d.color = color;
    d.text = s;
    /* The label is a queued draw task: it runs after this callback returns, so
       LVGL must own a copy. text_length is bytes, and lv_strndup(text, 0)
       would copy nothing, hence the explicit length. */
    d.text_length = (uint32_t)strlen(s);
    d.text_local = 1;
    d.align = align;
    lv_draw_label(l, &d, &a);
}

static void text_right(lv_layer_t *l, const lv_font_t *font, lv_color_t color, int right,
                       int y, int w, const char *s)
{
    text(l, font, color, right - w + 1, y, w, s, LV_TEXT_ALIGN_RIGHT);
}

/* Dotted fill, the way btop draws a bar: cells with a one pixel gap. */
static void bar(lv_layer_t *l, int x, int y, int w, int h, float frac, lv_color_t color)
{
    rect(l, x, y, w, h, C_TRACK, 1);
    if (frac < 0.0f) {
        frac = 0.0f;
    }
    if (frac > 1.0f) {
        frac = 1.0f;
    }
    const int filled = (int)(frac * (float)w + 0.5f);
    const int step = 4; /* 3 px cell + 1 px gap */
    for (int px = 0; px < filled; px += step) {
        const int cw = (filled - px < 3) ? (filled - px) : 3;
        rect(l, x + px, y, cw, h, color, 0);
    }
}

/* Line graph of an arbitrary value array; the max in the window sets the scale. */
/* btop-style graph: the area under the curve is a field of 2 px dots with a
   1 px gap between rows, dimmed, and the curve itself is a bright dotted edge.
   An antialiased polyline was the first attempt; at 552 px wide it read as a
   hairline on the panel, nothing like btop.

   Rows are merged into runs, so the cost is about a dozen rects per row rather
   than one per sample. */
static void spark(lv_layer_t *l, int x, int y, int w, int h, const float *v, uint16_t n,
                  lv_color_t color)
{
    rect(l, x, y, w, h, C_PANEL, 0);
    if (n < 2 || w < 2 || h < 3) {
        return;
    }

    float max = 1.0f;
    for (uint16_t i = 0; i < n; i++) {
        if (v[i] > max) {
            max = v[i];
        }
    }

    const uint16_t count = (n > MAC_HISTORY) ? MAC_HISTORY : n;
    const lv_color_t body = lv_color_mix(color, lv_color_black(), 120);

    for (int row = 0; row + 2 <= h; row += 3) {
        const int y_row = y + h - 2 - row;
        const int need = (y + h - 1) - y_row;
        int run = -1;
        for (uint16_t i = 0; i < count; i++) {
            const int height = (int)(v[i] / max * (float)(h - 1) + 0.5f);
            const bool on = height >= need;
            if (on && run < 0) {
                run = (int)i;
            }
            if (run >= 0 && (!on || i + 1 == count)) {
                const int last = on ? (int)i : (int)i - 1;
                const int x1 = x + run * (w - 1) / (count - 1);
                const int x2 = x + last * (w - 1) / (count - 1);
                /* 2 px dots with a 2 px gap: a solid run at this size reads as
                   a filled block, which is what the first attempt looked like. */
                for (int px = x1; px <= x2; px += 4) {
                    const int cw = (x2 - px + 1 < 2) ? (x2 - px + 1) : 2;
                    rect(l, px, y_row, cw, 2, body, 0);
                }
                run = -1;
            }
        }
    }

    /* Dotted edge: a bright cap every other sample, so the curve stays legible
       against the dim fill. */
    for (uint16_t i = 0; i < count; i += 2) {
        int height = (int)(v[i] / max * (float)(h - 1) + 0.5f);
        if (height > h - 1) {
            height = h - 1;
        }
        const int px = x + (int)((int32_t)i * (w - 1) / (count - 1));
        rect(l, px, y + h - 1 - height, 2, 2, color, 0);
    }
}

/* Panel frame with the title notched into the top border, btop style. */
static void panel(lv_layer_t *l, int x, int y, int w, int h, const char *title,
                  lv_color_t color, const char *right)
{
    rect(l, x, y, w, h, C_PANEL, 0);
    box(l, x, y, w, h);

    lv_point_t size;
    lv_text_get_size(&size, title, &lv_font_montserrat_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    rect(l, x + 8, y - 6, size.x + 10, 13, C_BG, 0);
    text(l, &lv_font_montserrat_12, color, x + 13, y - 7, size.x + 4, title, LV_TEXT_ALIGN_LEFT);

    if (right != NULL && right[0] != '\0') {
        text_right(l, &lv_font_montserrat_10, C_FAINT, x + w - 8, y - 6, 120, right);
    }
}

/* ------------------------------------------------------------------------- */
/* Formatting                                                                 */
/* ------------------------------------------------------------------------- */
static void fmt_kb(char *out, size_t len, float kb)
{
    if (kb >= 1024.0f * 1024.0f) {
        snprintf(out, len, "%.1fG", kb / (1024.0f * 1024.0f));
    } else if (kb >= 1024.0f) {
        snprintf(out, len, "%.0fM", kb / 1024.0f);
    } else {
        snprintf(out, len, "%.0fK", kb);
    }
}

static void fmt_rate(char *out, size_t len, float bps)
{
    if (bps >= 1024.0f * 1024.0f) {
        snprintf(out, len, "%.1f MB/s", bps / (1024.0f * 1024.0f));
    } else if (bps >= 1024.0f) {
        snprintf(out, len, "%.0f KB/s", bps / 1024.0f);
    } else {
        snprintf(out, len, "%.0f B/s", bps);
    }
}

static lv_color_t load_color(float pct)
{
    return (pct >= 80.0f) ? C_ERR : (pct >= 50.0f) ? C_WARN : C_OK;
}

/* One label/value cell: key on the left, value right-aligned inside the cell
   with a gutter. The value box is 84 px because a narrower one made eight
   characters ("1374 rpm") wrap onto the line below. */
static void kv(lv_layer_t *l, int x, int y, int w, const char *key, const char *value,
               lv_color_t color)
{
    const int vw = (w / 2 < 84) ? w / 2 : 84;
    text(l, &lv_font_montserrat_10, C_MUTED, x, y, w - vw - 4, key, LV_TEXT_ALIGN_LEFT);
    text_right(l, &lv_font_montserrat_12, color, x + w, y - 1, vw, value);
}

/* ------------------------------------------------------------------------- */
/* Panels                                                                     */
/* ------------------------------------------------------------------------- */
static void draw_header(lv_layer_t *l, const mac_snapshot_t *s)
{
    char buf[48];

    /* The tab strip stays on screen and owns x 24..436, so the host and the
       load figures start to its right. */
    text(l, &lv_font_montserrat_12, C_TEXT, 448, 6, 110, s->host[0] ? s->host : "mac",
         LV_TEXT_ALIGN_LEFT);

    snprintf(buf, sizeof(buf), "load %.2f %.2f %.2f", s->load[0], s->load[1], s->load[2]);
    text_right(l, &lv_font_montserrat_10, C_MUTED, SCR_W - 96, 7, 190, buf);

    time_t now = time(NULL);
    struct tm tm_local;
    if (localtime_r(&now, &tm_local) != NULL && tm_local.tm_year > 120) {
        strftime(buf, sizeof(buf), "%H:%M:%S", &tm_local);
    } else {
        snprintf(buf, sizeof(buf), "--:--:--");
    }
    text_right(l, &lv_font_montserrat_14, C_TEXT, SCR_W - 32, 4, 80, buf);

    rect(l, SCR_W - 16, 11, 8, 8, s->valid ? C_OK : C_ERR, LV_RADIUS_CIRCLE);
}

static void draw_cpu(lv_layer_t *l, const mac_snapshot_t *s, float *hist, uint16_t hist_n)
{
    panel(l, CPU_X, CPU_Y, CPU_W, CPU_H, "cpu", C_CPU, NULL);

    char buf[32];
    snprintf(buf, sizeof(buf), "%.0f%%", s->cpu_pct);
    text(l, &lv_font_montserrat_20, load_color(s->cpu_pct), CPU_X + 8, CPU_Y + 8, 70, buf,
         LV_TEXT_ALIGN_LEFT);
    text(l, &lv_font_montserrat_10, C_FAINT, CPU_X + 8 + 56, CPU_Y + 17, 60, "total",
         LV_TEXT_ALIGN_LEFT);

    snprintf(buf, sizeof(buf), "%uP / %uE / %u cores", (unsigned)s->p_count,
             (unsigned)(s->core_count > s->p_count ? s->core_count - s->p_count : 0),
             (unsigned)s->core_count);
    text_right(l, &lv_font_montserrat_10, C_FAINT, CPU_X + CPU_W - 8, CPU_Y + 17, 160, buf);

    spark(l, CPU_X + 6, CPU_Y + 32, CPU_W - 12, 40, hist, hist_n, C_CPU);

    const int col_w = (CPU_W - 12) / 2;
    for (uint8_t i = 0; i < s->core_count && i < MAC_CORES_MAX; i++) {
        const int col = (i < 7) ? 0 : 1;
        const int row = (i < 7) ? i : (int)i - 7;
        const int x = CPU_X + 6 + col * col_w;
        const int y = CPU_Y + 76 + row * 10;

        snprintf(buf, sizeof(buf), "C%u", (unsigned)i);
        text(l, &lv_font_montserrat_10, C_MUTED, x, y - 1, 22, buf, LV_TEXT_ALIGN_LEFT);

        bar(l, x + 22, y, 150, 5, s->core_pct[i] * 0.01f, (i < s->p_count) ? C_OK : C_NET);

        snprintf(buf, sizeof(buf), "%.0f", s->core_pct[i]);
        text_right(l, &lv_font_montserrat_10, C_TEXT, x + 206, y - 1, 30, buf);

        snprintf(buf, sizeof(buf), "%u", (unsigned)s->core_mhz[i]);
        text_right(l, &lv_font_montserrat_10, C_FAINT, x + 262, y - 1, 44, buf);
    }
}

static void draw_mem(lv_layer_t *l, const mac_snapshot_t *s)
{
    panel(l, MEM_X, MEM_Y, MEM_W, MEM_H, "mem", C_MEM, NULL);

    const float total = s->mem.total_kb > 0 ? s->mem.total_kb : 1.0f;
    const float used = s->mem.used_kb;
    char buf[48], buf2[48];

    snprintf(buf, sizeof(buf), "%.0f%%", 100.0f * used / total);
    text(l, &lv_font_montserrat_20, C_TEXT, MEM_X + 8, MEM_Y + 8, 70, buf, LV_TEXT_ALIGN_LEFT);

    char used_s[16], total_s[16];
    fmt_kb(used_s, sizeof(used_s), used);
    fmt_kb(total_s, sizeof(total_s), total);
    snprintf(buf, sizeof(buf), "%s of %s", used_s, total_s);
    text_right(l, &lv_font_montserrat_10, C_FAINT, MEM_X + MEM_W - 8, MEM_Y + 17, 160, buf);

    /* Used first (app + wired + compressed, the figure in the headline), then
       the reclaimable cache as a dim tail, so the bright part of the bar agrees
       with the percentage. */
    const int bx = MEM_X + 8;
    const int bw = MEM_W - 16;
    int bx_cur = bx;
    const int by = MEM_Y + 34;
    const struct {
        float kb;
        lv_color_t color;
    } seg[] = {
        {s->mem.app_kb, C_MEM},
        {s->mem.wired_kb, C_WARN},
        {s->mem.comp_kb, C_ERR},
        {s->mem.cached_kb, C_CACHE},
    };
    rect(l, bx, by, bw, 10, C_TRACK, 2);
    for (size_t i = 0; i < sizeof(seg) / sizeof(seg[0]); i++) {
        const int w = (int)(seg[i].kb / total * (float)bw + 0.5f);
        if (w > 0) {
            rect(l, bx_cur, by, w, 10, seg[i].color, 0);
            bx_cur += w;
        }
    }

    const int col_w = (MEM_W - 24) / 2;
    const int row_x[2] = {MEM_X + 8, MEM_X + 8 + col_w + 8};

    fmt_kb(buf, sizeof(buf), s->mem.app_kb);
    kv(l, row_x[0], MEM_Y + 50, col_w, "app", buf, C_TEXT);
    fmt_kb(buf, sizeof(buf), s->mem.cached_kb);
    kv(l, row_x[1], MEM_Y + 50, col_w, "cached", buf, C_TEXT);

    fmt_kb(buf, sizeof(buf), s->mem.wired_kb);
    kv(l, row_x[0], MEM_Y + 68, col_w, "wired", buf, C_TEXT);
    fmt_kb(buf, sizeof(buf), s->mem.comp_kb);
    kv(l, row_x[1], MEM_Y + 68, col_w, "comp", buf, C_TEXT);

    fmt_kb(buf, sizeof(buf), s->mem.free_kb);
    kv(l, row_x[0], MEM_Y + 86, col_w, "free", buf, C_TEXT);

    char swap_used[24], swap_total[24];
    fmt_kb(swap_used, sizeof(swap_used), s->mem.swap_used_kb);
    fmt_kb(swap_total, sizeof(swap_total), s->mem.swap_total_kb);
    snprintf(buf2, sizeof(buf2), "%s/%s", swap_used, swap_total);
    kv(l, row_x[1], MEM_Y + 86, col_w, "swap", buf2, C_TEXT);
}

static void draw_gpu(lv_layer_t *l, const mac_snapshot_t *s)
{
    panel(l, GPU_X, GPU_Y, GPU_W, GPU_H, "gpu", C_GPU, NULL);

    char buf[32];
    snprintf(buf, sizeof(buf), "%.0f%%", s->gpu_pct);
    text(l, &lv_font_montserrat_20, C_TEXT, GPU_X + 8, GPU_Y + 8, 70, buf, LV_TEXT_ALIGN_LEFT);
    snprintf(buf, sizeof(buf), "%u MHz", (unsigned)s->gpu_mhz);
    text_right(l, &lv_font_montserrat_10, C_FAINT, GPU_X + GPU_W - 8, GPU_Y + 17, 90, buf);

    bar(l, GPU_X + 8, GPU_Y + 34, GPU_W - 16, 6, s->gpu_pct * 0.01f, C_GPU);

    const int kvw = GPU_W - 16;
    snprintf(buf, sizeof(buf), "%.1f °C", s->cpu_temp_c);
    kv(l, GPU_X + 8, GPU_Y + 50, kvw, "cpu", buf, C_TEXT);
    snprintf(buf, sizeof(buf), "%.1f °C", s->gpu_temp_c);
    kv(l, GPU_X + 8, GPU_Y + 68, kvw, "gpu", buf, C_TEXT);
    snprintf(buf, sizeof(buf), "%u rpm", (unsigned)s->fan_rpm);
    kv(l, GPU_X + 8, GPU_Y + 86, kvw, "fan", buf, C_TEXT);
    snprintf(buf, sizeof(buf), "%.1f W", s->pkg_w);
    kv(l, GPU_X + 8, GPU_Y + 104, kvw, "pkg", buf, C_TEXT);
}

static void draw_net(lv_layer_t *l, const mac_snapshot_t *s, const float *rx, const float *tx,
                     uint16_t n)
{
    /* The interface name rides in the title: the corner is where the download
       figure sits, and the two collided on a 232 px panel. */
    char title[24];
    snprintf(title, sizeof(title), "net %s", s->net.iface[0] ? s->net.iface : "");
    panel(l, NET_X, NET_Y, NET_W, NET_H, title, C_NET, NULL);

    char buf[32];
    fmt_rate(buf, sizeof(buf), s->net.rx_bps);
    text(l, &lv_font_montserrat_10, C_MEM, NET_X + 8, NET_Y + 8, 60, "down", LV_TEXT_ALIGN_LEFT);
    text_right(l, &lv_font_montserrat_10, C_MEM, NET_X + NET_W - 8, NET_Y + 8, 130, buf);

    fmt_rate(buf, sizeof(buf), s->net.tx_bps);
    text(l, &lv_font_montserrat_10, C_NET, NET_X + 8, NET_Y + 72, 60, "up", LV_TEXT_ALIGN_LEFT);
    text_right(l, &lv_font_montserrat_10, C_NET, NET_X + NET_W - 8, NET_Y + 72, 130, buf);

    spark(l, NET_X + 8, NET_Y + 24, NET_W - 16, 42, rx, n, C_MEM);
    spark(l, NET_X + 8, NET_Y + 88, NET_W - 16, 42, tx, n, C_NET);
}

static void draw_disk(lv_layer_t *l, const mac_snapshot_t *s)
{
    panel(l, DSK_X, DSK_Y, DSK_W, DSK_H, "dsk", C_DSK, NULL);

    const float total = s->disk.total_kb > 0 ? s->disk.total_kb : 1.0f;
    const float used = total - s->disk.free_kb;
    char buf[32];

    snprintf(buf, sizeof(buf), "%.0f%% used", 100.0f * used / total);
    text(l, &lv_font_montserrat_12, C_TEXT, DSK_X + 8, DSK_Y + 8, DSK_W - 16, buf,
         LV_TEXT_ALIGN_LEFT);

    bar(l, DSK_X + 8, DSK_Y + 34, DSK_W - 16, 8, used / total, C_DSK);

    const int kvw = DSK_W - 16;
    char u[16], f[16], t[16];
    fmt_kb(u, sizeof(u), used);
    fmt_kb(f, sizeof(f), s->disk.free_kb);
    fmt_kb(t, sizeof(t), total);
    kv(l, DSK_X + 8, DSK_Y + 52, kvw, "used", u, C_TEXT);
    kv(l, DSK_X + 8, DSK_Y + 70, kvw, "free", f, C_TEXT);
    kv(l, DSK_X + 8, DSK_Y + 88, kvw, "total", t, C_TEXT);
    text(l, &lv_font_montserrat_10, C_FAINT, DSK_X + 8, DSK_Y + 112, kvw, "APFS /",
         LV_TEXT_ALIGN_LEFT);
}

static void draw_procs(lv_layer_t *l, const mac_snapshot_t *s)
{
    panel(l, PRC_X, PRC_Y, PRC_W, PRC_H, "proc", C_PROC, NULL);

    char buf[32];
    const uint8_t shown = s->proc_count < PRC_ROWS ? s->proc_count : PRC_ROWS;
    snprintf(buf, sizeof(buf), "%u of %u", (unsigned)shown, (unsigned)s->proc_total);
    text_right(l, &lv_font_montserrat_10, C_FAINT, PRC_X + PRC_W - 8, PRC_Y - 6, 120, buf);

    const int x0 = PRC_X + 8;
    const int pid_r = x0 + 46;
    const int name_x = x0 + 54;
    const int name_w = 300;
    const int cpu_r = x0 + 428;
    const int mem_r = x0 + PRC_W - 16;

    text(l, &lv_font_montserrat_10, C_MUTED, x0, PRC_Y + 8, 44, "PID", LV_TEXT_ALIGN_LEFT);
    text(l, &lv_font_montserrat_10, C_MUTED, name_x, PRC_Y + 8, 200, "PROGRAM", LV_TEXT_ALIGN_LEFT);
    text_right(l, &lv_font_montserrat_10, C_MUTED, cpu_r, PRC_Y + 8, 50, "CPU%");
    text_right(l, &lv_font_montserrat_10, C_MUTED, mem_r, PRC_Y + 8, 70, "MEM");
    rect(l, x0, PRC_Y + 22, PRC_W - 16, 1, C_LINE, 0);

    for (uint8_t i = 0; i < s->proc_count && i < PRC_ROWS; i++) {
        const mac_proc_t *p = &s->procs[i];
        const int y = PRC_Y + 30 + i * 19;

        /* Faint CPU bar behind the row, the way btop's proc_cpu_graphs look. */
        const int bw = (int)(p->cpu * 3.0f);
        if (bw > 0) {
            rect(l, name_x, y, bw > 480 ? 480 : bw, 14, C_PROC_BAR, 0);
        }

        snprintf(buf, sizeof(buf), "%d", (int)p->pid);
        text_right(l, &lv_font_montserrat_10, C_FAINT, pid_r, y + 1, 46, buf);
        text(l, &lv_font_montserrat_10, C_TEXT, name_x, y + 1, name_w, p->name, LV_TEXT_ALIGN_LEFT);

        snprintf(buf, sizeof(buf), "%.0f", p->cpu);
        text_right(l, &lv_font_montserrat_10, load_color(p->cpu), cpu_r, y + 1, 44, buf);

        char mem[16];
        fmt_kb(mem, sizeof(mem), p->mem_kb);
        text_right(l, &lv_font_montserrat_10, C_MUTED, mem_r, y + 1, 64, mem);
    }

    if (!s->valid) {
        text(l, &lv_font_montserrat_14, C_ERR, PRC_X + 8, PRC_Y + 30, 400,
             "no data from the Mac - start macmon on it", LV_TEXT_ALIGN_LEFT);
    }
}

/* ------------------------------------------------------------------------- */
/* Draw callback                                                              */
/* ------------------------------------------------------------------------- */
static void on_draw(lv_event_t *e)
{
    lv_layer_t *l = lv_event_get_layer(e);
    static float hist[MAC_HISTORY];

    static float rx[MAC_HISTORY];
    static float tx[MAC_HISTORY];

    mac_stats_lock();
    const mac_snapshot_t *s = mac_stats_get();
    const uint16_t hist_n = s->hist_count;
    /* The snapshot keeps the samples in a ring; every graph wants oldest
       first, so copy through the head for all three. */
    const uint16_t start = (hist_n == MAC_HISTORY) ? s->hist_head : 0;
    for (uint16_t i = 0; i < hist_n; i++) {
        const uint16_t idx = (uint16_t)((start + i) % MAC_HISTORY);
        hist[i] = s->cpu_hist[idx];
        rx[i] = s->rx_hist[idx];
        tx[i] = s->tx_hist[idx];
    }

    draw_header(l, s);
    draw_cpu(l, s, hist, hist_n);
    draw_mem(l, s);
    draw_gpu(l, s);
    draw_net(l, s, rx, tx, hist_n);
    draw_disk(l, s);
    draw_procs(l, s);
    mac_stats_unlock();
}

/* ------------------------------------------------------------------------- */
/* Public                                                                     */
/* ------------------------------------------------------------------------- */
lv_obj_t *ui_mac_create(lv_obj_t *parent)
{
    s_root = lv_obj_create(parent);
    lv_obj_remove_style_all(s_root);
    lv_obj_set_size(s_root, SCR_W, SCR_H);
    lv_obj_set_pos(s_root, 0, 0);
    lv_obj_set_style_bg_color(s_root, C_BG, 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_root, false);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_root, on_draw, LV_EVENT_DRAW_MAIN, NULL);

    return s_root;
}

void ui_mac_refresh(void)
{
    if (s_root == NULL || !s_visible) {
        return;
    }
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000ULL);
    if (now - s_last_ms < 900) {
        return;
    }
    s_last_ms = now;
    lv_obj_invalidate(s_root);
}

void ui_mac_set_visible(bool on)
{
    if (s_root == NULL) {
        return;
    }
    s_visible = on;
    if (on) {
        lv_obj_remove_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        s_last_ms = 0;
        lv_obj_invalidate(s_root);
    } else {
        lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    }
}
