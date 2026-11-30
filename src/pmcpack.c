#include "pmcpack.h"

#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <pspaudio.h>
#include <pspgu.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

/* See pmcpack.h. The file layout is written by tools/pmc_pack.py; the two must agree. */

typedef struct { char tag[4]; unsigned off, size; } Toc;
typedef struct { unsigned short id, w, h, pad; unsigned nruns, off; } ImgHdr;
typedef struct { unsigned short y, x, len, pad; unsigned abgr; } ImgRun;
typedef struct { unsigned short s100, px; short ascent, descent;
                 unsigned short first, count; unsigned tab; } FontSize;
typedef struct { short adv16, xo, yo; unsigned char w, h; unsigned short nruns, pad;
                 unsigned runs; } Glyph;
typedef struct { unsigned char y, x, len, a; } GlyphRun;
struct V { unsigned int c; short x, y, z; };

static unsigned char *g_pak;
static unsigned       g_pak_len;
static int            g_on = 1;

static const unsigned int *g_back, *g_splash, *g_noart, *g_back11, *g_splash11, *g_noart_hi;
static const unsigned char *g_imgs, *g_font;
static const short *g_snd[4];
static int          g_snd_frames[4];

static const unsigned char *section(const char *tag, unsigned *size)
{
    unsigned n = *(const unsigned *)(g_pak + 8);
    const Toc *t = (const Toc *)(g_pak + 12);
    for (unsigned i = 0; i < n; i++)
        if (!memcmp(t[i].tag, tag, 4) && t[i].off + t[i].size <= g_pak_len)
        {
            if (size) *size = t[i].size;
            return g_pak + t[i].off;
        }
    return NULL;
}

static const unsigned int *raw_image(const char *tag, int w, int h)
{
    unsigned size = 0;
    const unsigned char *p = section(tag, &size);
    if (!p || size < 4 + (unsigned)w * h * 4) return NULL;
    if (((const unsigned short *)p)[0] != w || ((const unsigned short *)p)[1] != h) return NULL;
    return (const unsigned int *)(p + 4);     /* 64-aligned section + 4: word aligned */
}

/* ---- sounds -------------------------------------------------------------------------------- */

#define SND_BLOCK 1024
static int           g_snd_ch = -1;
static SceUID        g_snd_thread = -1, g_snd_sema = -1;
static volatile int  g_snd_req, g_snd_quit, g_snd_on = 1, g_snd_muted;
static short         g_snd_buf[SND_BLOCK * 2] __attribute__((aligned(64)));

static int sound_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    while (!g_snd_quit)
    {
        sceKernelWaitSema(g_snd_sema, 1, NULL);
        int which = g_snd_req;
        g_snd_req = 0;
        if (g_snd_quit || which < 1 || which > 3 || !g_snd[which]) continue;

        const short *s = g_snd[which];
        int left = g_snd_frames[which];
        while (left > 0 && !g_snd_quit)
        {
            if (g_snd_req) break;                       /* a newer sound cuts this one off */
            int n = left > SND_BLOCK ? SND_BLOCK : left;
            memcpy(g_snd_buf, s, (size_t)n * 4);
            if (n < SND_BLOCK) memset(g_snd_buf + n * 2, 0, (size_t)(SND_BLOCK - n) * 4);
            sceAudioOutputBlocking(g_snd_ch, 0x5000, g_snd_buf);
            s += n * 2;
            left -= n;
        }
        if (g_snd_req) sceKernelSignalSema(g_snd_sema, 1);   /* the cut-in sound plays next */
    }
    return 0;
}

static void sound_init(void)
{
    for (int i = 1; i <= 3; i++)
    {
        char tag[5] = { 'S', 'N', 'D', (char)('0' + i), 0 };
        unsigned size = 0;
        const unsigned char *p = section(tag, &size);
        if (!p || size < 4) continue;
        int frames = (int)*(const unsigned *)p;
        if (4 + (unsigned)frames * 4 > size) continue;
        g_snd[i] = (const short *)(p + 4);
        g_snd_frames[i] = frames;
    }
    g_snd_ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, SND_BLOCK, PSP_AUDIO_FORMAT_STEREO);
    if (g_snd_ch < 0) return;
    g_snd_sema = sceKernelCreateSema("nmc_uisnd", 0, 0, 1, NULL);
    g_snd_thread = sceKernelCreateThread("nmc_uisnd", sound_thread, 0x12, 0x4000, 0, NULL);
    if (g_snd_sema < 0 || g_snd_thread < 0) { sceAudioChRelease(g_snd_ch); g_snd_ch = -1; return; }
    sceKernelStartThread(g_snd_thread, 0, NULL);
}

