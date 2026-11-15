/*
 * Host stand-in for main/bsp/board_config.h.
 *
 * The UI only asks the BSP for the panel geometry and the history depth, so the
 * simulator keeps those two facts here instead of pulling in driver/gpio.h and
 * the real pin map. Values must match the board: BSP_LCD_H_RES/V_RES are the
 * physical panel, MONITOR_HISTORY_LEN sizes every ring buffer in metrics.h.
 */
#pragma once

#define BSP_LCD_H_RES           800
#define BSP_LCD_V_RES           480

#define MONITOR_HISTORY_LEN     60
