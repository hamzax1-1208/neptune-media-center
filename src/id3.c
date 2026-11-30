#include <pspiofilemgr.h>
#include <psprtc.h>
#include <stdlib.h>
#include <string.h>

#include "id3.h"

/* sceRtcGetCurrentTick counts microseconds — the same source ki_millis divides down. */
static unsigned int now_us(void)
{
    u64 t;
    sceRtcGetCurrentTick(&t);
    return (unsigned int)t;
}

static unsigned int g_open_us, g_io_us;

void ki_id3_stats_reset(void) { g_open_us = 0; g_io_us = 0; }
unsigned int ki_id3_open_us(void) { return g_open_us; }
unsigned int ki_id3_io_us(void)   { return g_io_us; }

/* ---- the syncsafe trap ---------------------------------------------------------------------
 *
 * A syncsafe integer carries 7 bits per byte, top bit always clear, so the value can never
 * contain a run of set bits that a decoder would mistake for an MPEG frame sync. Hence <<21,
 * <<14, <<7 — not <<24, <<16, <<8.
 *
 * The trap: the TAG header size is syncsafe in every version, but FRAME sizes are syncsafe only
 * in v2.4. In v2.3 they are plain big-endian 32-bit. Read a v2.3 frame as syncsafe and every
 * size comes out too small, so you land mid-frame, read garbage as the next frame ID, and bail —
 * which presents as "tags work on some files and not others", the worst possible symptom.
 */
static long syncsafe(const unsigned char *p)
{
    return ((long)p[0] << 21) | ((long)p[1] << 14) | ((long)p[2] << 7) | (long)p[3];
}

static long be32(const unsigned char *p)
{
    return ((long)p[0] << 24) | ((long)p[1] << 16) | ((long)p[2] << 8) | (long)p[3];
}

long ki_id3_len(int fd)
{
    unsigned char h[10];

    sceIoLseek(fd, 0, PSP_SEEK_SET);
    if (sceIoRead(fd, h, 10) != 10) return 0;
    if (h[0] != 'I' || h[1] != 'D' || h[2] != '3') return 0;

    /* A set top bit means this is not a syncsafe size, so the file is not what it claims. Treat
     * it as untagged rather than compute a nonsense offset and seek into the middle of audio. */
    if ((h[6] | h[7] | h[8] | h[9]) & 0x80) return 0;

    long n = syncsafe(h + 6) + 10;
    if (h[5] & 0x10) n += 10;          /* footer present */
    return n;
}

/* ---- text decoding -------------------------------------------------------------------------
 *
 * ID3 text frames start with an encoding byte. All four are real and all four turn up in the
 * wild, so all four are handled — a Japanese tag is almost always UTF-16, and guessing Latin-1
 * for it would render mojibake rather than fail.
 */
static void put(unsigned short *dst, int cap, int *n, unsigned short u)
{
    if (*n < cap - 1) dst[(*n)++] = u;
}

/* ID3v1's numbered genres (0-79) and Winamp's extension (80-147). ID3v2 TCON may refer to them
 * as "(17)", "(17)Rock" or a bare "17". */
