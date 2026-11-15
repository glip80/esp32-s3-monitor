/*
 * Host stand-in for main/bsp/board_config.h.
 *
 * The UI only asks the BSP for the panel geometry and the history depth, so the
 * simulator includes the same board_geometry.h the real BSP uses instead of
 * copying the numbers: change the panel or the ring length and the sim follows
 * without anyone remembering to edit a stub.
 *
 * The pin map, I2C port and timing constants stay out: they need driver/gpio.h.
 */
#pragma once

#include "board_geometry.h"
