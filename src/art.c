#include <pspkernel.h>
#include <pspgu.h>
#include <pspiofilemgr.h>
#include <stdlib.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>
#include <setjmp.h>
#include <jpeglib.h>
#include <png.h>

#include "art.h"
#include "id3.h"
#include "ui.h"   /* ui_rect — the cover is painted as rectangles, not a texture (see ki_art_draw) */

/* Decoded with libjpeg (software), NOT sceJpeg (hardware).
 *
 * sceJpeg is the PSP's video MJPEG unit and it refused the .hack 30th-anniversary cover with
 * SCE_JPEG_ERROR_UNSUPPORT_IMAGE_SIZE (0x80650020) — measured. It is built for small frames and
 * has three separate walls: a size ceiling, 4:2:0-only chroma, and no progressive. libjpeg has
 * none of them: any size (memory permitting), any subsampling, baseline or progressive. It is
 * slower, but album art decodes once per track, not per frame, so that cost is invisible.
 *
 * It also outputs a KNOWN byte order (JCS_EXT_RGBA), which retires the red/blue-swap question
 * that sceJpeg's ambiguous "rgba" left open. */

/* Biggest cover we will hold. The native RGBA buffer at the ceiling is 2048*2048*4 = 16MB,
 * malloc'd transiently against a ~23MB heap and freed the instant it is downsampled. Past this it
 * is refused for memory, not for any decoder limit — libjpeg itself has none. */
#define ART_MAX_DIM  2048
#define ART_JPEG_CAP (3 * 1024 * 1024)   /* the compressed JPEG; a hi-res cover can be 2-3MB */

/* The drawable texture, downsampled to a fixed size. 64-byte aligned — a cache-line — because
 * the writeback below is what the GE actually reads, and a sub-line-aligned base makes the flush
 * unreliable. 128x128x4 = 64KB. */
static unsigned int __attribute__((aligned(64))) g_tex[ART_TEX * ART_TEX];

/* The same cover at ART_HI x ART_HI for the large PMC views (Big Album fills 272 lines). Kept
 * beside the 128 copy rather than replacing it: the mosaic draw is one sprite per texel, and 272^2
 * of those would not fit a frame's display list. This one is painted by the CPU instead. */
static unsigned int __attribute__((aligned(64))) g_tex_hi[ART_HI * ART_HI];

static int  g_have;
static char g_loaded[512];   /* the path currently in the texture, so a repeat call is a no-op */
static char g_status[64] = "boot";

const char *ki_art_status(void) { return g_status; }

void ki_art_init(void)
{
    /* Nothing to do — libjpeg needs no module and no global init. Kept so the call site does not
     * have to know that. */
}

/* libjpeg aborts the process on a fatal error unless error_exit is redirected. setjmp/longjmp is
 * the library's own prescribed way to turn that into a recoverable return — without it, one
 * corrupt cover would take the whole app down. */
struct ji_err { struct jpeg_error_mgr pub; jmp_buf jb; };

static void ji_on_error(j_common_ptr c)
{
    longjmp(((struct ji_err *)c->err)->jb, 1);
}

/* Box-downsample a native sw x sh RGBA image into a dw x dh grid of ABGR cells (stride = dw).
 * A box filter, not nearest-neighbour: shrinking to a fraction of the source with point sampling
 * shimmers and drops thin lines, and averaging the covered block is the cheapest thing that does
 * not. Shared by album art (square dst) and photos (aspect-fit dst). */
