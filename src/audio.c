#include <pspkernel.h>
#include <pspaudio.h>
#include <pspmp3.h>
#include <psputility.h>
#include <pspiofilemgr.h>
#include <malloc.h>
#include <string.h>
#include <stdio.h>

#include "audio.h"
#include "id3.h"

/* Buffers the Media Engine reads directly, so they are 64-byte aligned. The header asks for
 * mp3Buf >= 8192 "(+1472 bytes workspace)" and pcmBuf >= 9216. The workspace note is why the
 * allocation is larger than the size we declare: sceMp3 scribbles past mp3BufSize, and a heap
 * corruption from a 1472-byte overrun would surface somewhere else entirely, hours later. */
#define MP3_BUF   (16 * 1024)
#define MP3_SLACK 1472
#define PCM_BUF   (9216)

static SceUChar8 *g_mp3buf;
static SceUChar8 *g_pcmbuf;

static int g_fd = -1;
static SceInt32 g_handle = -1;

/* sceAudioSRCChReserve returns 0 on success — it is NOT a channel handle, and there is only one
 * SRC channel (sceAudioSRCOutputBlocking takes no channel argument). The old name was g_channel,
 * assigned from that return, and it "worked" purely because 0 satisfies both `!(x < 0)` and
 * `x >= 0`. A variable whose name asserts something false is a bug that has not gone off yet. */
static int g_src_open;
static int g_src_rate;      /* what the open channel is configured for */
static int g_src_samples;

/* Errors carry their numbers. "sceAudioSRCChReserve failed" cost a boot cycle and told us
 * nothing; the arguments it rejected would have told us everything. */
static char g_errbuf[128];

static volatile KiPlayState g_state = KI_STOPPED;
static volatile int g_quit;
static volatile int g_finished;
static volatile int g_seek_ms = -1;   /* >= 0 = a seek the decode thread has not picked up yet */
static int g_settle;                  /* frames of post-seek grace left before a decode fail is fatal */
static SceUID g_thread = -1;

static int g_rate;
static int g_duration_ms;
static const char *g_error;

/* Most recent decoded window, mono. Written by the decode thread, read by the UI thread — see
 * the note on ki_audio_peek about why that is deliberately unlocked. */
static short g_viz[KI_VIZ_SAMPLES];
static volatile int g_viz_have;

/* Equalizer (Settings): a cheap one-pole tone control applied to the MP3 PCM in place before it
 * goes out. lp = low-passed (bass) band, hp = sample - lp (treble); out = sample + bg*lp + tg*hp
 * with Q8 gains. Fixed-point, per-channel state, a handful of int ops per sample — negligible on
 * the 333MHz core. 0 = flat (the loop is skipped entirely and the PCM is untouched). */
static int g_eq;            /* 0 flat, 1 bass, 2 treble */
static int g_eq_lp[2];      /* per-channel low-pass accumulator, Q8 */
void ki_audio_set_eq(int preset) { g_eq = (preset < 0 || preset > 2) ? 0 : preset; }

int ki_audio_peek(short *dst, int n)
{
    if (g_state != KI_PLAYING) return 0;

    int have = g_viz_have;
    if (have <= 0) return 0;
    if (n < have) have = n;

    memcpy(dst, g_viz, (size_t)have * sizeof(short));
    return have;
}

const char *ki_audio_error(void) { return g_error; }
KiPlayState ki_audio_state(void) { return g_state; }
int ki_audio_duration_ms(void) { return g_duration_ms; }

int ki_audio_take_finished(void)
{
    int f = g_finished;
    g_finished = 0;
    return f;
}

int ki_audio_position_ms(void)
{
    if (g_handle < 0 || g_rate <= 0) return 0;
    SceInt32 s = sceMp3GetSumDecodedSample(g_handle);
    if (s < 0) return 0;
    return (int)((long long)s * 1000 / g_rate);
}

/* ---- decode thread ------------------------------------------------------------------------ */

/* Feeds sceMp3 from the file and pushes PCM out. Runs on its own thread because
 * sceAudioSRCOutputBlocking blocks until the hardware has room — which is exactly the pacing we
 * want, and exactly what must not happen on the thread drawing the UI.
 */
