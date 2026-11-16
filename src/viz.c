#include <math.h>
#include <string.h>

#include "viz.h"
#include "audio.h"

#define N 256          /* 256 bins over 44.1kHz = 172Hz per bin. Enough to see, cheap to do. */
#define PI 3.14159265358979f

/* What a full-scale sine actually comes out as.
 *
 *   samples are +/-1.0     x1.0
 *   Hann coherent gain     x0.5
 *   the DFT sum itself     xN
 *                          -------
 *                          N/4  ->  64 at N=256
 *
 * Not 1.0, which is what the first version silently assumed by feeding raw magnitudes into
 * 20*log10. Everything pegged. If N or the window ever change, this changes with them.
 */
#define VIZ_FULL_SCALE ((float)N / 4.0f)

/* How far down the bars still show. 60dB is a lot of range for a 64px bar, but music's quiet
 * bands live down there and the whole point of a log scale is that they stay visible. */
#define VIZ_FLOOR_DB 60.0f

static float g_lv[KI_VIZ_BANDS];
static float g_pk[KI_VIZ_BANDS];

/* Peaks snap up instantly and sink at a fixed rate — not exponentially. A proportional fall
 * would linger forever near the bottom and crawl at the top; a constant one reads as gravity,
 * which is what the eye expects a dropping marker to do. ~0.9 of full scale per second at 60fps. */
#define PEAK_FALL 0.015f

/* Iterative radix-2 Cooley-Tukey, in place. */
static void fft(float *re, float *im, int n)
{
    /* Bit-reversal permutation. */
    for (int i = 1, j = 0; i < n; i++)
    {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;

        if (i < j)
        {
            float t;
            t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }

    for (int len = 2; len <= n; len <<= 1)
    {
        float ang = -2.0f * PI / (float)len;
        float wr = cosf(ang), wi = sinf(ang);

        for (int i = 0; i < n; i += len)
        {
            float cr = 1.0f, ci = 0.0f;

            for (int j = 0; j < len / 2; j++)
            {
                int a = i + j, b = i + j + len / 2;

                float vr = re[b] * cr - im[b] * ci;
                float vi = re[b] * ci + im[b] * cr;

                re[b] = re[a] - vr; im[b] = im[a] - vi;
                re[a] = re[a] + vr; im[a] = im[a] + vi;

                float ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = ncr;
            }
        }
    }
}

int ki_viz_frame(float *out, float *peaks)
{
    short pcm[N];
    int got = ki_audio_peek(pcm, N);

    static float re[N], im[N];

    for (int i = 0; i < N; i++)
    {
        float s = (i < got) ? (float)pcm[i] / 32768.0f : 0.0f;

        /* Hann window. Without it, chopping a continuous signal into 256-sample chunks leaks
         * energy across every bin and the whole spectrum smears upward — the bars would move,
         * but they would not mean anything. */
        float w = 0.5f - 0.5f * cosf(2.0f * PI * (float)i / (float)(N - 1));

        re[i] = s * w;
        im[i] = 0.0f;
    }

    fft(re, im, N);

    for (int b = 0; b < KI_VIZ_BANDS; b++)
    {
        /* Log-spaced bands. Linear bands would give the top octave half the display and the
         * bass three bins — musically useless, since pitch is logarithmic and so is hearing. */
        float lo = powf((float)(N / 2 - 1), (float)b / (float)KI_VIZ_BANDS);
        float hi = powf((float)(N / 2 - 1), (float)(b + 1) / (float)KI_VIZ_BANDS);

        int i0 = (int)lo; if (i0 < 1) i0 = 1;
        int i1 = (int)hi; if (i1 <= i0) i1 = i0 + 1;
        if (i1 > N / 2) i1 = N / 2;

        float peak = 0.0f;
        for (int i = i0; i < i1; i++)
        {
            float m = sqrtf(re[i] * re[i] + im[i] * im[i]);
            if (m > peak) peak = m;
        }

        /* Decibels, not raw magnitude — but AGAINST FULL SCALE, which is the part I skipped.
         *
         * An unnormalised FFT does not return 0..1. Samples come in at +/-1.0, the Hann window
         * has a coherent gain of 0.5, and the transform itself multiplies by N — so a full-scale
         * sine lands at N * 0.5 * 0.5 = N/4, which is 64 here, not 1.0.
         *
         * The first version fed that straight into 20*log10 and got +36dB for full scale. With a
         * -60dB floor that is (36+60)/60 = 1.6, clamped to 1.0. Worse: even a genuinely quiet
         * band at magnitude 1.0 gives 0dB, which ALSO clamps to 1.0. Every bar pegged, always.
         *
         * "dB is the right transform" was correct and the units were never checked — the same
         * mistake Kiyora's visualiser made, wearing a different hat.
         */
        float m  = peak / VIZ_FULL_SCALE;                 /* 1.0 == full scale */
        float db = 20.0f * log10f(m + 1e-6f);             /* 0dB at full scale, negative below */
        float v  = (db + VIZ_FLOOR_DB) / VIZ_FLOOR_DB;    /* -60dB -> 0, 0dB -> 1 */

        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        if (got == 0) v = 0.0f;

        /* Instant attack, eased decay — the shape borrowed from Kiyora, where it was measured
         * to look right. A transient should snap; a decay should fall. */
        g_lv[b] = (v > g_lv[b]) ? v : g_lv[b] * 0.80f + v * 0.20f;
        out[b] = g_lv[b];

        /* The marker rides the bar up and sinks at a constant rate. */
        if (g_lv[b] >= g_pk[b]) g_pk[b] = g_lv[b];
        else                    g_pk[b] -= PEAK_FALL;

        if (g_pk[b] < 0.0f) g_pk[b] = 0.0f;
        if (peaks) peaks[b] = g_pk[b];
    }

    return got;
}