void pk_sound(int which)
{
    if (!g_pak || !g_on || !g_snd_on || g_snd_muted || g_snd_ch < 0) return;
    if (which < 1 || which > 3 || !g_snd[which]) return;
    g_snd_req = which;
    sceKernelSignalSema(g_snd_sema, 1);
}

int  pk_sounds_on(void)     { return g_snd_on; }
void pk_set_sounds(int on)  { g_snd_on = on ? 1 : 0; }
void pk_mute(int muted)     { g_snd_muted = muted ? 1 : 0; }

/* ---- loading ------------------------------------------------------------------------------- */

int pk_load(void)
{
    SceUID fd = sceIoOpen(PK_PATH, PSP_O_RDONLY, 0777);
    if (fd < 0) return 0;
    int len = (int)sceIoLseek(fd, 0, PSP_SEEK_END);
    sceIoLseek(fd, 0, PSP_SEEK_SET);
    if (len < 64 || len > 8 * 1024 * 1024) { sceIoClose(fd); return 0; }
    g_pak = (unsigned char *)memalign(64, (size_t)len);
    if (!g_pak) { sceIoClose(fd); return 0; }
    int got = sceIoRead(fd, g_pak, (SceSize)len);
    sceIoClose(fd);
    g_pak_len = (unsigned)len;
    if (got != len || memcmp(g_pak, "NMCP", 4) || *(const unsigned *)(g_pak + 4) != 1 ||
        12 + 12 * *(const unsigned *)(g_pak + 8) > g_pak_len)
    { free(g_pak); g_pak = NULL; return 0; }

    g_back   = raw_image("BACK", 480, 272);
    g_splash = raw_image("SPLH", 480, 272);
    g_noart  = raw_image("NART", 128, 128);
    g_noart_hi = raw_image("NAHI", 272, 272);    /* NULL with a pack built before it existed */
    g_back11   = raw_image("BK11", 480, 272);
    g_splash11 = raw_image("SP11", 480, 272);
    g_imgs   = section("IMGS", NULL);
    g_font   = section("FONT", NULL);
    sound_init();
    return 1;
}

int  pk_present(void) { return g_pak != NULL; }
int  pk_on(void)      { return g_pak != NULL && g_on; }
void pk_set_on(int on) { g_on = on ? 1 : 0; }

#ifdef KI_EMU
const unsigned int *pk_backdrop11(void) { return NULL; }
const unsigned int *pk_splash11(void)   { return NULL; }
#else
const unsigned int *pk_backdrop11(void) { return pk_on() ? g_back11 : NULL; }
const unsigned int *pk_splash11(void)   { return pk_on() ? g_splash11 : NULL; }
#endif

#ifdef KI_EMU
/* Emulator test builds only (make KI_EMU=1): PPSSPP does not show pictures the CPU writes
 * straight into video memory, so the backdrop and splash are left out there and the drawn
 * gradient stands in, to keep everything else on screen checkable. */
const unsigned int *pk_backdrop(void) { return NULL; }
const unsigned int *pk_splash(void)   { return NULL; }
#else
const unsigned int *pk_backdrop(void) { return pk_on() ? g_back : NULL; }
const unsigned int *pk_splash(void)   { return pk_on() ? g_splash : NULL; }
#endif
const unsigned int *pk_noart(void)    { return pk_on() ? g_noart : NULL; }
const unsigned int *pk_noart_hi(void) { return pk_on() ? g_noart_hi : NULL; }

