/*
 * Host stand-in for ESP-IDF's esp_err.h: the type and the two codes the UI
 * returns or compares against.
 */
#pragma once

typedef int esp_err_t;

#define ESP_OK                  0

#define ESP_ERR_INVALID_STATE   0x103
