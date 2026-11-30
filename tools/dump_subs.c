/* Host-side: parse one .srt with src/subs.c and print what the player would show at each
 * half second, as code points. For checking a real file without a PSP.
 *
 *   gcc -std=c99 -DKI_SUBS_HOST -Isrc tools/dump_subs.c src/subs.c -o /tmp/dump_subs
 *   /tmp/dump_subs file.srt [seconds]
 */
#include <stdio.h>
#include <stdlib.h>

#include "subs.h"

int main(int argc, char **argv)
{
    static unsigned char buf[1 << 20];
    const unsigned short *L[KI_SUBS_MAX_LINES];
    int secs = argc > 2 ? atoi(argv[2]) : 20, last = -2;
    FILE *f;
    int n, cues;

    if (argc < 2 || !(f = fopen(argv[1], "rb"))) { fprintf(stderr, "usage: dump_subs file.srt [seconds]\n"); return 2; }
    n = (int)fread(buf, 1, sizeof(buf), f);
    fclose(f);
    cues = ki_subs_parse(buf, n);
    printf("%d bytes, %d cues\n", n, cues);
    for (int ms = 0; ms <= secs * 1000; ms += 500)
    {
        int k = ki_subs_at(ms, L, KI_SUBS_MAX_LINES);
        int sig = k ? (int)(L[0] - (const unsigned short *)0) : -1;
        if (sig == last) continue;
        last = sig;
        printf("%6d ms: %d line(s)\n", ms, k);
        for (int i = 0; i < k; i++)
        {
            printf("          [%d] ", i);
            for (const unsigned short *p = L[i]; *p; p++)
            {
                if (*p >= 32 && *p < 127) putchar((int)*p);
                else printf("<U+%04X>", *p);
            }
            putchar('\n');
        }
    }
    return 0;
}
