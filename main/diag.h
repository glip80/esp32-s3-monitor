/*
 * Bring-up diagnostics that do not need a working display: dump what LVGL has
 * rendered so the graphics pipeline can be verified over the console.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Emit a downscaled RGB888 thumbnail of the panel framebuffer as base64.
 *
 * Prints `THUMB-BEGIN <cols> <rows>`, then `THUMB <chunk>` lines, then
 * `THUMB-END`. Decoding the chunks gives a raw RGB image of exactly what the
 * panel is being fed, which distinguishes "graphics broken" from "backlight off".
 */
void diag_dump_fb_thumbnail(int cols, int rows);

#ifdef __cplusplus
}
#endif
