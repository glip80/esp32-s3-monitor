/*
 * Board configuration for the Waveshare ESP32-S3-Touch-LCD-7C(-BOX).
 *
 * Verified against the board itself, not just the wiki: the I2C bus answers on
 * GPIO47/48 with a GT911 ("911" product id) and a PCA9554-class expander at
 * 0x24, which matches the 7C pin table and rules out the plain Touch-LCD-7
 * (GPIO8/9, CH422G at 0x38, no panel reset, no panel power switch).
 */
#pragma once

#include "driver/gpio.h"
#include "driver/i2c_types.h"
#include "sdkconfig.h"
#include "soc/gpio_num.h"

#include "board_geometry.h"

/* ------------------------------------------------------------------------- */
/* I2C bus -- expander, touch controller and the external I2C header.         */
/* Default 47/48 for the 7C; override in menuconfig if a different board.     */
/* ------------------------------------------------------------------------- */
#define BSP_I2C_PORT            I2C_NUM_0
#define BSP_I2C_SDA_GPIO        ((gpio_num_t)CONFIG_MONITOR_I2C_SDA)
#define BSP_I2C_SCL_GPIO        ((gpio_num_t)CONFIG_MONITOR_I2C_SCL)
#define BSP_I2C_FREQ_HZ         400000
/* The expander and touch sit behind a ribbon with no external pull-ups and NACK
   at 400 kHz, so they get their own slower clock. */
#define CH422G_I2C_FREQ_HZ      100000

/* ------------------------------------------------------------------------- */
/* CH422G (plain Touch-LCD-7) addresses, kept for that variant.               */
/* ------------------------------------------------------------------------- */
#define CH422G_ADDR_MODE        0x24
#define CH422G_ADDR_OUTPUT      0x38

/* ------------------------------------------------------------------------- */
/* I/O expander (TCA9554 / PCA9554) at 0x24.                                  */
/* Output map from the 7C schematic:                                          */
/*   EXIO0 LCD_RST      panel reset, active low                               */
/*   EXIO1 CTP_RST      touch reset                                           */
/*   EXIO2 DISP         backlight enable                                      */
/*   EXIO3 PA_CTRL      speaker amplifier enable                              */
/*   EXIO4 SD_CS        TF card chip select, active low                       */
/*   EXIO5 LCD_VDD_EN   panel / VCOM power enable                             */
/* ------------------------------------------------------------------------- */
#define BSP_EXP_LCD_RST         0
#define BSP_EXP_TOUCH_RST       1
#define BSP_EXP_BACKLIGHT       2
#define BSP_EXP_PA_CTRL         3
#define BSP_EXP_SD_CS           4
#define BSP_EXP_LCD_VDD_EN      5

/* ------------------------------------------------------------------------- */
/* RGB LCD panel: 800x480, 16-bit parallel RGB565.                            */
/* G5/G6 live on GPIO9/GPIO8 here; GPIO47/48 are the I2C bus on this board.   */
/* Size comes from board_geometry.h, shared with the host simulator.          */
/* ------------------------------------------------------------------------- */
#define BSP_LCD_PIXEL_CLOCK_HZ  (16 * 1000 * 1000)
#define BSP_LCD_BPP             16
#define BSP_LCD_DATA_WIDTH      16
#define BSP_LCD_BOUNCE_LINES    10

#define BSP_LCD_GPIO_DISP       GPIO_NUM_NC  /* backlight is EXIO2 on the expander */
#define BSP_LCD_GPIO_VSYNC      GPIO_NUM_3
#define BSP_LCD_GPIO_HSYNC      GPIO_NUM_46
#define BSP_LCD_GPIO_DE         GPIO_NUM_5
#define BSP_LCD_GPIO_PCLK       GPIO_NUM_7

#define BSP_LCD_GPIO_DATA0      GPIO_NUM_14  /* B3 */
#define BSP_LCD_GPIO_DATA1      GPIO_NUM_38  /* B4 */
#define BSP_LCD_GPIO_DATA2      GPIO_NUM_18  /* B5 */
#define BSP_LCD_GPIO_DATA3      GPIO_NUM_17  /* B6 */
#define BSP_LCD_GPIO_DATA4      GPIO_NUM_10  /* B7 */
#define BSP_LCD_GPIO_DATA5      GPIO_NUM_39  /* G2 */
#define BSP_LCD_GPIO_DATA6      GPIO_NUM_0   /* G3 */
#define BSP_LCD_GPIO_DATA7      GPIO_NUM_45  /* G4 */
#define BSP_LCD_GPIO_DATA8      GPIO_NUM_9   /* G5 -- was 48 on the 7 */
#define BSP_LCD_GPIO_DATA9      GPIO_NUM_8   /* G6 -- was 47 on the 7 */
#define BSP_LCD_GPIO_DATA10     GPIO_NUM_21  /* G7 */
#define BSP_LCD_GPIO_DATA11     GPIO_NUM_1   /* R3 */
#define BSP_LCD_GPIO_DATA12     GPIO_NUM_2   /* R4 */
#define BSP_LCD_GPIO_DATA13     GPIO_NUM_42  /* R5 */
#define BSP_LCD_GPIO_DATA14     GPIO_NUM_41  /* R6 */
#define BSP_LCD_GPIO_DATA15     GPIO_NUM_40  /* R7 */

/* ------------------------------------------------------------------------- */
/* Touch panel (GT911 at 0x5D, on the shared bus).                            */
/* Reset comes from EXIO1; the interrupt line is GPIO4 but polling is used.   */
/* ------------------------------------------------------------------------- */
#define BSP_TOUCH_GPIO_RST      GPIO_NUM_NC
#define BSP_TOUCH_GPIO_INT      GPIO_NUM_NC
#define BSP_TOUCH_IRQ_GPIO      GPIO_NUM_4

/* ------------------------------------------------------------------------- */
/* Dashboard timing                                                           */
/* ------------------------------------------------------------------------- */
#define MONITOR_SAMPLE_PERIOD_MS 1000
