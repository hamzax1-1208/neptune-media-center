#ifndef KIYOMI_SUBS_H
#define KIYOMI_SUBS_H

/* SubRip (.srt) subtitles for the video player.
 *
 * A subtitle file is found by name: `ms0:/VIDEO/Episode 01.mp4` picks up
 * `ms0:/VIDEO/Episode 01.srt`. The whole file is read once at play start, converted to UCS-2 (the
 * one text representation the renderer takes) and indexed by start time, so the per-frame lookup
 * is a binary search and touches no file.
 *
 * Encoding is detected, because .srt files in the wild are not labelled: a UTF-8 or UTF-16LE byte
 * order mark is believed; otherwise the bytes are UTF-8 if they decode cleanly as UTF-8, and
 * Windows-1254 (Turkish, a superset of Latin-1 for everything but six letters) if they do not.
 *
 * Formatting tags (<i>, <b>, <font ...>, {\an8}) are removed, not rendered.
 */

#define KI_SUBS_MAX_LINES 3     /* lines kept per cue; further lines are dropped */

/* Formats (since 1.85, after PMPlayer Advance): SubRip .srt, Advanced/SubStation .ass/.ssa (the
 * fansub format: Dialogue lines, override tags stripped, \N line breaks, vector drawings skipped)
 * and MicroDVD .sub ({frame}{frame}text, '|' line breaks). Detected from the text itself, so a
 * misnamed file still reads. Cues that overlap in time are all shown, oldest first.
 *
 * MicroDVD counts video frames: tell it the video's rate (frames per 1000 s) before loading. A
 * {1}{1}23.976 first line in the file overrides it, as the format allows. */
void ki_subs_set_fps(int fps_milli);

/* Parses an in-memory .srt. Replaces whatever was loaded. Returns the number of cues (0 if the
 * buffer held none), or -1 if memory ran out. Pure: no I/O, so it runs in a host-side test. */
int  ki_subs_parse(const unsigned char *buf, int len);

/* Looks for the .srt beside `video_path` (a CP932 path, as the rest of the player passes around)
 * and loads it. Returns the cue count, 0 when there is no file, -1 on a read or memory failure. */
int  ki_subs_load(const char *video_path);

void ki_subs_free(void);
int  ki_subs_count(void);

/* The cue showing at `ms`: fills lines[0..n-1] with NUL-terminated UCS-2 strings (valid until the
 * next parse/free) and returns n, 0..KI_SUBS_MAX_LINES. 0 means nothing is on screen. */
int  ki_subs_at(int ms, const unsigned short **lines, int max_lines);

#endif
