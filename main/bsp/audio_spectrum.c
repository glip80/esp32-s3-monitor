/*
 * 512-point spectrum analyser: Hann window, in-place radix-2 FFT, 18 log bands.
 *
 * Everything here is arithmetic on fixed arrays. The FFT is the textbook
 * iterative Cooley-Tukey: bit-reversal permutation, then log2(N) butterfly
 * passes against a twiddle table built once in init. No library FFT, no
 * allocation, no state outside the caller's struct.
 *
 * Scaling: for a real sine of peak amplitude A sitting on a bin, the windowed
 * transform peaks at |X| = A/2 * sum(window). Dividing by that and by 32768
 * turns the bin magnitude into a full-scale fraction, so 0 dB is a full-scale
 * sine and the band map is the same at any input gain.
 */
#include "audio_spectrum.h"

#include <math.h>
#include <string.h>

#define FFT_N AUDIO_SPECTRUM_FFT_N
#define NBANDS AUDIO_SPECTRUM_BANDS

#define EDGE_LOW_HZ 80.0f   /* first band starts here */
#define EDGE_TOP_HZ 6000.0f /* last band ends here, unless Nyquist is lower */
#define FLOOR_DB (-60.0f)   /* band value 0.0 */
#define CEIL_DB (-10.0f)    /* band value 1.0 */
#define DECAY 0.80f         /* per-frame fall, rise is instant */

#define TWO_PI 6.283185307179586f

