/*
 * Host stand-in for the ESP timer: monotonic microseconds, driven by the
 * simulator clock so a headless run is reproducible.
 */
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);
