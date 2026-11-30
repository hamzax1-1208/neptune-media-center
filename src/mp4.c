#include <pspiofilemgr.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "mp4.h"

/* ---- error channel ------------------------------------------------------------------------- */

static char g_err[96];
static void fail(const char *why) { snprintf(g_err, sizeof(g_err), "%s", why); }
const char *ki_mp4_error(void) { return g_err; }

/* ---- big-endian readers (MP4 is big-endian throughout) ------------------------------------- */

static unsigned rd16(const unsigned char *p) { return (p[0] << 8) | p[1]; }
static unsigned rd32(const unsigned char *p)
{
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3];
}
static unsigned long long rd64(const unsigned char *p)
{
    return ((unsigned long long)rd32(p) << 32) | rd32(p + 4);
}

/* ---- box walking ---------------------------------------------------------------------------
 *
 * A box is [size:4][type:4][payload]. size==1 means a 64-bit largesize follows the type; size==0
 * means "to the end of the parent". Everything here navigates by seeking on the size field and
 * never reads a payload it does not want — which is what lets it skip an 80MB mdat to reach the
 * moov behind it without touching the media.
 */
static int box_at(int fd, long long pos, long long end,
                  unsigned *type, long long *payload, long long *next)
{
    unsigned char h[16];
    if (pos + 8 > end) return 0;

    sceIoLseek(fd, pos, PSP_SEEK_SET);
    if (sceIoRead(fd, h, 8) != 8) return 0;

    unsigned long long size = rd32(h);
    *type = rd32(h + 4);
    long long hdr = 8;

    if (size == 1)
    {
        if (sceIoRead(fd, h + 8, 8) != 8) return 0;
        size = rd64(h + 8);
        hdr = 16;
    }
    else if (size == 0)
    {
        size = (unsigned long long)(end - pos);
    }

    if (size < (unsigned long long)hdr) return 0;      /* malformed: header longer than the box */

    *payload = pos + hdr;
    *next    = pos + (long long)size;
    if (*next > end) *next = end;                       /* clamp a size that overruns the parent */
    return 1;
}

/* First child of type `want` within [start,end). Returns 1 and its payload range, or 0. */
static int find_child(int fd, long long start, long long end, unsigned want,
                      long long *pstart, long long *pend)
{
    long long pos = start;
    unsigned  t;
    long long pay, nxt;
    while (box_at(fd, pos, end, &t, &pay, &nxt))
    {
        if (t == want) { *pstart = pay; *pend = nxt; return 1; }
        if (nxt <= pos) break;
        pos = nxt;
    }
    return 0;
}

#define FOURCC(a,b,c,d) (((unsigned)(a)<<24)|((unsigned)(b)<<16)|((unsigned)(c)<<8)|(unsigned)(d))

/* ---- reading a leaf box's payload into RAM ------------------------------------------------- */

/* Slurps [start,end) into a fresh buffer. Caller frees. Caps the read: a corrupt size should not
 * ask for a 2GB malloc on a 32MB machine. */
static unsigned char *slurp(int fd, long long start, long long end, int *out_len)
{
    long long n = end - start;
    if (n <= 0 || n > 8 * 1024 * 1024) { fail("table too large"); return NULL; }

    unsigned char *buf = (unsigned char *)malloc((size_t)n);
    if (!buf) { fail("out of memory"); return NULL; }

    sceIoLseek(fd, start, PSP_SEEK_SET);
    if (sceIoRead(fd, buf, (int)n) != (int)n) { free(buf); fail("short read"); return NULL; }

    *out_len = (int)n;
    return buf;
}

/* ---- the index tables ---------------------------------------------------------------------- */

/* Each of these is a full box: 4 bytes version/flags, then a 4-byte entry_count, then the array.
 * Loaded whole and kept — the sample locator walks them directly. */
