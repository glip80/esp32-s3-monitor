/*
 * One look for the whole panel.
 *
 * The dashboard, the weather card and the devices tab all draw from these
 * constants, so a colour or a margin is changed in exactly one place. The
 * numbers are the 800x480 layout from the design mock: 24 px page margin,
 * a 30 px header band, a 26 px tab strip and two 154 px card rows.
 */
#pragma once

#include "board_config.h"
#include "lvgl.h"

/* ------------------------------------------------------------------------- */
/* Palette                                                                    */
/* ------------------------------------------------------------------------- */
#define UI_BG        lv_color_hex(0x0F1115)
#define UI_BG_TOP    lv_color_hex(0x151B24) /*!< screen gradient, top edge    */
#define UI_CARD      lv_color_hex(0x1A1D24)
#define UI_CARD_TOP  lv_color_hex(0x1A232C) /*!< highlighted card, top edge   */
#define UI_LINE      lv_color_hex(0x2A2E38)
#define UI_TEXT      lv_color_hex(0xFFFFFF)
#define UI_MUTED     lv_color_hex(0x8B92A5)
#define UI_ACCENT    lv_color_hex(0x00E5FF)
#define UI_WARN      lv_color_hex(0xFFB800)
#define UI_OK        lv_color_hex(0x00FF88)
#define UI_ERR       lv_color_hex(0xFF5A5F)
#define UI_PILL_BG   lv_color_hex(0x1B1F26) /*!< white 5% over the background */

/* ------------------------------------------------------------------------- */
/* Layout                                                                     */
/* ------------------------------------------------------------------------- */
#define UI_MARGIN     24
#define UI_HEADER_Y   24
#define UI_HEADER_CY  40 /*!< vertical centre of the header band            */
#define UI_TAB_Y      64
#define UI_TAB_W      106 /* five tabs + the hint must fit 752 px */
#define UI_TAB_H      26
#define UI_GRID_Y     108
#define UI_GAP        16
#define UI_CARD_W     ((BSP_LCD_H_RES - 2 * UI_MARGIN - 2 * UI_GAP) / 3)
#define UI_CARD_H     154
#define UI_CONTENT_W  (BSP_LCD_H_RES - 2 * UI_MARGIN)
#define UI_CONTENT_H  (2 * UI_CARD_H + UI_GAP)
#define UI_FOOTER_Y   (BSP_LCD_V_RES - 36)
#define UI_PAD        20 /*!< inner padding of a card, horizontal           */
#define UI_PAD_TOP    16 /*!< label sits here                               */
#define UI_PAD_BOTTOM 14 /*!< value sits this far off the bottom edge       */
#define UI_VALUE_GAP  10 /*!< space between a value and its unit            */

/* Content column shared by the cards, the weather card and the devices list. */
#define UI_BODY_Y     UI_GRID_Y
#define UI_BODY_W     UI_CONTENT_W
#define UI_BODY_H     UI_CONTENT_H
