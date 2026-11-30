#include "subs.h"

#include <stdlib.h>
#include <string.h>

/* See subs.h for the shape. Everything above ki_subs_load is plain C with no PSP calls, so
 * tools/test_subs.c can compile this file on a PC and check the parser there. */

#define SUBS_MAX_FILE  (768 * 1024)   /* a two-hour film's .srt is ~150KB; refuse anything absurd */
#define SUBS_MAX_CUES  6000
#define SUBS_MAX_LINE  160            /* UCS-2 units kept per line, before the renderer clips */

typedef struct {
    int start, end;          /* milliseconds */
    int text;                /* offset into g_pool of the first line */
    int nlines;
} Cue;

static Cue            *g_cues;
static int             g_ncues;
static int             g_maxdur;      /* longest cue, ms: how far back an overlap search looks */
static int             g_fps_milli = 23976;   /* MicroDVD counts frames; the video says how fast */

void ki_subs_set_fps(int fps_milli) { g_fps_milli = fps_milli > 1000 ? fps_milli : 23976; }
static unsigned short *g_pool;        /* every cue line, each NUL-terminated, back to back */

void ki_subs_free(void)
{
    free(g_cues); g_cues = NULL;
    free(g_pool); g_pool = NULL;
    g_ncues = 0;
}

int ki_subs_count(void) { return g_ncues; }

/* ---- bytes -> UCS-2 ------------------------------------------------------------------------ */

/* Windows-1254 differs from Latin-1 in 0x80-0x9F (mostly punctuation) and in six letters. Only
 * the entries a subtitle plausibly uses are mapped; the rest of 0x80-0x9F becomes a space. */
static unsigned short cp1254(unsigned char c)
{
    switch (c)
    {
    case 0xD0: return 0x011E;   /* G breve */
    case 0xDD: return 0x0130;   /* I dotted */
    case 0xDE: return 0x015E;   /* S cedilla */
    case 0xF0: return 0x011F;   /* g breve */
    case 0xFD: return 0x0131;   /* i dotless */
    case 0xFE: return 0x015F;   /* s cedilla */
    case 0x85: return 0x2026;   /* ellipsis */
    case 0x91: case 0x92: return '\'';
    case 0x93: case 0x94: return '"';
    case 0x96: case 0x97: return '-';
    }
    if (c >= 0x80 && c <= 0x9F) return ' ';
    return c;
}

/* Returns 1 if the whole buffer is well-formed UTF-8. Pure ASCII counts: it decodes the same
 * either way. Windows-1254 text with accented letters almost never passes, because a lone byte
 * above 0x7F is not valid UTF-8. */
static int looks_utf8(const unsigned char *p, int n)
{
    int i = 0;
    while (i < n)
    {
        unsigned char c = p[i];
        int need;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0 && c >= 0xC2) need = 1;
        else if ((c & 0xF0) == 0xE0) need = 2;
        else if ((c & 0xF8) == 0xF0 && c <= 0xF4) need = 3;
        else return 0;
        for (int k = 1; k <= need; k++)
        {
            if (i + k >= n) return 0;
            if ((p[i + k] & 0xC0) != 0x80) return 0;
        }
        i += need + 1;
    }
    return 1;
}

/* Decodes the file into a fresh UCS-2 array (NUL-terminated). Characters outside the BMP become
 * '?': the PSP's fonts have nothing for them anyway. Returns NULL if memory runs out. */
static unsigned short *to_ucs2(const unsigned char *p, int n, int *out_len)
{
    unsigned short *w = (unsigned short *)malloc(((size_t)n + 1) * sizeof(unsigned short));
    int o = 0, i = 0;
    if (!w) return NULL;

    if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE)                 /* UTF-16LE with BOM */
    {
        for (i = 2; i + 1 < n; i += 2) w[o++] = (unsigned short)(p[i] | (p[i + 1] << 8));
    }
    else
    {
        int utf8 = 0;
        if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) { utf8 = 1; i = 3; }
        else utf8 = looks_utf8(p, n);

        while (i < n)
        {
            unsigned char c = p[i];
            if (!utf8) { w[o++] = cp1254(c); i++; continue; }
            if (c < 0x80) { w[o++] = c; i++; }
            else if ((c & 0xE0) == 0xC0 && i + 1 < n)
            { w[o++] = (unsigned short)(((c & 0x1F) << 6) | (p[i + 1] & 0x3F)); i += 2; }
            else if ((c & 0xF0) == 0xE0 && i + 2 < n)
            { w[o++] = (unsigned short)(((c & 0x0F) << 12) | ((p[i + 1] & 0x3F) << 6) | (p[i + 2] & 0x3F)); i += 3; }
            else if ((c & 0xF8) == 0xF0 && i + 3 < n) { w[o++] = '?'; i += 4; }
            else { w[o++] = '?'; i++; }                          /* malformed byte in a BOM'd file */
        }
    }
    w[o] = 0;
    *out_len = o;
    return w;
}