static void downsample_to(const unsigned char *src, int sw, int sh,
                          unsigned int *dst, int dw, int dh)
{
    for (int ty = 0; ty < dh; ty++)
    {
        int sy0 = ty * sh / dh, sy1 = (ty + 1) * sh / dh;
        if (sy1 <= sy0) sy1 = sy0 + 1;

        for (int tx = 0; tx < dw; tx++)
        {
            int sx0 = tx * sw / dw, sx1 = (tx + 1) * sw / dw;
            if (sx1 <= sx0) sx1 = sx0 + 1;

            unsigned int r = 0, g = 0, b = 0, n = 0;
            for (int sy = sy0; sy < sy1; sy++)
            {
                const unsigned char *row = src + (long)(sy * sw + sx0) * 4;
                for (int sx = sx0; sx < sx1; sx++, row += 4)
                { r += row[0]; g += row[1]; b += row[2]; n++; }
            }
            if (!n) n = 1;
            r /= n; g /= n; b /= n;

            /* src is R,G,B,A (libjpeg JCS_EXT_RGBA), packed into 0xAABBGGRR. */
            dst[ty * dw + tx] = 0xFF000000u | (b << 16) | (g << 8) | r;
        }
    }
}

/* Bilinear resample of RGBA bytes into ABGR cells, for covers smaller than the target (the box
 * filter above only averages, so on enlargement it would fall back to blocky point sampling). */
static void upsample_to(const unsigned char *src, int sw, int sh, unsigned int *dst, int dw, int dh)
{
    for (int ty = 0; ty < dh; ty++)
    {
        int fy = (int)(((long long)ty * 2 + 1) * sh * 128 / (2 * dh)) - 64;   /* 1/128 px */
        if (fy < 0) fy = 0;
        int y0 = fy >> 7, wy = fy & 127, y1 = y0 + 1 < sh ? y0 + 1 : y0;
        for (int tx = 0; tx < dw; tx++)
        {
            int fx = (int)(((long long)tx * 2 + 1) * sw * 128 / (2 * dw)) - 64;
            if (fx < 0) fx = 0;
            int x0 = fx >> 7, wx = fx & 127, x1 = x0 + 1 < sw ? x0 + 1 : x0;
            const unsigned char *a = src + ((long)y0 * sw + x0) * 4, *b = src + ((long)y0 * sw + x1) * 4;
            const unsigned char *c = src + ((long)y1 * sw + x0) * 4, *d = src + ((long)y1 * sw + x1) * 4;
            unsigned int px = 0xFF000000u;
            for (int k = 0; k < 3; k++)
            {
                int top = a[k] * (128 - wx) + b[k] * wx, bot = c[k] * (128 - wx) + d[k] * wx;
                int v = (top * (128 - wy) + bot * wy + 8192) >> 14;
                px |= (unsigned int)v << (8 * k);
            }
            dst[ty * dw + tx] = px;
        }
    }
}

static void downsample(const unsigned char *src, int w, int h)
{
    downsample_to(src, w, h, g_tex, ART_TEX, ART_TEX);
    if (w >= ART_HI && h >= ART_HI) downsample_to(src, w, h, g_tex_hi, ART_HI, ART_HI);
    else                            upsample_to(src, w, h, g_tex_hi, ART_HI, ART_HI);
}

const unsigned int *ki_art_hi(void) { return g_have ? g_tex_hi : NULL; }

/* Scales `src` (sw x sh ABGR) into dst at (x, y), dw x dh, clipped to the 480x272 frame and to
 * columns [cx0, cx1). Box average when shrinking, bilinear when enlarging. */
