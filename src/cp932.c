#include "cp932.h"

/* The table is stored packed, because the valid lead and trail ranges both have holes in them
 * and a full 256x256 array would be 128KB to hold 22KB of answers. */
static int lead_index(unsigned char b)
{
    if (b >= 0x81 && b <= 0x9F) return b - 0x81;
    if (b >= 0xE0 && b <= 0xFC) return (b - 0xE0) + 31;
    return -1;
}

static int trail_index(unsigned char b)
{
    if (b >= 0x40 && b <= 0x7E) return b - 0x40;
    if (b >= 0x80 && b <= 0xFC) return (b - 0x80) + 63;
    return -1;
}

int ki_cp932_to_ucs2(const char *sjis, unsigned short *dst, int cap, int *bad)
{
    const unsigned char *p = (const unsigned char *)sjis;
    int n = 0;

    if (bad) *bad = 0;
    if (cap < 1) return 0;

    while (*p && n < cap - 1)
    {
        unsigned char b = *p;

        /* ASCII is its own answer in CP932. This is the path that carries the entire Latin UI,
         * so it stays independent of the table: a broken table costs the kana, not everything. */
        if (b < 0x80)
        {
            dst[n++] = b;
            p++;
            continue;
        }

        /* Half-width katakana — a contiguous run, no table needed. ｱ is 0xB1 -> U+FF71. */
        if (b >= 0xA1 && b <= 0xDF)
        {
            dst[n++] = (unsigned short)(0xFF61 + (b - 0xA1));
            p++;
            continue;
        }

        int li = lead_index(b);
        /* p[1] is safe to read even at the end of the string: it is the NUL, and trail_index
         * rejects it. A truncated pair falls through to the substitution below. */
        int ti = (li >= 0) ? trail_index(p[1]) : -1;

        if (li >= 0 && ti >= 0)
        {
            unsigned short u = ki_cp932_dbcs[li * KI_CP932_TRAILS + ti];
            if (u)
            {
                dst[n++] = u;
                p += 2;
                continue;
            }
            /* A well-formed pair that maps to no character. Consume both bytes — resyncing on
             * the trail byte would turn one bad character into a cascade of them. */
            dst[n++] = KI_CP932_SUB;
            p += 2;
            if (bad) (*bad)++;
            continue;
        }

        /* 0x80, 0xA0, 0xFD-0xFF, or a lead with no valid trail. One byte, one substitution. */
        dst[n++] = KI_CP932_SUB;
        p++;
        if (bad) (*bad)++;
    }

    dst[n] = 0;
    return n;
}
