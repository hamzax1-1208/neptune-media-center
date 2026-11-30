#ifndef KIYOMI_WMPVIS_H
#define KIYOMI_WMPVIS_H

/* Windows Media Player 8's visualizations, recreated for Neptune.
 *
 * The collections and preset names are WMP 8's own (wmploc.dll / wmpvis.dll 8.00.00.4487, from
 * Windows XP): Ambience, Bars and Waves, Battery, Musical Colors, Particle, Plenoptic, Spikes. The
 * effects are Neptune's own code, matched by eye against the real ones (run locally in a small
 * host and fed the same music); none of Microsoft's code or data is used here.
 *
 * Everything is painted by the CPU, so it runs the same on the PSP and on a PC (tools/vistest.c
 * renders every preset to pictures). Internally 240x136, smoothed up to the 480x272 frame. Plain C,
 * no PSP headers. */

#define WV_W 480
#define WV_H 272

int  wv_count(void);
const char *wv_collection(int i);
const char *wv_name(int i);
int  wv_next_collection(int i);     /* first preset of the collection after i's (wraps) */
void wv_select(int i);
int  wv_current(void);
const char *wv_playing_name(void);  /* the preset a "Random" one is showing right now, or NULL */

/* One frame. `pcm` holds the newest `n` mono samples (n may be 0: silence), `dt` the seconds since
 * the last frame. Paints all of `fb`, 480x272 ABGR with a stride of 480. */
void wv_render(const short *pcm, int n, float dt, unsigned int *fb);

#endif
