/*
 * Host test for main/bsp/audio_spectrum.c.
 *
 * Build and run, no LVGL and no ESP-IDF:
 *
 *   cc -std=gnu11 -O2 -Wall -Wextra -o /tmp/audio_spectrum_test \
 *      main/bsp/audio_spectrum.c sim/tests/audio_spectrum_test.c -lm
 *   /tmp/audio_spectrum_test
 *
 * The include below is relative on purpose. sim/tests sits two levels under the
 * repo root, so the plain command above finds the header with no -I, which
 * keeps this test independent of sim/Makefile and main/CMakeLists.txt.
 *
 * One line per check, "ok" or "FAIL", and a non-zero exit if anything failed.
 *
 * The three tones are fed at rising amplitude as well as rising frequency
 * because the bands are log spaced: band 3 is one FFT bin wide, band 10 seven,
 * band 16 thirty-two. A pure tone's *mean* bin magnitude therefore drops as the
 * band widens (about -1, -11 and -24 dB here), so equal amplitudes would make
 * the 4 kHz bar quieter than the 1 kHz one. The amplitudes below put the three
 * peaks at roughly 0.37, 0.45 and 0.54, which is what the "rising peaks" check
 * is meant to see: a working band map, not the band width.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../main/bsp/audio_spectrum.h"

#define FS 16000        /* stream rate of every case */
#define SECONDS 1       /* length of every case */
#define NSAMPLES (FS * SECONDS)
#define CHUNK 160       /* samples per feed call */

#define PI_F 3.14159265358979323846f

static int s_failures;

static void check(int ok, const char *name, const char *detail)
{
    if (ok) {
        printf("ok   %s\n", name);
        return;
    }
    printf("FAIL %s   (%s)\n", name, detail ? detail : "");
    s_failures++;
}

/* ------------------------------------------------------------------------- */
/* Signal sources                                                             */
/* ------------------------------------------------------------------------- */
static int16_t s_chunk[CHUNK];

static void feed_sine(audio_spectrum_t *s, float hz, float amp, int nsamples)
{
    for (int done = 0; done < nsamples;) {
        int n = nsamples - done;
        if (n > CHUNK) {
            n = CHUNK;
        }
        for (int i = 0; i < n; i++) {
            const float t = (float)(done + i) / (float)FS;
            s_chunk[i] = (int16_t)lrintf(amp * sinf(2.0f * PI_F * hz * t));
        }
        audio_spectrum_feed(s, s_chunk, (size_t)n);
        done += n;
    }
}

static void feed_two_tones(audio_spectrum_t *s, float hz_a, float amp_a,
                           float hz_b, float amp_b, int nsamples)
{
    for (int done = 0; done < nsamples;) {
        int n = nsamples - done;
        if (n > CHUNK) {
            n = CHUNK;
        }
        for (int i = 0; i < n; i++) {
            const float t = (float)(done + i) / (float)FS;
            const float v = amp_a * sinf(2.0f * PI_F * hz_a * t) +
                            amp_b * sinf(2.0f * PI_F * hz_b * t);
            s_chunk[i] = (int16_t)lrintf(v);
        }
        audio_spectrum_feed(s, s_chunk, (size_t)n);
        done += n;
    }
}

static void feed_silence(audio_spectrum_t *s, int nsamples)
{
    for (int i = 0; i < CHUNK; i++) {
        s_chunk[i] = 0;
    }
    for (int done = 0; done < nsamples; done += CHUNK) {
        audio_spectrum_feed(s, s_chunk, (size_t)CHUNK);
    }
}

/* Deterministic white noise: xorshift32, amplitude about a quarter of full
   scale, so every band is well clear of the noise floor without clipping. */
static uint32_t s_rng = 0x9e3779b9u;

static int16_t noise_sample(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (int16_t)(((int32_t)(s_rng >> 16) - 32768) / 4);
}

