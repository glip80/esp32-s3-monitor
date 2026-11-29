/*
 * Weather for a configurable location (HOME by default), from Open-Meteo.
 *
 * No API key and no account: the endpoint takes a latitude/longitude and returns
 * current conditions plus 24 hourly temperatures for the detail chart.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WEATHER_HOURS 24

typedef struct {
    bool valid;              /*!< at least one successful poll                */
    float temp_c;
    float tmax_c;            /*!< today's forecast high                       */
    float tmin_c;            /*!< today's forecast low                        */
    int humidity;            /*!< relative humidity, percent                  */
    float wind_kmh;
    int code;                /*!< WMO weather code                            */
    float hourly[WEATHER_HOURS];
    int hourly_count;
    char label[24];          /*!< place name shown on the card                */
} weather_data_t;

/** @brief Start the polling task. */
esp_err_t weather_start(void);

void weather_lock(void);
void weather_unlock(void);

/** @brief Snapshot accessor; valid only between lock/unlock. */
const weather_data_t *weather_get(void);

/** @brief Short human readable condition for a WMO code ("Clear", "Rain", ...). */
const char *weather_condition_text(int code);

#ifdef __cplusplus
}
#endif
