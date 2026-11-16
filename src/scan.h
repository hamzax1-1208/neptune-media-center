#ifndef KIYOMI_SCAN_H
#define KIYOMI_SCAN_H

#include <psptypes.h>   /* SceOff, ScePspDateTime — see KiEntry.size / .mtime */

/* SceIoDirent.d_name is 256 bytes, so anything smaller can silently lose the tail of a
 * filename — and the card's names are fansub-length. Match it rather than guess. */
#define KI_NAME_MAX 256

/* "ms0:/VIDEO/" + a series folder + a 255-char leaf lands near 310. 384 leaves room without
 * pretending to know the user's stick better than they do. Overruns are counted, not assumed
 * away: see KiList.overlong. */
#define KI_PATH_MAX 384

/* One media file found on the stick. Path is absolute ("ms0:/MUSIC/...") because that is
 * what sceIoOpen wants later; nothing gains from storing it split. */
typedef struct {
    char path[KI_PATH_MAX];
    char name[KI_NAME_MAX];  /* the leaf, for display */
    int  is_dir_leaf;        /* found under a series/album folder rather than the root */

    /* Straight out of sceIoDread's d_stat, which we were throwing away.
     *
     * These cost NOTHING to collect — the directory read already carries them — and they are
     * what lets a cached ID3 tag be validated without opening the file. Opening is the entire
     * problem: measured at 2013ms of a 2623ms tag pass, 8.6ms per file, all of it FAT32 directory
     * walking on a 256GB card, and untouchable by any read strategy.
     *
     * Size AND mtime, not either alone: an edit that preserves length still moves mtime, and a
     * tag rewrite that lands on the same second still changes length. A cache that can go stale
     * without noticing is the exact failure this project keeps producing.
     */
    SceOff         size;
    ScePspDateTime mtime;
} KiEntry;

typedef struct {
    KiEntry *items;
    int count;
    int capacity;
    int truncated;    /* hit the cap: say so rather than silently showing a subset */
    int overlong;     /* paths that did not fit and were dropped rather than stored broken */

    /* Directories sceIoDopen refused. Counted because the alternative is what happened on the
     * real card: "Beni Aya Götür" holds 13 episodes and the scan reported 677 of 690 with no
     * complaint at all. A folder that cannot be opened must say so. */
    int unreadable;
    char first_bad[KI_PATH_MAX];
} KiList;

/* Walks `root` recursively, keeping files whose extension matches one in `exts`
 * (lowercase, no dot, NULL-terminated: {"mp3", NULL}).
 *
 * Depth is capped: the real card measures 5 levels at its deepest, and an unbounded
 * recursion on a malformed stick is how you get a stack overflow on a 64MB machine.
 */
void ki_scan(KiList *out, const char *root, const char *const *exts, int max_depth);

/* Same, but appends to an existing list instead of clearing it — and keeps the counters running
 * rather than resetting them, so a drop in the second root is still reported.
 *
 * Music needs this: the card keeps tracks in ms0:/MUSIC *and* ms0:/PSP/MUSIC, the latter being
 * where Wipeout reads its custom soundtrack from. Scanning only the first quietly misses 37.
 */
void ki_scan_add(KiList *out, const char *root, const char *const *exts, int max_depth);

/* Lists the immediate subdirectories of `root` — no recursion, no extension filter.
 *
 * This is how PMC browses: a series (or album) is a folder, you enter it, and the pivot then
 * carries the sibling folder names so left/right pages between them. 690 videos as one flat list
 * is a filesystem dump; 33 series you can page through is a media centre.
 *
 * Uses the same KiList, so `unreadable` still reports the folders the firmware will not open —
 * which on this card is exactly one, and it is the one holding 13 episodes.
 */
void ki_scan_dirs(KiList *out, const char *root);

/* Milliseconds since boot — for reporting how long the scan actually took rather than
 * guessing whether it needs a cache. */
unsigned int ki_millis(void);

#endif
