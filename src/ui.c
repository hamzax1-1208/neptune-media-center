#include <pspkernel.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspge.h>
#include <intraFont.h>
#include <stdio.h>

#include "ui.h"
#include "cp932.h"
#include "pmcpack.h"

#include <string.h>

/* A full-screen picture the CPU copies into the frame before the GPU draws on it, used in place
 * of the clear when a frame is begun with the matching colour. This is how the PMC theme's real
 * background reaches the screen: the same direct-to-VRAM route the video frames take, since
 * textured sprites do not show on this panel. */
static const unsigned int *g_backdrop;
static unsigned int        g_backdrop_key;
static int                 g_frame_backdrop;

#define SCR_W 480
#define SCR_H 272
#define BUF_W 512          /* the framebuffer is 512 wide even though 480 is shown */

/* The two framebuffers, as offsets from the eDRAM base — the same two ui_init hands to
 * sceGuDrawBuffer / sceGuDispBuffer. ui_backbuffer resolves these against the eDRAM base at
 * runtime so video CSC can write to the buffer that is about to be shown. */
#define FB_DRAW 0x00000
#define FB_DISP 0x88000

static unsigned int __attribute__((aligned(16))) g_list[262144];

/* Which framebuffer is currently the back (draw) buffer, toggled by ui_end's swap. Starts at
 * FB_DRAW because ui_init draws there first. */
static unsigned int g_draw_off = FB_DRAW;
static void        *g_edram;

static intraFont *g_ltn;   /* Latin — carries the ASCII */
static intraFont *g_jpn;   /* Japanese — the fallback for everything else */