void ki_img_blit(const unsigned int *src, int sw, int sh, unsigned int *dst, int stride,
                 int x, int y, int dw, int dh, int cx0, int cx1)
{
    if (!src || dw <= 0 || dh <= 0) return;
    if (cx0 < 0) cx0 = 0;
    if (cx1 > 480) cx1 = 480;
    for (int ty = 0; ty < dh; ty++)
    {
        int oy = y + ty;
        if (oy < 0 || oy >= 272) continue;
        unsigned int *row = dst + oy * stride;
        if (dw <= sw)
        {
            int sy0 = ty * sh / dh, sy1 = (ty + 1) * sh / dh;
            if (sy1 <= sy0) sy1 = sy0 + 1;
            for (int tx = 0; tx < dw; tx++)
            {
                int ox = x + tx;
                if (ox < cx0 || ox >= cx1) continue;
                int sx0 = tx * sw / dw, sx1 = (tx + 1) * sw / dw;
                if (sx1 <= sx0) sx1 = sx0 + 1;
                unsigned int r = 0, g = 0, b = 0, n = 0;
                for (int sy = sy0; sy < sy1; sy++)
                    for (int sx = sx0; sx < sx1; sx++)
                    {
                        unsigned int p = src[sy * sw + sx];
                        r += p & 0xFF; g += (p >> 8) & 0xFF; b += (p >> 16) & 0xFF; n++;
                    }
                row[ox] = 0xFF000000u | ((b / n) << 16) | ((g / n) << 8) | (r / n);
            }
        }
        else
        {
            int fy = (int)(((long long)ty * 2 + 1) * sh * 128 / (2 * dh)) - 64;
            if (fy < 0) fy = 0;
            int y0 = fy >> 7, wy = fy & 127, y1 = y0 + 1 < sh ? y0 + 1 : y0;
            for (int tx = 0; tx < dw; tx++)
            {
                int ox = x + tx;
                if (ox < cx0 || ox >= cx1) continue;
                int fx = (int)(((long long)tx * 2 + 1) * sw * 128 / (2 * dw)) - 64;
                if (fx < 0) fx = 0;
                int x0 = fx >> 7, wx = fx & 127, x1 = x0 + 1 < sw ? x0 + 1 : x0;
                unsigned int a = src[y0 * sw + x0], b = src[y0 * sw + x1];
                unsigned int c = src[y1 * sw + x0], d = src[y1 * sw + x1];
                unsigned int px = 0xFF000000u;
                for (int k = 0; k < 24; k += 8)
                {
                    int top = (int)((a >> k) & 0xFF) * (128 - wx) + (int)((b >> k) & 0xFF) * wx;
                    int bot = (int)((c >> k) & 0xFF) * (128 - wx) + (int)((d >> k) & 0xFF) * wx;
                    px |= (unsigned int)((top * (128 - wy) + bot * wy + 8192) >> 14) << k;
                }
                row[ox] = px;
            }
        }
    }
}

/* Decodes a PNG buffer to native RGBA via libpng's simplified png_image API — the whole decode
 * is three calls and it hands back exactly the RGBA layout the downsample already expects. The
 * card's screenshots are PNG, so photos need this alongside the JPEG path. Returns malloc'd RGBA
 * (caller frees) with w/h, or NULL with g_status set. */
static unsigned char *png_decode(const unsigned char *png, int plen, int *out_w, int *out_h)
{
    png_image image;
    memset(&image, 0, sizeof(image));
    image.version = PNG_IMAGE_VERSION;

    if (!png_image_begin_read_from_memory(&image, png, (size_t)plen))
    { snprintf(g_status, sizeof(g_status), "png: bad header"); return NULL; }

    if ((int)image.width > ART_MAX_DIM || (int)image.height > ART_MAX_DIM)
    {
        snprintf(g_status, sizeof(g_status), "png %ux%u too big", image.width, image.height);
        png_image_free(&image);
        return NULL;
    }

    image.format = PNG_FORMAT_RGBA;   /* R,G,B,A — same byte order libjpeg gives, so downsample is shared */

    unsigned char *rgba = (unsigned char *)malloc(PNG_IMAGE_SIZE(image));
    if (!rgba)
    { snprintf(g_status, sizeof(g_status), "png: no mem"); png_image_free(&image); return NULL; }

    /* row_stride 0 = tight rows; no background needed for RGBA. */
    if (!png_image_finish_read(&image, NULL, rgba, 0, NULL))
    { snprintf(g_status, sizeof(g_status), "png: decode failed"); free(rgba); png_image_free(&image); return NULL; }

    *out_w = (int)image.width;
    *out_h = (int)image.height;
    png_image_free(&image);
    return rgba;
}

/* Decodes a JPEG buffer to native RGBA. Returns a malloc'd buffer (caller frees) with the width
 * and height, or NULL with g_status set. Shared by the cover and the photo paths so there is one
 * libjpeg boilerplate, not two that drift. */
