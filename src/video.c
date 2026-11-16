#include <pspkernel.h>
#include <pspaudio.h>
#include <psputility.h>
#include <pspiofilemgr.h>
#include <pspmpeg.h>
#include <pspaudiocodec.h>
#include <malloc.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#include "video.h"
#include "mp4.h"

/* Crash breadcrumb log: append one line, flushed to disk immediately, so the LAST line written
 * survives a hard power-off and names the exact call that killed the console. Read after a crash. */
static int g_vlog_on;
static void vlog(const char *fmt, ...)
{
    if (!g_vlog_on) return;
    char buf[160];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    int fd = sceIoOpen("ms0:/kiyomi_vlog.txt", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd >= 0) { sceIoWrite(fd, buf, n); sceIoClose(fd); }
}
static void vlog_hex(const char *tag, const unsigned char *p, int n)
{
    if (!g_vlog_on) return;
    vlog("%s (%d bytes):\n", tag, n);
    char line[3*16 + 2];
    for (int i = 0; i < n; i += 16)
    {
        int j = 0, k;
        for (k = 0; k < 16 && i + k < n; k++)
            j += snprintf(line + j, sizeof(line) - j, "%02x ", p[i + k]);
        line[j++] = '\n'; line[j] = 0;
        vlog("%s", line);
    }
}
static int g_pack_dumped;
static int g_pix_dumped;
static int g_au_dumped;

/* H.264 + AAC playback on the Media Engine. See video.h for the shape of the route and why CSC
 * writes to the framebuffer rather than a texture.
 *
 * WHAT IS MEASURED AND WHAT IS NOT. The offsets and call order below come from Jpcsp's HLE of
 * these modules (byte-exact) cross-checked against the pspsdk headers. Three things Jpcsp CANNOT
 * settle, because it feeds bytes to a lenient software decoder rather than the real ME, are marked
 * VERIFY and built as single-point toggles so hardware can decide them without a rewrite:
 *
 *   1. NAL framing (VID_ANNEXB)  — does the ME AVC decoder want Annex-B 00000001 start codes with
 *      SPS/PPS prepended, or the raw mp4 length-prefixed sample? Annex-B is the documented answer
 *      and the default here; flip VID_ANNEXB to 0 to feed the sample untouched.
 *   2. Chroma plane order (VID_CR_CB_SWAP) — the decode output hands back plane pointers Jpcsp does
 *      not label; if colour comes out with red and blue right but greens/purples wrong, the Cr/Cb
 *      pair is swapped. One #define.
 *   3. AAC rate/channels — Jpcsp reads no rate field, so the work-area offset for it is unknown.
 *      We do not need it for OUTPUT: the sample rate comes from the container's AudioSpecificConfig
 *      (mp4.c already parsed it) and drives the SRC channel. Whether the decoder itself needs to be
 *      told is the open question — flagged at the audio init.
 *
 * This is the same measure-first bargain every other file here made with the hardware. */

/* ---- error channel ------------------------------------------------------------------------- */

static char g_err[160];
static const char *g_error;
static void fail(const char *why) { snprintf(g_err, sizeof(g_err), "%s", why); g_error = g_err; }
const char *ki_video_error(void) { return g_error; }

/* What sceUtilityLoadModule returned for each AV module at init. Kept so a decoder failure can say
 * whether the module was even up — ki_audio_init loads AVCODEC first (for sceMp3), so video's own
 * load of it comes back "already loaded", which is not an error and must not stop init. */
static int g_mod_avc = 1;
static int g_mod_aac = 1;

/* fail(), but carrying the sce return code and the module state — a bare "open failed" cost a boot
 * cycle on the audio path and taught us nothing; the number is the diagnosis. */
static void fail_rc(const char *what, int rc)
{
    snprintf(g_err, sizeof(g_err), "%s=0x%08X  avc=0x%08X aac=0x%08X",
             what, (unsigned)rc, (unsigned)g_mod_avc, (unsigned)g_mod_aac);
    g_error = g_err;
}

/* ---- tunables the hardware gets to overrule --------------------------------------------------
 *
 * See the header block above. Wrong guesses here are a black screen or wrong colours, not a
 * crash — and each is one line to flip once the panel has spoken. */
#define VID_ANNEXB      1     /* 1: rewrite length prefixes to 00000001 and prepend SPS/PPS */
#define VID_CR_CB_SWAP  0     /* 1: swap the Cr/Cb plane pointers into CSC */

/* ---- decoder contexts (sizes are exact Jpcsp constants; over-aligned to a cache line) ------- */

/* 96 bytes for video, 108 for audio. Both are read and written by the ME, so both are 64-byte
 * aligned and flushed out of the cache before every ME call — the ME sees main memory through its
 * own path and a dirty line left in the CPU cache is a frame of garbage it never sees updated. */
/* ---- sceMpeg AVC decoder (the route sceVideocodec's undocumented decode call would not give us)
 *
 * The proven PSP path: feed the H.264 elementary stream through sceMpeg's ringbuffer, register it
 * as an AVC stream, pull access units with sceMpegGetAvcAu, and sceMpegAvcDecode each straight to
 * an RGBA framebuffer — the decoder does the colour conversion itself (format 8888), so there is no
 * separate CSC step. Data MUST go through the ringbuffer (a callback copies our ES in); the AU does
 * not carry the bytes. */
#define VID_RING_PACKETS 512                 /* 512 * 2048 = 1MB ring — a comfortable GOP of slack */
#define FRAME_STRIDE     512                 /* framebuffer width in pixels */
#define FRAME_W          480
#define FRAME_H          272

static SceMpeg          g_mpeg;              /* the mpeg handle (an opaque void*) */
static SceMpegRingbuffer g_ring;
static SceMpegStream    *g_avc_stream;
static SceMpegAu         g_avc_au;
static unsigned char    *g_ringdata;         /* ring storage */
static unsigned char    *g_mpegdata;         /* mpeg handle storage */
static void             *g_esbuf;            /* AVC ES buffer in use */
static void             *g_esbuf_big;        /* our own large ES buffer (sceMpeg's is only ~8KB) */
static int               g_esbuf_owned;      /* 1 => from sceMpegMallocAvcEsBuf (must Free) */
#define ES_BIG (512 * 1024)

/* The decoded frame lives here (its own 512x272 RGBA buffer) and is copied to whichever back
 * framebuffer each UI frame — unlike CSC, sceMpegAvcDecode advances the stream every call, so the
 * frame cannot simply be re-emitted into both double-buffers; it is kept and blitted. */
/* Decode-ahead frame queue. The ME keeps its own reference frames in EDRAM, so these output buffers
 * are just display targets — we decode several frames ahead into a ring and pop them at the display
 * rate, so the per-GOP session rebuild (a brief decode stall) stays hidden behind buffered frames. */
#define NVBUF 8
static unsigned int     *g_vbuf[NVBUF];      /* each 512*272 RGBA, 64-aligned */
static volatile int      g_wr, g_rd, g_disp; /* decode-write idx, display-read idx, buffer being shown */
#define VQ_COUNT() (((g_wr) - (g_rd) + NVBUF) % NVBUF)   /* frames queued, ready to display */

static unsigned long g_actx[27]  __attribute__((aligned(64)));   /* sceAudiocodec work area */
static unsigned char g_ain[0x600] __attribute__((aligned(64)));  /* one AAC access unit in */

/* Decoded-PCM ring: the AAC decoder runs AHEAD, banking finished 1024-frame blocks here; a separate
 * output thread drains them into the SRC channel. This is what stops the crunch — video decoding
 * seizes the single Media Engine in bursts (a whole-GOP RingbufferPut + several AvcDecodes back to
 * back), and with decode wired straight to sceAudioSRCOutputBlocking those bursts made the audio
 * thread miss its ~21 ms output deadline and underrun. ~0.5 s of slack absorbs the worst GOP stall. */
#define APCM_RING 24
static short g_pcmring[APCM_RING][2048] __attribute__((aligned(64)));  /* [block][1024 frames*2ch] */
static volatile int g_pcm_wr, g_pcm_rd;
#define PCM_COUNT() (((g_pcm_wr) - (g_pcm_rd) + APCM_RING) % APCM_RING)

/* The video access unit, assembled: [SPS][PPS] on a keyframe, then the sample with its NAL length
 * prefixes turned into start codes. 512KB covers a 480x272 keyframe with room to spare — a corrupt
 * size is refused against this rather than malloc'd blindly. */
#define AU_CAP (512 * 1024)
static unsigned char *g_au;

/* ---- the stream ---------------------------------------------------------------------------- */

static Mp4 g_mp4;
static int g_mp4_open;
static int g_fd  = -1;    /* video sample reads, from the UI thread */
static long long g_file_bytes;   /* whole-file size, for the info overlay's bitrate estimate */
static int g_afd = -1;    /* audio sample reads, from the audio thread — a SEPARATE fd so the two */
                          /* threads' lseek+read pairs cannot interleave on one file position */

static volatile KiVideoState g_state = KV_STOPPED;
static volatile int g_quit;
static volatile int g_finished;
static volatile int g_seek_ms = -1;     /* >=0: a seek the threads have not taken up yet */

static int g_have_edram_a;
static int g_have_frame;                 /* g_frame holds a decoded frame worth blitting */
static int g_src_open;

/* sceMpeg is created and torn down PER VIDEO — unlike sceVideocodec it exposes sceMpegDelete, so a
 * clean Create/Delete each play avoids any carried-over decoder state. sceMpegInit itself is global
 * and done once at ki_video_init. The AAC decoder is still set up once (g_ac_ready). */
static int g_mpeg_created;               /* sceMpegCreate done for the current video */
static int g_ac_ready;                   /* audiocodec CheckNeedMem+GetEDRAM+Init done */

/* Decode bookkeeping the play loop reads (never shown on screen): g_dbg_rc is the last
 * sceMpegGetAvcAu return — a GOP is drained once the ES is exhausted AND getAu stops returning 0;
 * g_dbg_fed/g_dbg_img gate the PMF self-test's auto-pause. */
static int g_dbg_fed, g_dbg_img, g_dbg_rc;