void ui_init(void)
{
    /* The eDRAM base — framebuffer offsets are relative to it, and video CSC needs the absolute
     * pointer. Fetched once; it does not move. */
    g_edram = sceGeEdramGetAddr();
    g_draw_off = FB_DRAW;

    sceGuInit();
    sceGuStart(GU_DIRECT, g_list);

    sceGuDrawBuffer(GU_PSM_8888, (void *)0, BUF_W);
    sceGuDispBuffer(SCR_W, SCR_H, (void *)0x88000, BUF_W);
    sceGuDepthBuffer((void *)0x110000, BUF_W);

    sceGuOffset(2048 - (SCR_W / 2), 2048 - (SCR_H / 2));
    sceGuViewport(2048, 2048, SCR_W, SCR_H);
    sceGuDepthRange(65535, 0);

    /* This block matches libintrafont's own samples/libraries/psp_window.c exactly. Note what
     * is NOT here: sceGuEnable(GU_TEXTURE_2D). intraFont owns the texture state and binds its
     * glyph atlas per draw; the sample never touches it, so neither do we. */
    sceGuScissor(0, 0, SCR_W, SCR_H);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuDepthFunc(GU_GEQUAL);
    sceGuEnable(GU_DEPTH_TEST);
    sceGuFrontFace(GU_CW);
    sceGuShadeModel(GU_SMOOTH);
    sceGuEnable(GU_CULL_FACE);
    sceGuEnable(GU_CLIP_PLANES);

    /* Glyphs are alpha-blended out of a 4-bit paletted atlas; without this they would arrive
     * as opaque blocks. */
    sceGuEnable(GU_BLEND);
    sceGuBlendFunc(GU_ADD, GU_SRC_ALPHA, GU_ONE_MINUS_SRC_ALPHA, 0, 0);

    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

/* The Latin faces are ltn0..ltn15 — different weights and styles, and which index is which is
 * not something to take on faith. Try the usual sans first and fall back down the list, then
 * say which one actually loaded.
 */
static const char *const LTN[] = {
    "flash0:/font/ltn8.pgf",
    "flash0:/font/ltn0.pgf",
    "flash0:/font/ltn4.pgf",
    NULL,
};

static const char *g_ltn_path = "(none)";

const char *ui_ltn_path(void) { return g_ltn_path; }
int ui_fonts_ok(void) { return g_ltn && g_jpn; }

void ui_font_stats(int which, int *n_chars, int *texw, int *texh, int *adv, int *has_tex)
{
    intraFont *f = which ? g_jpn : g_ltn;
    if (!f) { *n_chars = *texw = *texh = *adv = *has_tex = -1; return; }

    *n_chars = (int)f->n_chars;
    *texw    = (int)f->texWidth;
    *texh    = (int)f->texHeight;
    *adv     = (int)f->advancex;   /* quarterpixels */
    *has_tex = f->texture ? 1 : 0;
}

int ui_measure(const char *s)
{
    if (!g_ltn) return -1;
    return (int)intraFontMeasureText(g_ltn, s);
}

int ui_fonts(const char **why)
{
    /* Documented as "returns 1 on success" — so this test is the right way round. */
    if (intraFontInit() != 1) { *why = "intraFontInit did not return 1"; return -1; }

    /* Options 0 — NO encoding flag. Measured on hardware:
     *
     *     ltn8  opt=0     chars 324   w("Hello") = 33
     *     ltn8  opt=SJIS  chars 324   w("Hello") = 0
     *     jpn0  opt=0     chars 9778  w("Hello") = 43
     *     jpn0  opt=SJIS  chars 9778  w("Hello") = 0
     *
     * Same file, same glyph count, same atlas — the encoding flag alone takes it to zero, and
     * it kills plain ASCII too. libccc reads its codepage tables from flash0:/vsh/etc/cptbl.dat
     * (LZR-compressed) into pointers that live in bss; nothing here ever triggered that load,
     * so every lookup hit a null table and returned nothing.
     *
     * So: load raw, and do the Shift-JIS conversion explicitly in ui_text where it can fail
     * visibly instead of silently. Matches the upstream sample, which also loads its Latin
     * faces with 0.
     */
    /* CACHE_* is not an encoding bit — the encoding lives up at 0x00010000*CCC_CPxxx, so these
     * cannot resurrect the width-zeroing bug above. They fix a different one.
     *
     * The 256x256 we measured is not "the font's atlas", which is how I read it for hours. It is
     * a CACHE, and the header is explicit: the default holds "about 100 chars". ltn8 has 324
     * glyphs and jpn0 has 9778. One screen of this card's track list is five rows of kanji, every
     * glyph distinct — well past 100 — so glyphs get evicted and re-uploaded while quads already
     * queued in the display list still reference them. That is what the artifacting is.
     *
     * ltn8: CACHE_ALL, all 324 glyphs baked at load into a 512x512. It never evicts again.
     * jpn0: CACHE_LARGE only. 9778 glyphs do not fit in any texture the PSP will hold, so it
     *       still evicts — but from ~100 slots to ~400, which covers a screenful of kanji
     *       instead of a fifth of one. CACHE_ALL here would try to bake 9778 glyphs at load and
     *       fail slowly.
     */
    for (int i = 0; LTN[i] && !g_ltn; i++)
        if ((g_ltn = intraFontLoad(LTN[i], INTRAFONT_CACHE_ALL)) != 0)
            g_ltn_path = LTN[i];

    if (!g_ltn) { *why = "no ltn*.pgf in flash0:/font/"; return -1; }

    /* The kana and kanji live here — 9778 glyphs, measured. 60 of the names on this card need
     * it. */
    g_jpn = intraFontLoad("flash0:/font/jpn0.pgf", INTRAFONT_CACHE_LARGE);
    if (!g_jpn) { *why = "flash0:/font/jpn0.pgf would not load"; return -1; }

    /* Latin draws, Japanese covers what Latin lacks. One print call handles a name that is
     * half ASCII and half kana — which is exactly what "02. ラストリモート ～ Type A
     * Personality" is.
     */
    intraFontSetAltFont(g_ltn, g_jpn);

    /* NOTHING calls intraFontSetEncoding here, and that absence is the whole fix.
     *
     * The previous build loaded both fonts with options 0 — correct — and then set the SJIS
     * encoding at runtime anyway, twice, in two leftover blocks I never deleted. The hardware
     * printed the contradiction plainly: the live font measured width("Hello") = 0 while the
     * probe, loading the same ltn8.pgf with opt=0 and touching nothing else, measured 33.
     * Same file, same boot, two answers. The load option was never the problem; setting the
     * encoding afterwards does exactly the same damage, because both roads end at the same
     * dead libccc.
     *
     * Encoding is not intraFont's job now. ui_text converts explicitly and prints UCS-2.
     */
    *why = NULL;
    return 0;
}

void ui_set_backdrop(const unsigned int *img, unsigned int key)
{
    g_backdrop = img;
    g_backdrop_key = key;
}

int ui_backdrop_on(void) { return g_frame_backdrop; }

#ifdef KI_EMU
/* Emulator test builds: PPSSPP never shows what the CPU writes into VRAM (it draws the GPU's
 * frames on the host), so here the picture goes to the GPU as a texture instead, in 64-pixel
 * strips. Textured sprites draw in PPSSPP; on Hamza's PSP they do not, which is why the real
 * build copies the picture in below. Same picture either way. */
void ui_begin_image(const unsigned int *img)
{
    struct V { unsigned short u, v; short x, y, z; };
    sceKernelDcacheWritebackRange((void *)img, SCR_W * SCR_H * 4);
    g_frame_backdrop = 0;
    sceGuStart(GU_DIRECT, g_list);
    sceGuClearColor(0xFF000000);
    sceGuClearDepth(0);
    sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);
    sceGuScissor(0, 0, SCR_W, SCR_H);
    sceGuEnable(GU_TEXTURE_2D);
    sceGuTexMode(GU_PSM_8888, 0, 0, 0);
    sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGBA);   /* alpha from the picture (opaque): blending is on */
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    for (int x0 = 0; x0 < SCR_W; x0 += 64)
    {
        int w = SCR_W - x0 < 64 ? SCR_W - x0 : 64;
        sceGuTexImage(0, 64, 512, SCR_W, img + x0);
        sceGuTexFlush();
        struct V *v = (struct V *)sceGuGetMemory(2 * sizeof(struct V));
        v[0].u = 0;                   v[0].v = 0;                     v[0].x = (short)x0;       v[0].y = 0;             v[0].z = 0;
        v[1].u = (unsigned short)w;   v[1].v = (unsigned short)SCR_H; v[1].x = (short)(x0 + w); v[1].y = (short)SCR_H; v[1].z = 0;
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
    }
    sceGuDisable(GU_TEXTURE_2D);
}
#else
void ui_begin_image(const unsigned int *img)
{
    /* Through the cache (fast), then written back, so nothing is still sitting in the data cache
     * when the GPU reads the buffer. 480 visible columns of the 512-wide buffer. */
    unsigned int *d = (unsigned int *)ui_backbuffer();
    for (int y = 0; y < SCR_H; y++)
        memcpy(d + y * BUF_W, img + y * SCR_W, SCR_W * 4);
    sceKernelDcacheWritebackRange(d, BUF_W * SCR_H * 4);
    ui_begin_noclear();
    sceGuScissor(0, 0, SCR_W, SCR_H);
    g_frame_backdrop = 1;
}
#endif