static unsigned char *jpeg_decode(const unsigned char *jpeg, int jlen, int *out_w, int *out_h)
{
    struct jpeg_decompress_struct cinfo;
    struct ji_err jerr;
    unsigned char *rgba = NULL;

    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = ji_on_error;

    if (setjmp(jerr.jb))
    {
        snprintf(g_status, sizeof(g_status), "libjpeg rejected it");
        jpeg_destroy_decompress(&cinfo);
        free(rgba);
        return NULL;
    }

    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, (unsigned char *)jpeg, (unsigned long)jlen);
    jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_EXT_RGBA;   /* known R,G,B,A byte order */
    jpeg_start_decompress(&cinfo);

    int w = (int)cinfo.output_width, h = (int)cinfo.output_height;
    if (w <= 0 || h <= 0 || w > ART_MAX_DIM || h > ART_MAX_DIM)
    {
        snprintf(g_status, sizeof(g_status), "%dx%d too big", w, h);
        jpeg_destroy_decompress(&cinfo);
        return NULL;
    }

    rgba = (unsigned char *)malloc((size_t)w * h * 4);
    if (!rgba)
    {
        snprintf(g_status, sizeof(g_status), "no mem for %dx%d", w, h);
        jpeg_destroy_decompress(&cinfo);
        return NULL;
    }

    while ((int)cinfo.output_scanline < h)
    {
        unsigned char *row = rgba + (long)cinfo.output_scanline * w * 4;
        jpeg_read_scanlines(&cinfo, &row, 1);
    }

    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);

    *out_w = w; *out_h = h;
    return rgba;
}

int ki_art_load(const char *path)
{
    if (path && !strcmp(path, g_loaded)) return g_have;   /* already loaded */

    g_have = 0;
    g_loaded[0] = '\0';
    if (!path) return 0;
    snprintf(g_loaded, sizeof(g_loaded), "%s", path);

    unsigned char *jpeg = (unsigned char *)malloc(ART_JPEG_CAP);
    if (!jpeg) { snprintf(g_status, sizeof(g_status), "no mem for jpeg"); return 0; }

    int jlen = ki_id3_read_art(path, jpeg, ART_JPEG_CAP);
    if (jlen <= 0)
    {
        const char *why = "no art";
        switch (jlen)
        {
            case -1: why = "no ID3 tag";          break;
            case -2: why = "tag, no picture";     break;   /* my parse, or genuinely artless */
            case -3: why = "picture but not jpeg (png?)"; break;
            case -4: why = "jpeg too big";        break;
        }
        snprintf(g_status, sizeof(g_status), "%s", why);
        free(jpeg);
        return 0;
    }

    int w = 0, h = 0;
    unsigned char *rgba = jpeg_decode(jpeg, jlen, &w, &h);
    free(jpeg);
    if (!rgba) return 0;   /* g_status already set */

    downsample(rgba, w, h);   /* to the square 128x128 cover buffer */
    free(rgba);

    snprintf(g_status, sizeof(g_status), "ok %dx%d", w, h);
    g_have = 1;
    return 1;
}

/* ---- standalone photos --------------------------------------------------------------------- */

#define PHOTO_MAX 176   /* the aspect-fit buffer's longest side; 176x176x4 = 124KB */

static unsigned int __attribute__((aligned(16))) g_photo[PHOTO_MAX * PHOTO_MAX];
static int  g_pw, g_ph, g_photo_have;

/* The same picture fitted to the 480x272 screen at full resolution, for the CPU route
 * (ki_photo_frame). Allocated on first use; without it only the mosaic is there. */
static unsigned int *g_photo_hi;
static int g_hw, g_hh;
static char g_photo_loaded[512];
static char g_photo_status[64] = "-";

const char *ki_photo_status(void) { return g_photo_status; }
int ki_photo_have(void) { return g_photo_have; }