/* Serialises the two ME users. The video decode + CSC run on the UI thread, the audio decode on
 * its own; the codec library is not documented as re-entrant across them, and one mutex is far
 * cheaper than debugging an ME lockup from a photograph. */
static SceUID g_me_mutex = -1;
static void me_lock(void)   { if (g_me_mutex >= 0) sceKernelWaitSema(g_me_mutex, 1, 0); }
static void me_unlock(void) { if (g_me_mutex >= 0) sceKernelSignalSema(g_me_mutex, 1); }

/* ---- video timing: presentation ticks walked out of stts ----------------------------------- */

/* stts is run-length (sample_count, sample_delta). Rather than sum from zero every frame, the
 * decode walks it forward one sample at a time and seeks reset it. This mirrors how the demuxer
 * keeps the tables compressed instead of expanding a per-sample array. */
typedef struct {
    int      idx;          /* next video sample to decode */
    long long ticks;       /* presentation tick of sample idx */
    int      run;          /* current stts entry */
    int      run_left;     /* samples left in this run */
} VClock;
static VClock g_v;

static unsigned stts_delta(const Mp4Track *t, int run)
{
    if (run < 0 || run >= t->stts_n) return 0;
    return t->stts[run * 2 + 1];
}

static void vclock_reset_to(const Mp4Track *t, int target)
{
    g_v.idx = 0; g_v.ticks = 0; g_v.run = 0;
    g_v.run_left = (t->stts_n > 0) ? (int)t->stts[0] : 0x7fffffff;

    while (g_v.idx < target)
    {
        g_v.ticks += stts_delta(t, g_v.run);
        g_v.idx++;
        if (--g_v.run_left <= 0 && g_v.run + 1 < t->stts_n)
        { g_v.run++; g_v.run_left = (int)t->stts[g_v.run * 2 + 0]; }
    }
}

static void vclock_advance(const Mp4Track *t)
{
    g_v.ticks += stts_delta(t, g_v.run);
    g_v.idx++;
    if (--g_v.run_left <= 0 && g_v.run + 1 < t->stts_n)
    { g_v.run++; g_v.run_left = (int)t->stts[g_v.run * 2 + 0]; }
}

static int ticks_to_ms(const Mp4Track *t, long long ticks)
{
    if (t->timescale == 0) return 0;
    return (int)(ticks * 1000 / t->timescale);
}

/* Largest keyframe sample number (0-based) at or before `sample`. stss is 1-based; absent means
 * every sample is a keyframe. */
static int keyframe_at_or_before(const Mp4Track *t, int sample)
{
    if (!t->stss || t->stss_n == 0) return sample;
    int best = 0;
    for (int i = 0; i < t->stss_n; i++)
    {
        int s = (int)t->stss[i] - 1;
        if (s <= sample && s > best) best = s;
        if (s > sample) break;          /* stss is ascending */
    }
    return best;
}

/* ---- master clock -------------------------------------------------------------------------- */

/* Audio is the clock when there is audio: sceAudioSRCOutputBlocking paces the audio thread to real
 * time and the decoded-sample count is the wall clock, exactly as the MP3 path does it. With no
 * audio track, the video's own presentation time is the clock and the frame pacing free-runs off
 * sceKernelGetSystemTimeWide instead. */
static volatile long long g_audio_samples;   /* total AAC samples pushed to the SRC */
static int g_arate;                           /* from the ASC — the output rate */
static int g_audio_ok;                        /* AAC decoder set up: audio drives the clock */
static char g_audio_note[128];                /* why audio is off, for the overlay; "" when fine */
const char *ki_video_audio_note(void) { return g_audio_note[0] ? g_audio_note : (void *)0; }

static long long g_video_base_us;             /* system time when the audio-less clock started */
static long long g_paused_us;                 /* accumulated paused time, so pause freezes it */
static long long g_pause_started_us;

static int master_ms(void)
{
    if (g_audio_ok && g_arate > 0)
        return (int)(g_audio_samples * 1000 / g_arate);

    long long now = (long long)sceKernelGetSystemTimeWide();
    long long paused = g_paused_us + (g_state == KV_PAUSED ? now - g_pause_started_us : 0);
    return (int)((now - g_video_base_us - paused) / 1000);
}

int ki_video_position_ms(void) { return (g_state == KV_STOPPED) ? 0 : master_ms(); }

int ki_video_duration_ms(void)
{
    const Mp4Track *t = &g_mp4.vtrk;
    if (t->present && t->timescale) return (int)(t->duration * 1000 / t->timescale);
    const Mp4Track *a = &g_mp4.atrk;
    if (a->present && a->timescale) return (int)(a->duration * 1000 / a->timescale);
    return 0;
}

int ki_video_width(void)  { return g_mp4.width; }
int ki_video_height(void) { return g_mp4.height; }

KiVideoState ki_video_state(void) { return g_state; }

int ki_video_take_finished(void)
{
    int f = g_finished; g_finished = 0; return f;
}

/* ---- reading a sample off the card --------------------------------------------------------- */

static int read_sample(int fd, unsigned long long off, unsigned size, unsigned char *dst, int cap)
{
    if ((int)size > cap) return -1;
    if (sceIoLseek(fd, (long long)off, PSP_SEEK_SET) < 0) return -1;
    return sceIoRead(fd, dst, (int)size);
}

/* ---- video: assemble one access unit and hand it to the ME --------------------------------- */

/* Turns MP4 sample bytes into what the AVC decoder is fed. In Annex-B mode: on a keyframe prepend
 * SPS then PPS (each 00000001 + NAL), then copy the sample rewriting every `nal_len_size`-byte
 * big-endian length prefix into a 00000001 start code. The mp4 stores concatenated
 * [len][NAL][len][NAL]... — the same walk the demuxer's self-check reads the first prefix from.
 * Returns assembled length, or -1. */
static int assemble_au(const unsigned char *sample, int slen, int keyframe, unsigned char *out, int cap)
{
#if VID_ANNEXB
    static const unsigned char SC[4] = { 0, 0, 0, 1 };
    int n = 0;
    int ls = g_mp4.nal_len_size;

    if (keyframe)
    {
        if (n + 4 + g_mp4.sps_len + 4 + g_mp4.pps_len > cap) return -1;
        memcpy(out + n, SC, 4); n += 4;
        memcpy(out + n, g_mp4.sps, g_mp4.sps_len); n += g_mp4.sps_len;
        memcpy(out + n, SC, 4); n += 4;
        memcpy(out + n, g_mp4.pps, g_mp4.pps_len); n += g_mp4.pps_len;
    }

    int p = 0;
    while (p + ls <= slen)
    {
        unsigned nlen = 0;
        for (int k = 0; k < ls; k++) nlen = (nlen << 8) | sample[p + k];
        p += ls;
        if (nlen == 0 || p + (int)nlen > slen) break;      /* trust the table, not a stray length */

        if (n + 4 + (int)nlen > cap) return -1;
        memcpy(out + n, SC, 4); n += 4;
        memcpy(out + n, sample + p, nlen); n += (int)nlen;
        p += (int)nlen;
    }
    return n;
#else
    (void)keyframe;
    if (slen > cap) return -1;
    memcpy(out, sample, slen);
    return slen;
#endif
}

/* ---- in-RAM PSMF muxer ---------------------------------------------------------------------
 *
 * sceMpeg only decodes a PSMF/PMF stream, never bare H.264 — sceMpegGetAvcAu could not parse the
 * elementary stream (0x80618001) and the raw ES-buffer path crashed. So the demuxer's access units
 * are wrapped, on the fly, into a minimal PSMF: a 0x800 header (parsed once via
 * sceMpegQueryStreamOffset), then an MPEG-2 Program Stream body of 2048-byte packs served through
 * the ring callback. Each pack is [pack header][one video PES carrying a slice of the current AU,
 * Annex-B][padding PES], to the byte layout PPSSPP's scePsmf/sceMpeg parsers validate. Big-endian.
 *
 * The AVC the ME wants: each AU begins with an access-unit delimiter (NAL 9), SPS+PPS are in-band
 * before every IDR, NALs carry 00000001 start codes. (SEI is omitted in this first pass — flagged
 * as the least-certain requirement; added if the decoder rejects the stream.) */
#define PACK_SIZE     2048
#define PACK_PAYLOAD  2000            /* ES bytes per pack; room for pack(14)+PES(19)+pad-PES(6) */

static int      g_es_eof;            /* whole track muxed */
static int      g_mux_hdr_done;      /* the header was handed to sceMpegQueryStreamOffset */
static int      g_mux_sample;        /* next video sample to wrap */
static int      g_mux_pos, g_mux_len;/* byte cursor within the current AU's ES (staged in g_au) */
static int      g_mux_au_start;      /* next PES is the first of its AU (carries PTS/DTS) */
static int      g_mux_first_pack;    /* the very first pack carries the system header */
static int      g_mux_need_dir;      /* emit a 0x1BF directory before the current chunk's first pack */
static int      g_dec_frame;         /* decode-side frame index (which AU getAu just handed us) */
static int      g_gop_start, g_gop_end;  /* current GOP's frame range [start, end); one per session */
static int      segment_start(int startFrame);   /* open a fresh per-GOP session (defined below) */
static void     mpeg_session_close(void);
static long long g_mux_scr;          /* running SCR, 90kHz-ish; sceMpeg does not validate it */
static int      g_mux_frame_90k;     /* per-frame 90kHz increment */
static unsigned  g_stream_size;      /* MPEG-PS body size, for the header */
static long long g_total_dur_90k;
static unsigned char g_psmf_hdr[PACK_SIZE] __attribute__((aligned(64)));
static unsigned char g_dir[PACK_SIZE];       /* generated private_stream_2 directory payload */
static int      g_dir_len, g_dir_frames;     /* payload length; frames it covers */

/* PMF SELF-TEST: feed a real .pmf's own program-stream packs (read straight from the file) through
 * the identical ring -> GetAvcAu -> AvcDecode pipeline. If a real PMF decodes here but our muxed MP4
 * does not, the decode path works and the fault is purely our muxing; if a real PMF also fails, plain
 * user-mode sceMpeg cannot decode AVC on this hardware and muxing is the wrong battle. */
