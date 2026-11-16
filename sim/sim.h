/*
 * Host simulator for the dashboard.
 *
 * Both backends build the UI through ui_dashboard_create() -- the firmware's own
 * entry point -- with the real main/ui sources compiled against the same LVGL
 * 9.6 tree the panel uses. Layout, styles, fonts and timers are the panel's code,
 * not a mock-up; only the panel driver, the touch controller, the data sources
 * and the adapter lock are replaced (sim/fake_data.c, sim/platform.c).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Fixed wall clock for headless runs: 2026-11-15 12:00:00 UTC. The header clock
   reads time(), which platform.c overrides while the shot backend drives the
   virtual clock, so two frames taken minutes apart are byte-identical. */
#define SIM_EPOCH_S 1794744000

typedef struct {
    bool shot;              /*!< headless: render, write a PPM, exit        */
    const char *shot_path;  /*!< where --shot writes; default sim-shot.ppm  */
    int frames;             /*!< headless steps of 100 ms of virtual time   */
    int preset;             /*!< fake-data scenario, see fake_data_preset() */
    int tab;                /*!< start on this tab, -1 = leave the default    */
    int face;               /*!< force an emotion 0..6, -1 = none             */
    int tap_x[4];           /*!< up to four synthetic taps, in order          */
    int tap_y[4];
    int tap_count; /*!< synthetic taps, applied in order        */
    int chats;              /*!< send this many prompts, 3.5 s apart        */
    int crop_x, crop_y;     /*!< write only this rectangle; 0 w = whole frame */
    int crop_w, crop_h;
} sim_opts_t;

/* Monotonic milliseconds; the headless backend drives it by hand. */
uint32_t sim_now_ms(void);
void sim_tick_start(uint32_t ms);
void sim_tick_advance(uint32_t ms);

/* Backends; each returns a process exit code. */
int sim_run_sdl(const sim_opts_t *opts);
int sim_run_headless(const sim_opts_t *opts);