static int decode_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;

    g_eq_lp[0] = g_eq_lp[1] = 0;   /* fresh EQ filter state per track — no carry-over pop */

    while (!g_quit)
    {
        /* Seek here, on the thread that owns the decoder. Every MPEG-1 Layer III frame is 1152
         * samples, so the frame number is just position x rate / 1152 — the same arithmetic that
         * gives the track length, run backwards. */
        int want = g_seek_ms;
        if (want >= 0 && g_rate > 0)
        {
            SceUInt32 frame = (SceUInt32)((long long)want * g_rate / 1152 / 1000);
            sceMp3ResetPlayPositionByFrame(g_handle, frame);
            g_seek_ms = -1;

            /* The reset empties the decoder's stream buffer. The next few decodes can fail
             * legitimately — MP3's bit reservoir lets a frame borrow bytes from the frame before
             * it, and right after a seek that frame is not in the buffer yet. So the failure is
             * "not primed", not "broken". g_settle counts down that grace period below. */
            g_settle = 4;
        }

        if (g_state != KI_PLAYING)
        {
            /* Paused: idle without burning the CPU and without touching the decoder. */
            sceKernelDelayThread(20000);
            continue;
        }

        /* Feed until the decoder stops asking, not once. One feed is a single buffer's worth,
         * which is fine in steady state but leaves the buffer half-empty right after a seek —
         * exactly when the bit reservoir needs it full. */
        while (sceMp3CheckStreamDataNeeded(g_handle) > 0)
        {
            SceUChar8 *dst = 0;
            SceInt32 towrite = 0, srcpos = 0;

            if (sceMp3GetInfoToAddStreamData(g_handle, &dst, &towrite, &srcpos) < 0)
            {
                g_error = "sceMp3GetInfoToAddStreamData failed";
                goto dead;
            }

            sceIoLseek(g_fd, srcpos, PSP_SEEK_SET);
            int n = sceIoRead(g_fd, dst, towrite);
            if (n < 0) { g_error = "read failed"; goto dead; }

            if (sceMp3NotifyAddStreamData(g_handle, n) < 0)
            {
                g_error = "sceMp3NotifyAddStreamData failed";
                goto dead;
            }

            /* Nothing left in the file and the decoder still wants more: end of track. But if we
             * just sought backwards there IS more, so only treat it as the end when not settling. */
            if (n == 0)
            {
                if (g_settle > 0) break;      /* let the decode below try what is buffered */
                g_finished = 1; g_state = KI_STOPPED;
                goto stopped;
            }
        }

        SceShort16 *pcm = 0;
        SceInt32 bytes = sceMp3Decode(g_handle, &pcm);

        if (bytes < 0)
        {
            /* In the grace window after a seek, a failed decode means "not primed yet" — drop
             * this frame and let the feed above top the buffer up on the next pass. Outside it,
             * a negative return is a real decoder failure. */
            if (g_settle > 0) { g_settle--; continue; }
            g_error = "sceMp3Decode failed";
            goto dead;
        }
        if (g_settle > 0) g_settle--;   /* a clean decode also ends the grace window */
        if (bytes == 0) { g_finished = 1; g_state = KI_STOPPED; goto stopped; }

        /* Tap for the visualiser, on the way past. sceMp3 hands back 16-bit interleaved stereo,
         * so a sample pair is 4 bytes; mixed to mono because the visualiser wants the signal,
         * not the stereo image. */
        {
            int n = bytes / 4;
            if (n > KI_VIZ_SAMPLES) n = KI_VIZ_SAMPLES;
            for (int i = 0; i < n; i++)
                g_viz[i] = (short)(((int)pcm[i * 2] + (int)pcm[i * 2 + 1]) / 2);
            g_viz_have = n;
        }

        /* Equalizer, in place, after the viz tap (which wants the source signal). Skipped when flat. */
        if (g_eq)
        {
            int n = bytes / 4;                     /* interleaved stereo sample-pairs */
            int bg = (g_eq == 1) ? 190 : 0;        /* bass boost gain, Q8 */
            int tg = (g_eq == 2) ? 190 : 0;        /* treble boost gain, Q8 */
            for (int i = 0; i < n; i++)
                for (int c = 0; c < 2; c++)
                {
                    int s = pcm[i * 2 + c];
                    g_eq_lp[c] += ((s << 8) - g_eq_lp[c]) >> 5;   /* ~210Hz one-pole low-pass */
                    int lp = g_eq_lp[c] >> 8;
                    int hp = s - lp;
                    int o  = s + ((bg * lp + tg * hp) >> 8);
                    pcm[i * 2 + c] = (short)(o > 32767 ? 32767 : (o < -32768 ? -32768 : o));
                }
        }

        sceAudioSRCOutputBlocking(PSP_AUDIO_VOLUME_MAX, pcm);
    }

    /* Two ways out of the loop, named so the difference is legible: `dead` left g_error set and
     * the UI shows it; `stopped` is an ordinary end-of-track. Both just leave the thread. */