static int      g_pmf_mode;
static int      g_pmf_nodecode;      /* isolation: pull AUs but never call sceMpegAvcDecode */
static int      g_pmf_fd = -1;
static unsigned g_pmf_pos, g_pmf_end;

static void wr32be(unsigned char *p, unsigned v){ p[0]=v>>24; p[1]=v>>16; p[2]=v>>8; p[3]=v; }
static void wr16be(unsigned char *p, unsigned v){ p[0]=v>>8; p[1]=v; }
static void wr_ts6(unsigned char *p, long long t){ p[0]=0; p[1]=0; wr32be(p+2,(unsigned)t); }

/* 5-byte PES timestamp, `prefix` nibble = 0x2 (PTS-only), 0x3 (PTS when DTS present), 0x1 (DTS). */
static void wr_pts5(unsigned char *p, long long t, int prefix)
{
    p[0]=(prefix<<4)|((int)((t>>30)&7)<<1)|1;
    p[1]=(t>>22)&0xff;
    p[2]=((int)((t>>15)&0x7f)<<1)|1;
    p[3]=(t>>7)&0xff;
    p[4]=((int)(t&0x7f)<<1)|1;
}

/* Annex-B ES of video sample `i` into g_au: AUD, then (keyframe) SPS+PPS, then the slice NALs.
 * Returns length. assemble_au already does SPS/PPS + start-code conversion; the AUD is prepended. */
static int build_au_es(int i, int *key)
{
    const Mp4Track *t = &g_mp4.vtrk;
    unsigned long long off; unsigned size;
    if (!ki_mp4_sample(t, i, &off, &size, key)) return 0;
    unsigned char *scratch = g_au + AU_CAP;
    int n = read_sample(g_fd, off, size, scratch, AU_CAP);
    if (n <= 0) return 0;

    static const unsigned char AUD[6] = { 0,0,0,1, 0x09, 0x10 };
    memcpy(g_au, AUD, 6);
    /* SPS/PPS go in the GOP's keyframe (the first AU of each fresh session), which is where the
     * decoder needs them. */
    int rest = assemble_au(scratch, n, (i == g_gop_start), g_au + 6, AU_CAP - 6);
    if (rest <= 0) return 0;
    return 6 + rest;
}

static int g_muxlog;   /* bounded breadcrumb budget for the mux path */

/* The private_stream_2 directory getAu reads AU sizes from. Re-emitted every DIR_CHUNK frames. */
#define DIR_CHUNK 460
static const unsigned char DIRHDR[14] =
    { 0x01,0xe0,0x00,0x02,0x00,0x02,0x00,0x06,0x00,0x06,0x00,0x00,0x00,0x00 };

static int vid_au_size(int i)
{
    const Mp4Track *t = &g_mp4.vtrk;
    unsigned sz = t->stsz_fixed ? t->stsz_fixed : (t->stsz ? t->stsz[i] : 0);
    /* Matches build_au_es: SPS/PPS in the GOP's keyframe. Keep in lockstep or the stream desyncs. */
    return 6 + ((i == g_gop_start) ? 8 + g_mp4.sps_len + g_mp4.pps_len : 0) + (int)sz;
}
/* Index of the next keyframe strictly after frame i, or stsz_n if none (i.e. end of the last GOP). */
static int vid_next_key(int i)
{
    const Mp4Track *t = &g_mp4.vtrk;
    if (!t->stss || t->stss_n == 0) return i + 1;   /* every frame is its own GOP */
    int lo = 0, hi = t->stss_n - 1, ans = t->stsz_n;
    while (lo <= hi) { int m = (lo+hi)/2, v = (int)t->stss[m] - 1;
        if (v > i) { ans = v; hi = m-1; } else lo = m+1; }
    return ans;
}

/* Build the directory payload for ONE GOP: frames [start, next-keyframe). getAu wants a fresh
 * directory at every IDR — spanning GOPs with one directory crashed at the 2nd keyframe. */
static void build_dir(int start)
{
    int end = vid_next_key(start);
    int nent = end - start;
    if (nent > DIR_CHUNK) nent = DIR_CHUNK;   /* cap to one pack (GOPs are normally well under this) */
    if (nent < 1) nent = 1;
    memcpy(g_dir, DIRHDR, 14);
    int payload = 18 + nent * 4;
    g_dir[14] = ((payload-16)>>8)&0xff; g_dir[15] = (payload-16)&0xff;
    g_dir[16] = (nent>>8)&0xff;         g_dir[17] = nent&0xff;
    int de = 18;
    for (int k = 0; k < nent; k++)
    {
        unsigned v = 0x00800000u | (unsigned)vid_au_size(start + k);
        g_dir[de++]=(v>>24)&0xff; g_dir[de++]=(v>>16)&0xff; g_dir[de++]=(v>>8)&0xff; g_dir[de++]=v&0xff;
    }
    g_dir_len = de;
    g_dir_frames = nent;
}

static int mux_load_next_au(void)
{
    while (g_mux_sample < g_gop_end)         /* this session muxes only the current GOP */
    {
        int f = g_mux_sample;
        int key, len = build_au_es(f, &key);
        g_mux_sample++;
        if (len <= 0) continue;
        g_mux_len = len; g_mux_pos = 0; g_mux_au_start = 1;
        if (f == g_gop_start) { build_dir(f); g_mux_need_dir = 1; }   /* GOP directory, once */
        return 1;
    }
    g_es_eof = 1;   /* this GOP fully muxed */
    return 0;
}

static void build_psmf_header(void)
{
    unsigned char *h = g_psmf_hdr;
    memset(h, 0, PACK_SIZE);
    memcpy(h, "PSMF", 4);
    memcpy(h + 4, "0014", 4);                       /* match real PMFs (was "0015") */
    wr32be(h + 0x08, 0x800);                       /* streamOffset */
    wr32be(h + 0x0C, g_stream_size);               /* streamSize   */
    wr_ts6(h + 0x54, 90000);                       /* first presentation timestamp */
    wr_ts6(h + 0x5A, 90000 + g_total_dur_90k);     /* last  presentation timestamp */
    wr16be(h + 0x80, 1);                           /* numStreams */
    h[0x82] = 0xE0;                                /* video stream id; EPMap fields stay 0 */
    h[0x8E] = FRAME_W / 16;                        /* width/16  = 30 */
    h[0x8F] = FRAME_H / 16;                        /* height/16 = 17 */
}

/* One 2048-byte MPEG-PS pack of the body. Returns 1, or 0 at end of stream. */
static int mux_next_pack(unsigned char *out)
{
    if (g_mux_pos >= g_mux_len && !mux_load_next_au()) return 0;
    if (g_muxlog < 12) { vlog("  pack: sample=%d pos=%d/%d au_start=%d\n",
                              g_mux_sample, g_mux_pos, g_mux_len, g_mux_au_start); g_muxlog++; }

    memset(out, 0, PACK_SIZE);
    int p = 0;
    long long s = g_mux_scr;

    /* pack header: 00 00 01 BA + MPEG-2 SCR(6, base 33 bits + ext 9 bits, marker bits) + mux_rate(3)
     * + stuffing(1) = 14 bytes. The old code wrote a 5-byte MPEG-1 SCR (13-byte header), shifting
     * every following start code by one byte so the demuxer could not parse the pack. */
    out[p++]=0; out[p++]=0; out[p++]=1; out[p++]=0xBA;
    out[p++]=0x40 | (int)(((s>>30)&7)<<3) | 0x04 | (int)((s>>28)&3);  /* '01' base[32:30] m base[29:28] */
    out[p++]=(s>>20)&0xff;                                            /* base[27:20] */
    out[p++]=(int)(((s>>15)&0x1f)<<3) | 0x04 | (int)((s>>13)&3);      /* base[19:15] m base[14:13] */
    out[p++]=(s>>5)&0xff;                                             /* base[12:5] */
    out[p++]=(int)((s&0x1f)<<3) | 0x04;                               /* base[4:0] m ext[8:7]=0 */
    out[p++]=0x01;                                                    /* ext[6:0]=0 marker */
    out[p++]=0x01; out[p++]=0x89; out[p++]=0xC3;   /* program_mux_rate + markers (arbitrary) */
    out[p++]=0xF8;                                  /* reserved + stuffing_length 0 */

    /* A directory is emitted before each DIR_CHUNK's first pack (g_mux_need_dir, set in
     * mux_load_next_au). getAu reads it to size the chunk's AUs. The system header (STD bounds) goes
     * out once, ahead of the very first directory. g_dir holds this chunk's real AU sizes. */
    if (g_mux_need_dir && g_mux_au_start)
    {
        if (g_mux_first_pack)
        {
            static const unsigned char SYSHDR[18] = {
                0x00,0x00,0x01,0xBB, 0x00,0x0C,
                0x80,0xC3,0x51, 0x80,0xF0,0x7F, 0xB9,0xE0,0xFB, 0xBD,0xE0,0x08 };
            memcpy(out + p, SYSHDR, sizeof(SYSHDR)); p += (int)sizeof(SYSHDR);
            g_mux_first_pack = 0;
        }
        out[p++]=0x00; out[p++]=0x00; out[p++]=0x01; out[p++]=0xBF;
        out[p++]=(g_dir_len>>8)&0xff; out[p++]=g_dir_len&0xff;   /* packet length = payload size */
        memcpy(out + p, g_dir, g_dir_len); p += g_dir_len;
        g_mux_need_dir = 0;
    }

    /* video PES: 00 00 01 E0, framed exactly like the real PMF. First PES of an AU carries PTS+DTS
     * and a 3-byte P-STD buffer extension (flags 0x81 0xC1, header_data_length 0x0D); continuation
     * PESes carry no timestamps (flags 0x81 0x00, header_data_length 0x00). */
    out[p++]=0; out[p++]=0; out[p++]=1; out[p++]=0xE0;
    int lenpos = p; p += 2;
    if (g_mux_au_start)
    {
        /* GOP-relative PTS: each session is a fresh PSMF whose header claims first-PTS 90000. */
        long long pts = 90000 + (long long)(g_mux_sample - 1 - g_gop_start) * g_mux_frame_90k;
        out[p++]=0x81;
        out[p++]=0xC1;                              /* PTS+DTS + PES extension present */
        out[p++]=0x0D;                              /* header data length = 13 */
        wr_pts5(out + p, pts, 0x3); p += 5;         /* PTS */
        wr_pts5(out + p, pts, 0x1); p += 5;         /* DTS = PTS (no B-frames) */
        out[p++]=0x1E; out[p++]=0x60; out[p++]=0xFB;/* P-STD buffer ext (from real PMF) */
        g_mux_au_start = 0;
    }
    else
    {
        out[p++]=0x81;
        out[p++]=0x00;                              /* no PTS/DTS/ext */
        out[p++]=0x00;                              /* header data length = 0 */
    }

    /* Fill the rest of the pack with AU payload; if the AU ends first, a padding PES takes the slack. */
    int room = PACK_SIZE - p;
    int au_left = g_mux_len - g_mux_pos;
    int chunk = (au_left < room) ? au_left : room;
    memcpy(out + p, g_au + g_mux_pos, chunk);
    p += chunk;
    g_mux_pos += chunk;
    wr16be(out + lenpos, (unsigned)(p - lenpos - 2));

    /* padding PES fills any remaining bytes of the 2048 pack */
    if (p + 6 <= PACK_SIZE)
    {
        out[p++]=0; out[p++]=0; out[p++]=1; out[p++]=0xBE;
        wr16be(out + p, (unsigned)(PACK_SIZE - p - 2));
    }

    g_mux_scr += 100;
    if (!g_pack_dumped) { vlog_hex("first muxed pack", out, 176); g_pack_dumped = 1; }
    return 1;
}

