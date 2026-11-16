/*
 * Host test for main/console_line.c -- no LVGL, no ESP-IDF, no board.
 *
 * The console task hands every line it reads to console_line_split(), so these
 * cases pin the shapes a typed command actually takes: a quoted SSID with a
 * space, an apostrophe in an unquoted SSID, padding around a word, an empty
 * line, an unbalanced quote and more tokens than the caller accepts.
 */
#include <stdio.h>
#include <string.h>

#include "console_line.h"

static int s_failures;

/* Print the case before splitting: the split is in place, so the buffer no
   longer reads as the original line afterwards. */
static void expect(const char *in, int want_argc, const char *a0, const char *a1, const char *a2)
{
    char shown[160];
    snprintf(shown, sizeof(shown), "\"%s\"", in);

    char line[160];
    snprintf(line, sizeof(line), "%s", in);

    char *argv[8] = {NULL};
    const int argc = console_line_split(line, argv, (int)(sizeof(argv) / sizeof(argv[0])));
    const char *want[3] = {a0, a1, a2};

    int ok = (argc == want_argc);
    for (int i = 0; ok && i < want_argc && i < 3; i++) {
        ok = want[i] != NULL && argv[i] != NULL && strcmp(argv[i], want[i]) == 0;
    }

    printf("%s %-34s argc=%d want=%d", ok ? "ok  " : "FAIL", shown, argc, want_argc);
    for (int i = 0; i < argc; i++) {
        printf(" [%d]=%s", i, argv[i] != NULL ? argv[i] : "(null)");
    }
    printf("\n");
    if (!ok) {
        s_failures++;
    }
}

int main(void)
{
    char l1[] = "wifi \"Cafe Net\" hunter2";
    expect(l1, 3, "wifi", "Cafe Net", "hunter2");

    char l2[] = "wifi Alex's_WiFi\r";
    expect(l2, 2, "wifi", "Alex's_WiFi", NULL);

    char l3[] = "   status   ";
    expect(l3, 1, "status", NULL, NULL);

    char l4[] = "";
    expect(l4, 0, NULL, NULL, NULL);

    /* Unbalanced quote: keep the rest as one token rather than dropping it. */
    char l5[] = "wifi \"Cafe Net";
    expect(l5, 2, "wifi", "Cafe Net", NULL);

    /* More tokens than the caller accepts: stop at max, never overrun. */
    char l6[] = "a b c d e";
    char *argv[3];
    const int argc = console_line_split(l6, argv, 3);
    const int ok = (argc == 3) && strcmp(argv[0], "a") == 0 &&
                   strcmp(argv[1], "b") == 0 && strcmp(argv[2], "c") == 0;
    printf("%s %-34s argc=%d want=3", ok ? "ok  " : "FAIL", "\"a b c d e\" max 3", argc);
    for (int i = 0; i < argc; i++) {
        printf(" [%d]=%s", i, argv[i]);
    }
    printf("\n");
    if (!ok) {
        s_failures++;
    }

    if (s_failures != 0) {
        printf("%d console_line case(s) failed\n", s_failures);
        return 1;
    }
    printf("console_line: all 6 cases pass\n");
    return 0;
}
