#include "console_line.h"

#include <stdbool.h>
#include <stddef.h>

static bool is_space(char c)
{
    return c == ' ' || c == '\t';
}

int console_line_split(char *line, char *argv[], int max)
{
    if (line == NULL || argv == NULL || max <= 0) {
        return 0;
    }

    /* Terminals send "\r\n" (miniterm, most serial programs) or "\n"; strip
       either before splitting so the last token carries no control byte. */
    size_t len = 0;
    while (line[len] != '\0') {
        len++;
    }
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) {
        line[--len] = '\0';
    }

    int argc = 0;
    char *p = line;
    while (argc < max) {
        while (is_space(*p)) {
            p++;
        }
        if (*p == '\0') {
            break;
        }

        if (*p == '"') {
            /* A leading quote opens one token that may contain spaces. An
               unbalanced quote keeps the rest of the line as the token: the
               command fails visibly instead of the text vanishing. */
            p++;
            argv[argc++] = p;
            while (*p != '\0' && *p != '"') {
                p++;
            }
            if (*p == '"') {
                *p++ = '\0';
            }
        } else {
            argv[argc++] = p;
            while (*p != '\0' && !is_space(*p)) {
                p++;
            }
            if (*p != '\0') {
                *p++ = '\0';
            }
        }
    }

    /* Anything past max stays in the buffer unparsed: argv[max] is never
       written, and the extra words are simply ignored. */
    return argc;
}
