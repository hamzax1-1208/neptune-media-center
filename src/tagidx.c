#include <pspiofilemgr.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "tagidx.h"

/* SAVEDATA is where homebrew data belongs on this machine — the XMB knows how to manage it, and
 * it does not depend on knowing where our own EBOOT was launched from (which ARK does not
 * promise, and this card keeps under "Homebrew and EBoot/KIYOMI"). */
#define IDX_DIR  "ms0:/PSP/SAVEDATA/KIYOMI"
#define IDX_PATH IDX_DIR "/tags.idx"

#define IDX_MAGIC 0x4F59494Bu   /* "KIYO" */
#define IDX_VER   2u   /* 2: KiTags gained genre */

typedef struct {
    char           path[KI_PATH_MAX];
    SceOff         size;
    ScePspDateTime mtime;
    KiTags         tags;
} IdxRec;

typedef struct {
    unsigned int magic;
    unsigned int ver;
    unsigned int recsize;   /* sizeof(IdxRec) */
    unsigned int count;
} IdxHdr;

/* Same file, byte for byte? Both fields, deliberately — see the header. */
static int fresh(const KiEntry *e, const IdxRec *r)
{
    return e->size == r->size
        && !memcmp(&e->mtime, &r->mtime, sizeof(ScePspDateTime))
        && !strcmp(e->path, r->path);
}

int ki_idx_load(const KiList *list, KiTags *tags, unsigned char *valid)
{
    memset(valid, 0, (size_t)list->count);

    int fd = sceIoOpen(IDX_PATH, PSP_O_RDONLY, 0777);
    if (fd < 0) return -1;                       /* first run: not an error */

    IdxHdr h;
    if (sceIoRead(fd, &h, sizeof(h)) != (int)sizeof(h)) { sceIoClose(fd); return -1; }

    /* recsize is checked as well as ver, so that changing KiTags or KI_PATH_MAX invalidates the
     * index automatically. Relying on remembering to bump IDX_VER by hand is how a cache starts
     * reinterpreting old bytes under a new struct layout and hands back confident nonsense —
     * which is precisely what libccc did to us with cptbl.dat. */
    if (h.magic != IDX_MAGIC || h.ver != IDX_VER || h.recsize != sizeof(IdxRec) ||
        h.count == 0 || h.count > 4096)
    { sceIoClose(fd); return -1; }

    IdxRec *recs = (IdxRec *)malloc((size_t)h.count * sizeof(IdxRec));
    if (!recs) { sceIoClose(fd); return -1; }

    int want = (int)((size_t)h.count * sizeof(IdxRec));
    int got  = sceIoRead(fd, recs, want);
    sceIoClose(fd);

    if (got != want) { free(recs); return -1; }

    int hits = 0;

    for (int i = 0; i < list->count; i++)
    {
        const KiEntry *e = &list->items[i];

        /* Try the same slot first. The index was written in list order and the library rarely
         * changes between runs, so this hits on the first probe almost every time and the linear
         * search below is the exception rather than 234^2 strcmps. */
        if (i < (int)h.count && fresh(e, &recs[i]))
        {
            tags[i] = recs[i].tags;
            valid[i] = 1;
            hits++;
            continue;
        }

        for (unsigned int j = 0; j < h.count; j++)
        {
            if (!fresh(e, &recs[j])) continue;
            tags[i] = recs[j].tags;
            valid[i] = 1;
            hits++;
            break;
        }
    }

    free(recs);
    return hits;
}

int ki_idx_save(const KiList *list, const KiTags *tags)
{
    if (list->count <= 0) return -1;

    /* Ignore the result: it fails with EEXIST every run after the first, which is the normal
     * case and not worth branching on. A real failure surfaces on the open below. */
    sceIoMkdir("ms0:/PSP/SAVEDATA", 0777);
    sceIoMkdir(IDX_DIR, 0777);

    IdxRec *recs = (IdxRec *)malloc((size_t)list->count * sizeof(IdxRec));
    if (!recs) return -1;

    for (int i = 0; i < list->count; i++)
    {
        memset(&recs[i], 0, sizeof(IdxRec));
        snprintf(recs[i].path, sizeof(recs[i].path), "%s", list->items[i].path);
        recs[i].size  = list->items[i].size;
        recs[i].mtime = list->items[i].mtime;
        recs[i].tags  = tags[i];
    }

    int fd = sceIoOpen(IDX_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) { free(recs); return -1; }

    IdxHdr h;
    h.magic   = IDX_MAGIC;
    h.ver     = IDX_VER;
    h.recsize = sizeof(IdxRec);
    h.count   = (unsigned int)list->count;

    int ok = (sceIoWrite(fd, &h, sizeof(h)) == (int)sizeof(h));

    /* One write of ~200KB rather than 234 small ones. The measurement that started all of this
     * says a read costs ~1.7ms fixed plus bandwidth; writes will not be kinder. */
    if (ok)
    {
        int want = (int)((size_t)list->count * sizeof(IdxRec));
        ok = (sceIoWrite(fd, recs, want) == want);
    }

    sceIoClose(fd);
    free(recs);

    /* If the write failed halfway, the file is now a truncated index with a valid header. The
     * recsize/count check on load will reject it (count says more than the file holds, so the
     * read comes up short) — but delete it rather than leave a corpse that has to be
     * re-diagnosed on the next boot. */
    if (!ok) sceIoRemove(IDX_PATH);

    return ok ? 0 : -1;
}