static int load_stsz(int fd, long long s, long long e, Mp4Track *t)
{
    int len; unsigned char *b = slurp(fd, s, e, &len);
    if (!b) return 0;
    if (len < 12) { free(b); fail("stsz truncated"); return 0; }

    t->stsz_fixed = rd32(b + 4);
    unsigned count = rd32(b + 8);
    t->stsz_n = (int)count;

    if (t->stsz_fixed == 0)
    {
        if (12 + (long long)count * 4 > len) { free(b); fail("stsz short"); return 0; }
        t->stsz = (unsigned *)malloc(count * sizeof(unsigned));
        if (!t->stsz) { free(b); fail("oom stsz"); return 0; }
        for (unsigned i = 0; i < count; i++) t->stsz[i] = rd32(b + 12 + i * 4);
    }
    free(b);
    return 1;
}

static int load_stco(int fd, long long s, long long e, Mp4Track *t, int wide)
{
    int len; unsigned char *b = slurp(fd, s, e, &len);
    if (!b) return 0;
    if (len < 8) { free(b); fail("stco truncated"); return 0; }

    unsigned count = rd32(b + 4);
    int step = wide ? 8 : 4;
    if (8 + (long long)count * step > len) { free(b); fail("stco short"); return 0; }

    t->stco = (unsigned long long *)malloc(count * sizeof(unsigned long long));
    if (!t->stco) { free(b); fail("oom stco"); return 0; }
    t->stco_n = (int)count;
    for (unsigned i = 0; i < count; i++)
        t->stco[i] = wide ? rd64(b + 8 + i * 8) : rd32(b + 8 + i * 4);

    free(b);
    return 1;
}

static int load_stsc(int fd, long long s, long long e, Mp4Track *t)
{
    int len; unsigned char *b = slurp(fd, s, e, &len);
    if (!b) return 0;
    if (len < 8) { free(b); fail("stsc truncated"); return 0; }

    unsigned count = rd32(b + 4);
    if (8 + (long long)count * 12 > len) { free(b); fail("stsc short"); return 0; }

    t->stsc = (unsigned *)malloc(count * 3 * sizeof(unsigned));
    if (!t->stsc) { free(b); fail("oom stsc"); return 0; }
    t->stsc_n = (int)count;
    for (unsigned i = 0; i < count; i++)
    {
        t->stsc[i * 3 + 0] = rd32(b + 8 + i * 12 + 0);
        t->stsc[i * 3 + 1] = rd32(b + 8 + i * 12 + 4);
        t->stsc[i * 3 + 2] = rd32(b + 8 + i * 12 + 8);
    }
    free(b);
    return 1;
}

static int load_stts(int fd, long long s, long long e, Mp4Track *t)
{
    int len; unsigned char *b = slurp(fd, s, e, &len);
    if (!b) return 0;
    if (len < 8) { free(b); fail("stts truncated"); return 0; }

    unsigned count = rd32(b + 4);
    if (8 + (long long)count * 8 > len) { free(b); fail("stts short"); return 0; }

    t->stts = (unsigned *)malloc(count * 2 * sizeof(unsigned));
    if (!t->stts) { free(b); fail("oom stts"); return 0; }
    t->stts_n = (int)count;
    for (unsigned i = 0; i < count; i++)
    {
        t->stts[i * 2 + 0] = rd32(b + 8 + i * 8 + 0);
        t->stts[i * 2 + 1] = rd32(b + 8 + i * 8 + 4);
    }
    free(b);
    return 1;
}

static int load_stss(int fd, long long s, long long e, Mp4Track *t)
{
    int len; unsigned char *b = slurp(fd, s, e, &len);
    if (!b) return 0;
    if (len < 8) { free(b); fail("stss truncated"); return 0; }

    unsigned count = rd32(b + 4);
    if (8 + (long long)count * 4 > len) { free(b); fail("stss short"); return 0; }

    t->stss = (unsigned *)malloc(count * sizeof(unsigned));
    if (!t->stss) { free(b); fail("oom stss"); return 0; }
    t->stss_n = (int)count;
    for (unsigned i = 0; i < count; i++) t->stss[i] = rd32(b + 8 + i * 4);

    free(b);
    return 1;
}

/* ---- codec setup: avcC (H.264) and esds (AAC) ---------------------------------------------- */

/* AVCDecoderConfigurationRecord: version, profile, compat, level, then (lengthSizeMinusOne | fc),
 * (numSPS | e0), [len16 + SPS]..., numPPS, [len16 + PPS]... — the SPS/PPS a raw H.264 decoder
 * needs prepended before the first frame, and the NAL length prefix size for every sample. */
