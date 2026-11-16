/*
 * In-place command-line splitter for the serial console.
 *
 * Plain C on purpose: the same object compiles into the firmware and into the
 * host test (sim/tests/console_line_test.c), so the parsing rules are proven
 * without a board.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Split a command line in place on spaces, honouring "double quotes".
 *
 * Trailing CR/LF is stripped first (the two line endings a terminal sends are
 * "\r\n" and "\n"). Tokens are cut by overwriting each separator with '\0'; a
 * token that starts with '"' runs to the closing quote, or to the end of the
 * line when the quote is unbalanced, and may contain spaces. Quotes are not
 * part of the token. No allocation and no strtok (which collapses empty fields
 * and is not reentrant).
 *
 * @param line  NUL-terminated line; modified in place
 * @param argv  receives pointers into line, at most max entries
 * @param max   capacity of argv; parsing stops there, so argv[max] is never written
 * @return number of tokens stored in argv (0 for an empty or blank line)
 */
int console_line_split(char *line, char *argv[], int max);

#ifdef __cplusplus
}
#endif