static const char *const GENRE_NAMES[] = {
    "Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk",
    "Grunge", "Hip-Hop", "Jazz", "Metal", "New Age", "Oldies",
    "Other", "Pop", "R&B", "Rap", "Reggae", "Rock",
    "Techno", "Industrial", "Alternative", "Ska", "Death Metal", "Pranks",
    "Soundtrack", "Euro-Techno", "Ambient", "Trip-Hop", "Vocal", "Jazz+Funk",
    "Fusion", "Trance", "Classical", "Instrumental", "Acid", "House",
    "Game", "Sound Clip", "Gospel", "Noise", "Alternative Rock", "Bass",
    "Soul", "Punk", "Space", "Meditative", "Instrumental Pop", "Instrumental Rock",
    "Ethnic", "Gothic", "Darkwave", "Techno-Industrial", "Electronic", "Pop-Folk",
    "Eurodance", "Dream", "Southern Rock", "Comedy", "Cult", "Gangsta",
    "Top 40", "Christian Rap", "Pop/Funk", "Jungle", "Native American", "Cabaret",
    "New Wave", "Psychedelic", "Rave", "Showtunes", "Trailer", "Lo-Fi",
    "Tribal", "Acid Punk", "Acid Jazz", "Polka", "Retro", "Musical",
    "Rock & Roll", "Hard Rock", "Folk", "Folk-Rock", "National Folk", "Swing",
    "Fast Fusion", "Bebop", "Latin", "Revival", "Celtic", "Bluegrass",
    "Avantgarde", "Gothic Rock", "Progressive Rock", "Psychedelic Rock", "Symphonic Rock", "Slow Rock",
    "Big Band", "Chorus", "Easy Listening", "Acoustic", "Humour", "Speech",
    "Chanson", "Opera", "Chamber Music", "Sonata", "Symphony", "Booty Bass",
    "Primus", "Porn Groove", "Satire", "Slow Jam", "Club", "Tango",
    "Samba", "Folklore", "Ballad", "Power Ballad", "Rhythmic Soul", "Freestyle",
    "Duet", "Punk Rock", "Drum Solo", "A Cappella", "Euro-House", "Dance Hall",
    "Goa", "Drum & Bass", "Club-House", "Hardcore", "Terror", "Indie",
    "BritPop", "Afro-Punk", "Polsk Punk", "Beat", "Christian Gangsta Rap", "Heavy Metal",
    "Black Metal", "Crossover", "Contemporary Christian", "Christian Rock", "Merengue", "Salsa",
    "Thrash Metal", "Anime", "J-Pop", "Synthpop"
};
#define GENRE_COUNT ((int)(sizeof(GENRE_NAMES) / sizeof(GENRE_NAMES[0])))

static void put_ascii(unsigned short *dst, int cap, const char *s)
{
    int i = 0;
    for (; s[i] && i < cap - 1; i++) dst[i] = (unsigned char)s[i];
    dst[i] = 0;
}

/* Rewrites a decoded TCON in place into a plain genre name. */
static void normalise_genre(unsigned short *g, int cap)
{
    int i = 0, n = 0, digits = 0;
    if (g[0] == '(')
    {
        i = 1;
        if (g[1] == 'R' && g[2] == 'X' && g[3] == ')') { put_ascii(g, cap, "Remix"); return; }
        if (g[1] == 'C' && g[2] == 'R' && g[3] == ')') { put_ascii(g, cap, "Cover"); return; }
        while (g[i] >= '0' && g[i] <= '9') { n = n * 10 + (g[i] - '0'); i++; digits++; }
        if (!digits || g[i] != ')') return;           /* "(something else" : leave it */
        i++;
        if (g[i])                                      /* "(17)Rock": the words win */
        {
            int k = 0;
            while (g[i] && k < cap - 1) g[k++] = g[i++];
            g[k] = 0;
            return;
        }
    }
    else
    {
        while (g[i] >= '0' && g[i] <= '9') { n = n * 10 + (g[i] - '0'); i++; digits++; }
        if (!digits || g[i]) return;                   /* ordinary words */
    }
    if (n >= 0 && n < GENRE_COUNT) put_ascii(g, cap, GENRE_NAMES[n]);
    else g[0] = 0;
}

