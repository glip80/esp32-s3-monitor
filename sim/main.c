/*
 * Entry point of the host simulator: argument parsing, LVGL bring-up, then the
 * window backend (default) or the screenshot backend (--shot).
 *
 *   ./build/sim                     800x480 window, mouse is a finger
 *   ./build/sim --preset 2          start with the link down
 *   ./build/sim --shot frame.ppm    render 20 s of virtual time and exit
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fake_data.h"
#include "lvgl.h"
#include "sim.h"

static uint32_t tick_cb(void)
{
    return sim_now_ms();
}

static void usage(void)
{
    printf("usage: sim [--shot FILE] [--frames N] [--preset 0-4] [--tap X,Y]\n"
           "\n"
           "  --shot FILE    render headless, write a PPM, exit\n"
           "  --frames N     headless steps of 100 ms of virtual time (default 200)\n"
           "  --preset N     0 nominal, 1 hot, 2 link lost, 3 busy, 4 cameras offline\n"
           "  --tap X,Y      headless: press the screen there half-way through\n"
           "\n"
           "window keys: q quit, 0-3 scenario, w toggle wifi, space freeze\n");
}

int main(int argc, char **argv)
{
    sim_opts_t opts = {
        .shot = false,
        .shot_path = "sim-shot.ppm",
        .frames = 200,
        .preset = 0,
        .tap_x = -1,
        .tap_y = -1,
    };

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            opts.shot = true;
            opts.shot_path = argv[++i];
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            opts.frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--preset") == 0 && i + 1 < argc) {
            opts.preset = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--tap") == 0 && i + 1 < argc) {
            if (sscanf(argv[++i], "%d,%d", &opts.tap_x, &opts.tap_y) != 2) {
                fprintf(stderr, "sim: --tap wants X,Y (e.g. 675,330)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        } else {
            fprintf(stderr, "sim: unknown argument '%s'\n", argv[i]);
            usage();
            return 2;
        }
    }

    lv_init();
    lv_tick_set_cb(tick_cb);

    /* The headless run drives a virtual clock; start it before the data stores
       are seeded, or their epoch is the host's uptime and every value drifts. */
    if (opts.shot) {
        sim_tick_start(1000u);
    }

    fake_data_init(sim_now_ms());
    fake_data_preset(opts.preset);

    return opts.shot ? sim_run_headless(&opts) : sim_run_sdl(&opts);
}
