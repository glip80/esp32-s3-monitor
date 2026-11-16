/*
 * Entry point of the host simulator: argument parsing, LVGL bring-up, then the
 * window backend (default) or the screenshot backend (--shot).
 *
 *   ./build/sim                     800x480 window, mouse is a finger
 *   ./build/sim --preset 2          start with the link down
 *   ./build/sim --shot frame.ppm    render 20 s of virtual time and exit
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "board_config.h"
#include "fake_data.h"
#include "lvgl.h"
#include "sim.h"

static uint32_t tick_cb(void)
{
    return sim_now_ms();
}

static void usage(void)
{
    printf("usage: sim [--shot FILE] [--frames N] [--preset 0-4] [--tab N]\n"
           "           [--face N] [--chats N] [--crop X,Y,W,H] [--tap X,Y ...]\n"
           "\n"
           "  --shot FILE    render headless, write a PPM, exit\n"
           "  --frames N     headless steps of 100 ms of virtual time (default 200)\n"
           "  --preset N     0 nominal, 1 hot, 2 link lost, 3 busy, 4 cameras offline\n"
           "  --tab N        start on a tab: 0 dashboard, 1 devices, 2 cameras, 3 Mac, 4 AI\n"
           "  --face N       force the orb emotion 0 neutral .. 6 sleepy\n"
           "  --chats N      send N prompts 3.5 s apart (ring-saturation test)\n"
           "  --crop X,Y,W,H write only that rectangle, for pixel assertions\n"
           "  --tap X,Y      synthetic tap; repeat up to 4 times, in order\n"
           "\n"
           "window keys: q quit, 0-3 scenario, w toggle wifi, space freeze\n");
}

/* Integer argument, whole string, inside [lo, hi]; exit 2 rather than render
   a nominal frame for a typo'd scenario. */
static int parse_int(const char *text, const char *what, int lo, int hi)
{
    char *end = NULL;
    errno = 0;
    const long value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < lo || value > hi) {
        fprintf(stderr, "sim: %s wants an integer in [%d, %d], got '%s'\n", what, lo, hi, text);
        exit(2);
    }
    return (int)value;
}

static void parse_tap(const char *text, sim_opts_t *opts)
{
    int x = -1;
    int y = -1;
    if (sscanf(text, "%d,%d", &x, &y) != 2 ||
        x < 0 || x >= BSP_LCD_H_RES || y < 0 || y >= BSP_LCD_V_RES) {
        fprintf(stderr, "sim: --tap wants X,Y inside %dx%d, got '%s'\n",
                BSP_LCD_H_RES, BSP_LCD_V_RES, text);
        exit(2);
    }
    if (opts->tap_count >= 4) {
        fprintf(stderr, "sim: at most four --tap points\n");
        exit(2);
    }
    opts->tap_x[opts->tap_count] = x;
    opts->tap_y[opts->tap_count] = y;
    opts->tap_count++;
}

int main(int argc, char **argv)
{
    sim_opts_t opts = {
        .shot = false,
        .shot_path = "sim-shot.ppm",
        .frames = 200,
        .preset = 0,
        .tab = -1,
        .face = -1,
        .chats = 0,
        .crop_x = 0,
        .crop_y = 0,
        .crop_w = 0,
        .crop_h = 0,
        .tap_x = {-1, -1, -1, -1},
        .tap_y = {-1, -1, -1, -1},
        .tap_count = 0,
    };

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            opts.shot = true;
            opts.shot_path = argv[++i];
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            opts.frames = parse_int(argv[++i], "--frames", 1, 100000);
        } else if (strcmp(argv[i], "--preset") == 0 && i + 1 < argc) {
            opts.preset = parse_int(argv[++i], "--preset", 0, 4);
        } else if (strcmp(argv[i], "--tap") == 0 && i + 1 < argc) {
            parse_tap(argv[++i], &opts);
        } else if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            opts.tab = parse_int(argv[++i], "--tab", 0, 4);
        } else if (strcmp(argv[i], "--face") == 0 && i + 1 < argc) {
            opts.face = parse_int(argv[++i], "--face", 0, 6);
        } else if (strcmp(argv[i], "--chats") == 0 && i + 1 < argc) {
            opts.chats = parse_int(argv[++i], "--chats", 0, 8);
        } else if (strcmp(argv[i], "--crop") == 0 && i + 1 < argc) {
            int x, y, w, h;
            if (sscanf(argv[++i], "%d,%d,%d,%d", &x, &y, &w, &h) != 4 ||
                x < 0 || y < 0 || w <= 0 || h <= 0 ||
                x + w > BSP_LCD_H_RES || y + h > BSP_LCD_V_RES) {
                fprintf(stderr, "sim: --crop wants X,Y,W,H inside %dx%d, got '%s'\n",
                        BSP_LCD_H_RES, BSP_LCD_V_RES, argv[i]);
                return 2;
            }
            opts.crop_x = x; opts.crop_y = y; opts.crop_w = w; opts.crop_h = h;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        } else {
            fprintf(stderr, "sim: unknown argument '%s'\n", argv[i]);
            usage();
            return 2;
        }
    }

    if (opts.shot) {
        /* The clock is frozen at SIM_EPOCH_S, so pin the zone too: localtime_r()
           would otherwise read the host's TZ and the digits would move. */
        setenv("TZ", "UTC0", 1);
        tzset();
        sim_tick_start(1000u);
    }

    lv_init();
    lv_tick_set_cb(tick_cb);

    fake_data_init(sim_now_ms());
    fake_data_preset(opts.preset);

    return opts.shot ? sim_run_headless(&opts) : sim_run_sdl(&opts);
}
