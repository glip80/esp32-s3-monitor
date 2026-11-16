/*
 * Window backend: an 800x480 SDL window whose mouse stands in for the GT911.
 *
 * LVGL's own SDL driver owns the window and pumps its own events; this file only
 * watches the same event stream through SDL's filter hook, so shortcut keys work
 * without creating an LVGL keyboard input device (which would steal focus).
 */
#include <stdio.h>

#include "SDL.h"
#include "board_config.h"
#include "esp_err.h"
#include "fake_data.h"
#include "lvgl.h"
#include "sim.h"
#include "ui_dashboard.h"
#include "ui_visual.h"

static bool s_closed;

static int watch_events(void *user, SDL_Event *event)
{
    (void)user;

    if (event->type == SDL_QUIT ||
        (event->type == SDL_WINDOWEVENT && event->window.event == SDL_WINDOWEVENT_CLOSE)) {
        s_closed = true;
        /* Swallow the event. LVGL's own handler answers a close with
           lv_display_delete(), which frees every screen while the UI's timers
           still point at them; leaving the loop first avoids that. */
        return 0;
    }

    if (event->type == SDL_KEYDOWN) {
        switch (event->key.keysym.sym) {
        case SDLK_q:
        case SDLK_ESCAPE:
            s_closed = true;
            break;
        case SDLK_0: case SDLK_1: case SDLK_2: case SDLK_3:
            fake_data_preset(event->key.keysym.sym - SDLK_0);
            printf("sim: preset %d\n", event->key.keysym.sym - SDLK_0);
            break;
        case SDLK_w:
            fake_data_toggle_wifi();
            printf("sim: wifi toggled\n");
            break;
        case SDLK_SPACE:
            fake_data_toggle_pause();
            printf("sim: frozen/unfrozen\n");
            break;
        default:
            break;
        }
    }

    return 1; /* keep every other event in the queue for LVGL's handler */
}

int sim_run_sdl(const sim_opts_t *opts)
{
    (void)opts;

    lv_display_t *disp = lv_sdl_window_create(BSP_LCD_H_RES, BSP_LCD_V_RES);
    if (disp == NULL) {
        fprintf(stderr, "sim: could not open an SDL window\n");
        return 1;
    }
    lv_sdl_window_set_title(disp, "esp32-s3-monitor - host sim");
    lv_sdl_window_set_zoom(disp, 1);
    lv_sdl_mouse_create();

    SDL_SetEventFilter(watch_events, NULL);

    if (ui_dashboard_create() != ESP_OK) {
        fprintf(stderr, "sim: ui_dashboard_create failed\n");
        return 1;
    }
    if (opts->tab >= 0) {
        ui_dashboard_set_tab(opts->tab);
    }
    if (opts->face >= 0) {
        ui_visual_set_emotion((ai_emotion_t)opts->face);
    }
    printf("sim: dashboard up, q quits, 0-3 scenarios, w wifi, space freeze\n");

    while (!s_closed) {
        uint32_t idle_ms = lv_timer_handler();
        fake_data_tick(sim_now_ms());
        if (idle_ms < 1) {
            idle_ms = 1;
        } else if (idle_ms > 5) {
            idle_ms = 5;
        }
        SDL_Delay(idle_ms);
    }

    return 0;
}
