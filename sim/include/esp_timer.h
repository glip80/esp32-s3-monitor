/*
 * Host stand-in for ESP-IDF's esp_timer.h: the UI uses esp_timer_get_time() to
 * time the "pending" state on a devices tile. Microseconds since start, from the
 * simulator clock, so a frozen headless run keeps the state it started in.
 */
#pragma once

#include <stdint.h>

#include "sim.h"

static inline int64_t esp_timer_get_time(void)
{
    return (int64_t)sim_now_ms() * 1000;
}