void pk_shutdown(void)
{
    if (g_snd_thread >= 0)
    {
        g_snd_quit = 1;
        sceKernelSignalSema(g_snd_sema, 1);
        sceKernelWaitThreadEnd(g_snd_thread, NULL);
        sceKernelDeleteThread(g_snd_thread);
        g_snd_thread = -1;
    }
    if (g_snd_sema >= 0) { sceKernelDeleteSema(g_snd_sema); g_snd_sema = -1; }
    if (g_snd_ch >= 0)   { sceAudioChRelease(g_snd_ch); g_snd_ch = -1; }
    free(g_pak); g_pak = NULL;
}

/* ---- bitmaps ------------------------------------------------------------------------------- */

static const ImgHdr *find_img(int id)
{
    if (!pk_on() || !g_imgs) return NULL;
    unsigned n = *(const unsigned *)g_imgs;
    const ImgHdr *h = (const ImgHdr *)(g_imgs + 4);
    for (unsigned i = 0; i < n; i++) if (h[i].id == id) return &h[i];
    return NULL;
}

static void flush(struct V *v, int nv)
{
    if (nv <= 0) return;
    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, nv, 0, v);
}

/* Horizontal map: native column -> screen offset, keeping the caps native and stretching the
 * middle. */
static int hmap(int sx, int nw, int tw, int capl, int capr)
{
    if (sx <= capl) return sx;
    if (sx >= nw - capr) return tw - (nw - sx);
    int mid_n = nw - capl - capr, mid_t = tw - capl - capr;
    if (mid_n <= 0) return capl;
    return capl + (sx - capl) * mid_t / mid_n;
}

static int draw_runs(const ImgHdr *h, int x, int y, int tw, int th, int capl, int capr,
                     int cx, int cy, int cw, int ch)
{
    const ImgRun *r = (const ImgRun *)(g_imgs + h->off);
    struct V *v = (struct V *)sceGuGetMemory(h->nruns * 2 * sizeof(struct V));
    int nv = 0;
    for (unsigned i = 0; i < h->nruns; i++)
    {
        int ry = r[i].y, rx0 = r[i].x, rx1 = r[i].x + r[i].len;
        if (ry < cy || ry >= cy + ch) continue;                  /* outside the cell */
        if (rx0 < cx) rx0 = cx;
        if (rx1 > cx + cw) rx1 = cx + cw;
        if (rx1 <= rx0) continue;
        rx0 -= cx; rx1 -= cx; ry -= cy;
        int X0 = x + hmap(rx0, cw, tw, capl, capr);
        int X1 = x + hmap(rx1, cw, tw, capl, capr);
        int Y0 = y + ry * th / ch;
        int Y1 = y + (ry + 1) * th / ch;
        if (X1 <= X0 || Y1 <= Y0) continue;
        v[nv].c = r[i].abgr; v[nv].x = (short)X0; v[nv].y = (short)Y0; v[nv].z = 0; nv++;
        v[nv].c = r[i].abgr; v[nv].x = (short)X1; v[nv].y = (short)Y1; v[nv].z = 0; nv++;
    }
    flush(v, nv);
    return 1;
}

int pk_img(int id, int x, int y, int w, int h, int capl, int capr)
{
    const ImgHdr *hd = find_img(id);
    if (!hd) return 0;
    if (w <= 0) w = hd->w;
    if (h <= 0) h = hd->h;
    if (capl + capr > w) capl = capr = 0;
    return draw_runs(hd, x, y, w, h, capl, capr, 0, 0, hd->w, hd->h);
}

int pk_cell_sz(int id, int cols, int rows, int cell, int x, int y, int w, int h)
{
    const ImgHdr *hd = find_img(id);
    if (!hd || cols <= 0 || rows <= 0 || cell < 0 || cell >= cols * rows || w <= 0 || h <= 0) return 0;
    int cw = hd->w / cols, ch = hd->h / rows;
    return draw_runs(hd, x, y, w, h, 0, 0, (cell % cols) * cw, (cell / cols) * ch, cw, ch);
}

