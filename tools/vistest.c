/* Host test bench for src/wmpvis.c: runs every visualization over real music on a PC and saves
 * frames as PPM pictures, so the effects can be looked at without a PSP (PPSSPP cannot show
 * CPU-painted frames).
 *
 *   ffmpeg -i song.mp3 -ac 1 -ar 44100 -f s16le song.raw
 *   gcc -O2 -Isrc tools/vistest.c src/wmpvis.c -lm -o vistest
 *   ./vistest song.raw outdir [start-seconds] [seconds-per-preset] [only-preset]
 *
 * For each preset it plays `seconds` of the song from `start` at 60 frames a second, as the PSP
 * would (the newest 512 samples each frame), and writes outdir/NN_a.ppm halfway and NN_b.ppm at
 * the end, plus names.txt. Also prints the average time per frame. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "wmpvis.h"

static void save(const char *path, const unsigned int *fb)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", WV_W, WV_H);
    for (int i = 0; i < WV_W * WV_H; i++)
    {
        unsigned int p = fb[i];
        fputc(p & 255, f); fputc((p >> 8) & 255, f); fputc((p >> 16) & 255, f);
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: vistest song.raw outdir [start] [seconds] [only]\n"); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long bytes = ftell(f);
    fseek(f, 0, SEEK_SET);
    short *pcm = malloc((size_t)bytes);
    if (fread(pcm, 1, (size_t)bytes, f) != (size_t)bytes) { fclose(f); return 1; }
    fclose(f);
    long nsamp = bytes / 2;
    double start = argc > 3 ? atof(argv[3]) : 60.0, secs = argc > 4 ? atof(argv[4]) : 4.0;
    int only = argc > 5 ? atoi(argv[5]) : -1;

    static unsigned int fb[WV_W * WV_H];
    char path[512];

    /* Video mode (outdir "-"): every preset for `secs` in a row on one continuous stretch of the
     * song, rendered at 60 fps and written at 30 fps as raw RGB24 to stdout, for ffmpeg. */
    if (!strcmp(argv[2], "-"))
    {
        static unsigned char rgb[WV_W * WV_H * 3];
        long k = 0;
        for (int p = 0; p < wv_count(); p++)
        {
            wv_select(p);
            for (int f = 0; f < (int)(secs * 60.0); f++, k++)
            {
                long pos = (long)((start + k / 60.0) * 44100.0);
                if (pos + 512 > nsamp) pos = nsamp - 512;
                wv_render(pcm + pos, 512, 1.0f / 60.0f, fb);
                if (k & 1) continue;
                for (int i = 0; i < WV_W * WV_H; i++)
                {
                    rgb[i * 3] = fb[i] & 255; rgb[i * 3 + 1] = (fb[i] >> 8) & 255; rgb[i * 3 + 2] = (fb[i] >> 16) & 255;
                }
                fwrite(rgb, 1, sizeof(rgb), stdout);
            }
        }
        return 0;
    }
    snprintf(path, sizeof(path), "%s/names.txt", argv[2]);
    FILE *names = fopen(path, "w");
    double total = 0.0, base = start;
    long frames = 0;
    for (int p = 0; p < wv_count(); p++)
    {
        /* each collection starts again at `start`, as the reference captures do */
        if (p == 0 || strcmp(wv_collection(p), wv_collection(p - 1))) start = base;
        if (only >= 0 && p != only) { start += secs * 0.5; continue; }
        wv_select(p);
        int nf = (int)(secs * 60.0);
        for (int k = 0; k < nf; k++)
        {
            long pos = (long)((start + k / 60.0) * 44100.0);
            if (pos + 512 > nsamp) pos = nsamp - 512;
            clock_t c0 = clock();
            wv_render(pcm + pos, 512, 1.0f / 60.0f, fb);
            total += (double)(clock() - c0) / CLOCKS_PER_SEC;
            frames++;
            if (k == nf / 2 - 1 || k == nf - 1)
            {
                snprintf(path, sizeof(path), "%s/%02d_%c.ppm", argv[2], p, k == nf - 1 ? 'b' : 'a');
                save(path, fb);
            }
        }
        if (names) fprintf(names, "%02d\t%s\t%s\n", p, wv_collection(p), wv_name(p));
        start += secs * 0.5;      /* walk through the song a little per preset */
    }
    if (names) fclose(names);
    printf("%ld frames, %.3f ms per frame on this PC\n", frames, total * 1000.0 / (double)frames);
    return 0;
}
