#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief True when appending @p byte to the current line starts the value of a
 * `secret <name> <value>` command.
 *
 * The console turns this into a local echo flag. Keeping the decision here as a
 * pure predicate lets the host test pin exactly which characters go dark
 * without a board or a serial cable.
 */
static inline bool console_secret_value_start(const char *line, size_t len, char byte)
{
    static const char word[] = "secret";
    return byte == ' ' && line != NULL && len == sizeof(word) - 1 &&
           memcmp(line, word, sizeof(word) - 1) == 0;
}

/**
 * @brief Install the configured REPL channel and start the console task.
 *
 * Idempotent. The task blocks on one byte at a time and runs the commands in
 * the README: wifi, secret, status, heap, reboot, switch, factory-reset and
 * help. `secret <name> <value>` hides the value while it is typed. It never
 * calls LVGL and needs no display, so a board whose panel never came up can
 * still be provisioned from the console.
 */
void console_start(void);

#ifdef __cplusplus
}
#endif
