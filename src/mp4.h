#ifndef KIYOMI_MP4_H
#define KIYOMI_MP4_H

/* An ISO-BMFF (MP4) demuxer — stage one of video playback.
 *
 * sceMpeg wants PSMF, not MP4, so nothing on this card plays through it. The route the SDK does
 * give us is the raw-codec path: sceVideocodec decodes H.264 access units, sceMpegBaseCsc turns
 * the YCbCr into RGB, and sceAudiocodec decodes the AAC. Every one of those wants coded frames
 * pulled out of the container by hand — which is this file's whole job.
 *
 * It does NOT decode. It parses the box tree, reads the sample tables (stsz/stsc/stco/stts/stss),
 * lifts the codec setup (avcC's SPS/PPS, esds' AudioSpecificConfig), and hands back the file
 * offset, size and keyframe flag of any sample on demand. The decoders come next, on top of this.
 *
 * Built and PROVED before a decoder is written on top of it: a wrong stsc walk feeds garbage
 * offsets to sceVideocodec and crashes with no way to tell demux from decode apart. So the first
 * thing that runs it is a probe screen that reads the numbers off the real files — same
 * measure-first discipline as the tag index.
 *
 * The card's files, measured: ftyp mp42, mdat at the FRONT, moov at the BACK. moov-at-the-end is
 * handled for free — the top level is scanned for it wherever it sits.
 */

#define MP4_SPS_MAX 512
#define MP4_PPS_MAX 256
#define MP4_ASC_MAX  64

/* Chapters, when the file carries them. The card's remuxes that have any use the Nero 'chpl' box
 * (moov/udta/chpl) — an mkvtoolnix/ffmpeg artefact. Most fansub MP4s have none, so chapter_n is 0
 * far more often than not, and the UI treats that as "no chapters" rather than an error. */
#define MP4_MAX_CHAPTERS 64
typedef struct {
    int  ms;            /* start time in milliseconds */
    char title[64];     /* UTF-8/ASCII, as written; NUL-terminated */
} Mp4Chapter;

/* One track's sample tables, loaded into RAM. Kept compressed (the four index tables) rather than
 * expanded to a per-sample array: a 24-minute episode is ~34k samples, and the stco/stsz pair
 * already answers "where and how big is sample i" without materialising all of them. */
typedef struct {
    int                present;
    unsigned           handler;      /* 'vide' or 'soun', as a FourCC */
    unsigned           timescale;    /* ticks per second for this track's durations */
    unsigned long long duration;     /* in `timescale` ticks */

    unsigned           *stsz;        /* per-sample byte sizes, or NULL if fixed */
    int                 stsz_n;
    unsigned            stsz_fixed;  /* non-zero: every sample is this many bytes */

    unsigned long long *stco;        /* chunk file offsets (co64 promoted into this) */
    int                 stco_n;

    unsigned           *stsc;        /* 3 per entry: first_chunk(1-based), samples_per_chunk, sdi */
    int                 stsc_n;

    unsigned           *stts;        /* 2 per entry: sample_count, sample_delta */
    int                 stts_n;

    unsigned           *stss;        /* keyframe sample numbers (1-based); NULL => all are keys */
    int                 stss_n;
} Mp4Track;

typedef struct {
    int  ok;

    int  has_video;
    char vcodec[8];                          /* "avc1" */
    int  width, height;
    unsigned char sps[MP4_SPS_MAX]; int sps_len;
    unsigned char pps[MP4_PPS_MAX]; int pps_len;
    int  nal_len_size;                       /* bytes of length prefix on each NAL (usually 4) */

    int  has_audio;
    char acodec[8];                          /* "mp4a" */
    int  arate, achannels;
    unsigned char asc[MP4_ASC_MAX]; int asc_len;   /* AudioSpecificConfig */

    Mp4Track vtrk, atrk;

    /* Audio tracks (since 1.85). Every 'soun' track is counted and its language kept; only the
     * one at index want_audio is loaded into atrk (the first, if that index does not exist). */
    int  want_audio;
    int  audio_count;
    int  audio_index;                        /* which one atrk is */
    char alang[8][4];                        /* ISO 639-2, e.g. "jpn", "eng"; "" if unset */

    Mp4Chapter chapters[MP4_MAX_CHAPTERS];   /* from a Nero chpl box; empty when the file has none */
    int        chapter_n;

    /* First video sample, read back at open as an end-to-end self-check: the tables say the frame
     * is `v0_size` bytes at `v0_off`, and `v0_nal` is the NAL length prefix actually sitting there.
     * The two should agree — that agreement is the probe's proof the stsc/stco walk is right. */
    unsigned long long v0_off;
    unsigned           v0_size;
    unsigned           v0_nal;
} Mp4;

/* Parses `path` into `m`. Returns 1 on success, 0 on failure (ki_mp4_error says why). Allocates
 * the sample tables — ki_mp4_close frees them. */
int  ki_mp4_open(const char *path, Mp4 *m);
/* The same, loading audio track `audio_index` (0-based) instead of the first. */
int  ki_mp4_open_audio(const char *path, Mp4 *m, int audio_index);
void ki_mp4_close(Mp4 *m);

int  ki_mp4_sample_count(const Mp4Track *t);

/* File offset, byte size and keyframe flag of sample `i` (0-based). Returns 1, or 0 if out of
 * range. This is the demuxer's whole product: hand it a sample index, get back where the coded
 * frame lives so a decoder can read and decode it. */
int  ki_mp4_sample(const Mp4Track *t, int i,
                   unsigned long long *offset, unsigned *size, int *keyframe);

/* Frames per second times 1000 (so 23976 means 23.976), from sample count over duration. 0 if
 * unknown. Reported rather than trusted — it is the kind of derived number worth seeing. */
int  ki_mp4_fps_milli(const Mp4 *m);

const char *ki_mp4_error(void);

#endif