/* ------------------------------------------------------------------------- */
/* FFT                                                                        */
/* ------------------------------------------------------------------------- */
static void fft(float *re, float *im, const float *tw_re, const float *tw_im)
{
    /* Bit-reversal permutation. */
    for (int i = 1, j = 0; i < FFT_N; i++) {
        int bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            float t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }

    /* Butterflies. */
    for (int len = 2; len <= FFT_N; len <<= 1) {
        const int half = len >> 1;
        const int step = FFT_N / len;
        for (int base = 0; base < FFT_N; base += len) {
            for (int k = 0; k < half; k++) {
                const float wr = tw_re[k * step];
                const float wi = tw_im[k * step];
                const int a = base + k;
                const int b = a + half;
                const float tr = re[b] * wr - im[b] * wi;
                const float ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* One frame                                                                  */
/* ------------------------------------------------------------------------- */
static void analyse(audio_spectrum_t *s)
{
    for (int i = 0; i < FFT_N; i++) {
        s->re[i] = s->frame[i] * s->window[i];
        s->im[i] = 0.0f;
    }
    fft(s->re, s->im, s->tw_re, s->tw_im);

    for (int b = 0; b < NBANDS; b++) {
        const int lo = s->bin_lo[b];
        const int hi = s->bin_hi[b];
        float sum = 0.0f;
        for (int k = lo; k <= hi; k++) {
            sum += sqrtf(s->re[k] * s->re[k] + s->im[k] * s->im[k]);
        }
        const float mag = (sum / (float)(hi - lo + 1)) * s->bin_norm;

        /* 20*log10 of 0 is -inf; the floor swallows it, but keep log10f fed. */
        float db = (mag > 1e-7f) ? 20.0f * log10f(mag) : FLOOR_DB;
        if (db < FLOOR_DB) {
            db = FLOOR_DB;
        }
        if (db > CEIL_DB) {
            db = CEIL_DB;
        }
        const float v = (db - FLOOR_DB) / (CEIL_DB - FLOOR_DB);

        /* Fast attack, slow release: a hit shows on the next frame, a tail
           fades over roughly twenty. */
        const float prev = s->bands[b] * DECAY;
        s->bands[b] = (v > prev) ? v : prev;
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */
void audio_spectrum_init(audio_spectrum_t *s, int sample_rate_hz)
{
    if (!s) {
        return;
    }
    memset(s, 0, sizeof(*s));

    s->sample_rate_hz = (sample_rate_hz > 0) ? sample_rate_hz : 16000;

    /* Periodic Hann: exactly zero leakage for a tone on a bin, and its taps
       sum to N/2, which the magnitude scale below relies on. */
    float sum = 0.0f;
    for (int i = 0; i < FFT_N; i++) {
        s->window[i] = 0.5f - 0.5f * cosf(TWO_PI * (float)i / (float)FFT_N);
        sum += s->window[i];
    }

    for (int k = 0; k < FFT_N / 2; k++) {
        const float a = -TWO_PI * (float)k / (float)FFT_N;
        s->tw_re[k] = cosf(a);
        s->tw_im[k] = sinf(a);
    }

    /* A full-scale sine on a bin reads 1.0: |X| = A/2 * sum(window). */
    s->bin_norm = 2.0f / (sum * 32768.0f);

    /* Log edges. The last one is pinned to the top so rounding in the ratio
       cannot leave the final band a hair above the ceiling. */
    const float nyquist = 0.5f * (float)s->sample_rate_hz;
    float top = 0.9f * nyquist;
    if (top > EDGE_TOP_HZ) {
        top = EDGE_TOP_HZ;
    }
    if (top < 2.0f * EDGE_LOW_HZ) {
        top = 2.0f * EDGE_LOW_HZ; /* absurdly low rate: keep the ratio > 1 */
    }

    const float ratio = powf(top / EDGE_LOW_HZ, 1.0f / (float)NBANDS);
    float edge = EDGE_LOW_HZ;
    for (int i = 0; i <= NBANDS; i++) {
        s->edges[i] = edge;
        edge *= ratio;
    }
    s->edges[0] = EDGE_LOW_HZ;
    s->edges[NBANDS] = top;

    /* Map each half-open [edge[b], edge[b+1]) onto whole FFT bins. A band
       narrower than one bin keeps that bin, so no band is ever empty. */
    const float bin_hz = (float)s->sample_rate_hz / (float)FFT_N;
    const int max_bin = FFT_N / 2 - 1;
    for (int b = 0; b < NBANDS; b++) {
        int lo = (int)ceilf(s->edges[b] / bin_hz);
        int hi = (int)ceilf(s->edges[b + 1] / bin_hz) - 1;
        if (lo < 1) {
            lo = 1; /* skip DC */
        }
        if (lo > max_bin) {
            lo = max_bin;
        }
        if (hi > max_bin) {
            hi = max_bin;
        }
        if (hi < lo) {
            hi = lo;
        }
        s->bin_lo[b] = (int16_t)lo;
        s->bin_hi[b] = (int16_t)hi;
    }
}

void audio_spectrum_feed(audio_spectrum_t *s, const int16_t *pcm, size_t n)
{
    if (!s || (!pcm && n > 0)) {
        return;
    }

    for (size_t i = 0; i < n; i++) {
        s->frame[s->fill++] = (float)pcm[i];
        if (s->fill == FFT_N) {
            analyse(s);

            /* 50 % hop: the next frame starts on the second half of this one. */
            memmove(s->frame, s->frame + FFT_N / 2,
                    (FFT_N / 2) * sizeof(s->frame[0]));
            s->fill = FFT_N / 2;
        }
    }
}

void audio_spectrum_bands(audio_spectrum_t *s, float *out, int n)
{
    if (!s || !out || n <= 0) {
        return;
    }

    if (n <= NBANDS) {
        /* Fewer bars than bands: each bar takes the loudest band in its slice
           rather than a mean, so a narrow peak is not washed out. */
        for (int i = 0; i < n; i++) {
            int lo = (i * NBANDS) / n;
            int hi = ((i + 1) * NBANDS) / n;
            if (hi <= lo) {
                hi = lo + 1;
            }
            float v = 0.0f;
            for (int b = lo; b < hi; b++) {
                if (s->bands[b] > v) {
                    v = s->bands[b];
                }
            }
            out[i] = v;
        }
        return;
    }

    for (int i = 0; i < NBANDS; i++) {
        out[i] = s->bands[i];
    }
    for (int i = NBANDS; i < n; i++) {
        out[i] = 0.0f;
    }
}

void audio_spectrum_fake(float *out, int n, uint32_t ms)
{
    if (!out || n <= 0) {
        return;
    }

    const float t = (float)ms / 1000.0f;
    const int half = (n + 1) / 2; /* odd band goes left */

    for (int i = 0; i < n; i++) {
        const int right = (i >= half);
        const int span = right ? (n - half) : half;
        const float idx = (float)(right ? (i - half) : i);

        /* Tone A near band 3 of the left half, tone B near band 13 of the
           full 18: 0.33 * 9 = 2.97 and 0.44 * 9 = 3.96, plus the 9-band
           offset the right half starts at. */
        const float centre = right ? 0.44f * (float)span : 0.33f * (float)span;
        const float d = idx - centre;
        const float bump = expf(-0.5f * d * d / (1.4f * 1.4f));

        /* Different rates and phases: the two halves never breathe together. */
        const float rate = right ? 1.9f : 0.7f;
        const float phase = right ? 1.7f : 0.0f;
        const float breath = 0.5f + 0.5f * sinf(TWO_PI * rate * t + phase);
        const float floor = 0.02f + 0.015f * sinf(TWO_PI * 0.23f * t + (right ? 2.1f : 0.6f));

        float v = floor + (right ? 0.85f : 0.75f) * breath * bump;
        if (v < 0.0f) {
            v = 0.0f;
        }
        if (v > 1.0f) {
            v = 1.0f;
        }
        out[i] = v;
    }
}
