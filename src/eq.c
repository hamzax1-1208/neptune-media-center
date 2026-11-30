#include "eq.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct { float b0, b1, b2, a1, a2; } Biquad;
typedef struct { float x1, x2, y1, y2; } BqState;

/* dB gains for low shelf, mid peak, high shelf. */
static const signed char GAINS[KI_EQ_COUNT][3] = {
    {  0,  0,  0 },   /* flat */
    {  6,  0,  0 },   /* bass */
    {  0,  0,  6 },   /* treble */
    {  3,  1,  3 },   /* acoustic */
    {  3, -2,  3 },   /* classical */
    {  5, -2,  4 },   /* electronic */
    {  6,  1,  1 },   /* hip hop */
    {  3, -1,  2 },   /* jazz */
    { -1,  3,  1 },   /* pop */
    {  4, -2,  4 },   /* rock */
};
static const char *const NAMES[KI_EQ_COUNT] = {
    "flat", "bass", "treble", "acoustic", "classical", "electronic", "hip hop", "jazz", "pop", "rock",
};

static int     g_preset;
static float   g_pre = 1.0f;          /* headroom so a boosted band does not clip */
static Biquad  g_bq[3];
static BqState g_st[2][3];            /* [channel][band] */

const char *ki_eq_name(int p) { return (p >= 0 && p < KI_EQ_COUNT) ? NAMES[p] : "?"; }
int ki_eq_preset(void) { return g_preset; }

void ki_eq_reset(void) { memset(g_st, 0, sizeof(g_st)); }

/* type 0 = low shelf, 1 = peaking, 2 = high shelf; slope / Q fixed at sensible musical values. */
static Biquad design(int type, float f0, float db, float rate)
{
    float A = powf(10.0f, db / 40.0f);
    float w0 = 2.0f * (float)M_PI * f0 / rate;
    float cw = cosf(w0), sw = sinf(w0);
    float b0, b1, b2, a0, a1, a2;
    if (type == 1)
    {
        float alpha = sw / (2.0f * 1.0f);                         /* Q = 1 */
        b0 = 1.0f + alpha * A;  b1 = -2.0f * cw;  b2 = 1.0f - alpha * A;
        a0 = 1.0f + alpha / A;  a1 = -2.0f * cw;  a2 = 1.0f - alpha / A;
    }
    else
    {
        float alpha = sw / 2.0f * sqrtf((A + 1.0f / A) * (1.0f / 0.9f - 1.0f) + 2.0f);   /* S = 0.9 */
        float sa = 2.0f * sqrtf(A) * alpha;
        if (type == 0)
        {
            b0 = A * ((A + 1) - (A - 1) * cw + sa);
            b1 = 2 * A * ((A - 1) - (A + 1) * cw);
            b2 = A * ((A + 1) - (A - 1) * cw - sa);
            a0 = (A + 1) + (A - 1) * cw + sa;
            a1 = -2 * ((A - 1) + (A + 1) * cw);
            a2 = (A + 1) + (A - 1) * cw - sa;
        }
        else
        {
            b0 = A * ((A + 1) + (A - 1) * cw + sa);
            b1 = -2 * A * ((A - 1) + (A + 1) * cw);
            b2 = A * ((A + 1) + (A - 1) * cw - sa);
            a0 = (A + 1) - (A - 1) * cw + sa;
            a1 = 2 * ((A - 1) - (A + 1) * cw);
            a2 = (A + 1) - (A - 1) * cw - sa;
        }
    }
    Biquad q = { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
    return q;
}

void ki_eq_set(int preset, int rate)
{
    if (preset < 0 || preset >= KI_EQ_COUNT) preset = KI_EQ_FLAT;
    if (rate < 8000) rate = 44100;
    g_preset = preset;
    static const float F[3] = { 120.0f, 1000.0f, 8000.0f };
    int maxdb = 0;
    for (int b = 0; b < 3; b++)
    {
        float f = F[b];
        if (f > rate * 0.45f) f = rate * 0.45f;
        g_bq[b] = design(b, f, (float)GAINS[preset][b], (float)rate);
        if (GAINS[preset][b] > maxdb) maxdb = GAINS[preset][b];
    }
    /* Half the largest boost comes off the input: loud masters would otherwise clip on every
     * boosted beat, and the saturation below is a last resort, not the plan. */
    g_pre = powf(10.0f, -(float)maxdb * 0.5f / 20.0f);
    ki_eq_reset();
}

void ki_eq_process(short *pcm, int frames)
{
    if (g_preset == KI_EQ_FLAT || !pcm) return;
    for (int i = 0; i < frames; i++)
        for (int c = 0; c < 2; c++)
        {
            float x = (float)pcm[i * 2 + c] * g_pre;
            for (int b = 0; b < 3; b++)
            {
                const Biquad *q = &g_bq[b];
                BqState *s = &g_st[c][b];
                float y = q->b0 * x + q->b1 * s->x1 + q->b2 * s->x2 - q->a1 * s->y1 - q->a2 * s->y2;
                s->x2 = s->x1; s->x1 = x;
                s->y2 = s->y1; s->y1 = y;
                x = y;
            }
            int o = (int)(x + (x >= 0 ? 0.5f : -0.5f));
            pcm[i * 2 + c] = (short)(o > 32767 ? 32767 : (o < -32768 ? -32768 : o));
        }
}
