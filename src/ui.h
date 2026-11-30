#ifndef KIYOMI_UI_H
#define KIYOMI_UI_H

/* Colours are ABGR on the PSP (0xAABBGGRR), not the ARGB you are used to. Get this backwards
 * and everything is orange. */
#define UI_WHITE  0xFFFFFFFF
#define UI_DIM    0xFFE0C8A0   /* pale blue in ABGR: R=A0 G=C8 B=E0 */
#define UI_SHADOW 0x80000000

/* One definition, applied to BOTH fonts. intraFont->size is per-font and the alt font inherits
 * nothing, so a literal written in one place and forgotten in the other is exactly how the
 * first render came out with 0.8 Latin and 1.0 kana on the same line. */
#define UI_SIZE   0.8f

/* Loads the firmware's own fonts out of flash0:/font/ — Latin for the ASCII, Japanese as the
 * fallback for everything else. Returns 0 on success; on failure `why` names the step.
 *
 * Call this BEFORE ui_init, while pspDebugScreen can still print. Font loading only parses
 * files and builds textures in RAM — it needs no GU — and doing it first means a failure can
 * be *read* instead of inferred from the colour of a blank screen.
 */
int ui_fonts(const char **why);

/* What actually loaded. Reported rather than assumed: "no red screen" is not evidence. */
const char *ui_ltn_path(void);
int ui_fonts_ok(void);

/* Reads the loaded font's own struct — it is public, so guessing is optional. Splits "the PGF
 * did not parse" from "the PGF is fine and the draw path is broken", which need opposite fixes.
 *   n_chars == 0  -> nothing was parsed out of the file
 *   has_tex == 0  -> no glyph atlas was allocated
 * All of it works without GU, so it can be printf'd.
 */
void ui_font_stats(int which, int *n_chars, int *texw, int *texh, int *adv, int *has_tex);

/* Width the font thinks a string is. 0 means it would draw nothing — the same test the
 * upstream sample uses (`if (intraFontPrint(...) == x) -> "[n/a]"`). */
int ui_measure(const char *s);

/* Same, for the path text actually takes. Also the way to ask whether a glyph exists at all:
 * measure a one-character string and see if it comes back 0. That is how the wave-dash question
 * (U+FF5E vs U+301C) gets settled by the font instead of by argument. */
int ui_measure_ucs2(const unsigned short *s);

/* Longest string ui_text will convert. Names are capped at KI_NAME_MAX bytes and Shift-JIS is
 * at worst 1 UCS-2 unit per byte, so this cannot overflow. */
#define KI_TEXT_MAX 260

/* How many characters ki_cp932_to_ucs2 had to substitute. Non-zero means the card holds bytes
 * CP932 has no character for — not a font failure. Reported, never silent. */
int ui_conv_fails(void);

/* Brings up the graphics hardware. Takes over the display, so nothing can be printed after. */
void ui_init(void);
void ui_shutdown(void);

/* Placeholder background. PMC's browse screens are a blue vertical gradient — this is flat
 * until that gets drawn properly from docs/pmc-reference.md. */
#define UI_BLUE   0xFF8A4A18   /* ABGR */
#define UI_RED    0xFF2020C0

void ui_begin(unsigned int clear_abgr);                /* start a frame, clear it, reset the clip */

/* Starts a frame WITHOUT clearing the colour buffer — only the depth buffer. For video: the frame
 * has already been colour-converted straight into the back buffer by sceMpegBaseCscVme, and a
 * colour clear would erase it before the overlay is drawn on top. Depth still clears, or the
 * overlay's z=0 quads test against last frame's leftovers. */
void ui_begin_noclear(void);

/* Absolute VRAM address of the buffer currently being drawn into — the one ui_end will next put on
 * screen. This is where sceMpegBaseCscVme colour-converts a video frame. Tracks the double-buffer
 * swap internally so it always names the back buffer. */
void *ui_backbuffer(void);

/* The back buffer's stride in pixels — the framebuffer is 512 wide though 480 shows. CSC needs
 * this as its destination width. */
int   ui_backbuffer_stride(void);

/* Restricts drawing to a rectangle — needed the moment a list scrolls smoothly, because a row
 * halfway out of the window must be cut off rather than drawn across the pivot bar above it.
 * ui_begin resets this every frame, so a forgotten reset cannot leak into the next screen. */
void ui_clip(int x, int y, int w, int h);

