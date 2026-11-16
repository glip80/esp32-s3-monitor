/*
 * The visual half of the AI tab.
 *
 * One renderer: ui_orb.c -- HUD rings, a sphere that follows the audio level and
 * an 18-band equalizer. It sits behind this interface so the page never talks to
 * the renderer directly, and so a second one can be added without touching the
 * chat column, the bubbles or the keyboard.
 */
#pragma once

#include <stdbool.h>

#include "ai_chat.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Build the card at an explicit rectangle and return it. */
lv_obj_t *ui_visual_create(lv_obj_t *parent, int x, int y, int w, int h);

/** @brief Emotion from the reply's [tag]. */
void ui_visual_set_emotion(ai_emotion_t e);

/** @brief Turn state: idle / waiting / streaming / error (and voice later). */
void ui_visual_set_state(ai_state_t s);

/** @brief Pause the animation while the tab is hidden. */
void ui_visual_set_active(bool on);

/** @brief 0..1 audio level; the sphere grows and the glow widens. */
void ui_visual_set_level(float level);

/* Implementation. */
lv_obj_t *ui_orb_create(lv_obj_t *parent, int x, int y, int w, int h);
void ui_orb_set_emotion(ai_emotion_t e);
void ui_orb_set_state(ai_state_t s);
void ui_orb_set_active(bool on);
void ui_orb_set_level(float level);

#ifdef __cplusplus
}
#endif
