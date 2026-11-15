/*
 * Diagnostic: find which GPIO pair an I2C bus is actually on.
 *
 * Bit-banged on purpose. The hardware controller binds to one pin pair per
 * port and complains when asked to move, so a software scan can try every
 * candidate pair cheaply and leave the driver untouched.
 *
 * Only compiled when CONFIG_MONITOR_I2C_SWEEP is set.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Probe every ordering of the candidate pins for the given addresses.
 *
 * Uses open-drain outputs with the internal pull-ups enabled, so a pair that is
 * not a bus simply reads as idle. Prints one line per pair that ACKs anything.
 *
 * @param addrs   addresses to probe on each pair
 * @param n_addrs how many addresses
 * @return number of (pair, address) hits
 */
int i2c_sweep_run(const uint8_t *addrs, int n_addrs);

#ifdef __cplusplus
}
#endif