dead:
stopped:
    sceKernelExitThread(0);
    return 0;
}

/* ---- lifecycle ---------------------------------------------------------------------------- */

int ki_audio_init(const char **why)
{
    *why = NULL;

    /* AVCODEC first — MP3 depends on it, and loading them the other way round fails in a way
     * that looks like "sceMp3 is broken". */
    if (sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC) < 0)
    { *why = "could not load PSP_MODULE_AV_AVCODEC"; return -1; }

    if (sceUtilityLoadModule(PSP_MODULE_AV_MP3) < 0)
    { *why = "could not load PSP_MODULE_AV_MP3"; return -1; }

    if (sceMp3InitResource() < 0)
    { *why = "sceMp3InitResource failed"; return -1; }

    g_mp3buf = (SceUChar8 *)memalign(64, MP3_BUF + MP3_SLACK);
    g_pcmbuf = (SceUChar8 *)memalign(64, PCM_BUF);
    if (!g_mp3buf || !g_pcmbuf) { *why = "out of memory for decode buffers"; return -1; }

    return 0;
}

/* Closes the SRC channel, and does not lie about whether it worked.
 *
 * THE track-change bug: the old code was `if (g_src_open) { sceAudioSRCChRelease(); g_src_open =
 * 0; }` — the return ignored. The channel refuses to release while samples are still queued in
 * it, so the release failed, the flag said "closed" anyway, the channel stayed reserved, and the
 * next reserve was refused because one was already open. First track played; every track after
 * it died on "sceAudioSRCChReserve failed".
 *
 * So: retry while it drains, and only believe it is closed when it says so.
 */
static int src_close(void)
{
    if (!g_src_open) return 0;

    int r = sceAudioSRCChRelease();
    for (int i = 0; i < 20 && r < 0; i++)
    {
        sceKernelDelayThread(10000);   /* 10ms per try, 200ms total — a queue drains in far less */
        r = sceAudioSRCChRelease();
    }

    if (r >= 0) { g_src_open = 0; g_src_rate = 0; g_src_samples = 0; }
    return r;
}

/* Stops the decoder and closes the file. Leaves the SRC channel open on purpose — see
 * ki_audio_play, which reuses it whenever the next track has the same rate. */
static void stop_track(void)
{
    g_quit = 1;
    if (g_thread >= 0)
    {
        /* Wait for it rather than delete it out from under a blocking audio call. */
        sceKernelWaitThreadEnd(g_thread, NULL);
        sceKernelDeleteThread(g_thread);
        g_thread = -1;
    }
    g_quit = 0;

    if (g_handle >= 0)  { sceMp3ReleaseMp3Handle(g_handle); g_handle = -1; }
    if (g_fd >= 0)      { sceIoClose(g_fd); g_fd = -1; }

    /* Or a seek requested against the old track would fire against the new one. */
    g_seek_ms = -1;
    g_state = KI_STOPPED;
}

static void teardown(void)
{
    stop_track();
    src_close();
}

void ki_audio_stop(void)
{
    teardown();
}

void ki_audio_seek(int ms)
{
    if (ms < 0) ms = 0;
    if (g_duration_ms > 0 && ms > g_duration_ms) ms = g_duration_ms;
    g_seek_ms = ms;
}

void ki_audio_toggle_pause(void)
{
    if (g_state == KI_PLAYING)     g_state = KI_PAUSED;
    else if (g_state == KI_PAUSED) g_state = KI_PLAYING;
}