static SceInt32 ring_cb(ScePVoid pData, SceInt32 numPackets, ScePVoid param)
{
    (void)param;
    unsigned char *dst = (unsigned char *)pData;
    int p;
    if (g_pmf_mode)
    {
        /* Serve the real file's packs verbatim from streamOffset onward. */
        for (p = 0; p < numPackets; p++)
        {
            if (g_pmf_pos >= g_pmf_end) { g_es_eof = 1; break; }
            sceIoLseek(g_pmf_fd, g_pmf_pos, PSP_SEEK_SET);
            int n = sceIoRead(g_pmf_fd, dst + p * PACK_SIZE, PACK_SIZE);
            if (n <= 0) { g_es_eof = 1; break; }
            g_pmf_pos += PACK_SIZE;
        }
        return p;
    }
    for (p = 0; p < numPackets; p++)
        if (!mux_next_pack(dst + p * PACK_SIZE)) break;
    return p;   /* packets produced; 0 => end of stream */
}

/* Pulls the next AVC access unit out of the muxed PSMF ring and decodes it to g_frame — the proven
 * PSP-libpmfplayer path: top up the ring (the callback muxes on demand), sceMpegGetAvcAu, then
 * sceMpegAvcDecode straight to the RGBA framebuffer. Returns 1 when a frame was produced. */
static int decode_next_frame(void)
{
    /* NO file I/O anywhere in this ME-locked region — vlog's sceIo* calls between getAu and
     * AvcDecode were disrupting the Media Engine mid-decode (crash at a shifting frame). */
    me_lock();
    int avail = sceMpegRingbufferAvailableSize(&g_ring);
    if (avail > 0) sceMpegRingbufferPut(&g_ring, avail, avail);

    SceInt32 unk = 0;
    int gr = sceMpegGetAvcAu(&g_mpeg, g_avc_stream, &g_avc_au, &unk);
    SceInt32 init = 0;
    /* Decode into the queue's write slot. The 4th arg is a POINTER TO the framebuffer pointer. A
     * frame is ready when the decoder sets init=1; the call's own return isn't otherwise needed. */
    void *outbuf = g_vbuf[g_wr];
    if (gr == 0 && !g_pmf_nodecode)
        sceMpegAvcDecode(&g_mpeg, &g_avc_au, FRAME_STRIDE, &outbuf, &init);
    me_unlock();

    if (init)
    {
        sceKernelDcacheInvalidateRange(g_vbuf[g_wr], FRAME_STRIDE * FRAME_H * 4);
        g_wr = (g_wr + 1) % NVBUF;             /* enqueue this frame for display */
    }

    g_dbg_fed++;
    g_dbg_rc  = gr;

    if (g_pmf_nodecode) { if (gr == 0) g_dbg_img++; return 0; }  /* img = AUs pulled, no decode */
    if (gr == 0 && init) { g_dbg_img++; return 1; }
    return 0;
}

/* Copies the decoded frame into the back framebuffer (512 stride), CENTERED, with the surrounding
 * area cleared to black. The ME writes each frame top-left in g_vbuf at FRAME_STRIDE pitch at the
 * video's true coded size (e.g. 480x272 for 16:9, 368x272 for 4:3). We must (a) copy only the real
 * width/height — not a fixed 480 — or the stale right/bottom of the reused buffer (a previously
 * played wider video's last frame) bleeds in, and (b) center it so 4:3 clips sit in the middle with
 * clean pillarbox bars instead of jammed to the left. */
/* Screen scaling mode (see video.h). Persists across videos. */
static int g_zoom;
void ki_video_set_zoom(int mode) { g_zoom = (mode < 0 || mode > 2) ? 0 : mode; }
int  ki_video_zoom(void)         { return g_zoom; }

/* Software output volume, 0..100 percent, scaled into the SRC output level. Independent of (and on
 * top of) the PSP's hardware volume keys — this is the one the app can show a bar for. Persists. */
static int g_volume = 100;
void ki_video_set_volume(int pct) { g_volume = pct < 0 ? 0 : (pct > 100 ? 100 : pct); }
int  ki_video_volume(void)        { return g_volume; }

void ki_video_info(char *out, int cap)
{
    int fps = ki_mp4_fps_milli(&g_mp4);              /* fps * 1000 */
    int dur = ki_video_duration_ms();
    int kbps = (dur > 0) ? (int)(g_file_bytes * 8 / dur) : 0;   /* bytes*8 / ms == kbps */

    char aud[48];
    if (g_mp4.has_audio)
        snprintf(aud, sizeof(aud), "AAC %d.%dkHz %dch",
                 g_arate / 1000, (g_arate % 1000) / 100, g_mp4.achannels ? g_mp4.achannels : 2);
    else
        snprintf(aud, sizeof(aud), "no audio");

    snprintf(out, cap, "H.264 %dx%d  %d.%02dfps  |  %s  |  ~%d kbps",
             g_mp4.width, g_mp4.height, fps / 1000, (fps % 1000) / 10, aud, kbps);
}

static void blit_frame(void *dst, int stride)
{
    unsigned int *src = g_vbuf[g_disp];
    if (!src) return;
    unsigned int *d = (unsigned int *)dst;

    int vw = g_mp4.width, vh = g_mp4.height;
    if (vw <= 0 || vw > FRAME_W) vw = FRAME_W;
    if (vh <= 0 || vh > FRAME_H) vh = FRAME_H;

    if (g_zoom == 0)
    {
        /* Normal: 1:1, centred, pillar/letterboxed. The fast path — a straight per-row copy. */
        int x0 = (FRAME_W - vw) / 2;
        int y0 = (FRAME_H - vh) / 2;
        for (int y = 0; y < FRAME_H; y++)
            memset(d + (size_t)y * stride, 0, FRAME_W * 4);
        for (int y = 0; y < vh; y++)
            memcpy(d + (size_t)(y + y0) * stride + x0, src + (size_t)y * FRAME_STRIDE, (size_t)vw * 4);
        return;
    }

    /* Scaled paths (nearest-neighbour). Full stretches the coded frame to the whole screen; Zoom
     * scales it up keeping aspect until it fills, cropping the overflow. Both map every destination
     * pixel back to a source pixel — ~130k lookups, only on the frames the user asked to scale. */
    int ox = 0, oy = 0;                 /* offset into the (virtual) scaled image, for cropping */
    int dw = FRAME_W, dh = FRAME_H;     /* size the coded frame is scaled to */
    if (g_zoom == 1)
    {
        /* fill: scale factor = max(W/vw, H/vh); the larger dimension overflows and is cropped. */
        int sw = FRAME_W * vh;          /* compare FRAME_W/vw vs FRAME_H/vh without floats */
        int sh = FRAME_H * vw;
        if (sw > sh) { dw = FRAME_W; dh = FRAME_W * vh / vw; }   /* width-limited */
        else         { dh = FRAME_H; dw = FRAME_H * vw / vh; }   /* height-limited */
        ox = (dw - FRAME_W) / 2;
        oy = (dh - FRAME_H) / 2;
    }

    for (int y = 0; y < FRAME_H; y++)
    {
        unsigned int *drow = d + (size_t)y * stride;
        int sy = (y + oy) * vh / dh;
        if (sy < 0) sy = 0;
        if (sy >= vh) sy = vh - 1;
        const unsigned int *srow = src + (size_t)sy * FRAME_STRIDE;
        for (int x = 0; x < FRAME_W; x++)
        {
            int sx = (x + ox) * vw / dw;
            if (sx < 0) sx = 0;
            if (sx >= vw) sx = vw - 1;
            drow[x] = srow[sx];
        }
    }
}

static int g_frame_ms = 40;   /* one frame's duration in ms, from the container fps */
static int g_next_due;        /* clock ms at which to advance to the next frame */

/* Seek handshake. ki_video_seek runs on the UI thread but MUST NOT touch the sceMpeg session — the
 * decode thread owns it. Instead it posts the target keyframe here; the decode thread tears the
 * session down, restarts it at that keyframe, and drops the stale frame queue. g_seek_req is cleared
 * once applied. The display holds (no frame advance) while a seek is pending. */
static volatile int g_seek_req;
static volatile int g_seek_key;

/* Set on a seek, cleared when video's first post-seek frame is up. While set, the audio OUTPUT
 * thread holds — so the master clock (g_audio_samples) does NOT advance during the ~50-100ms sceMpeg
 * session rebuild. Without this the audio runs ahead while video is still priming and lands a beat
 * early; the tiny silence during the rebuild is the normal cost of a seek. */
static volatile int g_prime;