static int parse_avcc(int fd, long long s, long long e, Mp4 *m)
{
    int len; unsigned char *b = slurp(fd, s, e, &len);
    if (!b) return 0;
    if (len < 7) { free(b); fail("avcC truncated"); return 0; }

    m->nal_len_size = (b[4] & 3) + 1;

    int off = 5;
    int nsps = b[off++] & 0x1f;
    if (nsps > 0)
    {
        if (off + 2 > len) { free(b); fail("avcC sps len"); return 0; }
        int l = rd16(b + off); off += 2;
        if (off + l > len || l > MP4_SPS_MAX) { free(b); fail("avcC sps"); return 0; }
        memcpy(m->sps, b + off, l); m->sps_len = l; off += l;
        /* Extra SPS, if any, are skipped: one is what a decoder is fed. */
        for (int i = 1; i < nsps && off + 2 <= len; i++) { int x = rd16(b + off); off += 2 + x; }
    }

    if (off >= len) { free(b); fail("avcC no pps"); return 0; }
    int npps = b[off++];
    if (npps > 0)
    {
        if (off + 2 > len) { free(b); fail("avcC pps len"); return 0; }
        int l = rd16(b + off); off += 2;
        if (off + l > len || l > MP4_PPS_MAX) { free(b); fail("avcC pps"); return 0; }
        memcpy(m->pps, b + off, l); m->pps_len = l;
    }

    free(b);
    return 1;
}

/* MPEG-4 descriptor length: 1..4 bytes, 7 bits each, high bit = "another byte follows". */
static int desc_len(const unsigned char *b, int len, int *off, int *out)
{
    int v = 0, n = 0;
    while (*off < len && n < 4)
    {
        unsigned char c = b[(*off)++];
        v = (v << 7) | (c & 0x7f);
        n++;
        if (!(c & 0x80)) { *out = v; return 1; }
    }
    return 0;
}

/* AAC sampling frequencies, indexed by the 4-bit samplingFrequencyIndex in the config. */
static const int AAC_RATE[16] = {
    96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050,
    16000, 12000, 11025,  8000,  7350,     0,     0,     0
};

/* esds -> ES_Descriptor(0x03) -> DecoderConfigDescriptor(0x04) -> DecoderSpecificInfo(0x05),
 * which is the AudioSpecificConfig: 5 bits object type, 4 bits rate index, 4 bits channels. */
static int parse_esds(int fd, long long s, long long e, Mp4 *m)
{
    int len; unsigned char *b = slurp(fd, s, e, &len);
    if (!b) return 0;

    int off = 4;                              /* version/flags */
    int dl;

    if (off >= len || b[off++] != 0x03) { free(b); fail("esds no ES"); return 0; }
    if (!desc_len(b, len, &off, &dl))   { free(b); fail("esds len"); return 0; }
    off += 3;                                 /* ES_ID(2) + flags(1); no dependency/url/ocr here */

    if (off >= len || b[off++] != 0x04) { free(b); fail("esds no DCD"); return 0; }
    if (!desc_len(b, len, &off, &dl))   { free(b); fail("esds dcd len"); return 0; }
    off += 13;                                /* objType(1)+streamType/bufsize(4)+max/avg br(8) */

    if (off >= len || b[off++] != 0x05) { free(b); fail("esds no DSI"); return 0; }
    if (!desc_len(b, len, &off, &dl))   { free(b); fail("esds dsi len"); return 0; }

    if (dl <= 0 || off + dl > len || dl > MP4_ASC_MAX) { free(b); fail("esds asc"); return 0; }
    memcpy(m->asc, b + off, dl);
    m->asc_len = dl;

    if (dl >= 2)
    {
        int ri = ((m->asc[0] & 0x07) << 1) | (m->asc[1] >> 7);   /* rate index straddles a byte */
        int ch = (m->asc[1] >> 3) & 0x0f;
        if (ri >= 0 && ri < 16 && AAC_RATE[ri]) m->arate = AAC_RATE[ri];
        if (ch >= 1 && ch <= 7) m->achannels = (ch == 7) ? 8 : ch;
    }

    free(b);
    return 1;
}

