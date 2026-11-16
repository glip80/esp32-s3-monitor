#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Install the configured REPL channel and start the console task.
 *
 * Idempotent. The task blocks on one byte at a time and runs the commands in
 * the README: wifi, status, heap, reboot, factory-reset and help. It never
 * calls LVGL and needs no display, so a board whose panel never came up can
 * still be provisioned from the console.
 */
void console_start(void);

#ifdef __cplusplus
}
#endif
