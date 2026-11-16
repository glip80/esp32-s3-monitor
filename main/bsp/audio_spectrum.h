/*
 * 512-point audio spectrum analyser.
 *
 * One mono PCM stream in, eighteen log-spaced band levels out. Plain C11 and
 * libm: no LVGL, no ESP-IDF, no FreeRTOS, no allocation. The panel and the host
 * simulator therefore link the same translation unit, and the band maths cannot
 * drift between the two builds.
 *
 * The bands run from 80 Hz to min(6000 Hz, 0.9 * Nyquist), log-spaced, so a
 * bass note gets a band of its own while a noisy top band is averaged over
 * enough bins to sit still.
 *
 * Typical use: init once with the stream rate, feed whatever the I2S read
 * returned, read the bands from the UI timer.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define AUDIO_SPECTRUM_BANDS 18
#define AUDIO_SPECTRUM_FFT_N 512

typedef struct {
    int sample_rate_hz;                     /**< stream rate, clamped to a sane value by init */

    size_t fill;                            /**< samples currently in frame[] */
    float window[AUDIO_SPECTRUM_FFT_N];     /**< Hann coefficients, built once in init */
    float frame[AUDIO_SPECTRUM_FFT_N];      /**< raw samples; the 50 % hop tail lives here */
    float re[AUDIO_SPECTRUM_FFT_N];         /**< FFT work buffer, real part */
    float im[AUDIO_SPECTRUM_FFT_N];         /**< FFT work buffer, imaginary part */
    float tw_re[AUDIO_SPECTRUM_FFT_N / 2];  /**< exp(-2*pi*i*k/N), real part */
    float tw_im[AUDIO_SPECTRUM_FFT_N / 2];  /**< exp(-2*pi*i*k/N), imaginary part */

    float edges[AUDIO_SPECTRUM_BANDS + 1];  /**< band edges in Hz, edges[0] = 80 */
    int16_t bin_lo[AUDIO_SPECTRUM_BANDS];   /**< first FFT bin of the band */
    int16_t bin_hi[AUDIO_SPECTRUM_BANDS];   /**< last FFT bin, always >= bin_lo */
    float bin_norm;                         /**< |X| -> full-scale amplitude */

    float bands[AUDIO_SPECTRUM_BANDS];      /**< smoothed band levels, 0..1 */
} audio_spectrum_t;

/**
 * @brief Build the window, the twiddle table and the band map.
 *
 * @param sample_rate_hz stream rate; values <= 0 fall back to 16000
 */
void audio_spectrum_init(audio_spectrum_t *s, int sample_rate_hz);

/**
 * @brief Push mono PCM in; every full 512-sample frame is analysed.
 *
 * The frame advances by 256 samples after each analysis (50 % overlap), so
 * bands refresh about 62 times a second at 16 kHz. Samples outside int16 are
 * not clipped: the caller owns the range.
 */
void audio_spectrum_feed(audio_spectrum_t *s, const int16_t *pcm, size_t n);

/**
 * @brief Copy the current smoothed band levels.
 *
 * With @p n <= 18 each output value is the loudest band in that bar's slice of
 * the 18, so a narrow peak survives a coarse display (n = 9 gives two bands per
 * bar). With @p n > 18 the first 18 values are copied and the rest zeroed.
 *
 * @param out destination, @p n floats
 * @param n number of bars wanted
 */
void audio_spectrum_bands(audio_spectrum_t *s, float *out, int n);

/**
 * @brief Deterministic stand-in spectrum for the host simulator.
 *
 * A two-tone envelope: one tone near band 3 breathing at 0.7 Hz, a second near
 * band 13 breathing at 1.9 Hz with a different phase, plus a small floor. The
 * left half of @p out (bands [0, n/2), rounded up) carries the first tone and
 * the right half the second, so the two sides move independently. Only sinf of
 * @p ms is used: the same ms always draws the same bars.
 *
 * @param out destination, @p n floats in 0..1
 * @param n number of bars, 18 for the full spectrum
 * @param ms wall clock in milliseconds
 */
void audio_spectrum_fake(float *out, int n, uint32_t ms);