void ui_begin(unsigned int clear_abgr)
{
    if (g_backdrop && clear_abgr == g_backdrop_key) { ui_begin_image(g_backdrop); return; }
    g_frame_backdrop = 0;
    sceGuStart(GU_DIRECT, g_list);
    sceGuClearColor(clear_abgr);
    /* Depth test is on (as in the sample), so the depth buffer has to be cleared with the
     * colour or the second frame tests against last frame's leftovers. */
    sceGuClearDepth(0);
    sceGuClear(GU_COLOR_BUFFER_BIT | GU_DEPTH_BUFFER_BIT);

    /* Reset the clip every frame rather than trusting each screen to undo its own. A scissor
     * left set from the previous frame is invisible until the one screen that needed no clip
     * comes up blank. */
    sceGuScissor(0, 0, SCR_W, SCR_H);
}

void ui_begin_noclear(void)
{
    sceGuStart(GU_DIRECT, g_list);

    /* Depth only — the colour buffer already holds the video frame that CSC wrote, and clearing
     * it would blank the frame under the overlay. Depth still has to clear or the overlay's z=0
     * geometry tests against the previous frame's depth. */
    sceGuClearDepth(0);
    sceGuClear(GU_DEPTH_BUFFER_BIT);

    sceGuScissor(0, 0, SCR_W, SCR_H);
}

void *ui_backbuffer(void)
{
    return (void *)((char *)g_edram + g_draw_off);
}

int ui_backbuffer_stride(void)
{
    return BUF_W;
}

void ui_clip(int x, int y, int w, int h)
{
    /* Genuinely (x, y, WIDTH, HEIGHT), despite every sample on earth passing (0,0,480,272) —
     * which is identical under a w/h or an x2/y2 reading and so proves nothing either way.
     * Settled by disassembling it: it computes `x2 = x + w - 1; y2 = y + h - 1`, so the header
     * is right and the "it really takes corners" folklore is wrong. Pass straight through. */
    sceGuScissor(x, y, w, h);
}

