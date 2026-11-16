#ifndef KIYOMI_RESUME_H
#define KIYOMI_RESUME_H

/* Remembers where each video was last stopped, so the player can offer to resume it.
 *
 * Backed by a tiny text file at the Memory Stick root (ms0:/nmc_resume.txt — the same always-writable
 * place the video vlog uses), keyed by a hash of the full path. Most-recently-touched entries are
 * kept; the table is LRU-capped, so a large library never grows the file without bound. Everything is
 * best-effort: a missing or unreadable file simply means "no saved positions", never an error. */

/* Saved position for `path` in milliseconds, or -1 if none is remembered. */
int  ki_resume_get(const char *path);

/* Remember `ms` as the position for `path` (moves it to the front of the table and rewrites). */
void ki_resume_put(const char *path, int ms);

/* Forget `path` entirely — used when a video finishes or is watched to the end. */
void ki_resume_clear(const char *path);

#endif
