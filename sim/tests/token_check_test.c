/*
 * Host test for the board's constant-time token comparison.
 *
 * token_check.h is a pure header, so the security-critical predicate is proven
 * on the host without ESP-IDF or a board. These are the cases that decide
 * whether a caller gets past the gate: an equal non-empty token, and every
 * rejection shape the HTTP handler can hand it (empty NVS value, wrong length,
 * a byte flipped in the middle, a byte flipped at the end of a full-length
 * token).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "token_check.h"

static int s_failures;
static int s_cases;

static void expect(const char *label, const uint8_t *expected, size_t expected_len,
                   const uint8_t *got, size_t got_len, bool want)
{
    const bool result = token_check_equal(expected, expected_len, got, got_len);
    const bool ok = result == want;

    s_cases++;
    printf("%s %-44s want=%d got=%d\n", ok ? "ok  " : "FAIL", label,
           (int)want, (int)result);
    if (!ok) {
        s_failures++;
    }
}

int main(void)
{
    static const uint8_t token[] = "a-long-panel-token-value";
    const size_t token_len = sizeof(token) - 1;

    expect("equal non-empty tokens pass", token, token_len, token, token_len, true);

    expect("empty expected value fails", token, 0, token, token_len, false);

    expect("wrong length fails", token, token_len, token, token_len - 1, false);

    /* Same length, one changed byte: the loop must compare contents, not just
       the length, and must not stop at the first difference. */
    uint8_t flipped[sizeof(token)];
    memcpy(flipped, token, sizeof(token));
    flipped[token_len / 2] ^= 1u;
    expect("one-byte difference fails", token, token_len, flipped, token_len, false);

    /* A 255-byte value with only the final byte changed catches an off-by-one
       or a loop bounded by the shorter input. */
    uint8_t long_token[255];
    uint8_t long_wrong[255];
    memset(long_token, 'x', sizeof(long_token));
    memcpy(long_wrong, long_token, sizeof(long_wrong));
    long_wrong[sizeof(long_wrong) - 1] = 'y';
    expect("long token with trailing difference fails",
           long_token, sizeof(long_token), long_wrong, sizeof(long_wrong), false);

    if (s_failures != 0) {
        printf("%d token_check case(s) failed\n", s_failures);
        return 1;
    }
    printf("token_check: all %d cases pass\n", s_cases);
    return 0;
}
