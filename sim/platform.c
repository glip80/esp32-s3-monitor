/*
 * Platform glue for the simulator: the clocks and the adapter lock.
 *
 * Time is real in the window backend and virtual in the screenshot backend, so a
 * headless run can render twenty seconds of dashboard history in a fraction of a
 * second and produce the same picture every time -- including the header clock,
 * because time() reports SIM_EPOCH_S plus the virtual clock while a shot is being
 * rendered.
 */
#include <pthread.h>
#include <stdbool.h>
#include <time.h>

#include "esp_err.h"
#include "esp_lv_adapter.h"
#include "sim.h"

static pthread_mutex_t s_lv_lock = PTHREAD_MUTEX_INITIALIZER;

static bool s_virtual;
static uint32_t s_virtual_ms;

uint32_t sim_now_ms(void)
{
    if (s_virtual) {
        return s_virtual_ms;
    }

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + (uint32_t)ts.tv_nsec / 1000000u);
}

void sim_tick_start(uint32_t ms)
{
    s_virtual = true;
    s_virtual_ms = ms;
}

void sim_tick_advance(uint32_t ms)
{
    s_virtual_ms += ms;
}

/*
 * The dashboard's header reads the wall clock (main/ui/ui_dashboard.c). A
 * headless frame must not depend on when it was taken, so while the virtual
 * clock is running, time() reports the fixed epoch plus that clock. The real
 * time comes from clock_gettime, not time(), or this would recurse.
 */
time_t time(time_t *out)
{
    time_t value;

    if (s_virtual) {
        value = (time_t)SIM_EPOCH_S + (time_t)(s_virtual_ms / 1000u);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        value = ts.tv_sec;
    }

    if (out != NULL) {
        *out = value;
    }
    return value;
}

esp_err_t esp_lv_adapter_lock(int32_t timeout_ms)
{
    (void)timeout_ms; /* one thread: nothing contends */
    return pthread_mutex_lock(&s_lv_lock) == 0 ? ESP_OK : ESP_ERR_INVALID_STATE;
}

void esp_lv_adapter_unlock(void)
{
    pthread_mutex_unlock(&s_lv_lock);
}
