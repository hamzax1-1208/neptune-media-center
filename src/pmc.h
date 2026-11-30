#ifndef KIYOMI_PMC_H
#define KIYOMI_PMC_H

#include "scan.h"   /* KiEntry is a typedef over an anonymous struct — no tag to forward-declare */

/* The Portable Media Center screens, per docs/pmc-reference.md — which is built from photographs
 * and marks its own gaps. Where that file says "do not invent answers to these", this one does
 * not: the type sizes and gradient stops below are first guesses to be corrected against the
 * hardware, and they say so at the point of definition.
 *
 * PMC is a navigation redesign, not a shrunken MCE: modes go in a horizontal pivot bar at the
 * top, content gets the full width, and the watermark runs rotated down the right edge.
 */

/* ---- Palette (ABGR: 0xAABBGGRR) -------------------------------------------------------------
 *
 * Since 1.85 the values marked MEASURED are read out of real Portable Media Center firmware
 * (Samsung YH-999, the 2004 release): either sampled from the theme's own bitmaps or taken from
 * its colour table. The photographs carried layout and idiom; these carry the pixels. Values not
 * marked MEASURED are still this project's own choices.
 */

/* MEASURED: the theme's 320x240 background bitmap. It is a DIAGONAL gradient, lightest at the
 * top-left and deepest at the bottom-right, not the top-to-bottom one the photos suggested. These
 * are its four corner pixels; pmc_bg() below draws it. */
#define PMC_BG_TL    0xFFDE9C4A   /* #4A9CDE */
#define PMC_BG_TR    0xFFA46229   /* #2962A4 */
#define PMC_BG_BL    0xFFC57B31   /* #317BC5 */
#define PMC_BG_BR    0xFF9C5220   /* #20529C */
/* When the PMC theme pack is on, the frame already started from the theme's real background
 * (ui_begin copied it in), so the gradient that approximates it is skipped. */
#define pmc_bg()     do { if (!ui_backdrop_on()) \
                         ui_gradient4(PMC_BG_TL, PMC_BG_TR, PMC_BG_BL, PMC_BG_BR); } while (0)

/* MEASURED: the same bitmap's top-row and bottom-row averages, for the places that want one
 * representative light or deep background colour (clears, fades). */
#define PMC_BG_TOP   0xFFCD873C   /* #3C87CD */
#define PMC_BG_BOT   0xFFA55D26   /* #265DA5 */

/* Now Playing is "noticeably lighter and greyer" than the browse screens — in PMC it takes its
 * cast from the album art. We have no art yet, so it is simply desaturated toward grey rather
 * than tinted from something that does not exist. */
#define PMC_NP_TOP   0xFFE8D8C8   /* rgb(200,216,232) */
#define PMC_NP_BOT   0xFF9C7050   /* rgb( 80,112,156) */
#define PMC_TRACK    0xFFE0A060   /* progress bar trough */

/* The inversion that makes PMC look like PMC: dark blue titles ON light blue, white bold body.
 * Most UIs do the opposite. Worth keeping. */
/* MEASURED value, inferred role: #214C86 is the theme colour table's dark blue (it fills six of
 * the 41 entries). That it is the title colour is read off the photos, not off the shell code. */
#define PMC_TITLE    0xFF864C21   /* #214C86 dark blue */

/* The pivot strip sits on a band lighter than the body beneath it — visible in every browse
 * photo, and what stops the pivot from floating over the rows.
 * MEASURED: the theme's 320x80 header band bitmap, a LEFT-to-RIGHT gradient. PMC_PIVOT_BAND is
 * its average, for anything that needs the band as a single colour. */
#define PMC_BAND_L   0xFFF6DEB4   /* #B4DEF6 */
#define PMC_BAND_R   0xFFE6B473   /* #73B4E6 */
#define PMC_PIVOT_BAND 0xFFEDC799 /* #99C7ED */
#define pmc_band(h)  ui_rect_grad4(0, 0, 480, (h), PMC_BAND_L, PMC_BAND_R, PMC_BAND_L, PMC_BAND_R)
#define PMC_BODY     0xFFFFFFFF   /* white, the title line of a row */
/* MEASURED value, inferred role: #C8E3FC is the colour table's pale blue. */
#define PMC_SUB      0xFFFCE3C8   /* #C8E3FC the second line: artist / date / folder */