int ki_photo_load(const char *path)
{
    if (path && !strcmp(path, g_photo_loaded)) return g_photo_have;

    g_photo_have = 0;
    g_photo_loaded[0] = '\0';
    if (!path) return 0;
    snprintf(g_photo_loaded, sizeof(g_photo_loaded), "%s", path);

    /* Read the whole file. Photos on this card run a few hundred KB; ART_JPEG_CAP (3MB) covers
     * anything short of a DSLR original, and the read is bounded by it. */
    int fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (fd < 0) { snprintf(g_photo_status, sizeof(g_photo_status), "cannot open"); return 0; }

    unsigned char *jpeg = (unsigned char *)malloc(ART_JPEG_CAP);
    if (!jpeg) { sceIoClose(fd); snprintf(g_photo_status, sizeof(g_photo_status), "no mem"); return 0; }

    int jlen = sceIoRead(fd, jpeg, ART_JPEG_CAP);
    sceIoClose(fd);

    /* Dispatch on the magic bytes: JPEG is FF D8 FF, PNG is 89 50 4E 47. Anything else (BMP, GIF)
     * is reported rather than fed to the wrong decoder. */
    int w = 0, h = 0;
    unsigned char *rgba = NULL;

    if (jlen >= 3 && jpeg[0] == 0xFF && jpeg[1] == 0xD8 && jpeg[2] == 0xFF)
        rgba = jpeg_decode(jpeg, jlen, &w, &h);
    else if (jlen >= 4 && jpeg[0] == 0x89 && jpeg[1] == 'P' && jpeg[2] == 'N' && jpeg[3] == 'G')
        rgba = png_decode(jpeg, jlen, &w, &h);
    else
    { free(jpeg); snprintf(g_photo_status, sizeof(g_photo_status), "not jpeg or png"); return 0; }

    free(jpeg);
    if (!rgba) { snprintf(g_photo_status, sizeof(g_photo_status), "%s", g_status); return 0; }

    /* Aspect-fit the longest side to PHOTO_MAX. */
    if (w >= h) { g_pw = PHOTO_MAX; g_ph = h * PHOTO_MAX / w; }
    else        { g_ph = PHOTO_MAX; g_pw = w * PHOTO_MAX / h; }
    if (g_pw < 1) g_pw = 1;
    if (g_ph < 1) g_ph = 1;

    downsample_to(rgba, w, h, g_photo, g_pw, g_ph);

    g_hw = g_hh = 0;
    if (!g_photo_hi) g_photo_hi = (unsigned int *)memalign(64, 480 * 272 * 4);
    if (g_photo_hi)
    {
        int fw = 480, fh = h * 480 / w;
        if (fh > 272) { fh = 272; fw = w * 272 / h; }
        if (fw < 1) fw = 1;
        if (fh < 1) fh = 1;
        if (w >= fw && h >= fh) downsample_to(rgba, w, h, g_photo_hi, fw, fh);
        else                    upsample_to(rgba, w, h, g_photo_hi, fw, fh);
        g_hw = fw; g_hh = fh;
    }
    free(rgba);

    snprintf(g_photo_status, sizeof(g_photo_status), "ok %dx%d", w, h);
    g_photo_have = 1;
    return 1;
}

/* Mosaic the photo, aspect-fit and centred on the whole 480x272 screen — same batched
 * coloured-sprite draw as the cover, just bigger. */
void ki_photo_draw(void)
{
    if (!g_photo_have) return;

    /* Fit g_pw x g_ph into 480x272 preserving aspect. */
    int aw = 480, ah = 272;
    int dw = aw, dh = g_ph * aw / g_pw;
    if (dh > ah) { dh = ah; dw = g_pw * ah / g_ph; }
    int ox = (aw - dw) / 2, oy = (ah - dh) / 2;

    struct V { unsigned int c; short x, y, z; };
    int cells = g_pw * g_ph;
    struct V *v = (struct V *)sceGuGetMemory((unsigned)cells * 2 * sizeof(struct V));

    int i = 0;
    for (int gy = 0; gy < g_ph; gy++)
    {
        int y0 = oy + gy * dh / g_ph, y1 = oy + (gy + 1) * dh / g_ph;
        for (int gx = 0; gx < g_pw; gx++)
        {
            unsigned int col = g_photo[gy * g_pw + gx];
            int x0 = ox + gx * dw / g_pw, x1 = ox + (gx + 1) * dw / g_pw;
            v[i].c = col; v[i].x = (short)x0; v[i].y = (short)y0; v[i].z = 0; i++;
            v[i].c = col; v[i].x = (short)x1; v[i].y = (short)y1; v[i].z = 0; i++;
        }
    }

    /* In batches: one draw of all 46k vertices shows nothing in PPSSPP (the cover's 29k does);
     * the PSP itself takes either. */
    sceGuDisable(GU_TEXTURE_2D);
    for (int at = 0; at < cells; at += 8192)
    {
        int n = cells - at < 8192 ? cells - at : 8192;
        sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, n * 2, 0, v + at * 2);
    }
}