static void decode(const unsigned char *src, int len, int enc, unsigned short *dst, int cap)
{
    int n = 0;

    if (enc == 0)
    {
        /* ISO-8859-1: every byte IS its code point. Latin-1 is the first 256 of Unicode by
         * construction, so this needs no table. */
        for (int i = 0; i < len; i++)
            put(dst, cap, &n, (unsigned short)src[i]);
    }
    else if (enc == 1 || enc == 2)
    {
        int be = (enc == 2);      /* enc 2 is UTF-16BE with no BOM */
        int i = 0;

        if (enc == 1 && len >= 2)
        {
            if (src[0] == 0xFF && src[1] == 0xFE) { be = 0; i = 2; }
            else if (src[0] == 0xFE && src[1] == 0xFF) { be = 1; i = 2; }
        }

        for (; i + 1 < len; i += 2)
        {
            unsigned short u = be ? (unsigned short)((src[i] << 8) | src[i + 1])
                                  : (unsigned short)((src[i + 1] << 8) | src[i]);
            if (!u) break;

            /* Surrogates would need UTF-32 and intraFont draws UCS-2, so a character outside the
             * BMP cannot be shown. Substitute visibly rather than emit half a pair, which would
             * render as one piece of garbage and look like a font bug. */
            if (u >= 0xD800 && u <= 0xDFFF) u = '?';
            put(dst, cap, &n, u);
        }
    }
    else
    {
        /* UTF-8 */
        int i = 0;
        while (i < len)
        {
            unsigned char c = src[i];
            unsigned short u;

            if (c < 0x80) { u = c; i += 1; }
            else if ((c & 0xE0) == 0xC0 && i + 1 < len)
            { u = (unsigned short)(((c & 0x1F) << 6) | (src[i+1] & 0x3F)); i += 2; }
            else if ((c & 0xF0) == 0xE0 && i + 2 < len)
            { u = (unsigned short)(((c & 0x0F) << 12) | ((src[i+1] & 0x3F) << 6) | (src[i+2] & 0x3F)); i += 3; }
            else { u = '?'; i += (c & 0xF8) == 0xF0 ? 4 : 1; }   /* 4-byte = beyond the BMP */

            if (!u) break;
            put(dst, cap, &n, u);
        }
    }

    /* Tags routinely carry trailing NULs and stray whitespace; a row that ends in a space looks
     * like a rendering bug rather than a tag with a space in it. */
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\t' || dst[n - 1] == '\r' ||
                     dst[n - 1] == '\n' || dst[n - 1] == 0))
        n--;

    dst[n] = 0;
}

/* TRCK is a STRING, and it is very often "3/12" rather than "3". Parsing it as an integer and
 * stopping at the slash is the whole job; treating the frame as a number would be wrong. */
static int track_of(const unsigned char *src, int len, int enc)
{
    unsigned short buf[16];
    decode(src, len, enc, buf, 16);

    int v = 0;
    for (int i = 0; buf[i]; i++)
    {
        if (buf[i] == '/') break;
        if (buf[i] < '0' || buf[i] > '9') continue;

        v = v * 10 + (buf[i] - '0');

        /* Bounded, because a tag is user data and this loop had no ceiling: a frame reading
         * "999999999999" would overflow the int and Now Playing would print whatever fell out.
         * Nothing on any album is track 1000, so anything past it is a broken tag, not a number
         * to render. The compiler spotted this from the far end — it warned that %02d could
         * write 11 chars into char[8], which is only possible if this could return garbage. */
        if (v > 999) return 0;
    }
    return v;
}

/* ---- a sliding window over the tag ----------------------------------------------------------
 *
 * The first version issued an lseek + a 10-byte read for EVERY frame, then another read for the
 * frame body — 15 to 20 syscalls per file. Measured on hardware: 234 files in 2881ms, about 12ms
 * each. That is not parsing, it is latency; a memory stick charges per round trip, and the whole
 * tag is usually a few KB that could have arrived in one.
 *
 * The intent was right — seek past half a megabyte of album art rather than slurp it — but
 * applied per frame, which is the wrong granularity by an order of magnitude. This keeps the
 * intent and pays once: a 16KB window covers an entire ordinary tag in a single read, and only
 * re-reads when something genuinely large (art) pushes past the end of it.
 */