static void feed_noise(audio_spectrum_t *s, int nsamples)
{
    for (int done = 0; done < nsamples;) {
        int n = nsamples - done;
        if (n > CHUNK) {
            n = CHUNK;
        }
        for (int i = 0; i < n; i++) {
            s_chunk[i] = noise_sample();
        }
        audio_spectrum_feed(s, s_chunk, (size_t)n);
        done += n;
    }
}

/* ------------------------------------------------------------------------- */
/* Band helpers                                                               */
/* ------------------------------------------------------------------------- */
static int peak_band(const float *v, int n)
{
    int best = 0;
    for (int i = 1; i < n; i++) {
        if (v[i] > v[best]) {
            best = i;
        }
    }
    return best;
}

/* Strict local maxima above @p floor; the outside of the array counts as 0.
   Returns the count and, when @p where is not NULL, up to @p cap band indices. */
static int local_maxima(const float *v, int n, float floor, int *where, int cap)
{
    int count = 0;
    for (int i = 0; i < n; i++) {
        const float left = (i > 0) ? v[i - 1] : 0.0f;
        const float right = (i + 1 < n) ? v[i + 1] : 0.0f;
        if (v[i] > floor && v[i] > left && v[i] > right) {
            if (where && count < cap) {
                where[count] = i;
            }
            count++;
        }
    }
    return count;
}