/* ---- the SRT grammar ----------------------------------------------------------------------- */

static int is_digit(unsigned short c) { return c >= '0' && c <= '9'; }

/* Reads "HH:MM:SS,mmm" (hours optional, '.' accepted for ','). Advances *pp. Returns ms or -1. */
static int read_time(const unsigned short **pp, const unsigned short *end)
{
    const unsigned short *p = *pp;
    int part[3] = { 0, 0, 0 }, nparts = 0, ms = 0;

    while (p < end && *p == ' ') p++;
    for (;;)
    {
        int v = 0, digits = 0;
        while (p < end && is_digit(*p)) { v = v * 10 + (*p - '0'); p++; digits++; }
        if (!digits || nparts >= 3) return -1;
        part[nparts++] = v;
        if (p < end && *p == ':') { p++; continue; }
        break;
    }
    if (nparts < 2) return -1;
    if (p < end && (*p == ',' || *p == '.'))
    {
        int digits = 0;
        p++;
        while (p < end && is_digit(*p)) { if (digits < 3) { ms = ms * 10 + (*p - '0'); digits++; } p++; }
        while (digits > 0 && digits < 3) { ms *= 10; digits++; }
    }
    *pp = p;
    if (nparts == 3) return ((part[0] * 60 + part[1]) * 60 + part[2]) * 1000 + ms;
    return (part[0] * 60 + part[1]) * 1000 + ms;
}

/* If [p,e) is a timing line, fills the start and end times (a, b) and returns 1. */
static int timing_line(const unsigned short *p, const unsigned short *e, int *a, int *b)
{
    int s = read_time(&p, e), t;
    if (s < 0) return 0;
    while (p < e && *p == ' ') p++;
    if (e - p < 3 || p[0] != '-' || p[1] != '-' || p[2] != '>') return 0;
    p += 3;
    t = read_time(&p, e);
    if (t < 0) return 0;
    *a = s; *b = t;
    return 1;
}

/* Copies one text line into the pool with <tags> and {tags} removed and outer spaces trimmed.
 * Returns the number of units written INCLUDING the terminating NUL, or 0 if the line is empty
 * once stripped. */
static int copy_line(const unsigned short *p, const unsigned short *e, unsigned short *dst)
{
    int o = 0;
    while (p < e)
    {
        unsigned short c = *p;
        if (c == '<' || c == '{')
        {
            unsigned short close = (c == '<') ? '>' : '}';
            const unsigned short *q = p + 1;
            while (q < e && *q != close) q++;
            if (q < e) { p = q + 1; continue; }      /* a real tag: drop it */
        }
        if (c == '\t') c = ' ';
        if (o < SUBS_MAX_LINE - 1 && !(o == 0 && c == ' ')) dst[o++] = c;
        p++;
    }
    while (o > 0 && dst[o - 1] == ' ') o--;
    if (o == 0) return 0;
    dst[o++] = 0;
    return o;
}

static int cue_cmp(const void *a, const void *b)
{
    return ((const Cue *)a)->start - ((const Cue *)b)->start;
}

/* Appends one cue whose text is [p,e), split into lines at ASS "\N" / "\n" and at `sep` (MicroDVD
 * uses '|'; 0 for none). "\h" is a hard space. Returns 1 if a cue with text was added. */
static int add_cue(int start, int end, const unsigned short *p, const unsigned short *e,
                   unsigned short sep, int *pool_used)
{
    if (g_ncues >= SUBS_MAX_CUES || end <= start) return 0;
    Cue c;
    c.start = start; c.end = end; c.text = *pool_used; c.nlines = 0;
    unsigned short line[SUBS_MAX_LINE * 2];
    int ln = 0;
    for (const unsigned short *q = p; ; q++)
    {
        int brk = 0, skip = 0;
        if (q >= e) brk = 1;
        else if (*q == '\\' && q + 1 < e && (q[1] == 'N' || q[1] == 'n')) { brk = 1; skip = 1; }
        else if (sep && *q == sep) brk = 1;
        if (brk)
        {
            if (c.nlines < KI_SUBS_MAX_LINES)
            {
                int n = copy_line(line, line + ln, g_pool + *pool_used);
                if (n > 0) { *pool_used += n; c.nlines++; }
            }
            ln = 0;
            if (q >= e) break;
            q += skip;
            continue;
        }
        unsigned short ch = *q;
        if (ch == '\\' && q + 1 < e && q[1] == 'h') { ch = ' '; q++; }
        if (ln < (int)(sizeof(line) / sizeof(line[0]))) line[ln++] = ch;
    }
    if (c.nlines == 0) return 0;
    g_cues[g_ncues++] = c;
    return 1;
}