/* 2KB, not 16KB. Measured on hardware, 234 files:
 *
 *   per-frame lseek+read   2881ms  (open ~2013, io ~870)
 *   one 16KB window        3845ms  (open  2013, io 1797)
 *
 * Batching was the right idea sized wrong by 8x. A memory stick charges for BYTES as much as for
 * round trips — 234 x 16KB is 3.7MB at roughly 2MB/s, to find tags that are typically under 2KB.
 * The old code moved about 2KB per file in twenty cheap reads; the new one moved 16KB in one
 * expensive one, and lost.
 *
 * 2KB covers an ordinary tag's text frames in a single read. Album art still costs nothing extra:
 * skipping it is `pos += fsize`, and the next rd_at simply refills past it.
 *
 * The other 2013ms is sceIoOpen walking FAT32 for each file, and no read strategy touches that.
 * Getting under ~2s means not opening the files at all — an index on the stick, keyed on the size
 * and mtime sceIoDread already hands us for free.
 */
#define RD_WIN 2048

typedef struct {
    int fd;
    unsigned char buf[RD_WIN];
    long base;      /* file offset of buf[0] */
    int  len;       /* valid bytes in buf */
} Rd;

/* Points *p at `need` bytes starting at `pos`, refilling the window only when it has to.
 * Returns 0 if the file cannot supply that much. */
static int rd_at(Rd *r, long pos, unsigned char **p, int need)
{
    if (need > RD_WIN) return 0;

    if (r->len == 0 || pos < r->base || pos + need > r->base + r->len)
    {
        unsigned int t0 = now_us();
        sceIoLseek(r->fd, pos, PSP_SEEK_SET);
        int n = sceIoRead(r->fd, r->buf, RD_WIN);
        g_io_us += now_us() - t0;

        if (n < need) { r->len = 0; return 0; }
        r->base = pos;
        r->len  = n;
    }

    *p = r->buf + (pos - r->base);
    return 1;
}

