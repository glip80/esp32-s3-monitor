/*
 * Host stand-in for ESP-IDF's esp_log.h.
 *
 * Same shape as the panel's console -- `I (1234) tag: message` -- with the
 * simulator's clock for the timestamp, so a run reads like a boot log and two
 * headless runs print identical output.
 */
#pragma once

#include <stdio.h>

#include "sim.h"

#define ESP_LOGE(tag, fmt, ...) fprintf(stderr, "E (%u) %s: " fmt "\n", sim_now_ms(), tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) fprintf(stderr, "W (%u) %s: " fmt "\n", sim_now_ms(), tag, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) fprintf(stdout, "I (%u) %s: " fmt "\n", sim_now_ms(), tag, ##__VA_ARGS__)