/* ASS / SSA time: H:MM:SS.cc */
static int ass_time(const unsigned short *p, const unsigned short *e)
{
    int h = 0, m = 0, sec = 0, cs = 0, part = 0, digits = 0;
    for (; p < e; p++)
    {
        if (*p == ' ') continue;
        if (is_digit(*p))
        {
            int d = *p - '0';
            if (part == 0) h = h * 10 + d;
            else if (part == 1) m = m * 10 + d;
            else if (part == 2) sec = sec * 10 + d;
            else if (digits < 2) { cs = cs * 10 + d; digits++; }
        }
        else if (*p == ':' && part < 2) part++;
        else if (*p == '.' && part == 2) part = 3;
        else return -1;
    }
    if (part < 2) return -1;
    if (digits == 1) cs *= 10;
    return ((h * 60 + m) * 60 + sec) * 1000 + cs * 10;
}

static int starts_with(const unsigned short *p, const unsigned short *e, const char *lit)
{
    for (; *lit; lit++, p++) if (p >= e || *p != (unsigned char)*lit) return 0;
    return 1;
}

/* ASS/SSA: the [Events] section's Format line names the fields; Dialogue lines follow it.
 * Text is always the last field and may itself contain commas. Vector drawings ({\p1}) are
 * shapes, not words, and are skipped. Comment: lines are ignored. */
static void parse_ass(const unsigned short *w, int wlen, int *pool_used)
{
    const unsigned short *p = w, *end = w + wlen;
    int nfields = 10, f_start = 1, f_end = 2;   /* the ASS v4+ default order */
    while (p < end)
    {
        const unsigned short *e = p;
        while (e < end && *e != '\n' && *e != '\r') e++;
        if (starts_with(p, e, "Format:"))
        {
            int idx = 0;
            const unsigned short *q = p + 7, *f0 = q;
            for (;; q++)
            {
                if (q >= e || *q == ',')
                {
                    const unsigned short *a = f0, *b = q;
                    while (a < b && *a == ' ') a++;
                    if (starts_with(a, b, "Start")) f_start = idx;
                    else if (starts_with(a, b, "End")) f_end = idx;
                    idx++;
                    if (q >= e) break;
                    f0 = q + 1;
                }
            }
            nfields = idx;
        }
        else if (starts_with(p, e, "Dialogue:"))
        {
            const unsigned short *q = p + 9, *f0 = q;
            const unsigned short *fs[16], *fe[16];
            int idx = 0;
            for (; q < e && idx < nfields - 1 && idx < 15; q++)
                if (*q == ',') { fs[idx] = f0; fe[idx] = q; idx++; f0 = q + 1; }
            if (idx == nfields - 1 && f_start < idx && f_end < idx)
            {
                int a = ass_time(fs[f_start], fe[f_start]);
                int b = ass_time(fs[f_end], fe[f_end]);
                int drawing = 0;
                for (const unsigned short *t = f0; t + 2 < e; t++)
                    if (t[0] == '\\' && t[1] == 'p' && t[2] >= '1' && t[2] <= '9') { drawing = 1; break; }
                if (a >= 0 && b >= 0 && !drawing) add_cue(a, b, f0, e, 0, pool_used);
            }
        }
        p = e;
        while (p < end && (*p == '\n' || *p == '\r')) p++;
    }
}

/* MicroDVD: {start}{end}text, in video frames, lines split by '|'. A first cue of {1}{1}23.976
 * declares the frame rate and is not shown. */