int ki_audio_play(const char *path)
{
    /* stop_track, not teardown: the SRC channel stays open across a track change. */
    stop_track();
    g_error = NULL;
    g_finished = 0;
    g_duration_ms = 0;
    g_rate = 0;

    g_fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
    if (g_fd < 0) { g_error = "could not open the file"; return -1; }

    SceOff end = sceIoLseek(g_fd, 0, PSP_SEEK_END);

    SceMp3InitArg args;
    memset(&args, 0, sizeof(args));

    /* Past the tag, at real MPEG frames — sceMp3 will not hunt for sync inside an ID3 header.
     * Shared with the tag reader rather than duplicated: this file had its own syncsafe parser
     * and id3.c had another, which is two chances to get <<21/<<14/<<7 wrong and no guarantee
     * they would ever be wrong the same way. */
    args.mp3StreamStart = ki_id3_len(g_fd);
    args.mp3StreamEnd   = end;
    args.mp3Buf         = g_mp3buf;
    args.mp3BufSize     = MP3_BUF;
    args.pcmBuf         = g_pcmbuf;
    args.pcmBufSize     = PCM_BUF;

    g_handle = sceMp3ReserveMp3Handle(&args);
    if (g_handle < 0) { g_error = "sceMp3ReserveMp3Handle failed"; teardown(); return -1; }

    /* sceMp3Init needs stream data already present — it reads the first header to work out the
     * rate and layout, so prime the buffer before calling it rather than after. */
    SceUChar8 *dst = 0;
    SceInt32 towrite = 0, srcpos = 0;
    if (sceMp3GetInfoToAddStreamData(g_handle, &dst, &towrite, &srcpos) >= 0)
    {
        sceIoLseek(g_fd, srcpos, PSP_SEEK_SET);
        int n = sceIoRead(g_fd, dst, towrite);
        if (n > 0) sceMp3NotifyAddStreamData(g_handle, n);
    }

    if (sceMp3Init(g_handle) < 0)
    { g_error = "sceMp3Init failed - not an mp3?"; teardown(); return -1; }

    g_rate = sceMp3GetSamplingRate(g_handle);

    /* Every MPEG-1 Layer III frame is 1152 samples, so length comes from the frame count and
     * the rate — no scanning the file. */
    SceInt32 frames = sceMp3GetFrameNum(g_handle);
    if (frames > 0 && g_rate > 0)
        g_duration_ms = (int)((long long)frames * 1152 * 1000 / g_rate);

    /* Reserve here, not on the first decode.
     *
     * The old code sized the channel from `bytes / 4` of whatever the first decode happened to
     * return. sceMp3GetMaxOutputSample is the decoder telling us how big a decode can get — the
     * question the channel actually needs answered, asked of the one thing that knows. The
     * header is strict about the rest: samplecount is min 17 / max 4111, and freq must be one of
     * 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11050, 8000.
     *
     * Both bounds are checked BEFORE the call, so an out-of-range value reports itself rather
     * than arriving as a bare "reserve failed" — which is exactly what the last build did, and
     * it cost a boot to learn nothing.
     */
    SceInt32 maxs = sceMp3GetMaxOutputSample(g_handle);

    if (maxs < 17 || maxs > 4111 || g_rate <= 0)
    {
        snprintf(g_errbuf, sizeof(g_errbuf),
                 "bad decoder params: maxsample=%d (need 17..4111) rate=%d ch=%d",
                 (int)maxs, g_rate, (int)sceMp3GetMp3ChannelNum(g_handle));
        g_error = g_errbuf;
        teardown();
        return -1;
    }

    /* Reuse the channel when the next track wants the same shape — which on this card is every
     * track, since they are all 44.1kHz. That keeps the release/reserve dance off the common
     * path entirely: the bug that broke track changes cannot fire if nothing is released.
     * Skipping between tracks is also instant, with no gap while a channel drains. */
    if (g_src_open && (g_src_rate != g_rate || g_src_samples != (int)maxs))
    {
        int rc = src_close();
        if (rc < 0)
        {
            snprintf(g_errbuf, sizeof(g_errbuf),
                     "SRCChRelease = 0x%08X (channel stuck open)", (unsigned)rc);
            g_error = g_errbuf;
            stop_track();
            return -1;
        }
    }

    if (!g_src_open)
    {
        int r = sceAudioSRCChReserve(maxs, g_rate, 2);
        if (r < 0)
        {
            snprintf(g_errbuf, sizeof(g_errbuf),
                     "SRCChReserve(%d, %d, 2) = 0x%08X  ch=%d",
                     (int)maxs, g_rate, (unsigned)r, (int)sceMp3GetMp3ChannelNum(g_handle));
            g_error = g_errbuf;
            teardown();
            return -1;
        }
        g_src_open    = 1;
        g_src_rate    = g_rate;
        g_src_samples = (int)maxs;
    }

    g_state = KI_PLAYING;

    /* Priority 0x10 — above the main thread's default 0x11, so decoding is never starved by the
     * UI. It spends nearly all its time blocked in the audio call anyway. */
    g_thread = sceKernelCreateThread("kiyomi_mp3", decode_thread, 0x10, 0x10000, 0, NULL);
    if (g_thread < 0) { g_error = "could not start the decode thread"; teardown(); return -1; }
    sceKernelStartThread(g_thread, 0, NULL);

    return 0;
}

void ki_audio_shutdown(void)
{
    teardown();
    sceMp3TermResource();
    free(g_mp3buf); g_mp3buf = NULL;
    free(g_pcmbuf); g_pcmbuf = NULL;
}
