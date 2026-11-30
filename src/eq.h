#ifndef KIYOMI_EQ_H
#define KIYOMI_EQ_H

/* The music equalizer: three bands (a low shelf at 120 Hz, a peak at 1 kHz, a high shelf at
 * 8 kHz), each a biquad from the Audio EQ Cookbook (R. Bristow-Johnson), applied in place to
 * 16-bit interleaved stereo. The presets carry Portable Media Center's names; the gains are this
 * project's own reading of what each name should sound like.
 *
 * Pure C with no PSP calls, so tools/test_eq.c can check the response on a PC. */

enum {
    KI_EQ_FLAT = 0, KI_EQ_BASS, KI_EQ_TREBLE,
    KI_EQ_ACOUSTIC, KI_EQ_CLASSICAL, KI_EQ_ELECTRONIC, KI_EQ_HIPHOP, KI_EQ_JAZZ, KI_EQ_POP,
    KI_EQ_ROCK,
    KI_EQ_COUNT
};

const char *ki_eq_name(int preset);

/* Selects a preset for a stream at `rate` Hz and clears the filter state. */
void ki_eq_set(int preset, int rate);
int  ki_eq_preset(void);

/* Filters `frames` stereo frames in place. Does nothing at all for KI_EQ_FLAT. */
void ki_eq_process(short *pcm, int frames);

/* Clears the filter memory (call at a track change so one song's tail cannot pop into the next). */
void ki_eq_reset(void);

#endif