static void parse_microdvd(const unsigned short *w, int wlen, int *pool_used)
{
    const unsigned short *p = w, *end = w + wlen;
    int fps = g_fps_milli, first = 1;
    while (p < end)
    {
        const unsigned short *e = p;
        while (e < end && *e != '\n' && *e != '\r') e++;
        long v[2] = { 0, 0 };
        const unsigned short *q = p;
        int ok = 1;
        for (int k = 0; k < 2 && ok; k++)
        {
            if (q >= e || *q != '{') { ok = 0; break; }
            q++;
            int digits = 0;
            while (q < e && is_digit(*q)) { v[k] = v[k] * 10 + (*q - '0'); q++; digits++; }
            if (q >= e || *q != '}' || (!digits && k == 0)) { ok = 0; break; }
            if (!digits) v[1] = -1;          /* {123}{} : open end, closed by the next cue */
            q++;
        }
        if (ok)
        {
            if (first && v[0] == 1 && v[1] == 1)
            {
                /* frame-rate declaration */
                long r = 0, frac = 0, fd = 0;
                const unsigned short *t = q;
                while (t < e && is_digit(*t)) { r = r * 10 + (*t - '0'); t++; }
                if (t < e && (*t == '.' || *t == ',')) for (t++; t < e && is_digit(*t) && fd < 3; t++, fd++) frac = frac * 10 + (*t - '0');
                while (fd < 3) { frac *= 10; fd++; }
                if (r > 0) fps = (int)(r * 1000 + frac);
            }
            else
            {
                int a = (int)(v[0] * 1000000LL / fps);
                int b = v[1] < 0 ? a + 3000 : (int)(v[1] * 1000000LL / fps);
                add_cue(a, b, q, e, '|', pool_used);
            }
            first = 0;
        }
        p = e;
        while (p < end && (*p == '\n' || *p == '\r')) p++;
    }
}

/* What the text is: 1 = ASS/SSA, 2 = MicroDVD, 0 = SubRip. Decided by the first lines. */
static int detect(const unsigned short *w, int wlen)
{
    const unsigned short *p = w, *end = w + wlen;
    for (int lines = 0; p < end && lines < 40; lines++)
    {
        const unsigned short *e = p;
        while (e < end && *e != '\n' && *e != '\r') e++;
        while (p < e && (*p == ' ' || *p == 0xFEFF)) p++;
        if (starts_with(p, e, "[Script Info]") || starts_with(p, e, "[Events]") ||
            starts_with(p, e, "Dialogue:")) return 1;
        if (p < e && *p == '{' && p + 1 < e && is_digit(p[1])) return 2;
        p = e;
        while (p < end && (*p == '\n' || *p == '\r')) p++;
    }
    return 0;
}

int ki_subs_parse(const unsigned char *buf, int len)
{
    int wlen = 0, pool_used = 0, in_cue = 0;
    int last_off = 0, last_is_number = 0;      /* the most recent text line of the open cue */
    unsigned short *w;
    const unsigned short *p, *end;
    Cue cur;

    ki_subs_free();
    if (!buf || len <= 0) return 0;

    w = to_ucs2(buf, len, &wlen);
    if (!w) return -1;
    /* The stripped text is never longer than the source, plus one NUL per line. */
    g_pool = (unsigned short *)malloc(((size_t)wlen + 2) * 2 * sizeof(unsigned short));
    g_cues = (Cue *)malloc(sizeof(Cue) * SUBS_MAX_CUES);
    if (!g_pool || !g_cues) { free(w); ki_subs_free(); return -1; }

    memset(&cur, 0, sizeof(cur));
    p = w; end = w + wlen;
    int fmt = detect(w, wlen);
    if (fmt == 1) parse_ass(w, wlen, &pool_used);
    else if (fmt == 2) parse_microdvd(w, wlen, &pool_used);
    while (fmt == 0 && p <= end)
    {
        const unsigned short *e = p;
        int a, b, blank;
        while (e < end && *e != '\n' && *e != '\r') e++;

        blank = 1;
        for (const unsigned short *q = p; q < e; q++) if (*q != ' ' && *q != '\t' && *q != 0xFEFF) { blank = 0; break; }

        if (timing_line(p, e, &a, &b))
        {
            /* A timing line always opens a cue, even without the blank line some files omit. In
             * such a file the line just before it was this cue's index number, already taken as
             * the previous cue's last text line: give it back. */
            if (in_cue && cur.nlines > 0 && last_is_number) { cur.nlines--; pool_used = last_off; }
            if (in_cue && cur.nlines > 0 && g_ncues < SUBS_MAX_CUES) g_cues[g_ncues++] = cur;
            cur.start = a; cur.end = b; cur.text = pool_used; cur.nlines = 0;
            in_cue = 1;
            last_is_number = 0;
        }
        else if (blank)
        {
            if (in_cue && cur.nlines > 0 && g_ncues < SUBS_MAX_CUES) g_cues[g_ncues++] = cur;
            in_cue = 0;
        }
        else if (in_cue && cur.nlines < KI_SUBS_MAX_LINES)
        {
            int n = copy_line(p, e, g_pool + pool_used);
            if (n > 0)
            {
                last_off = pool_used;
                last_is_number = 1;
                for (int k = 0; k < n - 1; k++)
                    if (!is_digit(g_pool[pool_used + k])) { last_is_number = 0; break; }
                pool_used += n;
                cur.nlines++;
            }
        }
        else if (in_cue) last_is_number = 0;   /* a line past the cap: not the one before a timing */
        /* else: the index number before a timing line, or text past the line cap — ignored */

        if (e >= end) break;
        p = e + 1;
        if (*e == '\r' && p < end && *p == '\n') p++;
    }
    if (fmt == 0 && in_cue && cur.nlines > 0 && g_ncues < SUBS_MAX_CUES) g_cues[g_ncues++] = cur;

    free(w);
    if (g_ncues == 0) { ki_subs_free(); return 0; }
    qsort(g_cues, (size_t)g_ncues, sizeof(Cue), cue_cmp);
    g_maxdur = 0;
    for (int i = 0; i < g_ncues; i++)
        if (g_cues[i].end - g_cues[i].start > g_maxdur) g_maxdur = g_cues[i].end - g_cues[i].start;
    return g_ncues;
}