unsigned int ui_fade(unsigned int abgr, float a)
{
    if (a <= 0.0f) return abgr & 0x00FFFFFF;
    if (a >= 1.0f) return abgr;

    unsigned int al = (unsigned int)((float)((abgr >> 24) & 0xFF) * a);
    return (abgr & 0x00FFFFFF) | (al << 24);
}

/* A plain untextured rectangle. Exists to tell two failures apart: if this draws and the text
 * does not, the GU pipeline is fine and intraFont is the problem; if neither draws, the 2D
 * setup is wrong and the font is a red herring. Guessing between those is how a blue screen
 * stays blue for an hour.
 */
void ui_rect(int x, int y, int w, int h, unsigned int abgr)
{
    struct V { unsigned int c; short x, y, z; };
    struct V *v = (struct V *)sceGuGetMemory(2 * sizeof(struct V));

    v[0].c = abgr; v[0].x = (short)x;       v[0].y = (short)y;       v[0].z = 0;
    v[1].c = abgr; v[1].x = (short)(x + w); v[1].y = (short)(y + h); v[1].z = 0;

    /* Left disabled afterwards on purpose: intraFont turns texturing on itself when it binds
     * its glyph atlas. Re-enabling it here would leave GU_TEXTURE_2D on with no texture bound. */
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, v);
}

void ui_arrow(int cx, int cy, int half, int dir, unsigned int abgr)
{
    struct V { unsigned int c; short x, y, z; };
    struct V *v = (struct V *)sceGuGetMemory(3 * sizeof(struct V));

    short tip  = (short)(dir > 0 ? cx + half : cx - half);
    short back = (short)(dir > 0 ? cx - half : cx + half);

    v[0].c = abgr; v[0].x = tip;  v[0].y = (short)cy;          v[0].z = 0;
    v[1].c = abgr; v[1].x = back; v[1].y = (short)(cy - half); v[1].z = 0;
    v[2].c = abgr; v[2].x = back; v[2].y = (short)(cy + half); v[2].z = 0;

    sceGuDisable(GU_TEXTURE_2D);
    /* Winding flips with dir, so culling would eat one of the two arrows and leave the other —
     * which reads as a layout bug, not a state bug, and would cost an hour. */
    sceGuDisable(GU_CULL_FACE);
    sceGuDrawArray(GU_TRIANGLES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 3, 0, v);
    sceGuEnable(GU_CULL_FACE);
}

/* PMC's browse background: light blue at the top, deeper toward the bottom.
 *
 * Two smooth-shaded triangles, not a stack of flat strips — sceGuShadeModel(GU_SMOOTH) is
 * already set in ui_init, so the hardware interpolates the corner colours for free and there is
 * no banding to trade against fill rate.
 *
 * Culling is switched off around the draw rather than reasoned about. GU_CULL_FACE with
 * GU_CW front faces is live for everything else, and a triangle strip's winding alternates by
 * construction — so one of the two triangles is going to be wound the "wrong" way whatever I
 * pick. Guessing which would mean a screen that is half background, and I have spent enough of
 * tonight inferring GU state from a blank display.
 */
void ui_rect_grad(int x, int y, int w, int h, unsigned int top_abgr, unsigned int bot_abgr)
{
    struct V { unsigned int c; short x, y, z; };
    struct V *v = (struct V *)sceGuGetMemory(4 * sizeof(struct V));

    v[0].c = top_abgr; v[0].x = (short)x;       v[0].y = (short)y;       v[0].z = 0;
    v[1].c = top_abgr; v[1].x = (short)(x + w); v[1].y = (short)y;       v[1].z = 0;
    v[2].c = bot_abgr; v[2].x = (short)x;       v[2].y = (short)(y + h); v[2].z = 0;
    v[3].c = bot_abgr; v[3].x = (short)(x + w); v[3].y = (short)(y + h); v[3].z = 0;

    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_CULL_FACE);
    sceGuDrawArray(GU_TRIANGLE_STRIP, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 4, 0, v);
    sceGuEnable(GU_CULL_FACE);
}

void ui_gradient(unsigned int top_abgr, unsigned int bot_abgr)
{
    ui_rect_grad(0, 0, SCR_W, SCR_H, top_abgr, bot_abgr);
}

/* Same quad, a colour per corner. The strip is two triangles split along the top-right to
 * bottom-left diagonal, so this is not a true bilinear blend — close enough for a soft
 * background, and the same vertex format ui_rect_grad already proved on the panel. */