/* ---- sample descriptions: which codec, and its setup box ----------------------------------- */

static int parse_stsd(int fd, long long s, long long e, Mp4 *m, int is_video)
{
    unsigned  t;
    long long pay, nxt;

    /* payload: version/flags(4) + entry_count(4), then the first sample entry box. */
    long long entry = s + 8;
    if (!box_at(fd, entry, e, &t, &pay, &nxt)) { fail("stsd empty"); return 0; }

    if (is_video)
    {
        m->vcodec[0] = (t >> 24) & 0xff; m->vcodec[1] = (t >> 16) & 0xff;
        m->vcodec[2] = (t >> 8) & 0xff;  m->vcodec[3] = t & 0xff; m->vcodec[4] = 0;

        /* VisualSampleEntry: 78 bytes, with width/height at payload+24/+26, then child boxes. */
        unsigned char hd[32];
        sceIoLseek(fd, pay, PSP_SEEK_SET);
        if (sceIoRead(fd, hd, 32) != 32) { fail("avc1 header"); return 0; }
        m->width  = rd16(hd + 24);
        m->height = rd16(hd + 26);

        long long cs, ce;
        if (!find_child(fd, pay + 78, nxt, FOURCC('a','v','c','C'), &cs, &ce))
        { fail("no avcC"); return 0; }
        return parse_avcc(fd, cs, ce, m);
    }
    else
    {
        m->acodec[0] = (t >> 24) & 0xff; m->acodec[1] = (t >> 16) & 0xff;
        m->acodec[2] = (t >> 8) & 0xff;  m->acodec[3] = t & 0xff; m->acodec[4] = 0;

        /* AudioSampleEntry: channelcount at payload+16, samplerate (upper 16) at payload+24, then
         * child boxes at payload+28. The esds rate wins when present; this is the fallback. */
        unsigned char hd[28];
        sceIoLseek(fd, pay, PSP_SEEK_SET);
        if (sceIoRead(fd, hd, 28) != 28) { fail("mp4a header"); return 0; }
        m->achannels = rd16(hd + 16);
        m->arate     = rd16(hd + 24);

        long long cs, ce;
        if (find_child(fd, pay + 28, nxt, FOURCC('e','s','d','s'), &cs, &ce))
            return parse_esds(fd, cs, ce, m);
        return 1;   /* no esds: keep the AudioSampleEntry values */
    }
}

/* ---- one track ----------------------------------------------------------------------------- */