int ki_subs_at(int ms, const unsigned short **lines, int max_lines)
{
    int lo = 0, hi = g_ncues - 1, last = -1, n = 0;

    /* Last cue that has started... */
    while (lo <= hi)
    {
        int mid = (lo + hi) / 2;
        if (g_cues[mid].start <= ms) { last = mid; lo = mid + 1; } else hi = mid - 1;
    }
    if (last < 0) return 0;

    /* ...then every cue still running at `ms`, oldest first: ASS fansubs run a sign and a line
     * of dialogue at once. Nothing older than the longest cue can still be showing. */
    int first = last;
    while (first > 0 && g_cues[first - 1].start >= ms - g_maxdur) first--;
    for (int i = first; i <= last && n < max_lines; i++)
    {
        if (ms >= g_cues[i].end) continue;
        const unsigned short *t = g_pool + g_cues[i].text;
        for (int k = 0; k < g_cues[i].nlines && n < max_lines; k++)
        {
            lines[n++] = t;
            while (*t) t++;
            t++;
        }
    }
    return n;
}

/* ---- finding and reading the file (PSP only) ------------------------------------------------ */

#ifndef KI_SUBS_HOST
#include <pspiofilemgr.h>

static int load_file(const char *path)
{
    SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0);
    unsigned char *buf;
    int size, got, n;

    if (fd < 0) return 0;                       /* no such file: the ordinary case */
    size = (int)sceIoLseek(fd, 0, PSP_SEEK_END);
    sceIoLseek(fd, 0, PSP_SEEK_SET);
    if (size <= 0 || size > SUBS_MAX_FILE) { sceIoClose(fd); return size == 0 ? 0 : -1; }
    buf = (unsigned char *)malloc((size_t)size);
    if (!buf) { sceIoClose(fd); return -1; }
    got = sceIoRead(fd, buf, (SceSize)size);
    sceIoClose(fd);
    n = (got == size) ? ki_subs_parse(buf, size) : -1;
    free(buf);
    return n;
}

int ki_subs_load(const char *video_path)
{
    static const char *const EXT[] = { ".srt", ".SRT", ".ass", ".ASS", ".ssa", ".SSA", ".sub", ".SUB" };
    char path[600];
    const char *dot = NULL;
    size_t stem;

    ki_subs_free();
    if (!video_path) return 0;
    /* '.' (0x2E) and '/' (0x2F) are never CP932 trail bytes, so a byte scan is safe here. */
    for (const char *q = video_path; *q; q++)
    {
        if (*q == '.') dot = q;
        else if (*q == '/') dot = NULL;
    }
    stem = dot ? (size_t)(dot - video_path) : strlen(video_path);
    if (stem + 5 > sizeof(path)) return 0;
    for (int i = 0; i < (int)(sizeof(EXT) / sizeof(EXT[0])); i++)
    {
        int n;
        memcpy(path, video_path, stem);
        strcpy(path + stem, EXT[i]);
        n = load_file(path);
        if (n != 0) return n;                   /* loaded, or failed on a file that exists */
    }
    return 0;
}
#endif