void ui_rect_grad4(int x, int y, int w, int h, unsigned int tl, unsigned int tr,
                   unsigned int bl, unsigned int br)
{
    struct V { unsigned int c; short x, y, z; };
    struct V *v = (struct V *)sceGuGetMemory(4 * sizeof(struct V));

    v[0].c = tl; v[0].x = (short)x;       v[0].y = (short)y;       v[0].z = 0;
    v[1].c = tr; v[1].x = (short)(x + w); v[1].y = (short)y;       v[1].z = 0;
    v[2].c = bl; v[2].x = (short)x;       v[2].y = (short)(y + h); v[2].z = 0;
    v[3].c = br; v[3].x = (short)(x + w); v[3].y = (short)(y + h); v[3].z = 0;

    sceGuDisable(GU_TEXTURE_2D);
    sceGuDisable(GU_CULL_FACE);
    sceGuDrawArray(GU_TRIANGLE_STRIP, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 4, 0, v);
    sceGuEnable(GU_CULL_FACE);
}

void ui_gradient4(unsigned int tl, unsigned int tr, unsigned int bl, unsigned int br)
{
    ui_rect_grad4(0, 0, SCR_W, SCR_H, tl, tr, bl, br);
}

/* Characters that came out of ki_cp932_to_ucs2 as substitutions. Non-zero means the card holds
 * a byte sequence CP932 has no character for — reported rather than left to look like a font
 * problem later. */
static int g_conv_fails;
int ui_conv_fails(void) { return g_conv_fails; }

int ui_measure_ucs2(const unsigned short *s)
{
    if (!g_ltn) return -1;
    return (int)intraFontMeasureTextUCS2(g_ltn, s);
}

/* Style is per-font and the alt font inherits NOTHING — intraFont->size, ->color and
 * ->shadowColor are all fields on the struct (header line 167) and altFont is just a pointer to
 * another one of those. Hardware showed it plainly: on one line, "02." drew at 0.8 and
 * "ラストリモート" drew at 1.0 right beside it. Both fonts, every time, or a name that switches
 * script mid-word switches size mid-word too.
 *
 * Signature order is (size, color, shadowColor, angle, options). The header's own doc comment
 * lists color/angle/shadowColor in a different order than the declaration — follow the
 * declaration, which is what the compiler binds to. Believing the prose would silently pass a
 * shadow colour as a rotation angle.
 */
static void style(unsigned int col, float size, float angle)
{
    intraFontSetStyle(g_ltn, size, col, UI_SHADOW, angle, INTRAFONT_ALIGN_LEFT);
    if (g_jpn)
        intraFontSetStyle(g_jpn, size, col, UI_SHADOW, angle, INTRAFONT_ALIGN_LEFT);
}

/* Shift-JIS in, UCS-2 out, counting substitutions on the way through.
 *
 * No intraFontActivate: INTRAFONT_ACTIVE means "the atlas is already bound, skip the upload" —
 * the opposite of what the name suggests — and the upstream sample never calls it.
 *
 * One path, not two. The old code converted with libccc and kept intraFontPrint as a fallback
 * "in case conversion is unavailable" — but libccc doesn't fail, it lies: with no cptbl.dat it
 * returned 3 units of 0000 for ラスト. The fallback never fired, and three NUL glyphs drew as
 * nothing. A fallback guarded by a return code that cannot report failure is not a fallback.
 *
 * ki_cp932_to_ucs2 carries ASCII through arithmetic rather than the table, so this path cannot
 * lose the Latin UI even if every kanji in the table were wrong.
 */
static int prep(const char *sjis, unsigned short *buf)
{
    int bad = 0;
    int n = ki_cp932_to_ucs2(sjis, buf, KI_TEXT_MAX, &bad);
    g_conv_fails += bad;
    return n;
}

float ui_text_ex(float x, float y, unsigned int col, float size, float angle, const char *sjis)
{
    /* Large ASCII text goes to the PMC theme's Segoe Light when the theme is on (pmcpack.h says
     * exactly which); everything else, and all of it when the theme is off, stays here. */
    float end;
    if (pk_text(x, y, col, size, angle, sjis, &end)) return end;

    if (!g_ltn) return x;

    style(col, size, angle);

    unsigned short buf[KI_TEXT_MAX];
    prep(sjis, buf);
    return intraFontPrintUCS2(g_ltn, x, y, buf);
}