/* Fast-forward/rewind scan: while set, the audio OUTPUT thread stays silent and does not advance the
 * clock, so the picture jumps keyframe-to-keyframe (driven by repeated seeks) with no chirps. */
static volatile int g_scrub;

/* Scene-thumbnail mode: while set, the worker threads idle and the UI thread drives the ME directly
 * to decode isolated keyframes. g_thumb_saved holds the play state to restore afterwards. */
static volatile int g_thumb;
static KiVideoState g_thumb_saved = KV_PLAYING;

int ki_video_seeking(void) { return g_seek_req || g_prime; }

static SceUID g_vthread = -1;      /* background decode thread (see video_thread) */
static void   decode_pump(void);
static void   apply_seek(void);

int ki_video_step(void *dst, int stride)
{
    if (g_state == KV_STOPPED) return 0;
    if (!g_mp4.vtrk.present) return 0;
    /* NOTE: do NOT gate on g_mpeg_created here — the decode thread briefly clears it during a GOP
     * rebuild, and the display (which only reads buffered frames) must keep showing through that. */

    int now = master_ms();

    if (g_state == KV_PLAYING)
    {
        /* MP4 decode happens on the background video_thread (so the per-GOP rebuild never blocks the
         * display). The PMF self-test has no thread — decode it inline. */
        if (g_pmf_mode && g_mpeg_created)
        {
            int budget = 8;
            while (budget-- > 0 && VQ_COUNT() < NVBUF - 1)
            {
                decode_next_frame();
                if (g_pmf_nodecode) { if (g_dbg_fed >= 150) g_state = KV_PAUSED; break; }
                if (g_dbg_img >= 1 || g_dbg_fed >= 20) { g_state = KV_PAUSED; break; }
            }
        }
        else if (g_vthread < 0)   /* fallback: decode inline if the background thread failed to start */
        {
            if (g_seek_req) apply_seek();
            int budget = 12;
            while (budget-- > 0 && !g_finished && VQ_COUNT() < NVBUF - 1) decode_pump();
        }

        /* DISPLAY: advance the queue to the frame the AUDIO clock is now on. `now` is master_ms(),
         * which returns the audio playback position whenever there's sound — so this keeps picture
         * locked to sound. Popping in a WHILE loop (not a single if) is what makes it a real sync:
         * if audio has run ahead — a decode hitch, a GOP rebuild — we DROP the stale frames in one
         * step and show the one that matches, instead of trailing a frame behind per call and never
         * catching up. Each pop advances the due-time by one frame (CFR: frame i shows at
         * i*g_frame_ms). When the decoder is behind (queue empty) we hold the last frame and reset
         * the due-time to now so no debt banks up to burst through later. */
        while (!g_seek_req && VQ_COUNT() > 0 && now >= g_next_due)
        {
            g_disp = g_rd;
            g_rd = (g_rd + 1) % NVBUF;
            g_have_frame = 1;
            g_next_due += g_frame_ms;
        }
        if (VQ_COUNT() == 0 && now >= g_next_due) g_next_due = now;

        /* Release the audio clock the moment video has a post-seek frame ready (or the stream ended,
         * so audio never hangs). g_prime was set by the seek and holds the output thread until here. */
        if (g_prime && (g_have_frame || g_finished)) g_prime = 0;
        if (g_finished && VQ_COUNT() == 0) g_state = KV_STOPPED;   /* end only after the queue drains */
    }

    if (!g_have_frame) return 0;
    blit_frame(dst, stride);
    return 1;
}

/* Re-blit the last displayed frame regardless of play state. The end-of-video fade-out composites a
 * rising black rect over this held frame so playback dissolves out instead of hard-cutting to the
 * browser. Valid until ki_video_stop frees the buffers, so callers must fade BEFORE stopping. */
int ki_video_blit_last(void *dst, int stride)
{
    if (!g_have_frame) return 0;
    blit_frame(dst, stride);
    return 1;
}

/* Background decoder: fills the frame queue and does all per-GOP session rebuilds off the main thread,
 * so the display never blocks and playback stays smooth. Single producer of g_wr; the main thread is
 * the single consumer (g_rd). */
/* Decode one frame into the queue and, at a GOP boundary, roll to the next GOP's session. */
static void decode_pump(void)
{
    decode_next_frame();
    if (g_es_eof && g_dbg_rc != 0)          /* current GOP drained */
    {
        if (g_gop_end >= g_mp4.vtrk.stsz_n) g_finished = 1;   /* last GOP: let the queue drain */
        else { mpeg_session_close(); if (segment_start(g_gop_end) < 0) g_finished = 1; }
    }
}

/* Applied ONLY on the thread that owns the sceMpeg session (the decode thread, or the main thread in
 * the no-thread fallback). Rebuilds the session at the requested keyframe and drops the queued frames
 * from the old position so the display resyncs cleanly to the audio clock. */
static void apply_seek(void)
{
    mpeg_session_close();
    g_wr = g_rd = g_disp = 0;   /* drop stale frames from before the seek */
    g_have_frame = 0;
    g_finished = 0;             /* clear any end-of-stream state (e.g. a backward seek) first... */
    if (segment_start(g_seek_key) < 0) g_finished = 1;   /* ...so a real failure here still sticks */
    g_seek_req = 0;
}

static int video_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    while (!g_quit)
    {
        /* Thumbnail mode: the UI thread is driving the ME directly to decode isolated keyframes, so
         * this thread must not touch the session at all until it's done. */
        if (g_thumb) { sceKernelDelayThread(2000); continue; }
        if (g_seek_req) { apply_seek(); continue; }
        if (g_state != KV_PLAYING || g_pmf_mode || g_finished || VQ_COUNT() >= NVBUF - 1)
        { sceKernelDelayThread(2000); continue; }
        decode_pump();
    }
    return 0;
}

/* ---- audio thread -------------------------------------------------------------------------- */

/* One AAC access unit per iteration, decoded on the ME and pushed to the SRC channel, which blocks
 * until the hardware has room — that block is the master clock. Modelled on audio.c's MP3 thread;
 * the difference is only the codec and that the demuxer, not sceMp3, says where each frame lives. */
static int g_aidx;   /* next AAC sample */

static int audio_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    const Mp4Track *a = &g_mp4.atrk;
    int nframes = a->stsz_n;

    while (!g_quit)
    {
        if (g_state != KV_PLAYING) { sceKernelDelayThread(20000); continue; }

        if (g_aidx >= nframes)
        {
            /* Decode is done. The file ends only once the OUTPUT thread has drained the ring too. */
            if (g_es_eof && PCM_COUNT() == 0) { g_finished = 1; g_state = KV_STOPPED; }
            sceKernelDelayThread(20000);
            continue;
        }

        /* Ring full: we're decoded far enough ahead. Wait for the output thread to free a slot. */
        if (PCM_COUNT() >= APCM_RING - 1) { sceKernelDelayThread(2000); continue; }

        unsigned long long off; unsigned size;
        if (!ki_mp4_sample(a, g_aidx, &off, &size, NULL)) { g_aidx++; continue; }
        if (size == 0 || size > sizeof(g_ain)) { g_aidx++; continue; }

        int n = read_sample(g_afd, off, size, g_ain, sizeof(g_ain));
        if (n <= 0) { g_aidx++; continue; }

        short *dst = g_pcmring[g_pcm_wr];    /* decode straight into the ring's write slot */
        g_actx[6] = (unsigned long)g_ain;    /* off 24: input AAC frame */
        g_actx[7] = (unsigned long)n;        /* off 28: input frame size */
        g_actx[8] = (unsigned long)dst;      /* off 32: PCM output */
        /* Leave bytes 44/45 (word[11]) at the 0 set during Init — they are the ME's input/output
         * frame-size selectors (0x600 in / 0x1000 out), NOT per-call data. The decoder reads a
         * fixed 0x600 window from inBuf and reports the bytes it actually consumed in word[7]. */

        me_lock();
        sceKernelDcacheWritebackInvalidateAll();
        int r = sceAudiocodecDecode(g_actx, PSP_CODEC_AAC);
        me_unlock();
        g_aidx++;

        if (r < 0) { g_error = "sceAudiocodecDecode failed"; continue; }

        /* Publish the finished block. The output thread picks it up; it never touches the ME, so its
         * SRC pacing can't be stalled by a video decode burst. */
        g_pcm_wr = (g_pcm_wr + 1) % APCM_RING;
    }

    sceKernelExitThread(0);
    return 0;
}

/* Drains the PCM ring into the SRC channel. sceAudioSRCOutputBlocking blocks until the hardware has
 * room, so this thread — and only this thread — is the audio clock. It never calls into the Media
 * Engine, so a video decode burst can no longer make it miss a deadline. g_audio_samples advances
 * here (true playback position), which master_ms reads to pace the video. */
static int audio_out_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    while (!g_quit)
    {
        if (g_state != KV_PLAYING)  { sceKernelDelayThread(20000); continue; }
        if (g_prime || g_scrub)     { sceKernelDelayThread(1000);  continue; }  /* seek/scan: hold+mute the clock */
        if (PCM_COUNT() == 0)       { sceKernelDelayThread(1000);  continue; }  /* starved: brief wait */

        sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX * g_volume / 100, g_pcmring[g_pcm_rd]);
        g_pcm_rd = (g_pcm_rd + 1) % APCM_RING;
        g_audio_samples += 1024;
    }
    sceKernelExitThread(0);
    return 0;
}

/* ---- lifecycle ----------------------------------------------------------------------------- */

static SceUID g_athread = -1;
static SceUID g_aout_thread = -1;

