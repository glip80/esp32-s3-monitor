/*
 * Host test for the decision that hides a `secret <name> <value>` value.
 *
 * The console task keeps one local echo flag; this pure predicate is what turns
 * it on, so the exact spelling that must go dark is pinned here rather than on
 * a board with a serial cable attached. No ESP-IDF, no LVGL, no board.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "console.h"

static int s_failures;
static int s_cases;

static void expect(const char *label, const char *line, size_t len, char byte, bool want)
{
    const bool got = console_secret_value_start(line, len, byte);
    const bool ok = got == want;

    s_cases++;
    printf("%s %-42s want=%d got=%d\n", ok ? "ok  " : "FAIL", label,
           (int)want, (int)got);
    if (!ok) {
        s_failures++;
    }
}

int main(void)
{
    expect("exact word then space starts a value", "secret", 6, ' ', true);
    expect("word then other printable byte", "secret", 6, 'x', false);
    expect("word then tab is not the trigger", "secret", 6, '\t', false);
    expect("case-sensitive word", "Secret", 6, ' ', false);
    expect("longer word is not the trigger", "secrets", 7, ' ', false);
    expect("shorter word is not the trigger", "secre", 5, ' ', false);
    expect("another command is not the trigger", "wifi", 4, ' ', false);
    expect("empty line", "", 0, ' ', false);
    expect("value already started stays started", "secret panel-token s", 20, 'x', false);
    expect("NULL line never triggers", NULL, 6, ' ', false);

    if (s_failures != 0) {
        printf("%d console_echo case(s) failed\n", s_failures);
        return 1;
    }
    printf("console_echo: all %d cases pass\n", s_cases);
    return 0;
}
