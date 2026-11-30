#ifndef KIYOMI_AUDIO_H
#define KIYOMI_AUDIO_H

/* MP3 playback via sceMp3 — the firmware's own decoder, which runs on the Media Engine.
 *
 * The ME is the PSP's second CPU. Decoding there rather than in software (libmad is right
 * next to it in the toolchain) means the main CPU keeps its whole frame budget for the UI, so
 * the gel still slides at 60fps while music plays. That is the entire reason for this route.
 *
 * sceAudioSRC* is used for output rather than a fixed channel because it resamples: this card
 * holds both 44.1kHz and 48kHz files and neither should be a special case.
 */

typedef enum {
    KI_STOPPED = 0,
    KI_PLAYING,
    KI_PAUSED,
} KiPlayState;

/* Loads the AV modules and reserves the decoder. Call once, before any play. Returns 0, or < 0
 * with `why` naming the step that failed — the modules are the part most likely to be refused,
 * and "no sound" with no reason is not a diagnosis. */
int ki_audio_init(const char **why);
void ki_audio_shutdown(void);

/* Starts `path`. Replaces whatever was playing. Returns 0 on success, < 0 on failure. */
int ki_audio_play(const char *path);

void ki_audio_stop(void);
void ki_audio_toggle_pause(void);

/* Jumps to `ms`. Requested, not performed: the decoder is owned by the decode thread, which is
 * usually blocked inside sceMp3Decode or the audio call, and resetting its play position from
 * the UI thread underneath it is a race with a codec. The thread picks this up at the top of its
 * next loop, which is at most one frame away and costs no locking. */
void ki_audio_seek(int ms);

KiPlayState ki_audio_state(void);

/* Position and length in milliseconds. Length is 0 when unknown. */
int ki_audio_position_ms(void);
int ki_audio_duration_ms(void);

/* Set when a track reaches its end on its own, so the UI can advance the queue. Reading it
 * clears it. */
int ki_audio_take_finished(void);

/* The last decoder error, or NULL. Reported rather than swallowed: a track that refuses to play
 * must say why, not just sit at 00:00. */
const char *ki_audio_error(void);

/* Crossfade (PMC's Now Playing setting): `ms` of overlap into the next track, 0 = off. The UI
 * names the next track with ki_audio_set_next (NULL = none) whenever it changes; near the end of
 * the playing track the decoder opens it, fades across and carries on with it — no stop and no
 * ki_audio_take_finished. ki_audio_take_advanced then reports 1 once, and ki_audio_now_path says
 * which file is playing. Tracks of another sample rate change over without a fade. */
void ki_audio_set_crossfade(int ms);
void ki_audio_set_next(const char *path);
int  ki_audio_take_advanced(void);
const char *ki_audio_now_path(void);

/* ---- visualiser tap ------------------------------------------------------------------------
 *
 * Copies up to `n` of the most recently decoded samples, mixed to mono. Returns how many.
 *
 * Kiyora had to screen-scrape libvlc's rendered spectrum bitmap and fight its clipping; here the
 * PCM is right there on its way to the hardware, so the visualiser reads the actual signal.
 *
 * The decode thread can be writing while this reads. That is knowingly unsynchronised: the worst
 * case is one frame built from half of two windows, which is invisible at 60fps, and a lock on
 * the audio path to prevent a cosmetic tear would be a bad trade.
 */
#define KI_VIZ_SAMPLES 512
int ki_audio_peek(short *dst, int n);

/* Equalizer preset for the Settings screen: 0 = flat, 1 = bass boost, 2 = treble boost. Applied to
 * the MP3 PCM in place before output; takes effect on the next decoded frame. */
void ki_audio_set_eq(int preset);

#endif