static int parse_trak(int fd, long long s, long long e, Mp4 *m)
{
    long long mdia_s, mdia_e, hdlr_s, hdlr_e, mdhd_s, mdhd_e, minf_s, minf_e, stbl_s, stbl_e;

    if (!find_child(fd, s, e, FOURCC('m','d','i','a'), &mdia_s, &mdia_e)) return 1; /* skip odd trak */
    if (!find_child(fd, mdia_s, mdia_e, FOURCC('h','d','l','r'), &hdlr_s, &hdlr_e)) return 1;

    unsigned char hb[12];
    sceIoLseek(fd, hdlr_s, PSP_SEEK_SET);
    if (sceIoRead(fd, hb, 12) != 12) return 1;
    unsigned handler = rd32(hb + 8);           /* 'vide' / 'soun' */

    int is_video = (handler == FOURCC('v','i','d','e'));
    int is_audio = (handler == FOURCC('s','o','u','n'));
    if (!is_video && !is_audio) return 1;      /* text/timed-metadata tracks: not ours */

    Mp4Track *t = is_video ? &m->vtrk : &m->atrk;
    if (is_audio)
    {
        /* Count it and keep its language (mdhd, version 0: a packed ISO 639-2 code at byte 20,
         * three 5-bit letters offset from 0x60). Load it only if it is the one asked for. */
        int k = m->audio_count++;
        long long ms_, me_;
        if (k < 8 && find_child(fd, mdia_s, mdia_e, FOURCC('m','d','h','d'), &ms_, &me_))
        {
            unsigned char lb[24];
            sceIoLseek(fd, ms_, PSP_SEEK_SET);
            if (sceIoRead(fd, lb, 24) == 24 && lb[0] == 0)
            {
                unsigned code = ((unsigned)lb[20] << 8) | lb[21];
                char *L = m->alang[k];
                L[0] = (char)(((code >> 10) & 31) + 0x60);
                L[1] = (char)(((code >> 5) & 31) + 0x60);
                L[2] = (char)((code & 31) + 0x60);
                L[3] = 0;
                if (code == 0 || !strcmp(L, "und")) L[0] = 0;
            }
        }
        if (k != m->want_audio) return 1;
        m->audio_index = k;
    }
    if (t->present) return 1;                  /* first of each kind wins */
    t->present = 1;
    t->handler = handler;

    if (find_child(fd, mdia_s, mdia_e, FOURCC('m','d','h','d'), &mdhd_s, &mdhd_e))
    {
        unsigned char mb[24];
        sceIoLseek(fd, mdhd_s, PSP_SEEK_SET);
        if (sceIoRead(fd, mb, 24) == 24)
        {
            /* version 0: vf(4) create(4) modify(4) timescale(4) duration(4). */
            t->timescale = rd32(mb + 12);
            t->duration  = rd32(mb + 16);
        }
    }

    if (!find_child(fd, mdia_s, mdia_e, FOURCC('m','i','n','f'), &minf_s, &minf_e)) return 1;
    if (!find_child(fd, minf_s, minf_e, FOURCC('s','t','b','l'), &stbl_s, &stbl_e)) return 1;

    long long cs, ce;

    if (find_child(fd, stbl_s, stbl_e, FOURCC('s','t','s','d'), &cs, &ce))
        if (!parse_stsd(fd, cs, ce, m, is_video)) return 0;

    if (find_child(fd, stbl_s, stbl_e, FOURCC('s','t','s','z'), &cs, &ce))
        if (!load_stsz(fd, cs, ce, t)) return 0;

    if (find_child(fd, stbl_s, stbl_e, FOURCC('s','t','s','c'), &cs, &ce))
        if (!load_stsc(fd, cs, ce, t)) return 0;

    if (find_child(fd, stbl_s, stbl_e, FOURCC('s','t','c','o'), &cs, &ce))
    { if (!load_stco(fd, cs, ce, t, 0)) return 0; }
    else if (find_child(fd, stbl_s, stbl_e, FOURCC('c','o','6','4'), &cs, &ce))
    { if (!load_stco(fd, cs, ce, t, 1)) return 0; }

    if (find_child(fd, stbl_s, stbl_e, FOURCC('s','t','t','s'), &cs, &ce))
        if (!load_stts(fd, cs, ce, t)) return 0;

    if (find_child(fd, stbl_s, stbl_e, FOURCC('s','t','s','s'), &cs, &ce))
        if (!load_stss(fd, cs, ce, t)) return 0;   /* absent => every sample is a keyframe */

    if (is_video) m->has_video = 1;
    else          m->has_audio = 1;
    return 1;
}

/* ---- chapters (optional) ------------------------------------------------------------------- */

/* Nero 'chpl' under moov/udta, the layout ffmpeg's mov_read_chpl reads: fullbox version(1)+flags(3),
 * then — only when version != 0 — a 4-byte reserved field, a 1-byte chapter count, and per chapter an
 * 8-byte start (100-ns units, so /10000 = ms), a 1-byte name length, and that many UTF-8 bytes.
 *
 * Everything is bounds-checked against the slurped box: a malformed table degrades to "no chapters"
 * rather than reading past the buffer. Titles are copied as-is (ASCII survives the CP932 text path;
 * a stray UTF-8 BOM is stripped so it doesn't render as tofu). */
