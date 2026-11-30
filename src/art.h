#ifndef KIYOMI_ART_H
#define KIYOMI_ART_H

/* Album art: the embedded JPEG cover, decoded and drawn on Now Playing where the visualiser
 * stands in. It is PMC's signature screen and the last thing on it that was ours rather than
 * theirs.
 *
 * Two things here cannot be verified from a build machine, only from the panel:
 *
 *  1. Channel order. sceJpegDecodeMJpeg documents its output as "rgba", but GU_PSM_8888 is ABGR
 *     in memory. If the two disagree, art comes out with red and blue swapped — blue skin, orange
 *     sky. That is a one-line flip (ART_SWAP_RB below), flagged rather than guessed.
 *  2. Baseline vs progressive. sceJpeg decodes baseline JPEG only. A progressive cover simply
 *     fails to decode, and the screen falls back to the visualiser — no crash, no art.
 */

#define ART_TEX 128    /* the on-screen texture: 128x128, power-of-two, ~64KB */
#define ART_HI  272    /* the large copy for the PMC Now Playing views (Big Album is 272 tall) */

void ki_art_init(void);

/* Loads and decodes `path`'s cover into the texture. Returns 1 if there is art to draw, 0 if the
 * file has none, it is not baseline JPEG, or it is too large. Cheap to call on every track
 * change — it does nothing if the path has not changed. */
int  ki_art_load(const char *path);

/* True if the last load produced a drawable cover. */
int  ki_art_have(void);

/* Draws the cover at (x, y), scaled to `size` square. No-op if there is none. */
void ki_art_draw(int x, int y, int size);

/* The same mosaic for a caller's own ART_TEX x ART_TEX picture (the PMC theme's default art). */
void ki_art_draw_rgba(const unsigned int *tex, int x, int y, int size);

/* The current cover at ART_HI x ART_HI, or NULL when there is none. */
const unsigned int *ki_art_hi(void);

/* CPU scale of an ABGR image into a 480x272 frame image (stride in pixels), clipped to the frame
 * and to columns [cx0, cx1): box-averaged when shrinking, bilinear when enlarging. */
void ki_img_blit(const unsigned int *src, int sw, int sh, unsigned int *dst, int stride,
                 int x, int y, int dw, int dh, int cx0, int cx1);

/* Why the last load produced no art — one short line, drawn on Now Playing while diagnosing.
 * "no art" and "decode failed X" and "1024x1024 too big" want opposite fixes and otherwise look
 * identical (the viz stands in for all of them). Temporary; comes out once art works. */
const char *ki_art_status(void);

/* ---- standalone photos ---------------------------------------------------------------------
 *
 * The picture viewer. Same libjpeg decode as the cover art and the same mosaic draw — the only
 * differences are that the JPEG comes from a whole file rather than an ID3 frame, and the
 * downsample preserves aspect ratio into a larger buffer instead of squashing to a square.
 *
 * JPEG only, like the covers: libjpeg is what we have, so a PNG or BMP is reported unsupported
 * rather than shown wrong.
 */
int  ki_photo_load(const char *path);   /* decode `path` into the photo buffer; 1 ok, 0 fail */
int  ki_photo_have(void);
void ki_photo_draw(void);               /* mosaic, aspect-fit and centred on the whole screen */
const char *ki_photo_status(void);
int  ki_photo_frame(unsigned int *dst);   /* full resolution into a 480x272 frame image; 0 = none */

#endif