/* Scales a colour's alpha. ABGR, so alpha is the top byte — for crossfades. */
unsigned int ui_fade(unsigned int abgr, float a);
void ui_rect(int x, int y, int w, int h, unsigned int abgr);
void ui_end(void);                                     /* finish, sync, swap */

/* Screen dim for the Display "brightness" setting: 0 = full brightness, 1..3 = progressively
 * darker (a translucent black sheet drawn over every frame in ui_end). */
void ui_set_dim(int level);

/* Vertical gradient over the whole screen — PMC's browse background. Two triangles with smooth
 * shading, not stacked strips: the hardware interpolates for free and banding is not a thing we
 * have to trade against fill rate. */
void ui_gradient(unsigned int top_abgr, unsigned int bot_abgr);

/* A vertically-graded rectangle. Same two smooth-shaded triangles as ui_gradient, but anywhere —
 * the visualiser's bars want it, and a flat bar is most of why a spectrum looks cheap. */
void ui_rect_grad(int x, int y, int w, int h, unsigned int top_abgr, unsigned int bot_abgr);

/* The same, with a colour per corner (top-left, top-right, bottom-left, bottom-right). The real
 * PMC background is a diagonal gradient and its header band a horizontal one; two-colour vertical
 * shading cannot draw either. ui_gradient4 is the full-screen form. */
void ui_rect_grad4(int x, int y, int w, int h, unsigned int tl, unsigned int tr,
                   unsigned int bl, unsigned int br);
void ui_gradient4(unsigned int tl, unsigned int tr, unsigned int bl, unsigned int br);

/* A 480x272 RGBA picture copied into the frame by the CPU instead of clearing it. Once set, any
 * ui_begin(key) frame starts from the picture; ui_backdrop_on says whether THIS frame did, so a
 * screen can skip drawing its own background over it. NULL turns it off. */
void ui_set_backdrop(const unsigned int *img, unsigned int key);
int  ui_backdrop_on(void);
void ui_begin_image(const unsigned int *img);   /* one frame from an explicit picture */

/* A function run once at the end of every frame, whichever screen drew it (power policy). */
void ui_set_frame_hook(void (*fn)(void));

/* A solid triangle pointing left (dir < 0) or right (dir > 0), centred on (cx, cy).
 *
 * Drawn rather than typed. The pivot arrows are ◄ ► (U+25C4/U+25BA) and ltn8 holds 324 glyphs —
 * whether those are among them is unestablished, and a missing glyph draws as nothing, so a
 * guess here fails silently and invisibly. Two triangles cost less than finding that out.
 */
void ui_arrow(int cx, int cy, int half, int dir, unsigned int abgr);

/* Numerals were briefly drawn here from rectangles, to escape the magnification ceiling on big
 * type. Crisp, and they looked awful — a rectilinear numeral beside real type reads as a
 * calculator. Removed rather than left lying around: the ceiling is real (see the note at the
 * track number in pmc.c) and the answer is to stay near native size, not to fake a face. */

/* Text, in increasing order of control. y is the BASELINE, not the top — intraFont draws "along
 * the baseline starting at x, y", so a box drawn around text sits above y, not below it.
 *
 * All of these style BOTH fonts. The alt font inherits nothing; see UI_SIZE. */
void  ui_text(float x, float y, unsigned int col, const char *sjis);
float ui_text_ex(float x, float y, unsigned int col, float size, float angle, const char *sjis);

/* Draws at most maxw pixels wide, ending in "..." if it had to cut. Three ASCII dots rather
 * than U+2026: ltn8 has 324 glyphs and whether an ellipsis is among them is not established,
 * and a missing glyph draws as nothing — which would make a truncated name look complete. */
void  ui_text_clip(float x, float y, float maxw, unsigned int col, float size, const char *sjis);

/* The same, for text that is ALREADY UCS-2 — ID3 tags, which arrive as Latin-1/UTF-16/UTF-8 and
 * are normalised on the way in. Filenames come from sceIoDread as CP932 and go through the
 * converter; tags never touch it. Two sources, two encodings, one internal representation. */
void  ui_text_clip_ucs2(float x, float y, float maxw, unsigned int col, float size,
                        const unsigned short *s);

/* Rendered width, in pixels, at the given size. Sets the style as a side effect — harmless,
 * since every draw sets it too. */
float ui_width(const char *sjis, float size);
float ui_width_ucs2(const unsigned short *s, float size);

#endif
