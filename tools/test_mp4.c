/* Host-side check of src/mp4.c's audio-track handling on a real file.
 *
 *   gcc -std=gnu99 -Wall -Itools/hostshim -Isrc tools/test_mp4.c src/mp4.c -o /tmp/test_mp4
 *   /tmp/test_mp4 file.mp4 [expected track count] [expected languages, comma separated]
 *
 * Opens the file once per audio track and prints what each open loaded. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp4.h"

int main(int argc, char **argv)
{
    static Mp4 m;
    int fail = 0;
    if (argc < 2) { fprintf(stderr, "usage: test_mp4 file.mp4 [count] [langs]\n"); return 2; }
    if (!ki_mp4_open(argv[1], &m)) { printf("open failed: %s\n", ki_mp4_error()); return 1; }
    int n = m.audio_count;
    printf("video %dx%d %s, %d audio track(s)\n", m.width, m.height, m.vcodec, n);
    char langs[64] = "";
    for (int i = 0; i < n && i < 8; i++)
    {
        strcat(langs, i ? "," : "");
        strcat(langs, m.alang[i]);
    }
    ki_mp4_close(&m);
    for (int i = 0; i <= n; i++)       /* one past the end: must fall back to track 0 */
    {
        if (!ki_mp4_open_audio(argv[1], &m, i)) { printf("open %d failed\n", i); fail++; continue; }
        printf("  asked %d -> loaded %d  lang '%s'  %s %dHz %dch  samples %d\n", i, m.audio_index,
               m.alang[m.audio_index], m.acodec, m.arate, m.achannels, m.atrk.stsz_n);
        int want = (i < n) ? i : 0;
        if (m.audio_index != want || !m.has_audio) { printf("    FAIL: expected track %d\n", want); fail++; }
        ki_mp4_close(&m);
    }
    if (argc > 2 && atoi(argv[2]) != n) { printf("FAIL: expected %s tracks\n", argv[2]); fail++; }
    if (argc > 3 && strcmp(argv[3], langs)) { printf("FAIL: languages '%s', expected '%s'\n", langs, argv[3]); fail++; }
    printf("languages: %s\n%s\n", langs, fail ? "FAILED" : "ok");
    return fail ? 1 : 0;
}
