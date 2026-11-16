#include <pspiofilemgr.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "resume.h"

/* The store lives at the stick root, next to the vlog — writable regardless of which folder the
 * EBOOT was launched from. One line per remembered video: hash<TAB>ms<TAB>leaf. The leaf is only for
 * a human reading the file; the hash is the key. */
#define RESUME_PATH  "ms0:/nmc_resume.txt"
#define RESUME_MAX   200
#define LEAF_CAP     64

typedef struct { unsigned key; int ms; char leaf[LEAF_CAP]; } Entry;

static Entry g_ent[RESUME_MAX];
static int   g_n;
static int   g_loaded;

/* djb2 over the whole path — collisions would only cross-remember two files, never crash. */
static unsigned hash_path(const char *s)
{
    unsigned h = 5381;
    for (; *s; s++) h = ((h << 5) + h) + (unsigned char)*s;
    return h;
}

static const char *leaf_of(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* Copy a display leaf, stripping the tab/newline that would corrupt the line format. */
static void copy_leaf(char *dst, const char *src)
{
    int i = 0;
    for (; src[i] && i < LEAF_CAP - 1; i++)
    {
        char c = src[i];
        dst[i] = (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
    }
    dst[i] = '\0';
}

static void load(void)
{
    if (g_loaded) return;
    g_loaded = 1;
    g_n = 0;

    int fd = sceIoOpen(RESUME_PATH, PSP_O_RDONLY, 0777);
    if (fd < 0) return;

    static char buf[RESUME_MAX * 128];
    int n = sceIoRead(fd, buf, (int)sizeof(buf) - 1);
    sceIoClose(fd);
    if (n <= 0) return;
    buf[n] = '\0';

    char *p = buf;
    while (*p && g_n < RESUME_MAX)
    {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';

        /* hash \t ms \t leaf */
        unsigned key = 0; int ms = 0;
        char *t1 = strchr(p, '\t');
        if (t1)
        {
            *t1 = '\0';
            key = (unsigned)strtoul(p, 0, 10);
            char *rest = t1 + 1;
            char *t2 = strchr(rest, '\t');
            const char *leaf = "";
            if (t2) { *t2 = '\0'; leaf = t2 + 1; }
            ms = atoi(rest);
            if (ms >= 0)
            {
                g_ent[g_n].key = key;
                g_ent[g_n].ms  = ms;
                copy_leaf(g_ent[g_n].leaf, leaf);
                g_n++;
            }
        }

        if (!nl) break;
        p = nl + 1;
    }
}

static void save(void)
{
    static char out[RESUME_MAX * 128];
    int len = 0;
    for (int i = 0; i < g_n; i++)
        len += snprintf(out + len, sizeof(out) - len, "%u\t%d\t%s\n",
                        g_ent[i].key, g_ent[i].ms, g_ent[i].leaf);

    int fd = sceIoOpen(RESUME_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd < 0) return;
    sceIoWrite(fd, out, len);
    sceIoClose(fd);
}

static int find(unsigned key)
{
    for (int i = 0; i < g_n; i++) if (g_ent[i].key == key) return i;
    return -1;
}

int ki_resume_get(const char *path)
{
    load();
    int i = find(hash_path(path));
    return (i >= 0) ? g_ent[i].ms : -1;
}

void ki_resume_put(const char *path, int ms)
{
    if (ms < 0) return;
    load();
    unsigned key = hash_path(path);
    int i = find(key);
    if (i < 0)
    {
        /* New entry at the front; drop the least-recently-touched (tail) when full. */
        if (g_n < RESUME_MAX) g_n++;
        for (int k = g_n - 1; k > 0; k--) g_ent[k] = g_ent[k - 1];
        i = 0;
        g_ent[0].key = key;
        copy_leaf(g_ent[0].leaf, leaf_of(path));
    }
    else if (i > 0)
    {
        /* Touch: move to the front so the LRU eviction keeps recent videos. */
        Entry e = g_ent[i];
        for (int k = i; k > 0; k--) g_ent[k] = g_ent[k - 1];
        g_ent[0] = e;
        i = 0;
    }
    g_ent[i].ms = ms;
    save();
}

void ki_resume_clear(const char *path)
{
    load();
    int i = find(hash_path(path));
    if (i < 0) return;
    for (int k = i; k + 1 < g_n; k++) g_ent[k] = g_ent[k + 1];
    g_n--;
    save();
}
