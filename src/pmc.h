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
 * Photographs of a compressed video, shot off a PSP screen. They carry layout and idiom
 * faithfully; they do not carry pixels. Treat every value here as a starting point.
 */

/* Vertical gradient, light at top -> deep at bottom. */
#define PMC_BG_TOP   0xFFF0C896   /* rgb(150,200,240) */
#define PMC_BG_BOT   0xFF963C14   /* rgb( 20, 60,150) */

/* Now Playing is "noticeably lighter and greyer" than the browse screens — in PMC it takes its
 * cast from the album art. We have no art yet, so it is simply desaturated toward grey rather
 * than tinted from something that does not exist. */
#define PMC_NP_TOP   0xFFE8D8C8   /* rgb(200,216,232) */
#define PMC_NP_BOT   0xFF9C7050   /* rgb( 80,112,156) */
#define PMC_TRACK    0xFFE0A060   /* progress bar trough */

/* The inversion that makes PMC look like PMC: dark blue titles ON light blue, white bold body.
 * Most UIs do the opposite. Worth keeping. */
#define PMC_TITLE    0xFF602810   /* rgb( 16, 40, 96) dark blue */

/* The pivot strip sits on a band lighter than the body beneath it — visible in every browse
 * photo, and what stops the pivot from floating over the rows. */
#define PMC_PIVOT_BAND 0xFFF8D8A8   /* rgb(168,216,248) */
#define PMC_BODY     0xFFFFFFFF   /* white, the title line of a row */
#define PMC_SUB      0xFFF0D7BE   /* rgb(190,215,240) the second line: artist / date / folder */

/* Selected: a flat green bar. Full-width in lists; tight around the text on the start screen.
 * The reference says the title goes *white* on the gel, so that is what happens — my instinct
 * says white-on-green is weak contrast, but the reference is an observation and the instinct is
 * a guess, and tonight has been very clear about which of those to trust. Correct it against
 * the photo, not against the instinct. */
#define PMC_GEL      0xFF32C88C   /* rgb(140,200, 50) */

/* The visualiser. Bars grade from the gel green at the base to a paler tint at the tip, with a
 * near-white marker riding the peak — a flat bar is most of why a spectrum looks cheap. */
#define PMC_VIZ_LO   0xFF32C88C   /* rgb(140,200, 50) — the gel, at the base */
#define PMC_VIZ_HI   0xFF78F0C8   /* rgb(200,240,120) — paler, at the tip */
#define PMC_VIZ_PK   0xFFC8FFE6   /* rgb(230,255,200) — the peak marker */

/* Watermark, rotated 90 degrees down an edge. Faint white on browse screens; on the start
 * screen it is "start" down the LEFT in a blue slightly darker than the background. */
#define PMC_WM       0x50FFFFFF
#define PMC_WM_START 0xC08C4619   /* rgb( 25, 70,140) */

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
