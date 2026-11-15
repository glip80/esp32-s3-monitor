/*
 * Host simulator for the dashboard.
 *
 * Both backends build the UI through ui_dashboard_create() -- the firmware's own
 * entry point -- with the real main/ui sources compiled against the same LVGL
 * 9.6 tree the panel uses. Layout, styles, fonts and timers are the panel's code,
 * not a mock-up; only the panel driver, the touch controller and the data
 * sources are replaced (see fake_data.c and platform.c).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool shot;              /*!< headless: render, write a PPM, exit        */
    const char *shot_path;  /*!< where --shot writes; default sim-shot.ppm  */
    int frames;             /*!< headless steps of 100 ms of virtual time   */
    int preset;             /*!< fake-data scenario, see fake_data_preset() */
    int tap_x;              /*!< headless: half-way tap at this point        */
    int tap_y;
} sim_opts_t;

/* Monotonic milliseconds; the headless backend drives it by hand. */
uint32_t sim_now_ms(void);
void sim_tick_start(uint32_t ms);
void sim_tick_advance(uint32_t ms);

/* Backends; each returns a process exit code. */
int sim_run_sdl(const sim_opts_t *opts);
int sim_run_headless(const sim_opts_t *opts);
