/*
 * Dashboard source cards: cameras, Home Assistant, the Mac and the assistant.
 *
 * One card per feed, each a one-line summary with the number that matters on
 * top and the detail underneath. Kept out of ui_dashboard.c so that the grid
 * stays about navigation and geometry, and so a feed's read-and-print lives
 * next to the single line it prints. Sizes come from ui_theme.h, so a card here
 * and a card in ui_dashboard.c are indistinguishable.
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_SOURCE_CAMERAS = 0,
    UI_SOURCE_DEVICES,
    UI_SOURCE_MAC,
    UI_SOURCE_AI,
    UI_SOURCE_COUNT, /*!< keep last: sizes the per-source tables          */
} ui_source_t;

/**
 * @brief Build one source card at an explicit rectangle.
 *
 * The rectangle is relative to @p parent, which is the dashboard page, and is
 * expected to be UI_CARD_W x UI_CARD_H so the card lines up with the metric and
 * weather cards beside it. A tap opens the tab the card summarises.
 */
lv_obj_t *ui_sources_create(lv_obj_t *parent, ui_source_t kind, int x, int y, int w, int h);

/**
 * @brief Re-read every feed and repaint the cards.
 *
 * Throttled to 1 Hz and only writes a label whose text changed: it is called
 * from the dashboard's 500 ms timer, and the panel should not repaint twice for
 * a timestamp that moved once. Call it without holding the metrics lock.
 */
void ui_sources_refresh(void);

#ifdef __cplusplus
}
#endif