static void parse_chpl(int fd, long long moov_s, long long moov_e, Mp4 *m)
{
    long long udta_s, udta_e, chpl_s, chpl_e;
    if (!find_child(fd, moov_s, moov_e, FOURCC('u','d','t','a'), &udta_s, &udta_e)) return;
    if (!find_child(fd, udta_s, udta_e, FOURCC('c','h','p','l'), &chpl_s, &chpl_e)) return;

    int len = 0;
    unsigned char *buf = slurp(fd, chpl_s, chpl_e, &len);
    if (!buf) { g_err[0] = 0; return; }   /* slurp set an error string; chapters are non-fatal */

    int p = 0;
    if (len < 5) { free(buf); return; }
    int version = buf[0];
    p = 4;                                   /* version(1) + flags(3) */
    if (version) { if (p + 4 > len) { free(buf); return; } p += 4; }   /* reserved */
    if (p + 1 > len) { free(buf); return; }
    int count = buf[p++];

    int n = 0;
    for (int i = 0; i < count && n < MP4_MAX_CHAPTERS; i++)
    {
        if (p + 9 > len) break;              /* 8-byte time + 1-byte name length */
        unsigned long long t100 = rd64(buf + p); p += 8;
        int nl = buf[p++];
        if (p + nl > len) break;

        const unsigned char *nm = buf + p;
        int off = 0;
        if (nl >= 3 && nm[0] == 0xEF && nm[1] == 0xBB && nm[2] == 0xBF) off = 3;   /* skip UTF-8 BOM */
        int cap = (int)sizeof(m->chapters[n].title) - 1;
        int cn  = nl - off; if (cn > cap) cn = cap; if (cn < 0) cn = 0;
        memcpy(m->chapters[n].title, nm + off, (size_t)cn);
        m->chapters[n].title[cn] = 0;
        m->chapters[n].ms = (int)(t100 / 10000ULL);
        p += nl;
        n++;
    }
    m->chapter_n = n;
    free(buf);
}

/* ---- open ---------------------------------------------------------------------------------- */

int ki_mp4_open(const char *path, Mp4 *m) { return ki_mp4_open_audio(path, m, 0); }

int ki_mp4_open_audio(const char *path, Mp4 *m, int audio_index)
{
    memset(m, 0, sizeof(*m));
    m->want_audio = audio_index < 0 ? 0 : audio_index;
    g_err[0] = 0;

    int fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    if (fd < 0) { fail("cannot open"); return 0; }

    long long size = sceIoLseek(fd, 0, PSP_SEEK_END);
    sceIoLseek(fd, 0, PSP_SEEK_SET);

    /* Top level: walk boxes for moov, skipping mdat's payload by its size alone. */
    long long moov_s = -1, moov_e = -1;
    long long pos = 0;
    unsigned  t;
    long long pay, nxt;
    while (box_at(fd, pos, size, &t, &pay, &nxt))
    {
        if (t == FOURCC('m','o','o','v')) { moov_s = pay; moov_e = nxt; break; }
        if (nxt <= pos) break;
        pos = nxt;
    }

    if (moov_s < 0) { sceIoClose(fd); fail("no moov"); return 0; }

    /* Every trak under moov. */
    pos = moov_s;
    while (box_at(fd, pos, moov_e, &t, &pay, &nxt))
    {
        if (t == FOURCC('t','r','a','k'))
            if (!parse_trak(fd, pay, nxt, m)) { sceIoClose(fd); ki_mp4_close(m); return 0; }
        if (nxt <= pos) break;
        pos = nxt;
    }

    /* Chapters are OPTIONAL — a failed or absent chpl just leaves chapter_n at 0. Never fatal. */
    parse_chpl(fd, moov_s, moov_e, m);

    /* Self-check: locate the first video sample from the tables just parsed, then actually read
     * its NAL length prefix off the disk. If the demux is right, that prefix equals the sample
     * size minus the prefix bytes. Done here while the fd is still open. */
    if (m->has_video)
    {
        unsigned long long off; unsigned sz; int key;
        if (ki_mp4_sample(&m->vtrk, 0, &off, &sz, &key))
        {
            m->v0_off = off;
            m->v0_size = sz;
            unsigned char lp[4] = { 0, 0, 0, 0 };
            sceIoLseek(fd, (long long)off, PSP_SEEK_SET);
            if (sceIoRead(fd, lp, m->nal_len_size) == m->nal_len_size)
            {
                unsigned v = 0;
                for (int k = 0; k < m->nal_len_size; k++) v = (v << 8) | lp[k];
                m->v0_nal = v;
            }
        }
    }

    sceIoClose(fd);

    if (!m->has_video && !m->has_audio) { ki_mp4_close(m); fail("no a/v tracks"); return 0; }

    /* Asked for a track this file does not have (the choice carries over from the last file):
     * open it again with the first. */
    if (!m->has_audio && m->audio_count > 0 && m->want_audio > 0)
    {
        ki_mp4_close(m);
        return ki_mp4_open_audio(path, m, 0);
    }
    m->ok = 1;
    return 1;
}

