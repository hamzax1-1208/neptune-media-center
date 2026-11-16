#include <pspiofilemgr.h>
#include <psprtc.h>
#include <string.h>
#include <stdio.h>

#include "scan.h"

unsigned int ki_millis(void)
{
    u64 t;
    sceRtcGetCurrentTick(&t);
    return (unsigned int)(t / 1000);
}

static int ext_matches(const char *name, const char *const *exts)
{
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1]) return 0;
    dot++;

    for (int i = 0; exts[i]; i++) {
        const char *a = dot;
        const char *b = exts[i];
        /* Case-insensitive compare against a lowercase literal. strcasecmp exists in
         * newlib, but the card holds .mp3 and .MP3 both and this is the whole of the
         * dependency, so do it here rather than reach for locale-aware anything. */
        while (*a && *b) {
            char c = *a;
            if (c >= 'A' && c <= 'Z') c += 32;
            if (c != *b) break;
            a++; b++;
        }
        if (!*a && !*b) return 1;
    }
    return 0;
}

static void walk(KiList *out, const char *path, const char *const *exts,
                 int depth, int max_depth)
{
    if (depth > max_depth) return;

    int fd = sceIoDopen(path);
    if (fd < 0)
    {
        /* Do not just return. On this card that lost 13 episodes without a word: the firmware
         * reports filenames in Shift-JIS, CP932 cannot represent "ö" or "ü", so the name it
         * hands back for "Beni Aya Götür" is not the name on the disk — and re-opening it by
         * that name finds nothing. Record it so the count and the cause are both visible. */
        out->unreadable++;
        if (out->first_bad[0] == '\0')
            snprintf(out->first_bad, sizeof(out->first_bad), "%s", path);
        return;
    }

    SceIoDirent d;
    /* Zero it before every read. sceIoDread carries private state in the struct and a
     * dirty d_private is the classic way this loop returns garbage or never ends. */
    memset(&d, 0, sizeof(d));

    while (sceIoDread(fd, &d) > 0) {
        if (d.d_name[0] != '.') {
            char child[KI_PATH_MAX];
            /* Root already ends in '/' only when it is "ms0:/". Everything else needs one. */
            size_t n = strlen(path);
            int trailing = (n > 0 && path[n - 1] == '/');

            /* snprintf cannot overflow, but it will happily hand back a truncated path — and
             * a truncated path is not a shorter name, it is a file that will not open. It
             * returns the length it *wanted*, so an overrun is detectable rather than
             * something to find out about later on a device with no debugger. */
            int want = snprintf(child, sizeof(child), "%s%s%s",
                                path, trailing ? "" : "/", d.d_name);
            if (want < 0 || (size_t)want >= sizeof(child)) {
                out->overlong++;
                memset(&d, 0, sizeof(d));
                continue;
            }

            if (FIO_S_ISDIR(d.d_stat.st_mode)) {
                walk(out, child, exts, depth + 1, max_depth);
            } else if (ext_matches(d.d_name, exts)) {
                if (out->count < out->capacity) {
                    KiEntry *e = &out->items[out->count++];
                    memcpy(e->path, child, (size_t)want + 1);
                    snprintf(e->name, sizeof(e->name), "%s", d.d_name);
                    e->is_dir_leaf = (depth > 0);

                    /* Free — the directory entry already carries them, and they are what makes a
                     * tag cache verifiable without paying 8.6ms to open the file. */
                    /* sce_st_mtime, not st_mtime — the sce_ prefix is there because st_mtime is
                     * a POSIX macro and would expand. */
                    e->size  = d.d_stat.st_size;
                    e->mtime = d.d_stat.sce_st_mtime;
                } else {
                    out->truncated = 1;
                }
            }
        }
        memset(&d, 0, sizeof(d));
    }

    sceIoDclose(fd);
}

void ki_scan(KiList *out, const char *root, const char *const *exts, int max_depth)
{
    /* overlong was missing here, so walk() incremented uninitialised stack garbage and the
     * screen reported "195820916 path(s) too long" on a card holding 932 files. The counter
     * exists precisely so drops are never silent — reporting nonsense is not better. */
    out->count = 0;
    out->truncated = 0;
    out->overlong = 0;
    out->unreadable = 0;
    out->first_bad[0] = '\0';
    walk(out, root, exts, 0, max_depth);
}

void ki_scan_add(KiList *out, const char *root, const char *const *exts, int max_depth)
{
    /* Deliberately resets nothing — not the count, and not the counters. A second root that
     * drops a folder must add to the tally, not start a fresh one that the caller never reads. */
    walk(out, root, exts, 0, max_depth);
}

void ki_scan_dirs(KiList *out, const char *root)
{
    out->count = 0;
    out->truncated = 0;
    out->overlong = 0;
    out->unreadable = 0;
    out->first_bad[0] = '\0';

    int fd = sceIoDopen(root);
    if (fd < 0)
    {
        out->unreadable++;
        snprintf(out->first_bad, sizeof(out->first_bad), "%s", root);
        return;
    }

    SceIoDirent d;
    memset(&d, 0, sizeof(d));

    while (sceIoDread(fd, &d) > 0)
    {
        if (d.d_name[0] != '.' && FIO_S_ISDIR(d.d_stat.st_mode))
        {
            if (out->count >= out->capacity) { out->truncated = 1; break; }

            KiEntry *e = &out->items[out->count];

            size_t n = strlen(root);
            int trailing = (n > 0 && root[n - 1] == '/');
            int want = snprintf(e->path, sizeof(e->path), "%s%s%s",
                                root, trailing ? "" : "/", d.d_name);

            /* Same rule as walk(): a truncated path is not a shorter name, it is a folder that
             * will not open. Count it rather than store something broken. */
            if (want < 0 || (size_t)want >= sizeof(e->path))
            {
                out->overlong++;
                memset(&d, 0, sizeof(d));
                continue;
            }

            snprintf(e->name, sizeof(e->name), "%s", d.d_name);
            e->is_dir_leaf = 1;
            out->count++;
        }
        memset(&d, 0, sizeof(d));
    }

    sceIoDclose(fd);
}
