/* Host-side test for src/eq.c: measures each preset's gain at a few frequencies with sine waves.
 *
 *   gcc -std=c99 -Wall -Wextra -Isrc tools/test_eq.c src/eq.c -lm -o /tmp/test_eq && /tmp/test_eq
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eq.h"

static int g_fail, g_checks;
#define CHECK(c, what) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL: %s\n", what); } } while (0)

/* RMS gain in dB of the EQ at frequency f (amplitude 4000, 1 s, steady state only). */
static double gain_db(int preset, double f)
{
    static short buf[44100 * 2];
    const int rate = 44100, n = 44100;
    ki_eq_set(preset, rate);
    double in2 = 0, out2 = 0;
    for (int i = 0; i < n; i++)
    {
        short v = (short)lrint(4000.0 * sin(2 * M_PI * f * i / rate));
        buf[i * 2] = buf[i * 2 + 1] = v;
    }
    short orig[200];
    (void)orig;
    for (int i = n / 2; i < n; i++) in2 += (double)buf[i * 2] * buf[i * 2];
    ki_eq_process(buf, n);
    for (int i = n / 2; i < n; i++) out2 += (double)buf[i * 2] * buf[i * 2];
    return 10.0 * log10(out2 / in2);
}

int main(void)
{
    static const double F[] = { 60, 1000, 12000 };
    printf("%-11s %8s %8s %8s   (dB at 60 Hz / 1 kHz / 12 kHz, after headroom)\n", "preset", "low", "mid", "high");
    for (int p = 0; p < KI_EQ_COUNT; p++)
    {
        double g[3];
        for (int k = 0; k < 3; k++) g[k] = gain_db(p, F[k]);
        printf("%-11s %8.2f %8.2f %8.2f\n", ki_eq_name(p), g[0], g[1], g[2]);
        if (p == KI_EQ_FLAT) CHECK(fabs(g[0]) < 0.01 && fabs(g[1]) < 0.01 && fabs(g[2]) < 0.01, "flat is untouched");
        if (p == KI_EQ_BASS)   CHECK(g[0] - g[2] > 4.5, "bass lifts lows over highs");
        if (p == KI_EQ_TREBLE) CHECK(g[2] - g[0] > 4.5, "treble lifts highs over lows");
        if (p == KI_EQ_POP)    CHECK(g[1] > g[0] && g[1] > g[2], "pop lifts the mids most");
        if (p == KI_EQ_ROCK)   CHECK(g[0] > g[1] + 3 && g[2] > g[1] + 3, "rock scoops the mids");
        CHECK(g[0] < 3.5 && g[1] < 3.5 && g[2] < 3.5, "headroom keeps every band under +3.5 dB");
    }

    /* flat really is bit-exact */
    short a[64], b[64];
    for (int i = 0; i < 64; i++) a[i] = b[i] = (short)(i * 517 - 16000);
    ki_eq_set(KI_EQ_FLAT, 44100);
    ki_eq_process(a, 32);
    CHECK(!memcmp(a, b, sizeof(a)), "flat leaves the samples bit-exact");

    /* a full-scale square wave through the loudest preset saturates instead of wrapping */
    static short sq[4096];
    for (int i = 0; i < 2048; i++) sq[i * 2] = sq[i * 2 + 1] = (i / 50) % 2 ? 32767 : -32768;
    ki_eq_set(KI_EQ_BASS, 44100);
    ki_eq_process(sq, 2048);
    int wrapped = 0;
    for (int i = 1; i < 2048; i++)
        if (abs(sq[i * 2] - sq[(i - 1) * 2]) > 60000) wrapped++;
    CHECK(wrapped <= 82, "no wrap-around on a full-scale square wave");

    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