void ki_mp4_close(Mp4 *m)
{
    Mp4Track *tk[2] = { &m->vtrk, &m->atrk };
    for (int k = 0; k < 2; k++)
    {
        free(tk[k]->stsz); free(tk[k]->stco); free(tk[k]->stsc);
        free(tk[k]->stts); free(tk[k]->stss);
    }
    memset(m, 0, sizeof(*m));
}

/* ---- sample location ----------------------------------------------------------------------- */

int ki_mp4_sample_count(const Mp4Track *t)
{
    return t->stsz_fixed ? t->stco_n /* approx for fixed+chunks */ : t->stsz_n;
}

/* Walks stsc to find which chunk holds sample `i` and where in that chunk it starts. stsc is a
 * run-length map: entry e covers chunks first_chunk[e]..first_chunk[e+1]-1, each holding spc[e]
 * samples. `first_sample_of_chunk` comes back so the caller can sum the preceding sizes. */
static int locate(const Mp4Track *t, int i, int *chunk0, int *first_sample_of_chunk)
{
    int sample = 0;
    for (int e = 0; e < t->stsc_n; e++)
    {
        unsigned first = t->stsc[e * 3 + 0];        /* 1-based */
        unsigned spc   = t->stsc[e * 3 + 1];
        unsigned next  = (e + 1 < t->stsc_n) ? t->stsc[(e + 1) * 3 + 0] : 0xffffffffu;

        unsigned runchunks = (next == 0xffffffffu)
                             ? (unsigned)(t->stco_n - (int)(first - 1))
                             : (next - first);
        if (spc == 0) continue;

        for (unsigned c = 0; c < runchunks; c++)
        {
            if (i < sample + (int)spc)
            {
                *chunk0 = (int)(first - 1) + (int)c;
                *first_sample_of_chunk = sample;
                return 1;
            }
            sample += (int)spc;
        }
    }
    return 0;
}

int ki_mp4_sample(const Mp4Track *t, int i,
                  unsigned long long *offset, unsigned *size, int *keyframe)
{
    int count = t->stsz_fixed ? 0 : t->stsz_n;
    if (!t->stsz_fixed && (i < 0 || i >= count)) return 0;
    if (!t->stco || !t->stsc) return 0;

    int chunk0, first_of_chunk;
    if (!locate(t, i, &chunk0, &first_of_chunk)) return 0;
    if (chunk0 < 0 || chunk0 >= t->stco_n) return 0;

    unsigned long long off = t->stco[chunk0];
    if (t->stsz_fixed)
    {
        off += (unsigned long long)(i - first_of_chunk) * t->stsz_fixed;
        if (size) *size = t->stsz_fixed;
    }
    else
    {
        for (int k = first_of_chunk; k < i; k++) off += t->stsz[k];
        if (size) *size = t->stsz[i];
    }
    if (offset) *offset = off;

    if (keyframe)
    {
        if (!t->stss || t->stss_n == 0) { *keyframe = 1; }   /* no stss => all keyframes */
        else
        {
            *keyframe = 0;
            unsigned want = (unsigned)(i + 1);               /* stss is 1-based */
            for (int k = 0; k < t->stss_n; k++)
                if (t->stss[k] == want) { *keyframe = 1; break; }
        }
    }
    return 1;
}

int ki_mp4_fps_milli(const Mp4 *m)
{
    const Mp4Track *t = &m->vtrk;
    if (!t->present || t->timescale == 0 || t->duration == 0) return 0;
    int n = t->stsz_fixed ? ki_mp4_sample_count(t) : t->stsz_n;
    if (n <= 0) return 0;
    /* frames / (duration/timescale) * 1000, ordered to keep the integer math honest. */
    return (int)((unsigned long long)n * t->timescale * 1000ULL / t->duration);
}
