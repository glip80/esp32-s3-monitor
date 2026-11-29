/* Minimal stand-in for IDF's nvs.h. Length semantics follow the real API: when
   out_value is NULL the call reports the required length; when the buffer is too
   small it returns ESP_ERR_NVS_INVALID_LENGTH and writes the required length. */
#pragma once

#include <stddef.h>

#include "esp_err.h"

typedef int nvs_handle_t;

#define NVS_READONLY  0
#define NVS_READWRITE 1

esp_err_t nvs_open(const char *name, int open_mode, nvs_handle_t *out_handle);
esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out_value, size_t *length);
esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value);
esp_err_t nvs_commit(nvs_handle_t handle);
void nvs_close(nvs_handle_t handle);
