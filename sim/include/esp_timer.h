/*
 * Host stand-in for ESP-IDF's esp_timer.h: monotonic microseconds from the
 * simulator clock, so a headless run is reproducible and a frozen run keeps
 * the "pending" state it started in. Defined in fake_mac.c, which owns the
 * Mac view's clock as well.
 */
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);
