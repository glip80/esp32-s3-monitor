/* Minimal stand-in for IDF's esp_log.h: logs are captured by the test so it can
   assert that a stored secret never appears in them. */
#pragma once

void app_creds_test_log(const char *level, const char *tag, const char *fmt, ...);

#define ESP_LOGE(tag, fmt, ...) app_creds_test_log("E", (tag), (fmt), ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) app_creds_test_log("I", (tag), (fmt), ##__VA_ARGS__)