void ui_text(float x, float y, unsigned int col, const char *sjis)
{
    ui_text_ex(x, y, col, UI_SIZE, 0.0f, sjis);
}

float ui_width(const char *sjis, float size)
{
    float pw;
    if (pk_width(sjis, size, &pw)) return pw;

    if (!g_ltn) return 0.0f;

    style(UI_WHITE, size, 0.0f);

    unsigned short buf[KI_TEXT_MAX];
    prep(sjis, buf);
    return intraFontMeasureTextUCS2(g_ltn, buf);
}

float ui_width_ucs2(const unsigned short *s, float size)
{
    if (!g_ltn || !s) return 0.0f;
    style(UI_WHITE, size, 0.0f);
    return intraFontMeasureTextUCS2(g_ltn, s);
}

/* The clipping half, once, taking UCS-2 — both public entry points converge here so the
 * ellipsis logic exists in one place. */
static void clip_ucs2(float x, float y, float maxw, const unsigned short *buf, int n)
{
    if (intraFontMeasureTextUCS2(g_ltn, buf) <= maxw)
    {
        intraFontPrintUCS2(g_ltn, x, y, buf);
        return;
    }

    unsigned short dots[4] = { '.', '.', '.', 0 };
    float dotw = intraFontMeasureTextUCS2(g_ltn, dots);

    /* Binary search rather than walking back one glyph at a time: MeasureTextUCS2Ex is O(k), so
     * a linear scan over a 60-char fansub name is O(n^2) per row, per frame, on a 333MHz MIPS.
     * Six measurements instead of sixty. */
    int lo = 0, hi = n;
    while (lo < hi)
    {
        int mid = (lo + hi + 1) / 2;
        if (intraFontMeasureTextUCS2Ex(g_ltn, buf, mid) + dotw <= maxw) lo = mid;
        else                                                            hi = mid - 1;
    }

    float ex = intraFontPrintUCS2Ex(g_ltn, x, y, buf, lo);
    intraFontPrintUCS2(g_ltn, ex, y, dots);
}

/* Filenames: CP932 in, because that is what sceIoDread gives us. */
void ui_text_clip(float x, float y, float maxw, unsigned int col, float size, const char *sjis)
{
    if (!g_ltn) return;

    style(col, size, 0.0f);

    unsigned short buf[KI_TEXT_MAX];
    int n = prep(sjis, buf);
    clip_ucs2(x, y, maxw, buf, n);
}

/* Tags: already UCS-2, and deliberately never near the CP932 table. An ID3 frame is Latin-1,
 * UTF-16 or UTF-8 — pushing it through a Shift-JIS converter would mangle everything CP932 has
 * no room for, which is most of Europe. */
void ui_text_clip_ucs2(float x, float y, float maxw, unsigned int col, float size,
                       const unsigned short *s)
{
    if (!g_ltn || !s || !s[0]) return;

    style(col, size, 0.0f);

    int n = 0;
    while (s[n] && n < KI_TEXT_MAX - 1) n++;
    clip_ucs2(x, y, maxw, s, n);
}

/* Display "brightness": a translucent black sheet over the whole frame, drawn last so it dims
 * everything including video. 0 = off (full brightness). Real dimming without touching the PSP's
 * backlight hardware, which the SDK doesn't cleanly expose. Set from the Display setting. */
static int g_ui_dim;
void ui_set_dim(int level) { g_ui_dim = level < 0 ? 0 : (level > 3 ? 3 : level); }

static void (*g_frame_hook)(void);
void ui_set_frame_hook(void (*fn)(void)) { g_frame_hook = fn; }

void ui_end(void)
{
    if (g_frame_hook) g_frame_hook();

    if (g_ui_dim > 0)
    {
        static const unsigned char A[4] = { 0, 70, 130, 185 };   /* alpha per level */
        ui_rect(0, 0, SCR_W, SCR_H, (unsigned int)A[g_ui_dim] << 24);
    }

    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuSwapBuffers();

    /* The swap just made the old display buffer the new draw buffer. Track it so ui_backbuffer
     * keeps naming the buffer the NEXT frame draws into — which is where video CSC must write. */
    g_draw_off = (g_draw_off == FB_DRAW) ? FB_DISP : FB_DRAW;
}

void ui_shutdown(void)
{
    if (g_jpn) intraFontUnload(g_jpn);
    if (g_ltn) intraFontUnload(g_ltn);
    intraFontShutdown();
    sceGuTerm();
}
