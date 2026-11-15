/*
 * Host stand-in for espressif/esp_lvgl_adapter: on the panel these calls take
 * the LVGL mutex the adapter task shares with the render task. The simulator
 * renders on one thread from main(), so the lock is a real mutex that nothing
 * contends, kept so the UI code compiles and runs unmodified.
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

esp_err_t esp_lv_adapter_lock(int32_t timeout_ms);
void esp_lv_adapter_unlock(void);
