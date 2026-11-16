/*
 * AI tab: chat with the local oMLX server, next to the face (or the orb).
 *
 * The page is built once and refreshed by its own 120 ms timer; the dashboard
 * only has to tell it when it becomes visible so the face animation can pause.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Build the AI page at an explicit rectangle (usually the body area). */
lv_obj_t *ui_ai_create(lv_obj_t *parent, int x, int y, int w, int h);

/** @brief Pull the chat view once and redraw what changed. */
void ui_ai_refresh(void);

/** @brief Pause or resume the visual while the tab is hidden. */
void ui_ai_set_visible(bool on);

/** @brief One-line state for the tab row: THINKING 7S, STREAMING, READY, an error. */
void ui_ai_status(char *out, size_t len);

#ifdef __cplusplus
}
#endif