int ki_id3_read(const char *path, KiTags *t)
{
    memset(t, 0, sizeof(*t));

    static Rd rd;   /* 16KB — static rather than on the stack, which is 16KB smaller than this */

    unsigned int t0 = now_us();
    rd.fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    g_open_us += now_us() - t0;

    if (rd.fd < 0) return -1;
    rd.base = 0;
    rd.len  = 0;

    int fd = rd.fd;

    unsigned char *h;
    if (!rd_at(&rd, 0, &h, 10)) { sceIoClose(fd); return 0; }
    if (h[0] != 'I' || h[1] != 'D' || h[2] != '3') { sceIoClose(fd); return 0; }
    if ((h[6] | h[7] | h[8] | h[9]) & 0x80) { sceIoClose(fd); return 0; }

    int  ver     = h[3];
    long tagend  = 10 + syncsafe(h + 6);

    /* v2.2 frames are 3-byte IDs and 3-byte sizes with no flags; v2.3/v2.4 are 4 and 4 plus two
     * flag bytes. Old rips really are still out there. */
    int idlen  = (ver == 2) ? 3 : 4;
    int hdrlen = (ver == 2) ? 6 : 10;

    long pos = 10;

    /* Extended header, if the flag says so — its own length prefix tells us how far to jump.
     * `h` is invalidated by any refill, so read the flag out before touching the window again. */
    int ext = (ver >= 3 && (h[5] & 0x40));

    if (ext)
    {
        unsigned char *e;
        if (rd_at(&rd, pos, &e, 4))
            pos += (ver == 4) ? syncsafe(e) : be32(e) + 4;
    }

    while (pos + hdrlen <= tagend)
    {
        unsigned char *fh;
        if (!rd_at(&rd, pos, &fh, hdrlen)) break;

        /* Padding: the tag is over, the rest is zeros. */
        if (fh[0] == 0) break;

        long fsize;
        if (ver == 2)      fsize = ((long)fh[3] << 16) | ((long)fh[4] << 8) | (long)fh[5];
        else if (ver == 4) fsize = syncsafe(fh + 4);   /* v2.4: syncsafe */
        else               fsize = be32(fh + 4);       /* v2.3: PLAIN big-endian. See above. */

        /* fh points INTO the window, and the next rd_at may refill it out from under us. Copy
         * the ID out before anything else can move the ground. */
        char id[4] = { 0, 0, 0, 0 };
        memcpy(id, fh, (size_t)idlen);

        pos += hdrlen;
        if (fsize <= 0) break;

        /* Text frames are small; anything large here is album art, which this pass skips. The
         * skip is now just `pos += fsize` — no seek, no read. If the art pushes past the window
         * the next rd_at refills at the new position, so a big tag costs two reads instead of
         * twenty.
         *
         * The old body read was `sceIoRead(fd, buf, fsize)`, which quietly depended on the file
         * position sitting exactly after the header. With a windowed reader the fd is wherever
         * the last refill left it, so that would have read the wrong bytes — silently, and only
         * for some files. Position is now always explicit.
         */
        if (fsize <= 1024)
        {
            unsigned char *body;
            if (rd_at(&rd, pos, &body, (int)fsize))
            {
                int enc = body[0];
                const unsigned char *txt = body + 1;
                int tlen = (int)fsize - 1;

                if (enc > 3) enc = 0;   /* out of spec; Latin-1 is the safest reading */

                if (tlen > 0)
                {
                    if (!memcmp(id, "TIT2", idlen) || !memcmp(id, "TT2", idlen))
                    { decode(txt, tlen, enc, t->title, KI_TAG_TITLE); t->have = 1; }

                    else if (!memcmp(id, "TPE1", idlen) || !memcmp(id, "TP1", idlen))
                    { decode(txt, tlen, enc, t->artist, KI_TAG_SHORT); t->have = 1; }

                    else if (!memcmp(id, "TALB", idlen) || !memcmp(id, "TAL", idlen))
                    { decode(txt, tlen, enc, t->album, KI_TAG_SHORT); t->have = 1; }
                    else if (!memcmp(id, "TCON", idlen) || !memcmp(id, "TCO", idlen))
                    { decode(txt, tlen, enc, t->genre, KI_TAG_SHORT); normalise_genre(t->genre, KI_TAG_SHORT); }

                    else if (!memcmp(id, "TRCK", idlen) || !memcmp(id, "TRK", idlen))
                    { t->track = track_of(txt, tlen, enc); }
                }
            }
        }

        pos += fsize;
    }

    sceIoClose(fd);
    return 0;
}

/* ---- cover art ------------------------------------------------------------------------------
 *
 * Separate walk from ki_id3_read on purpose. That one is tuned to be instant across 234 files and
 * deliberately skips the picture frame; this one runs for ONE file — the track being played — and
 * reads the picture, so it can afford direct reads instead of the shared 2KB window (which cannot
 * hold a 300KB image anyway).
 *
 * APIC body layout (v2.3/2.4):
 *   1 byte   text encoding
 *   n bytes  MIME type, Latin-1, NUL-terminated   ("image/jpeg")
 *   1 byte   picture type
 *   n bytes  description, in the encoding, NUL-terminated (double-NUL if UTF-16)
 *   ...      the image bytes
 *
 * v2.2 PIC is the same but the MIME is a fixed 3-char format code ("JPG"), not NUL-terminated.
 */
static int mime_is_jpeg(const unsigned char *m, int n)
{
    /* "jpeg" or "jpg", case-insensitive, anywhere in the MIME string. PNG and everything else is
     * rejected here rather than handed to sceJpeg, which decodes only JPEG. */
    for (int i = 0; i + 2 < n; i++)
    {
        int a = m[i] | 0x20, b = m[i+1] | 0x20, c = m[i+2] | 0x20;
        if (a == 'j' && b == 'p' && (c == 'g' || c == 'e')) return 1;
    }
    return 0;
}

