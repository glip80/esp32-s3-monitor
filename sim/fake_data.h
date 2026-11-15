/*
 * Synthetic data sources for the dashboard on the host.
 *
 * The three stores the UI reads -- metrics, weather, Home Assistant -- live on
 * the panel behind FreeRTOS tasks and real network calls. Here they are filled
 * from one tick function with smooth, deterministic values, so a screenshot can
 * be reproduced and a week of drift shows up in a few seconds of wall clock.
 *
 * Presets: 0 nominal, 1 hot + starved heap, 2 offline (weather and devices also
 * go stale), 3 busy house with rain.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/** @brief Seed the stores; call once before the UI is built. */
void fake_data_init(uint32_t now_ms);

/** @brief Advance every value to @p now_ms; call from the UI loop. */
void fake_data_tick(uint32_t now_ms);

/** @brief Scenario presets: 0 nominal, 1 hot, 2 link lost, 3 busy, 4 cameras offline. */
void fake_data_preset(int preset);

/** @brief Drop or restore the link, for the offline footer. */
void fake_data_toggle_wifi(void);

/** @brief Freeze or resume the values, to hold a frame still. */
void fake_data_toggle_pause(void);
