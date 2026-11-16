#ifndef KIYOMI_TAGIDX_H
#define KIYOMI_TAGIDX_H

#include "scan.h"
#include "id3.h"

/* The tag index — cached ID3 tags on the stick.
 *
 * Why it exists, measured rather than assumed. Tagging 234 files:
 *
 *     open   2013 ms   (8.6ms each: sceIoOpen walking FAT32 on a 256GB card)
 *     io      575 ms   (after the read window was sized properly)
 *     parse    ~35 ms
 *
 * Opening is 77% of it and no read strategy touches it. The only way under is to not open the
 * files — which is exactly what this does. One open, one read, and the 234 disappear.
 *
 * Validation is FREE and that is the whole trick: sceIoDread already hands back st_size and
 * st_mtime while walking the directory, so a cached tag can be checked against the real file
 * without going near it. Size AND mtime together — an edit that preserves length still moves
 * mtime, and a tag rewrite landing in the same second still changes length.
 *
 * A cache that cannot notice it is stale would be the fifth silent-failure bug of this project.
 * This one can.
 */

/* Fills `tags` for every entry whose cached record still matches the file on disk, and sets
 * valid[i] = 1 for those. Everything else is left untouched for the caller to read properly.
 * Returns the number of hits, or < 0 if there is no usable index yet (which is not an error —
 * it is the first run).
 *
 * `valid` must have room for list->count bytes.
 */
int ki_idx_load(const KiList *list, KiTags *tags, unsigned char *valid);

/* Writes the whole index from the current list. Rewriting wholesale rather than appending is
 * what prunes records for files that have been deleted — an index that only ever grows is one
 * that eventually describes a library that no longer exists. */
int ki_idx_save(const KiList *list, const KiTags *tags);

#endif
