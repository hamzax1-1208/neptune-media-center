#ifndef KIYOMI_VIDEO_H
#define KIYOMI_VIDEO_H

/* H.264 + AAC playback — milestone 5, built on top of the mp4.c demuxer.
 *
 * The route the SDK gives us for MP4 (sceMpeg wants PSMF, not this) is the raw-codec path, the
 * same one PMPlayer Advance proved years ago:
 *
 *   sceVideocodec    decodes an H.264 access unit on the Media Engine -> a tiled YCbCr420 frame
 *   sceMpegBaseCsc   turns that YCbCr into RGBA, writing STRAIGHT INTO the framebuffer
 *   sceAudiocodec    decodes an AAC frame on the ME -> PCM, pushed through sceAudioSRC
 *
 * Why CSC-into-the-framebuffer and not a texture: art.c learned the hard way that textured GU
 * sprites do not rasterise on this panel (see ki_art_draw's note). The cover art works around it
 * with a solid-quad mosaic, which is fine for a 128px still but would be hopeless at 480x272x24fps.
 * sceMpegBaseCscVme sidesteps textures entirely — it writes RGBA directly to a VRAM buffer, which
 * is exactly the back framebuffer. The UI overlay (scrubber, time) is then drawn OVER it with the
 * ordinary GU path and the frame is swapped. So a video frame is: CSC into the back buffer, draw
 * overlay, swap — no clear, or the video is erased before it is seen.
 *
 * Clock: audio is the master. sceAudioSRCOutputBlocking paces the audio thread to real time, and
 * the decoded-sample count is the wall clock everything else follows — the same trick audio.c uses
 * for MP3. The UI thread pulls video frames forward until the next one's presentation time passes
 * that clock, dropping late frames rather than falling behind. Video decode stays on the UI thread
 * (where the GU lives); audio decode runs on its own thread. The two ME codecs are used from
 * different threads but never truly concurrently — the library serialises on the ME itself.
 */

typedef enum {
    KV_STOPPED = 0,
    KV_PLAYING,
    KV_PAUSED,
} KiVideoState;

/* Loads the AV modules (AVC + AAC) and reserves the two ME decoders. Call once, before any play.
 * Returns 0, or < 0 with `why` naming the step that failed. Modules are the part most likely to be
 * refused, and "black screen, no reason" is not a diagnosis. */
int  ki_video_init(const char **why);
void ki_video_shutdown(void);

/* Opens `path`, sets up the H.264 and AAC decoders from its sample tables, and starts the audio
 * thread. Replaces whatever was playing. Returns 0, or < 0 (ki_video_error says why). */
int  ki_video_play(const char *path);

void ki_video_stop(void);
void ki_video_toggle_pause(void);

/* Jumps to `ms`. Snaps to the keyframe at or before the target (H.264 cannot start mid-GOP) and
 * lets the audio thread re-prime. Requested from the UI thread, performed by the decoders. */
void ki_video_seek(int ms);

/* ---- fast-forward / rewind (keyframe scan) ------------------------------------------------
 *
 * Smooth FF is impossible on the per-GOP decoder, so this is a keyframe scan: audio muted, the
 * picture jumps keyframe-to-keyframe. Built on the same session-rebuild handshake as ki_video_seek.
 *   begin  -> mute audio, freeze the clock (call once when the ramp starts)
 *   step   -> jump `speed` keyframes in `dir` (+1 forward / -1 back); throttle by only calling it
 *             once the previous jump's frame has landed (ki_video_step returned 1)
 *   end    -> unmute and resume normal playback from the landing position */
void ki_video_scrub_begin(void);
void ki_video_scrub_step(int dir, int speed);
void ki_video_scrub_end(void);

/* ---- chapters ------------------------------------------------------------------------------ */

/* How many chapters the current file has (0 = none). */
int  ki_video_chapter_count(void);

/* Chapter `i`: its start time (ms) into *ms and its title into *title (points at internal storage,
 * valid until the next play). Returns 1, or 0 if out of range. */
int  ki_video_chapter(int i, int *ms, const char **title);

/* Index of the chapter containing the current position, or -1 if none / before the first. */
int  ki_video_chapter_current(void);

/* Seek to the previous (dir < 0) or next (dir > 0) chapter boundary from the current position. */
void ki_video_chapter_skip(int dir);

/* ---- scene thumbnails ---------------------------------------------------------------------- */

