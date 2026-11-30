#ifndef KIYOMI_PMCPACK_H
#define KIYOMI_PMCPACK_H

/* The Portable Media Center theme pack: the real PMC artwork, Segoe Light and UI sounds, read at
 * start from ms0:/nmc_pmc.pak if it is there. Neptune ships none of it — the pack is built on the
 * user's PC by tools/pmc_pack.py from firmware the user downloaded — and every caller falls back
 * to Neptune's own drawing when the pack is missing or switched off.
 *
 * Everything is drawn without textures (they do not rasterise on the target panel; see art.c):
 * bitmaps and glyphs arrive pre-cut into runs of one colour, and each run is one solid sprite.
 */

#define PK_PATH "ms0:/nmc_pmc.pak"

/* Theme bitmap ids, as numbered in the theme module. */
#define PK_GEL_LIST    2     /* 265x19 selection bar, flat left end, rounded right end */
#define PK_GEL_TIGHT   501   /* 93x18 selection bar, rounded both ends (start screen) */
#define PK_BATT_WHITE  120   /* 4x2 cells of 13x20: top row levels 0-3, bottom row charging */
#define PK_STATE_WHITE 118   /* 3 cells of 15x15: play, pause, lock */
#define PK_HEADPHONES  300   /* 32x32 */

int  pk_load(void);            /* 1 if the pack loaded; safe to call once at start */
int  pk_present(void);         /* loaded, whatever the setting */
int  pk_on(void);              /* loaded AND switched on */
void pk_set_on(int on);

/* Full-screen 480x272 RGBA images (NULL when the theme is off): the background and the
 * startup picture. Shown by copying into the frame before the GPU draws — see ui_begin_image. */
const unsigned int *pk_backdrop(void);
const unsigned int *pk_splash(void);

/* The 128x128 default album art (headphones), or NULL. */
const unsigned int *pk_noart(void);
const unsigned int *pk_noart_hi(void);   /* the same at 272x272, or NULL (older pack) */

/* Draws bitmap `id` at (x, y), stretched to w x h (<= 0 keeps the native size). The left `capl`
 * and right `capr` columns keep their native width and only the middle stretches, so a rounded
 * bar end stays round at any length. Returns 0 (drawing nothing) if the theme is off or the id
 * is not in the pack, so the caller can draw its own instead. */
int  pk_img(int id, int x, int y, int w, int h, int capl, int capr);

/* Draws cell `cell` (row-major) of a strip of `cols` x `rows` equal cells, at native size. */
int  pk_cell(int id, int cols, int rows, int cell, int x, int y);
int  pk_cell_sz(int id, int cols, int rows, int cell, int x, int y, int w, int h);   /* scaled */

/* Segoe Light for Neptune's large text. Handles a string only when the theme is on, the size is
 * one the pack was built at (see PK_FACE_SIZES in tools/pmc_pack.py), the angle is 0 or +-90, and
 * every byte is printable ASCII; otherwise returns 0 and the caller uses the firmware font. */
int  pk_text(float x, float y, unsigned int abgr, float size, float angle, const char *s, float *end);
int  pk_width(const char *s, float size, float *w);

/* PMC's own faces for the 1:1 layout, by key: Segoe Light n -> PK_SEGOE(n) (n = 13, 18, 21, 36,
 * 39, 60), Tahoma 9 -> PK_TAHOMA / PK_TAHOMA_B. Already at screen size (PMC's size x 272/240).
 * Coordinates are screen pixels. The _u forms take UCS-2 (tags); all return 0, drawing nothing,
 * when the theme is off or the text has anything outside printable ASCII. */
#define PK_SEGOE(n)  (5000 + (n))
#define PK_TAHOMA    6009
#define PK_TAHOMA_B  7009
int  pk_text_key(int key, float x, float y, unsigned int abgr, float angle, const char *s, float *end);
int  pk_width_key(int key, const char *s, float *w);
int  pk_text_key_u(int key, float x, float y, unsigned int abgr, const unsigned short *u, int n, float *end);
int  pk_width_key_u(int key, const unsigned short *u, int n, float *w);
int  pk_face_px(int key);      /* the face's em in screen pixels, 0 if absent */

/* The 1:1 layout's frames: PMC's background / startup picture at 363x272, centred on black. */
const unsigned int *pk_backdrop11(void);
const unsigned int *pk_splash11(void);

/* UI sounds: PK_SND_SELECT (X), PK_SND_MOVE (cursor), PK_SND_START (startup chime). Played on a
 * normal audio channel of their own, so they mix over music. No-op when off or not loaded. */
#define PK_SND_SELECT 1
#define PK_SND_MOVE   2
#define PK_SND_START  3
void pk_sound(int which);
int  pk_sounds_on(void);
void pk_set_sounds(int on);
void pk_mute(int muted);       /* while a video plays */

void pk_shutdown(void);

#endif
