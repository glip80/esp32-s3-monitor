/*
 * Minimal CH422G I2C I/O expander driver.
 *
 * The expander is write-only: the output latch cannot be read back, so a
 * shadow register tracks what we last wrote. All board-level pins that are not
 * on the SoC (backlight, touch reset, SD card CS) go through here.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Create the shared I2C master bus and the CH422G device handles.
 *
 * Idempotent; also hands back the bus handle so the touch driver can join it.
 */
esp_err_t ch422g_init(i2c_master_bus_handle_t *bus_out);

/** @brief Shared I2C master bus, or NULL before ch422g_init(). */
i2c_master_bus_handle_t ch422g_bus(void);

/** @brief Write a raw value to the output latch (cached in the shadow). */
esp_err_t ch422g_write_latch(uint16_t value);

/** @brief Last value written to the latch. */
uint16_t ch422g_latch(void);

/** @brief Set or clear one EXIO line, leaving the others untouched. */
esp_err_t ch422g_set_exio(uint8_t exio, bool level);

/** @brief Drive the LCD backlight (EXIO2). */
esp_err_t ch422g_backlight(bool on);

/** @brief Assert or release the GT911 reset line (EXIO1). */
esp_err_t ch422g_touch_reset(bool released);

#ifdef __cplusplus
}
#endif