int pk_cell(int id, int cols, int rows, int cell, int x, int y)
{
    const ImgHdr *hd = find_img(id);
    if (!hd || cols <= 0 || rows <= 0 || cell < 0 || cell >= cols * rows) return 0;
    int cw = hd->w / cols, ch = hd->h / rows;
    return draw_runs(hd, x, y, cw, ch, 0, 0, (cell % cols) * cw, (cell / cols) * ch, cw, ch);
}

/* ---- Segoe Light --------------------------------------------------------------------------- */

static const FontSize *face_key(int key)
{
    if (!pk_on() || !g_font) return NULL;
    unsigned n = *(const unsigned *)g_font;
    const FontSize *fs = (const FontSize *)(g_font + 4);
    for (unsigned i = 0; i < n; i++) if (fs[i].s100 == key) return &fs[i];
    return NULL;
}

static const FontSize *face_for(float size)
{
    int s100 = (int)(size * 100.0f + 0.5f);
    if (s100 >= 5000) return NULL;          /* keys above are PMC faces, not sizes */
    return face_key(s100);
}

int pk_face_px(int key) { const FontSize *fs = face_key(key); return fs ? fs->px : 0; }

static int printable(const char *s)
{
    for (; *s; s++) if ((unsigned char)*s < 32 || (unsigned char)*s > 126) return 0;
    return 1;
}

static const Glyph *glyph(const FontSize *fs, unsigned char c)
{
    return (const Glyph *)(g_font + fs->tab) + (c - fs->first);
}

int pk_width(const char *s, float size, float *w)
{
    const FontSize *fs = face_for(size);
    if (!fs || !s || !printable(s)) return 0;
    int adv16 = 0;
    for (const char *p = s; *p; p++) adv16 += glyph(fs, (unsigned char)*p)->adv16;
    *w = (float)adv16 / 16.0f;
    return 1;
}

int pk_text(float x, float y, unsigned int abgr, float size, float angle, const char *s, float *end)
{
    const FontSize *fs = face_for(size);
    if (!fs || !s || !printable(s)) return 0;
    int rot = (angle == 0.0f) ? 0 : (angle == -90.0f) ? -1 : (angle == 90.0f) ? 1 : 2;
    if (rot == 2) return 0;

    unsigned total = 0;
    for (const char *p = s; *p; p++) total += glyph(fs, (unsigned char)*p)->nruns;

    int bx = (int)(x + 0.5f), by = (int)(y + 0.5f);
    unsigned ca = abgr >> 24, rgb = abgr & 0x00FFFFFFu;
    int pen16 = 0;

    if (total)
    {
        struct V *v = (struct V *)sceGuGetMemory(total * 2 * sizeof(struct V));
        int nv = 0;
        for (const char *p = s; *p; p++)
        {
            const Glyph *g = glyph(fs, (unsigned char)*p);
            const GlyphRun *r = (const GlyphRun *)(g_font + g->runs);
            int gx = (pen16 >> 4) + g->xo;           /* glyph left, relative to the pen start */
            for (unsigned i = 0; i < g->nruns; i++)
            {
                int a0 = gx + r[i].x, a1 = a0 + r[i].len;   /* along the baseline */
                int gy = g->yo + r[i].y;                     /* down from the baseline */
                int X0, Y0, X1, Y1;
                if (rot == 0)       { X0 = bx + a0; X1 = bx + a1; Y0 = by + gy; Y1 = Y0 + 1; }
                else if (rot < 0)   { X0 = bx + gy; X1 = X0 + 1; Y0 = by - a1; Y1 = by - a0; }
                else                { X1 = bx - gy; X0 = X1 - 1; Y0 = by + a0; Y1 = by + a1; }
                unsigned c = ((ca * r[i].a + 127) / 255) << 24 | rgb;
                v[nv].c = c; v[nv].x = (short)X0; v[nv].y = (short)Y0; v[nv].z = 0; nv++;
                v[nv].c = c; v[nv].x = (short)X1; v[nv].y = (short)Y1; v[nv].z = 0; nv++;
            }
            pen16 += g->adv16;
        }
        flush(v, nv);
    }
    if (end) *end = (rot == 0) ? x + (float)pen16 / 16.0f : x;
    return 1;
}

/* ---- PMC faces by key, ASCII and UCS-2 ----------------------------------------------------- */

