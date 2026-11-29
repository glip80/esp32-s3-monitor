/*
 * Constant-time comparison for the board's panel token.
 *
 * Header-only on purpose: the HTTP handler runs on the device, but the predicate
 * itself must be testable on the host without ESP-IDF. Every byte up to the
 * longer input is examined, out-of-range bytes are read as zero, and the length
 * and non-empty checks are folded into the result only after the loop. There is
 * no early return on a mismatch, so the time spent does not reveal where the
 * first differing byte was (or that the lengths differed).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief True only when both values are non-empty, equal in length and content.
 *
 * NULL is safe when the matching length is zero: no byte is read in that case.
 */
static inline bool token_check_equal(const uint8_t *expected, size_t expected_len,
                                     const uint8_t *got, size_t got_len)
{
    const size_t max_len = expected_len > got_len ? expected_len : got_len;
    unsigned diff = 0u;

    for (size_t i = 0; i < max_len; ++i) {
        const uint8_t a = (i < expected_len) ? expected[i] : 0u;
        const uint8_t b = (i < got_len) ? got[i] : 0u;
        diff |= (unsigned)(a ^ b);
    }

    /* Decided after the loop so neither a length mismatch nor an empty expected
       value can shorten the comparison. */
    diff |= (expected_len == got_len) ? 0u : 1u;
    diff |= (expected_len != 0u) ? 0u : 1u;
    return diff == 0u;
}

#ifdef __cplusplus
}
#endif