/* Selected: a flat green bar. Full-width in lists; tight around the text on the start screen.
 * The reference says the title goes *white* on the gel, so that is what happens — my instinct
 * says white-on-green is weak contrast, but the reference is an observation and the instinct is
 * a guess, and tonight has been very clear about which of those to trust. Correct it against
 * the photo, not against the instinct.
 *
 * MEASURED: the theme's 265x19 selection bar bitmap is a flat #22A73E — a deeper, bluer green
 * than the yellow-green the photos led to. White on it reads well, so the instinct was wrong. */
#define PMC_GEL      0xFF3EA722   /* #22A73E */

/* The visualiser. Bars grade from the gel green at the base to a paler tint at the tip, with a
 * near-white marker riding the peak — a flat bar is most of why a spectrum looks cheap. PMC had
 * no such screen: the base is the measured gel, the two tints are this project's own. */
#define PMC_VIZ_LO   0xFF3EA722   /* #22A73E — the gel, at the base */
#define PMC_VIZ_HI   0xFF9AE08C   /* #8CE09A — paler, at the tip */
#define PMC_VIZ_PK   0xFFDCFFD6   /* #D6FFDC — the peak marker */

/* Watermark, rotated 90 degrees down an edge. Faint white on browse screens; on the start
 * screen it is "start" down the LEFT in a blue slightly darker than the background.
 * MEASURED value, inferred role: #2B65A7 is the colour table's blue just below the background's
 * average (#3172B8), which is what "slightly darker than the background" describes. */
#define PMC_WM       0x50FFFFFF
#define PMC_WM_START 0xFFA7652B   /* #2B65A7 */

/* ---- Type ---------------------------------------------------------------------------------
 * Sizes are unmeasurable from the photos. These are chosen to fit 480x272 and to be legible on
 * the panel, then corrected by looking at it. */
/* Now measured off the photos rather than invented — as far as photos of a video on a handheld
 * allow. PMC is 320x240 at roughly 114dpi; the PSP is 480x272 at roughly 128dpi. Similar
 * physical size, similar dpi, so type stays at roughly PMC's PIXEL size rather than being scaled
 * up to fill 480. The extra width is room, not magnification. */
#define PMC_SZ_START 1.00f   /* start screen entries */
#define PMC_SZ_PIVOT 1.00f   /* the CURRENT pivot entry — visibly larger than its neighbours */
#define PMC_SZ_PIVOT_N 0.72f /* the neighbours */
#define PMC_SZ_ROW   0.75f   /* row title */
#define PMC_SZ_SUB   0.65f   /* row second line */

/* "start" runs about 40% of the screen height in the photo and sits immediately left of the
 * entries. That — not spreading the entries out — is what fills the start screen: at 1.10 it was
 * a faint smudge, the left half read as empty, and the four entries looked like they were
 * floating in it.
 *
 * At this size the glyphs are magnified: PGF glyphs are bitmaps baked into intraFont's cache at
 * their native size, and `size` only scales the quads. Anything over ~1.0 is a magnified bitmap
 * and will look soft. PMC's watermark is genuinely this big, so softness is the price of the
 * design rather than a bug to chase.
 */
#define PMC_SZ_WM_START 2.00f
#define PMC_SZ_WM       1.60f

/* Runs the whole UI: start screen -> browse -> settings. Returns when the user backs out of the
 * start screen.
 *
 * Borrows the caller's entry array rather than owning one: KiEntry is 644 bytes and a second
 * 2048-slot buffer would put 1.3MB in bss for no reason on a 32MB machine.
 */
void pmc_run(KiEntry *items, int capacity);

#endif