static int units_ok(const unsigned short *u, int n)
{
    for (int i = 0; i < n; i++) if (u[i] < 32 || u[i] > 126) return 0;
    return 1;
}

static int to_units(const char *s, unsigned short *u, int cap)
{
    int n = 0;
    for (; s[n] && n < cap; n++) u[n] = (unsigned char)s[n];
    return s[n] ? -1 : n;               /* -1: too long for the buffer */
}

static float width_units(const FontSize *fs, const unsigned short *u, int n)
{
    int adv16 = 0;
    for (int i = 0; i < n; i++) adv16 += glyph(fs, (unsigned char)u[i])->adv16;
    return (float)adv16 / 16.0f;
}

static void draw_units(const FontSize *fs, float x, float y, unsigned int abgr, int rot,
                       const unsigned short *u, int n)
{
    unsigned total = 0;
    for (int i = 0; i < n; i++) total += glyph(fs, (unsigned char)u[i])->nruns;
    if (!total) return;
    int bx = (int)(x + 0.5f), by = (int)(y + 0.5f);
    unsigned ca = abgr >> 24, rgb = abgr & 0x00FFFFFFu;
    int pen16 = 0, nv = 0;
    struct V *v = (struct V *)sceGuGetMemory(total * 2 * sizeof(struct V));
    for (int k = 0; k < n; k++)
    {
        const Glyph *g = glyph(fs, (unsigned char)u[k]);
        const GlyphRun *r = (const GlyphRun *)(g_font + g->runs);
        int gx = (pen16 >> 4) + g->xo;
        for (unsigned i = 0; i < g->nruns; i++)
        {
            int a0 = gx + r[i].x, a1 = a0 + r[i].len, gy = g->yo + r[i].y;
            int X0, Y0, X1, Y1;
            if (rot == 0)     { X0 = bx + a0; X1 = bx + a1; Y0 = by + gy; Y1 = Y0 + 1; }
            else if (rot < 0) { X0 = bx + gy; X1 = X0 + 1; Y0 = by - a1; Y1 = by - a0; }
            else              { X1 = bx - gy; X0 = X1 - 1; Y0 = by + a0; Y1 = by + a1; }
            unsigned c = ((ca * r[i].a + 127) / 255) << 24 | rgb;
            v[nv].c = c; v[nv].x = (short)X0; v[nv].y = (short)Y0; v[nv].z = 0; nv++;
            v[nv].c = c; v[nv].x = (short)X1; v[nv].y = (short)Y1; v[nv].z = 0; nv++;
        }
        pen16 += g->adv16;
    }
    flush(v, nv);
}

int pk_width_key_u(int key, const unsigned short *u, int n, float *w)
{
    const FontSize *fs = face_key(key);
    if (!fs || !u || !units_ok(u, n)) return 0;
    *w = width_units(fs, u, n);
    return 1;
}

int pk_text_key_u(int key, float x, float y, unsigned int abgr, const unsigned short *u, int n, float *end)
{
    const FontSize *fs = face_key(key);
    if (!fs || !u || !units_ok(u, n)) return 0;
    draw_units(fs, x, y, abgr, 0, u, n);
    if (end) *end = x + width_units(fs, u, n);
    return 1;
}

int pk_width_key(int key, const char *s, float *w)
{
    unsigned short u[256];
    int n = s ? to_units(s, u, 256) : -1;
    return n >= 0 && pk_width_key_u(key, u, n, w);
}

int pk_text_key(int key, float x, float y, unsigned int abgr, float angle, const char *s, float *end)
{
    unsigned short u[256];
    const FontSize *fs = face_key(key);
    int n = s ? to_units(s, u, 256) : -1;
    int rot = (angle == 0.0f) ? 0 : (angle == -90.0f) ? -1 : (angle == 90.0f) ? 1 : 2;
    if (!fs || n < 0 || rot == 2 || !units_ok(u, n)) return 0;
    draw_units(fs, x, y, abgr, rot, u, n);
    if (end) *end = rot == 0 ? x + width_units(fs, u, n) : x;
    return 1;
}
