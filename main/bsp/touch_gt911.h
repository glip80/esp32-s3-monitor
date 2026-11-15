/*
 * Minimal GT911 touch driver.
 *
 * The managed esp_lcd_touch_gt911 component refuses to initialise on this board:
 * it wants to own the reset line for its address-selection dance, but reset here
 * is expander EXIO1, so it skips that step and then fails its own config read.
 * The chip itself answers fine, so this talks to it directly.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    i2c_master_dev_handle_t dev;
} gt911_t;

/** @brief Attach to the controller at @p addr and verify its product id ("911"). */
esp_err_t gt911_init(gt911_t *tp, i2c_master_bus_handle_t bus, uint32_t scl_hz, uint8_t addr);

/**
 * @brief Read the current touch point.
 *
 * @param pressed set true when at least one point is active
 * @return ESP_OK on a successful poll (including "no touch"), error on bus failure
 */
esp_err_t gt911_poll(gt911_t *tp, int32_t *x, int32_t *y, bool *pressed);

#ifdef __cplusplus
}
#endif