int ki_video_init(const char **why)
{
    *why = NULL;

    /* AVCODEC underpins sceMpeg and the AAC decoder; MPEGBASE is sceMpeg's colour-conversion. Both
     * may already be up (ki_audio_init loaded AVCODEC for sceMp3), in which case the load returns
     * "already loaded" (0x80111102) — negative but NOT a failure, so the codes are only recorded. */
    g_mod_avc = sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC);
    sceUtilityLoadModule(PSP_MODULE_AV_MPEGBASE);
    g_mod_aac = sceUtilityLoadModule(PSP_MODULE_AV_AAC);

    /* sceMpeg's global init, once. Per-video Create/Delete happens in setup/close. */
    if (sceMpegInit() < 0) { *why = "sceMpegInit failed"; return -1; }

    g_me_mutex = sceKernelCreateSema("ki_me", 0, 1, 1, NULL);
    if (g_me_mutex < 0) { *why = "could not create ME mutex"; return -1; }

    /* AU_CAP*2: the head holds the assembled Annex-B unit, the tail the raw sample read off the
     * card. One allocation, two halves — see es_load_next. */
    g_au = (unsigned char *)memalign(64, AU_CAP * 2);
    if (!g_au) { *why = "out of memory for the AU buffer"; return -1; }

    /* The decoded-frame buffer (512x272 RGBA) and the two sceMpeg working buffers, allocated once.
     * The ring is sized for VID_RING_PACKETS; the mpeg handle by sceMpegQueryMemSize. */
    int okvbuf = 1;
    for (int i = 0; i < NVBUF; i++)
    {
        g_vbuf[i] = (unsigned int *)memalign(64, FRAME_STRIDE * FRAME_H * 4);
        if (g_vbuf[i]) memset(g_vbuf[i], 0, FRAME_STRIDE * FRAME_H * 4);
        else okvbuf = 0;
    }
    int ringSize = sceMpegRingbufferQueryMemSize(VID_RING_PACKETS);
    g_ringdata = (unsigned char *)memalign(64, ringSize);
    int mpegSize = sceMpegQueryMemSize(0);
    g_mpegdata = (unsigned char *)memalign(64, mpegSize);
    g_esbuf_big = memalign(64, ES_BIG);   /* our own big AVC ES buffer (sceMpeg's is ~8KB) */
    if (!okvbuf || !g_ringdata || !g_mpegdata || !g_esbuf_big)
    { *why = "out of memory for the mpeg buffers"; return -1; }

    return 0;
}

/* Per-play teardown: tear down the per-video sceMpeg objects, the file handles and the demuxer.
 * The AAC decoder's EDRAM is kept (set up once) and freed at shutdown. */
static void close_stream(void)
{
    mpeg_session_close();   /* full ordered teardown: stop, free ES, unregist, delete */
    if (g_fd >= 0)      { sceIoClose(g_fd);  g_fd  = -1; }
    if (g_afd >= 0)     { sceIoClose(g_afd); g_afd = -1; }
    if (g_pmf_fd >= 0)  { sceIoClose(g_pmf_fd); g_pmf_fd = -1; }
    g_pmf_mode = 0;
    if (g_mp4_open)     { ki_mp4_close(&g_mp4); g_mp4_open = 0; }
}

/* App-shutdown teardown of the persistent decoders. */
static void release_decoders(void)
{
    if (g_have_edram_a) { sceAudiocodecReleaseEDRAM(g_actx); g_have_edram_a = 0; }
    g_ac_ready = 0;
}

static void stop_threads(void)
{
    g_quit = 1;
    if (g_vthread >= 0)
    {
        sceKernelWaitThreadEnd(g_vthread, NULL);
        sceKernelDeleteThread(g_vthread);
        g_vthread = -1;
    }
    if (g_athread >= 0)
    {
        sceKernelWaitThreadEnd(g_athread, NULL);
        sceKernelDeleteThread(g_athread);
        g_athread = -1;
    }
    if (g_aout_thread >= 0)
    {
        sceKernelWaitThreadEnd(g_aout_thread, NULL);
        sceKernelDeleteThread(g_aout_thread);
        g_aout_thread = -1;
    }
    g_quit = 0;
}

void ki_video_stop(void)
{
    stop_threads();
    close_stream();

    if (g_src_open) { sceAudioSRCChRelease(); g_src_open = 0; }

    g_state = KV_STOPPED;
    g_have_frame = 0;
    g_seek_ms = -1;
    g_scrub = 0;
    g_thumb = 0;
    g_prime = 0;
}

/* --- per-GOP sceMpeg session ---------------------------------------------------------------------
 * The user-mode AVC decoder handles exactly one GOP (one IDR + its P-frames) and crashes on the next
 * IDR — mirroring how UMD Video splits a movie into independently-decoded clips. So each GOP gets its
 * own fresh sceMpeg session: build a self-contained PSMF (header + directory + that GOP's frames),
 * decode it, tear the session down, and open a new one for the next GOP. */
static int mpeg_session_open(void)
{
    int r;
    int ringSize = sceMpegRingbufferQueryMemSize(VID_RING_PACKETS);
    if ((r = sceMpegRingbufferConstruct(&g_ring, VID_RING_PACKETS, g_ringdata, ringSize,
                                        ring_cb, NULL)) < 0)
    { fail_rc("RingbufferConstruct", r); return -1; }
    int mpegSize = sceMpegQueryMemSize(0);
    if ((r = sceMpegCreate(&g_mpeg, g_mpegdata, mpegSize, &g_ring, FRAME_STRIDE, 0, 0)) < 0)
    { fail_rc("sceMpegCreate", r); return -1; }
    g_mpeg_created = 1;
    build_psmf_header();
    sceKernelDcacheWritebackInvalidateAll();
    SceInt32 soff = 0;
    if ((r = sceMpegQueryStreamOffset(&g_mpeg, g_psmf_hdr, &soff)) < 0)
    { fail_rc("QueryStreamOffset", r); return -1; }
    g_avc_stream = sceMpegRegistStream(&g_mpeg, 0, 0);
    if (!g_avc_stream) { fail("RegistStream NULL"); return -1; }
    g_esbuf = sceMpegMallocAvcEsBuf(&g_mpeg);   /* the ME needs its own ES buffer, not ours */
    if (!g_esbuf) { fail("MallocAvcEsBuf NULL"); return -1; }
    g_esbuf_owned = 1;
    sceMpegInitAu(&g_mpeg, g_esbuf, &g_avc_au);
    SceMpegAvcMode mode; mode.iUnk0 = -1; mode.iPixelFormat = SCE_MPEG_AVC_FORMAT_8888;
    sceMpegAvcDecodeMode(&g_mpeg, &mode);
    return 0;
}

static void mpeg_session_close(void)
{
    if (!g_mpeg_created) return;
    vlog("  close A: esbuf=%p stream=%p\n", g_esbuf, (void*)g_avc_stream);
    /* Minimal teardown: sceMpegDelete alone frees the ES buffer and registered streams. Freeing the
     * ES buffer or UnRegist first crashed Delete. */
    g_esbuf = 0; g_esbuf_owned = 0; g_avc_stream = 0;
    sceMpegDelete(&g_mpeg);
    g_mpeg_created = 0;
    vlog("  close D: deleted\n");
}

/* Open a fresh session that muxes+decodes the GOP starting at startFrame (up to the next keyframe). */
static int segment_start(int startFrame)
{
    g_gop_start  = startFrame;
    g_gop_end    = vid_next_key(startFrame);
    g_mux_sample = startFrame;
    g_mux_pos = g_mux_len = g_mux_au_start = 0;
    g_mux_scr = 0;
    g_mux_first_pack = 1;
    g_mux_need_dir = 0;
    g_es_eof = 0;
    /* NOTE: do NOT reset the frame queue here — it spans GOP boundaries so buffered frames from the
     * previous GOP keep displaying while this new session primes. */
    return mpeg_session_open();
}

/* Sets up the two decoders for the freshly-parsed stream. Open must precede GetEDRAM — Open is what
 * fills the "needed EDRAM" field GetEDRAM reads. Returns 0, or -1 with g_error set. */
