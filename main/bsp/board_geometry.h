/*
 * Panel geometry and the history depth, in a header the host build can include.
 *
 * board_config.h holds the pin map and pulls in driver/gpio.h and soc/gpio_num.h,
 * which macOS cannot compile. These three numbers are the only ones the UI and
 * the simulator need, so they live here and board_config.h includes this file:
 * one source of truth for the panel size, and `make sim` keeps compiling at the
 * size the board actually is.
 */
#pragma once

#define BSP_LCD_H_RES           800
#define BSP_LCD_V_RES           480

/** Samples kept per metric, oldest overwritten first. */
#define MONITOR_HISTORY_LEN     60