/* The picture, full resolution, centred on a black 480x272 frame image. 0 when there is none. */
int ki_photo_frame(unsigned int *dst)
{
    if (!g_photo_have || !g_hw || !dst) return 0;
    for (int i = 0; i < 480 * 272; i++) dst[i] = 0xFF000000u;
    int ox = (480 - g_hw) / 2, oy = (272 - g_hh) / 2;
    for (int y = 0; y < g_hh; y++)
        memcpy(dst + (oy + y) * 480 + ox, g_photo_hi + y * g_hw, (size_t)g_hw * 4);
    return 1;
}

int ki_art_have(void) { return g_have; }

/* Draws the cover as a grid of solid-coloured cells sampled from the 128x128 decode — a mosaic,
 * not a texture.
 *
 * NOT sceGuTexImage: on this hardware the textured-sprite path never mapped correctly (float
 * vertices did not rasterise in 2D; 16-bit texcoords normalised by 65536 and resisted every UV).
 * The pixels were always right — the decode proved that — only the texture draw was broken. So the
 * same pixels go out as coloured quads through the format ui_rect uses, which is bulletproof here.
 *
 * ONE batched draw, not one-per-cell. 120x120 is 14400 cells; as individual draws that would
 * crawl, but built into a single vertex buffer and handed to the GE in one sceGuDrawArray it is a
 * single primitive batch — the GE eats tens of thousands of sprites a frame without noticing. The
 * vertex format is exactly ui_rect's ({colour, x, y, z}), whose 12-byte stride matches the GE's
 * 4-aligned expectation, which is why that path always worked.
 */
#define ART_GRID 120   /* effectively per-pixel on the 120px panel */

static void draw_tex(const unsigned int *tex, int x, int y, int size);

void ki_art_draw(int x, int y, int size)
{
    if (!g_have) return;
    draw_tex(g_tex, x, y, size);
}

void ki_art_draw_rgba(const unsigned int *tex, int x, int y, int size)
{
    if (tex) draw_tex(tex, x, y, size);
}

static void draw_tex(const unsigned int *tex, int x, int y, int size)
{
    struct V { unsigned int c; short x, y, z; };
    int cells = ART_GRID * ART_GRID;
    struct V *v = (struct V *)sceGuGetMemory((unsigned)cells * 2 * sizeof(struct V));

    int i = 0;
    for (int gy = 0; gy < ART_GRID; gy++)
    {
        int sy = gy * ART_TEX / ART_GRID;
        int y0 = y + gy * size / ART_GRID;
        int y1 = y + (gy + 1) * size / ART_GRID;
        for (int gx = 0; gx < ART_GRID; gx++)
        {
            unsigned int col = tex[sy * ART_TEX + (gx * ART_TEX / ART_GRID)];
            int x0 = x + gx * size / ART_GRID;
            int x1 = x + (gx + 1) * size / ART_GRID;

            v[i].c = col; v[i].x = (short)x0; v[i].y = (short)y0; v[i].z = 0; i++;
            v[i].c = col; v[i].x = (short)x1; v[i].y = (short)y1; v[i].z = 0; i++;
        }
    }

    sceGuDisable(GU_TEXTURE_2D);
    sceGuDrawArray(GU_SPRITES, GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D, cells * 2, 0, v);
}