static int within_one(int got, int want)
{
    return abs(got - want) <= 1;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    static audio_spectrum_t s; /* ~10 KB of fixed arrays: keep it off the stack */
    float bands[AUDIO_SPECTRUM_BANDS];
    char detail[200];

    /* --- the three single tones, measured first so the rising-peak check can
       be folded into their verdicts ------------------------------------- */
    audio_spectrum_init(&s, FS);
    feed_sine(&s, 200.0f, 300.0f, NSAMPLES);
    audio_spectrum_bands(&s, bands, AUDIO_SPECTRUM_BANDS);
    const int p200 = peak_band(bands, AUDIO_SPECTRUM_BANDS);
    const float l200 = bands[p200];

    audio_spectrum_init(&s, FS);
    feed_sine(&s, 1000.0f, 1500.0f, NSAMPLES);
    audio_spectrum_bands(&s, bands, AUDIO_SPECTRUM_BANDS);
    const int p1k = peak_band(bands, AUDIO_SPECTRUM_BANDS);
    const float l1k = bands[p1k];

    audio_spectrum_init(&s, FS);
    feed_sine(&s, 4000.0f, 12000.0f, NSAMPLES);
    audio_spectrum_bands(&s, bands, AUDIO_SPECTRUM_BANDS);
    const int p4k = peak_band(bands, AUDIO_SPECTRUM_BANDS);
    const float l4k = bands[p4k];

    const int rising = (l200 < l1k) && (l1k < l4k);

    snprintf(detail, sizeof(detail), "peak %d, want 3 +-1; levels %.2f < %.2f < %.2f (rising %s)",
             p200, l200, l1k, l4k, rising ? "yes" : "NO");
    check(within_one(p200, 3) && rising, "200 Hz sine   peak band 3 (±1)", detail);

    snprintf(detail, sizeof(detail), "peak %d, want 10 +-1; levels %.2f < %.2f < %.2f (rising %s)",
             p1k, l200, l1k, l4k, rising ? "yes" : "NO");
    check(within_one(p1k, 10) && rising, "1 kHz sine    peak band 10 (±1)", detail);

    snprintf(detail, sizeof(detail), "peak %d, want 16 +-1; levels %.2f < %.2f < %.2f (rising %s)",
             p4k, l200, l1k, l4k, rising ? "yes" : "NO");
    check(within_one(p4k, 16) && rising, "4 kHz sine    peak band 16 (±1)", detail);

    /* --- silence ------------------------------------------------------- */
    audio_spectrum_init(&s, FS);
    feed_silence(&s, NSAMPLES);
    audio_spectrum_bands(&s, bands, AUDIO_SPECTRUM_BANDS);
    float loudest = 0.0f;
    for (int i = 0; i < AUDIO_SPECTRUM_BANDS; i++) {
        if (bands[i] > loudest) {
            loudest = bands[i];
        }
    }
    snprintf(detail, sizeof(detail), "loudest band %.4f, want < 0.02", loudest);
    check(loudest < 0.02f, "silence       all bands < 0.02", detail);

    /* --- white noise --------------------------------------------------- */
    audio_spectrum_init(&s, FS);
    feed_noise(&s, NSAMPLES);
    audio_spectrum_bands(&s, bands, AUDIO_SPECTRUM_BANDS);
    int above = 0;
    for (int i = 0; i < AUDIO_SPECTRUM_BANDS; i++) {
        if (bands[i] > 0.05f) {
            above++;
        }
    }
    snprintf(detail, sizeof(detail), "%d bands above 0.05, want >= 12", above);
    check(above >= 12, "white noise   >= 12 bands above 0.05", detail);

    /* --- two tones, far apart in frequency ----------------------------- */
    audio_spectrum_init(&s, FS);
    feed_two_tones(&s, 200.0f, 300.0f, 4000.0f, 12000.0f, NSAMPLES);
    audio_spectrum_bands(&s, bands, AUDIO_SPECTRUM_BANDS);
    int where[4] = {-1, -1, -1, -1};
    const int maxima = local_maxima(bands, AUDIO_SPECTRUM_BANDS, 0.05f, where, 4);
    snprintf(detail, sizeof(detail), "%d local maxima at bands %d and %d, want exactly 2",
             maxima, where[0], where[1]);
    check(maxima == 2, "two tones     two local maxima", detail);

    /* --- fake spectrum -------------------------------------------------- */
    {
        static const uint32_t stamps[] = {0u, 400u, 900u};
        float v[AUDIO_SPECTRUM_BANDS];
        float v0[AUDIO_SPECTRUM_BANDS];
        float v1[AUDIO_SPECTRUM_BANDS];
        int in_range = 1;
        float worst_split = 1.0f; /* smallest left/right difference seen */

        for (unsigned k = 0; k < sizeof(stamps) / sizeof(stamps[0]); k++) {
            audio_spectrum_fake(v, AUDIO_SPECTRUM_BANDS, stamps[k]);
            float split = 0.0f;
            for (int i = 0; i < AUDIO_SPECTRUM_BANDS; i++) {
                if (v[i] < 0.0f || v[i] > 1.0f) {
                    in_range = 0;
                }
            }
            /* Left half is [0, 9), right half [9, 18): the two tones sit at
               different bands, so the halves must not mirror each other. */
            for (int i = 0; i < AUDIO_SPECTRUM_BANDS / 2; i++) {
                const float d = fabsf(v[i] - v[i + AUDIO_SPECTRUM_BANDS / 2]);
                if (d > split) {
                    split = d;
                }
            }
            if (split < worst_split) {
                worst_split = split;
            }
        }

        audio_spectrum_fake(v0, AUDIO_SPECTRUM_BANDS, 0u);
        audio_spectrum_fake(v1, AUDIO_SPECTRUM_BANDS, 640u);
        float moved = 0.0f;
        for (int i = 0; i < AUDIO_SPECTRUM_BANDS; i++) {
            moved += fabsf(v0[i] - v1[i]);
        }

        snprintf(detail, sizeof(detail),
                 "smallest left/right split %.2f (want > 0.10), change over 640 ms %.2f (want > 0.10), range %s",
                 worst_split, moved, in_range ? "ok" : "OUT OF 0..1");
        check(in_range && worst_split > 0.10f && moved > 0.10f,
              "fake          left and right bands differ", detail);
    }

    if (s_failures == 0) {
        printf("audio-test: ok\n");
        return 0;
    }
    printf("audio-test: FAILED (%d)\n", s_failures);
    return 1;
}