/* Decode the keyframe at/before `ms` into a downscaled RGBA tile (`dst`, `dw`x`dh`, `dstride` px per
 * row). Drives the Media Engine directly on the CALLER's thread, so playback MUST be quiesced first
 * with ki_video_thumb_begin (which idles the worker threads). Returns 1 on success, 0 on failure.
 * Intended for building the scene-selection grid. Call ki_video_thumb_end(resume_ms) when done — it
 * resumes playback and rebuilds a clean session at resume_ms (the picked scene, or where you were). */
void ki_video_thumb_begin(void);
int  ki_video_thumb(int ms, void *dst, int dw, int dh, int dstride);
void ki_video_thumb_end(int resume_ms);

/* True while a seek/scrub jump is still settling (session rebuilding, frame not yet up). The scrub
 * UI polls this to throttle: issue the next ki_video_scrub_step only once this returns 0. */
int  ki_video_seeking(void);

KiVideoState ki_video_state(void);

/* Position and total length, in milliseconds. Length is 0 when unknown. Position follows the audio
 * clock, or the video PTS when a file has no audio track. */
int  ki_video_position_ms(void);
int  ki_video_duration_ms(void);

/* Decoded frame geometry, for the overlay to place itself. 0 before the first frame. */
int  ki_video_width(void);
int  ki_video_height(void);

/* Screen scaling, applied by the frame blit: 0 = normal (fit to screen, keep aspect, black bars),
 * 1 = zoom (scale up to fill, cropping the overflow), 2 = full (stretch to 480x272, ignore aspect).
 * The setting persists across videos. */
void ki_video_set_zoom(int mode);
int  ki_video_zoom(void);

/* One line of stream facts — codec / resolution / fps / audio / average bitrate — for the info
 * overlay. Writes at most `cap` bytes (NUL-terminated). */
void ki_video_info(char *out, int cap);

/* Software output volume, 0..KI_VIDEO_VOL_MAX percent (on top of the PSP's hardware volume).
 * Above 100 the samples are amplified (with clipping), for quiet sources. Persists. */
#define KI_VIDEO_VOL_MAX 200
void ki_video_set_volume(int pct);
int  ki_video_volume(void);

/* Advance decode to the master clock, then colour-convert the current frame into `dst` — the back
 * framebuffer, `stride` pixels wide (512 here). Call once per UI frame, BEFORE ui_begin_noclear /
 * the overlay: CSC writes straight to VRAM outside the GU pipeline, and the overlay composites over
 * it. Decoding only advances when a new frame is due by the clock (late frames are dropped to catch
 * up), but the CSC runs every call so BOTH double-buffers always carry the latest frame — otherwise
 * the buffer not written this tick would flash stale content on the next swap.
 *
 * Returns 1 once there is a frame to show, 0 before the first one has decoded (caller clears to
 * black those first ticks). `dst` is an absolute VRAM pointer — ui_backbuffer() supplies it. */
int  ki_video_step(void *dst, int stride);

/* Re-blit the last shown frame (held, no decode). For the end-of-video fade-out; call before
 * ki_video_stop, which frees the frame buffers. Returns 0 if no frame was ever shown. */
int  ki_video_blit_last(void *dst, int stride);

/* Set when playback reaches the end on its own, so the caller can leave the player. Reading it
 * clears it. */
int  ki_video_take_finished(void);

/* The last decoder error, or NULL. A file that refuses to play must say why. */
const char *ki_video_error(void);

/* Why audio is off for the current file, or NULL when sound is playing. Video plays silent rather
 * than refusing the file when the AAC decoder will not set up — this reports that as a minor note
 * for the overlay, not a fatal error. */
const char *ki_video_audio_note(void);

/* ---- audio tracks (multi-audio files) ---------------------------------------------------
 * The choice applies from the next ki_video_play; the player re-opens the file at the current
 * position to switch. The language is an ISO 639-2 code ("jpn") or "" when the file has none. */
void ki_video_set_audio_track(int i);
int  ki_video_audio_tracks(void);
int  ki_video_audio_track(void);
const char *ki_video_audio_lang(int i);

/* The video's frame rate in frames per 1000 s (for MicroDVD subtitles), 0 if unknown. */
int  ki_video_fps_milli(void);

#ifdef KI_DIRECT
/* ---- experimental direct decoder (test builds only: make KI_DIRECT=1) -----------------------
 *
 * The setting is read once at start, so a change takes effect the next time the app is launched.
 * `pref` is what is saved (1 = direct wanted); `state` is one line saying what this run actually
 * got: "classic", "direct: ready", or why it is not. Details go to ms0:/nmc_direct_log.txt. */
int  ki_video_decoder_pref(void);
void ki_video_set_decoder_pref(int direct);
const char *ki_video_decoder_state(void);
#endif

#endif
