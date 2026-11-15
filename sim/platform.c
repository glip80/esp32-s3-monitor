/*
 * Platform glue for the simulator: the clock and the adapter lock.
 *
 * Time is real in the window backend and virtual in the screenshot backend, so
 * a headless run can render twenty seconds of dashboard history in a fraction
 * of a second and produce the same picture every time.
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

esp_err_t esp_lv_adapter_lock(int32_t timeout_ms)
{
    (void)timeout_ms; /* one thread: nothing contends */
    return pthread_mutex_lock(&s_lv_lock) == 0 ? ESP_OK : ESP_ERR_INVALID_STATE;
}

void esp_lv_adapter_unlock(void)
{
    pthread_mutex_unlock(&s_lv_lock);
}