/* Returns the JPEG length (> 0), or a negative REASON so the caller can tell "the file has no
 * art" from "my parser missed it" from "the art is a PNG sceJpeg cannot read". They look
 * identical downstream — the visualiser stands in for all of them — and they want opposite fixes.
 *   -1  no ID3v2 tag at all
 *   -2  tag, but no picture frame
 *   -3  a picture, but not JPEG (PNG, etc.)
 *   -4  a JPEG, but larger than the caller's buffer
 */
int ki_id3_read_art(const char *path, unsigned char *dst, int cap)
{
    int fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (fd < 0) return -1;

    unsigned char h[10];
    if (sceIoRead(fd, h, 10) != 10 ||
        h[0] != 'I' || h[1] != 'D' || h[2] != '3' ||
        ((h[6] | h[7] | h[8] | h[9]) & 0x80))
    { sceIoClose(fd); return -1; }

    int  ver    = h[3];
    long tagend = 10 + syncsafe(h + 6);
    int  hdrlen = (ver == 2) ? 6 : 10;   /* the frame id is matched with memcmp, so no idlen here */

    long pos = 10;
    int  out = 0;
    int  reason = -2;   /* have a tag; assume no picture until one turns up */

    while (pos + hdrlen <= tagend)
    {
        unsigned char fh[10];
        sceIoLseek(fd, pos, PSP_SEEK_SET);
        if (sceIoRead(fd, fh, hdrlen) != hdrlen || fh[0] == 0) break;

        long fsize;
        if (ver == 2)      fsize = ((long)fh[3] << 16) | ((long)fh[4] << 8) | (long)fh[5];
        else if (ver == 4) fsize = syncsafe(fh + 4);
        else               fsize = be32(fh + 4);

        pos += hdrlen;
        if (fsize <= 0) break;

        int is_pic = (ver == 2) ? !memcmp(fh, "PIC", 3) : !memcmp(fh, "APIC", 4);

        /* Cap the read: a corrupt size field could otherwise ask for hundreds of MB. 4MB is far
         * past any real cover and still a sane bound. */
        if (is_pic && fsize > 0 && fsize < 4 * 1024 * 1024)
        {
            unsigned char *frame = (unsigned char *)malloc((size_t)fsize);
            if (frame)
            {
                sceIoLseek(fd, pos, PSP_SEEK_SET);
                if (sceIoRead(fd, frame, (int)fsize) == (int)fsize)
                {
                    int enc = frame[0];
                    int i = 1;
                    int jpeg = 0;

                    if (ver == 2)
                    {
                        /* 3-char format code, not NUL-terminated. */
                        jpeg = mime_is_jpeg(frame + 1, 3);
                        i = 4;                      /* enc + 3-char code */
                    }
                    else
                    {
                        int mstart = i;
                        while (i < fsize && frame[i] != 0) i++;
                        jpeg = mime_is_jpeg(frame + mstart, i - mstart);
                        i++;                        /* the MIME NUL */
                    }

                    if (i < fsize) i++;             /* picture type byte */

                    /* Skip the description. UTF-16 (enc 1/2) terminates on a 00 00 pair aligned
                     * to the 2-byte units; the others on a single 00. */
                    if (enc == 1 || enc == 2)
                    { while (i + 1 < fsize && !(frame[i] == 0 && frame[i+1] == 0)) i += 2; i += 2; }
                    else
                    { while (i < fsize && frame[i] != 0) i++; i++; }

                    int imglen = (int)fsize - i;
                    if (!jpeg)                              reason = -3;   /* PNG or other */
                    else if (imglen > cap)                  reason = -4;   /* too big */
                    else if (imglen > 0 && i >= 0 && i < fsize)
                    {
                        memcpy(dst, frame + i, (size_t)imglen);
                        out = imglen;
                    }
                }
                free(frame);
            }
            if (out) break;                        /* first usable cover wins */
        }

        pos += fsize;
    }

    sceIoClose(fd);
    return out ? out : reason;
}