static int setup_decoders(void)
{
    g_dbg_fed = g_dbg_img = g_dbg_rc = 0;
    g_es_eof = g_mux_hdr_done = g_mux_sample = g_mux_pos = g_mux_len = g_mux_au_start = 0;
    g_mux_scr = 0;
    g_mux_first_pack = 1;
    g_mux_need_dir = 0;
    g_wr = g_rd = g_disp = 0;   /* reset the frame queue at play start */
    g_dec_frame = 0;
    g_pack_dumped = 0;
    g_pix_dumped = 0;
    g_au_dumped = 0;
    g_next_due = 0;
    g_muxlog = 0;
    g_pmf_mode = 0;
    g_vlog_on = 0;   /* logging OFF for smooth playback (no per-GOP file I/O) */
    vlog("=== mp4 mux: video=%d audio=%d w=%d h=%d stsz_n=%d sps=%d pps=%d ===\n",
         g_mp4.has_video, g_mp4.has_audio, g_mp4.width, g_mp4.height,
         g_mp4.vtrk.stsz_n, g_mp4.sps_len, g_mp4.pps_len);

    /* Video: a fresh sceMpeg per play. Construct the ring (its callback muxes our PSMF on demand),
     * create the mpeg at 512 stride, RGBA8888 output, hand it the PSMF header to parse, register the
     * AVC stream and grab an ES buffer for the AU. */
    if (g_mp4.has_video)
    {
        int r;
        const Mp4Track *t = &g_mp4.vtrk;

        /* Frame duration (for pacing) and the 90kHz per-frame tick (for PSMF timestamps). */
        int fps = ki_mp4_fps_milli(&g_mp4);        /* fps * 1000 */
        g_frame_ms      = (fps > 0) ? (1000000 / fps) : 40;
        g_mux_frame_90k = (fps > 0) ? (90000000 / fps) : 3753;

        /* Precompute the muxed body size (for the header's streamSize) and total duration: each AU
         * becomes AUD + (keyframe SPS/PPS) + its NALs, chunked into 2048 packs. Walk stsz/stss once;
         * the annex-B conversion keeps a 4-byte-prefixed sample the same size. */
        int n = t->stsz_n;

        /* Estimate the muxed body size (for the header's streamSize) and total duration. The 0x1BF
         * directory (built per DIR_CHUNK in the muxer) adds ~one pack of overhead per chunk. */
        unsigned packs = 0; int ss = 0;
        for (int i = 0; i < n; i++)
        {
            unsigned sz = t->stsz_fixed ? t->stsz_fixed : (t->stsz ? t->stsz[i] : 0);
            int key;
            if (!t->stss || t->stss_n == 0) key = 1;
            else { while (ss < t->stss_n && (int)t->stss[ss] - 1 < i) ss++;
                   key = (ss < t->stss_n && (int)t->stss[ss] - 1 == i); }
            int es = 6 + (key ? 8 + g_mp4.sps_len + g_mp4.pps_len : 0) + (int)sz;
            packs += (es + PACK_PAYLOAD - 1) / PACK_PAYLOAD;
        }
        packs += (unsigned)(t->stss_n > 0 ? t->stss_n : n) + 8;   /* ~one directory pack per GOP */
        g_stream_size   = packs * PACK_SIZE;
        g_total_dur_90k = (long long)n * g_mux_frame_90k;

        /* Open the first GOP's session (frame 0). Each subsequent GOP re-opens in ki_video_step. */
        if (segment_start(0) < 0) return -1;
        (void)r;
    }

    /* Audio is NON-FATAL. Getting H.264 on screen is the milestone; the AAC path through
     * sceAudiocodec is the one piece the emulator cannot model (rate/channel setup, undocumented),
     * so a failure here disables sound and lets the video play silent rather than refusing the whole
     * file. The clock falls back to the wall clock (master_ms already handles !g_audio_ok). The
     * reason is kept in g_audio_note so the overlay can show "no audio: <code>" without pretending
     * the file would not play. */
    g_audio_ok = 0;
    if (g_mp4.has_audio)
    {
        g_arate = g_mp4.arate > 0 ? g_mp4.arate : 44100;

        /* Codec init ONCE too, like the video decoder. The SRC output channel below is per-play. */
        if (!g_ac_ready)
        {
            int r;
            memset(g_actx, 0, sizeof(g_actx));

            /* CheckNeedMem + GetEDRAM run first on a clean buffer: CheckNeedMem asks the ME how much
             * work RAM AAC needs (writes neededMem, word[4]); GetEDRAM allocates it and stores the
             * pointer in edramAddr (word[3]). Config fields go in AFTER, so neither call clobbers them. */
            if ((r = sceAudiocodecCheckNeedMem(g_actx, PSP_CODEC_AAC)) < 0)
            { snprintf(g_audio_note, sizeof(g_audio_note), "no audio: CheckNeedMem=0x%08X", (unsigned)r); goto audio_done; }
            if ((r = sceAudiocodecGetEDRAM(g_actx, PSP_CODEC_AAC)) < 0)
            { snprintf(g_audio_note, sizeof(g_audio_note), "no audio: GetEDRAM=0x%08X", (unsigned)r); goto audio_done; }
            g_have_edram_a = 1;

            /* AAC init config copied field-for-field from Sony's own sceAac library (uOFW
             * src/kd/libaac, sub_000012B8): word[5]=1 (an AAC mode flag the ME requires — leaving it 0
             * is what made Init return 0x807F00FD); word[10]=sample rate in Hz at byte 40, which MUST
             * be 24000/32000/44100/48000; and bytes 44 & 45 both 0 (the input/output frame-size
             * selectors → 0x600 in / 0x1000 out). Channels are deliberately NOT set — the AAC decoder
             * derives channel count from the bitstream itself. */
            g_actx[5]  = 1;
            g_actx[10] = (unsigned long)g_arate;
            g_actx[11] = 0;

            if ((r = sceAudiocodecInit(g_actx, PSP_CODEC_AAC)) < 0)
            { snprintf(g_audio_note, sizeof(g_audio_note), "no audio: AudiocodecInit=0x%08X", (unsigned)r); goto audio_done; }
            g_ac_ready = 1;
        }

        int rr = sceAudioSRCChReserve(1024, g_arate, 2);
        if (rr < 0) { snprintf(g_audio_note, sizeof(g_audio_note), "no audio: SRCChReserve=0x%08X", (unsigned)rr); goto audio_done; }
        g_src_open = 1;
        g_audio_ok = 1;
    }
audio_done:
    return 0;
}

/* Decode a real .pmf straight from the card through the same pipeline, to prove the ME path works. */
static int pmf_selftest(const char *path)
{
    int r;
    g_pmf_fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (g_pmf_fd < 0) { fail("pmf: open failed"); return -1; }
    g_pmf_end = (unsigned)sceIoLseek(g_pmf_fd, 0, PSP_SEEK_END);
    sceIoLseek(g_pmf_fd, 0, PSP_SEEK_SET);
    if (sceIoRead(g_pmf_fd, g_psmf_hdr, PACK_SIZE) != PACK_SIZE)
    { fail("pmf: header read failed"); return -1; }

    unsigned streamOffset = (g_psmf_hdr[8] << 24) | (g_psmf_hdr[9] << 16)
                          | (g_psmf_hdr[10] << 8) | g_psmf_hdr[11];
    g_pmf_mode = 1;
    g_pmf_nodecode = 0;   /* decode for real now that the buffer-arg bug is fixed */
    g_pmf_pos  = streamOffset ? streamOffset : 0x800;
    g_vlog_on  = 1;
    sceIoRemove("ms0:/kiyomi_vlog.txt");   /* fresh log per run */
    vlog("=== pmf selftest: off=%x size=%u ===\n", g_pmf_pos, g_pmf_end);
    g_es_eof   = 0;
    g_next_due = 0;
    g_dbg_fed = g_dbg_img = g_dbg_rc = 0;

    int ringSize = sceMpegRingbufferQueryMemSize(VID_RING_PACKETS);
    if ((r = sceMpegRingbufferConstruct(&g_ring, VID_RING_PACKETS, g_ringdata, ringSize,
                                        ring_cb, NULL)) < 0)
    { fail_rc("pmf RingbufferConstruct", r); return -1; }

    int mpegSize = sceMpegQueryMemSize(0);
    if ((r = sceMpegCreate(&g_mpeg, g_mpegdata, mpegSize, &g_ring, FRAME_STRIDE, 0, 0)) < 0)
    { fail_rc("pmf sceMpegCreate", r); return -1; }
    g_mpeg_created = 1;

    /* EXACT values from the proven PSP-libpmfplayer: iUnk0=-1, iPixelFormat(=their iUnk1)=3 (8888).
     * iUnk0=0 gave luma-only (green) frames; the correct first field is -1. */
    SceMpegAvcMode mode; mode.iUnk0 = -1; mode.iPixelFormat = SCE_MPEG_AVC_FORMAT_8888;
    sceMpegAvcDecodeMode(&g_mpeg, &mode);

    sceKernelDcacheWritebackInvalidateAll();
    SceInt32 soff = 0;
    if ((r = sceMpegQueryStreamOffset(&g_mpeg, g_psmf_hdr, &soff)) < 0)
    { fail_rc("pmf QueryStreamOffset", r); return -1; }

    g_avc_stream = sceMpegRegistStream(&g_mpeg, 0, 0);
    if (!g_avc_stream) { fail("pmf RegistStream NULL"); return -1; }
    g_esbuf = g_esbuf_big; g_esbuf_owned = 0;
    sceMpegInitAu(&g_mpeg, g_esbuf, &g_avc_au);
    g_wr = g_rd = g_disp = 0;

    /* Fake just enough of g_mp4 for ki_video_step's guards and the overlay. */
    g_mp4.has_video    = 1;
    g_mp4.vtrk.present = 1;
    g_mp4.width = 480; g_mp4.height = 272;
    g_frame_ms  = 40;
    g_audio_ok  = 0;
    snprintf(g_audio_note, sizeof(g_audio_note), "PMF SELF-TEST (offset 0x%x, %u bytes)",
             g_pmf_pos, g_pmf_end);

    g_video_base_us    = (long long)sceKernelGetSystemTimeWide();
    g_paused_us        = 0;
    g_pause_started_us = 0;
    g_state = KV_PLAYING;
    return 0;
}

int ki_video_play(const char *path)
{
    ki_video_stop();
    g_error = NULL;
    g_audio_note[0] = 0;
    g_finished = 0;
    g_have_frame = 0;
    g_audio_samples = 0;
    g_aidx = 0;

    /* A .pmf selection runs the decode-path self-test instead of the MP4 muxer. */
    int L = 0; while (path[L]) L++;
    if (L > 4 && (path[L-4]=='.') &&
        (path[L-3]=='p'||path[L-3]=='P') && (path[L-2]=='m'||path[L-2]=='M') &&
        (path[L-1]=='f'||path[L-1]=='F'))
        return pmf_selftest(path);

    if (!ki_mp4_open(path, &g_mp4))
    { fail(ki_mp4_error()); return -1; }
    g_mp4_open = 1;

    if (!g_mp4.has_video) { fail("no video track"); close_stream(); return -1; }

    g_fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (g_fd < 0) { fail("could not reopen the file"); close_stream(); return -1; }
    g_file_bytes = sceIoLseek(g_fd, 0, PSP_SEEK_END);   /* for the info overlay; read_sample re-seeks */

    /* A second handle for the audio thread — see g_afd. Only opened when there is audio to read. */
    if (g_mp4.has_audio)
    {
        g_afd = sceIoOpen(path, PSP_O_RDONLY, 0777);
        if (g_afd < 0) { fail("could not open the file for audio"); close_stream(); return -1; }
    }

    if (setup_decoders() < 0) { ki_video_stop(); return -1; }

    vclock_reset_to(&g_mp4.vtrk, 0);
    g_video_base_us   = (long long)sceKernelGetSystemTimeWide();
    g_paused_us       = 0;
    g_pause_started_us = 0;

    g_state = KV_PLAYING;

    /* Background decoder thread fills the frame queue and absorbs per-GOP rebuilds off the main thread.
     * Priority just below the UI so it decodes ahead without starving input. */
    g_vthread = sceKernelCreateThread("kiyomi_vdec", video_thread, 0x11, 0x10000, 0, NULL);
    if (g_vthread >= 0) sceKernelStartThread(g_vthread, 0, NULL);

    if (g_audio_ok)
    {
        g_aidx = 0;
        g_pcm_wr = g_pcm_rd = 0;

        /* Two threads: the decoder (priority just below the output thread) banks PCM into the ring;
         * the output thread (highest, spends its life blocked in the SRC call) drains it. Both above
         * the UI thread so neither is starved. Only started when AAC set up cleanly; otherwise the
         * video plays silent and the wall clock paces it. */
        g_athread    = sceKernelCreateThread("kiyomi_aac",  audio_thread,     0x11, 0x10000, 0, NULL);
        g_aout_thread = sceKernelCreateThread("kiyomi_aout", audio_out_thread, 0x10, 0x10000, 0, NULL);
        if (g_athread < 0 || g_aout_thread < 0)
        { g_audio_ok = 0; snprintf(g_audio_note, sizeof(g_audio_note), "no audio: thread create failed"); }
        else { sceKernelStartThread(g_athread, 0, NULL); sceKernelStartThread(g_aout_thread, 0, NULL); }
    }

    return 0;
}

void ki_video_toggle_pause(void)
{
    if (g_state == KV_PLAYING)
    {
        g_state = KV_PAUSED;
        g_pause_started_us = (long long)sceKernelGetSystemTimeWide();
    }
    else if (g_state == KV_PAUSED)
    {
        g_paused_us += (long long)sceKernelGetSystemTimeWide() - g_pause_started_us;
        g_state = KV_PLAYING;
    }
}

/* Post a jump to keyframe sample `key` (0-based). The shared core of ki_video_seek and the scrub
 * scan: hand the target to the decode thread (it owns the session), freeze the audio clock until the
 * frame lands, and re-base audio to the keyframe so picture and sound share one clock origin. */
static void post_seek_to_key(int key)
{
    const Mp4Track *t = &g_mp4.vtrk;
    vclock_reset_to(t, key);
    int key_ms = ticks_to_ms(t, g_v.ticks);

    /* Posting g_seek_key then g_seek_req (in that order) means the decode thread either sees no
     * request or a fully-formed one; it rebuilds the GOP session AT the keyframe and drops the stale
     * frame queue. The display holds until it lands. */
    g_seek_key = key;
    g_seek_req = 1;
    g_prime    = 1;     /* freeze the audio clock until video's first post-seek frame is up */

    if (g_audio_ok && g_arate > 0)
    {
        /* Audio restarts at the nearest AAC frame to the keyframe — ROUND, not floor: floor put the
         * restart up to a full 21ms frame early, a fixed audio-leads-video offset after every skip.
         * Then anchor the video due-time to that frame's EXACT time (not key_ms), so audio and video
         * share one clock origin and there's no residual A/V offset. AAC-LC is 1024 samples/frame. */
        long long denom = 1000LL * 1024;
        g_aidx = (int)(((long long)key_ms * g_arate + denom / 2) / denom);
        g_audio_samples = (long long)g_aidx * 1024;
        g_next_due = (int)((long long)g_audio_samples * 1000 / g_arate);

        /* Drop the blocks the decoder banked for the OLD position (slots [rd..wr)); it refills from
         * the new g_aidx. rd = wr empties the ring without racing the decoder's write index. */
        g_pcm_rd = g_pcm_wr;
    }
    else
    {
        /* No audio: the wall clock is the master, so just re-base it to the keyframe time. */
        g_next_due = key_ms;
        g_video_base_us = (long long)sceKernelGetSystemTimeWide() - (long long)key_ms * 1000;
        g_paused_us = 0;
        if (g_state == KV_PAUSED) g_pause_started_us = (long long)sceKernelGetSystemTimeWide();
    }

    g_have_frame = 0;   /* nothing valid to show until the keyframe decodes */
}

/* Video sample whose presentation time brackets `ms`. */
static int sample_at_ms(const Mp4Track *t, int ms)
{
    long long want_ticks = (long long)ms * t->timescale / 1000;
    vclock_reset_to(t, 0);
    while (g_v.idx + 1 < t->stsz_n && g_v.ticks < want_ticks) vclock_advance(t);
    return g_v.idx;
}

void ki_video_seek(int ms)
{
    if (g_state == KV_STOPPED) return;
    if (ms < 0) ms = 0;
    int dur = ki_video_duration_ms();
    if (dur > 0 && ms > dur) ms = dur;

    const Mp4Track *t = &g_mp4.vtrk;

    /* Video can only resume at a keyframe — H.264 mid-GOP is undecodable. Snap back to the keyframe
     * at or before the bracketing sample and post the rebuild. */
    int key = keyframe_at_or_before(t, sample_at_ms(t, ms));
    post_seek_to_key(key);
}

/* ---- fast-forward / rewind scan ------------------------------------------------------------ */

/* Move `steps` keyframes from the keyframe at/before `cur_key`, in direction `dir` (+/-1), clamped
 * to the stream. With no stss every sample is a keyframe, so it moves by whole samples. */
static int keyframe_step(const Mp4Track *t, int cur_key, int dir, int steps)
{
    if (!t->stss || t->stss_n == 0)
    {
        int k = cur_key + dir * steps;
        if (k < 0) k = 0;
        if (k >= t->stsz_n) k = t->stsz_n - 1;
        return k;
    }
    int idx = 0;                                   /* stss index of the current keyframe */
    for (int i = 0; i < t->stss_n; i++)
    {
        if ((int)t->stss[i] - 1 <= cur_key) idx = i;
        else break;
    }
    idx += dir * steps;
    if (idx < 0) idx = 0;
    if (idx >= t->stss_n) idx = t->stss_n - 1;
    return (int)t->stss[idx] - 1;
}

void ki_video_scrub_begin(void) { g_scrub = 1; }

void ki_video_scrub_step(int dir, int speed)
{
    if (g_state == KV_STOPPED || !g_mp4.vtrk.present) return;
    const Mp4Track *t = &g_mp4.vtrk;
    int cur_key = keyframe_at_or_before(t, sample_at_ms(t, master_ms()));
    post_seek_to_key(keyframe_step(t, cur_key, dir, speed > 0 ? speed : 1));
}

void ki_video_scrub_end(void)
{
    /* The last scrub_step already re-based the clock to the landing keyframe; just unmute. Playback
     * continues from there, in sync, because post_seek_to_key uses the same rebase math as a seek. */
    g_scrub = 0;
}

/* ---- chapters ------------------------------------------------------------------------------ */

int ki_video_chapter_count(void) { return g_mp4.chapter_n; }

int ki_video_chapter(int i, int *ms, const char **title)
{
    if (i < 0 || i >= g_mp4.chapter_n) return 0;
    if (ms)    *ms    = g_mp4.chapters[i].ms;
    if (title) *title = g_mp4.chapters[i].title;
    return 1;
}

int ki_video_chapter_current(void)
{
    int pos = ki_video_position_ms();
    int cur = -1;
    for (int i = 0; i < g_mp4.chapter_n; i++)
        if (g_mp4.chapters[i].ms <= pos) cur = i; else break;
    return cur;
}

void ki_video_chapter_skip(int dir)
{
    if (g_mp4.chapter_n == 0) return;
    int pos = ki_video_position_ms();
    if (dir > 0)
    {
        for (int i = 0; i < g_mp4.chapter_n; i++)
            if (g_mp4.chapters[i].ms > pos + 250) { ki_video_seek(g_mp4.chapters[i].ms); return; }
        /* already past the last chapter: nothing ahead to jump to */
    }
    else
    {
        /* Back to the previous boundary — but if we're more than ~3s into the current chapter, a
         * "previous" press restarts THIS chapter first, the way most players behave. */
        int cur = ki_video_chapter_current();
        if (cur < 0) { ki_video_seek(0); return; }
        int target = (pos - g_mp4.chapters[cur].ms > 3000 || cur == 0) ? cur : cur - 1;
        ki_video_seek(g_mp4.chapters[target].ms);
    }
}

/* ---- scene thumbnails ---------------------------------------------------------------------- */

void ki_video_thumb_begin(void)
{
    g_thumb_saved = g_state;
    g_thumb = 1;
    g_state = KV_PAUSED;               /* idles the worker threads on their state gates */
    sceKernelDelayThread(40000);       /* let any in-flight worker iteration park before we touch the ME */
}

int ki_video_thumb(int ms, void *dst, int dw, int dh, int dstride)
{
    if (!g_mp4.vtrk.present || !dst || dw <= 0 || dh <= 0) return 0;
    const Mp4Track *t = &g_mp4.vtrk;

    int key = keyframe_at_or_before(t, sample_at_ms(t, ms));
    mpeg_session_close();
    if (segment_start(key) < 0) return 0;

    /* Decode until this session emits its first frame — the GOP's keyframe. decode_next_frame writes
     * into g_vbuf[g_wr] then advances g_wr, so the frame we want is the slot g_wr had on entry. */
    int startwr = g_wr;
    int guard = 0;
    while (g_wr == startwr && guard++ < 800) decode_next_frame();
    if (g_wr == startwr) return 0;

    unsigned int *src = g_vbuf[startwr];
    unsigned int *d   = (unsigned int *)dst;
    int vw = g_mp4.width, vh = g_mp4.height;
    if (vw <= 0 || vw > FRAME_W) vw = FRAME_W;
    if (vh <= 0 || vh > FRAME_H) vh = FRAME_H;

    /* Nearest-neighbour downscale from the coded frame region (top-left of g_vbuf, FRAME_STRIDE pitch). */
    for (int y = 0; y < dh; y++)
    {
        int sy = y * vh / dh;
        const unsigned int *srow = src + (size_t)sy * FRAME_STRIDE;
        unsigned int *drow = d + (size_t)y * dstride;
        for (int x = 0; x < dw; x++) drow[x] = srow[x * vw / dw];
    }
    return 1;
}

void ki_video_thumb_end(int resume_ms)
{
    g_thumb = 0;
    g_state = g_thumb_saved;
    ki_video_seek(resume_ms);          /* rebuild a clean session at the resume/scene position */
}

void ki_video_shutdown(void)
{
    ki_video_stop();
    release_decoders();
    sceMpegFinish();
    if (g_me_mutex >= 0) { sceKernelDeleteSema(g_me_mutex); g_me_mutex = -1; }
    free(g_au);      g_au = NULL;
    for (int i = 0; i < NVBUF; i++) { free(g_vbuf[i]); g_vbuf[i] = NULL; }
    free(g_ringdata);  g_ringdata = NULL;
    free(g_mpegdata);  g_mpegdata = NULL;
    free(g_esbuf_big); g_esbuf_big = NULL;
}
