#include <pspctrl.h>
#include <psppower.h>
#include <psprtc.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "pmc.h"
#include "ui.h"
#include "scan.h"
#include "audio.h"
#include "viz.h"
#include "id3.h"
#include "tagidx.h"
#include "art.h"
#include "mp4.h"
#include "video.h"
#include "resume.h"

/* ---- state -------------------------------------------------------------------------------- */

typedef enum { CAT_MUSIC = 0, CAT_PICTURES, CAT_VIDEOS, CAT_SETTINGS } Cat;

static KiList g_list;
static int    g_order[2048];    /* sort by index, not by moving 644-byte structs around */
static int    g_scanned_as = -1;

/* The series/album folders. Separate from g_list because entering one refills g_list with its
 * contents — the folder you came from has to survive that. 256 KiEntry is 165KB of bss against
 * a measured 33 series; sharing the 2048-slot array would mean rescanning the parent on every
 * back-out. */
static KiEntry g_folder_items[256];
static KiList  g_folders;
static int     g_forder[256];

/* Tags, parallel to g_list. 448 bytes each against KiEntry's 644 — a third again on the same
 * 2048 slots, which is nothing on a 64MB machine.
 *
 * Only music gets tagged; a KiTags for 690 mp4s would be 900KB of zeros. */
static KiTags g_tags[2048];
static int    g_tagged;      /* how many of them actually had a tag */
static int    g_tag_ms;      /* and what asking cost — see the note in tag_all() */
static int    g_open_ms;     /* ...split into the two suspects, because two theories about */
static int    g_io_ms;       /*    where it goes have now both been wrong */
static int    g_cached;      /* tags the index supplied without opening anything */
static int    g_misses;      /* ...and the ones it could not, which had to be read */

/* What is actually on screen. g_order is every file, sorted; g_view is the subset that survives
 * de-duplication. Kept separate so the dedup can be switched off without a rescan — and so the
 * list count and the view count can never be confused for each other, which is the same trap
 * g_scanned_as fell into. */
static int g_view[2048];
static int g_view_n;
static int g_dedup = 1;      /* on by default: this card has each song two or three times */
static int g_dropped;

/* Live Settings state. Each is a real toggle wired to a real function (see the settings input
 * handler): visualizer, screen dim, MP3 equalizer, clock format. */
static int g_viz_on  = 1;    /* Effects: now-playing spectrum on/off */
static int g_bright  = 0;    /* Display: 0 = full brightness .. 3 = dimmest */
static int g_eq_sel  = 0;    /* Equalizer: 0 flat, 1 bass, 2 treble */
static int g_clock24 = 1;    /* International: 1 = 24-hour clock, 0 = 12-hour */

/* The player's own state. PMC's photos show no shuffle or repeat control anywhere — its Now
 * Playing has a progress bar, a play/pause glyph and a battery, and that is all. These are
 * Kiyomi's, on the buttons PMC never had. */
typedef enum { REP_OFF = 0, REP_ALL, REP_ONE, REP_COUNT } Repeat;
static const char *const REP_LABEL[REP_COUNT] = { "", "repeat all", "repeat 1" };

static Repeat g_repeat;
static int    g_shuffle;

static const char *const MUSIC_EXTS[] = { "mp3", NULL };
static const char *const VIDEO_EXTS[] = { "mp4", "pmf", NULL };
static const char *const PIC_EXTS[]   = { "jpg", "jpeg", "png", "bmp", NULL };

typedef enum { SORT_NAME = 0, SORT_FOLDER, SORT_NEW, SORT_COUNT } Sort;
static const char *const SORT_LABEL[SORT_COUNT] = { "sort by name", "sort by folder", "new" };

/* PMC's My Music pivot is new / albums / artists / playlists. Only "new" is here.
 *
 * It is the one that needs no new machinery: it wants a date, and every entry has carried mtime
 * since the tag index needed it for validation. Free then, free now.
 *
 * "new" is a flat sort. albums and artists are GROUPING — PMC's album rows are albums, not
 * tracks — a second list level whose names are UCS-2 from tags, not Shift-JIS from the
 * filesystem. That is what the Group machinery below is. playlists still needs playlists.
 */

/* ---- now-playing queue --------------------------------------------------------------------
 *
 * The queue is a SNAPSHOT, not a window into g_list. Browsing pictures or videos rescans g_list
 * out from under whatever is playing, so the moment the "now playing" entry has to survive a trip
 * through another category, the tracks it advances through cannot be indices into a list that no
 * longer holds music. Path plus tags is everything Now Playing draws or plays — so that is all it
 * keeps, and it keeps its own copy.
 *
 * 1024 against ~236 unique tracks on this card is headroom; it is still a cap, and a "play all"
 * over a bigger library would stop here rather than run off the end of the buffer. */
#define QUEUE_MAX 1024
typedef struct { char path[KI_PATH_MAX]; KiTags tags; } NpTrack;
static NpTrack g_q[QUEUE_MAX];
static int     g_qn;      /* queue length; 0 = nothing has ever played */
static int     g_qat;     /* the playing index into g_q */

/* Album / artist grouping. Members are g_list indices, so the level-2 track list shares g_tags
 * (parallel to g_list) and the numbering and dedup line up with everything else for free. One
 * shared member pool, CSR-style (off,count) per group: the members across all groups are exactly
 * the tracks, so no separate allocation per group can overflow it. */
typedef struct { unsigned short name[KI_TAG_SHORT]; int off; int count; } Group;
static Group g_groups[512];
static int   g_group_n;
static int   g_gmembers[2048];

/* My Music's pivot axis. songs and new are flat lists; albums and artists are group levels. */
typedef enum { AX_SONGS = 0, AX_ALBUMS, AX_ARTISTS, AX_NEW, AX_COUNT } Axis;
static const char *const AXIS_LABEL[AX_COUNT] = { "songs", "albums", "artists", "new" };

/* ---- animation ---------------------------------------------------------------------------- */

/* Everything on screen that moves, moves through here.
 *
 * The loop is vblank-locked — ui_end calls sceDisplayWaitVblankStart — so a frame is 1/60s and a
 * fixed coefficient is a fixed duration. No delta-time plumbing for a fixed-refresh handheld.
 *
 * Exponential ease-out is what this era's UI actually feels like: fast off the mark, settling
 * into place. It is also one line and has no tables.
 */
#define EASE_K    0.28f
#define EASE_SNAP 0.35f

static float ease(float cur, float target, float snap)
{
    float d = target - cur;
    if (d < snap && d > -snap) return target;   /* exponential decay never actually arrives */
    return cur + d * EASE_K;
}

/* Browse */
static float a_gel_row;      /* the gel's row, fractional — it slides between rows */
static float a_scroll;       /* list scroll in pixels */
static float a_pivot;        /* 1 -> 0 as a pivot change plays out */
static int   a_pivot_dir;
static const char *a_pivot_prev;

/* What sits either side on the strip, clipped by the screen edges. NULL when there is nothing
 * there — the ends of the strip do not wrap, which the photos cannot confirm either way, so it
 * stays the conservative reading. */
static const char *a_pivot_neigh_l;
static const char *a_pivot_neigh_r;

/* Start screen — the gel is tight around the text, so it has to morph, not just slide */
static float a_sy, a_sx, a_sw;

/* Screen transitions */
static float a_fade;

/* ---- text helpers ------------------------------------------------------------------------- */

/* "ms0:/MUSIC/Album/01 track.mp3" -> "Album". The second line of every row. */
static void parent_name(const char *path, char *out, int cap)
{
    const char *last = strrchr(path, '/');
    if (!last) { out[0] = '\0'; return; }

    const char *p = last - 1;
    while (p > path && *p != '/') p--;
    if (*p == '/') p++;

    int n = (int)(last - p);
    if (n < 0)    n = 0;
    if (n >= cap) n = cap - 1;
    memcpy(out, p, (size_t)n);
    out[n] = '\0';
}

/* "01 track.mp3" -> "01 track". Nobody wants to read the extension 690 times. */
static void stem(const char *name, char *out, int cap)
{
    int n = (int)strlen(name);
    const char *dot = strrchr(name, '.');
    if (dot && dot != name) n = (int)(dot - name);
    if (n >= cap) n = cap - 1;
    memcpy(out, name, (size_t)n);
    out[n] = '\0';
}

/* The leaf of an absolute path — "ms0:/MUSIC/x/01 track.mp3" -> "01 track.mp3". The queue keeps
 * paths, not the KiEntry, so Now Playing recovers the display name from the path itself. */
static const char *leaf(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* An ASCII string as UCS-2, for the two group names that come from us rather than a tag —
 * "Unknown Album" and "Unknown Artist". intraFont draws UCS-2; a char* would need a second path. */
static void ascii_to_ucs2(unsigned short *dst, int cap, const char *src)
{
    int i = 0;
    for (; src[i] && i < cap - 1; i++) dst[i] = (unsigned char)src[i];
    dst[i] = 0;
}

/* ---- sorting ------------------------------------------------------------------------------ */

/* qsort's comparator takes no context in C, so both of these go through file statics. Single
 * threaded, and every call sets them immediately before qsort. */
static Sort    g_sort_mode;
static KiList *g_cmp_list;

static int cmp_order(const void *a, const void *b)
{
    const KiEntry *x = &g_cmp_list->items[*(const int *)a];
    const KiEntry *y = &g_cmp_list->items[*(const int *)b];

    if (g_sort_mode == SORT_NEW)
    {
        /* Newest first. Field by field rather than packing into an int: ScePspDateTime is
         * year/month/day/hour/minute/second as separate shorts, and any packing would be my
         * arithmetic standing between the answer and the data for no reason. */
        const ScePspDateTime *a = &x->mtime, *b = &y->mtime;
        if (a->year   != b->year)   return b->year   - a->year;
        if (a->month  != b->month)  return b->month  - a->month;
        if (a->day    != b->day)    return b->day    - a->day;
        if (a->hour   != b->hour)   return b->hour   - a->hour;
        if (a->minute != b->minute) return b->minute - a->minute;
        if (a->second != b->second) return b->second - a->second;
        /* Same second: fall through to name, so the order is at least stable. */
    }
    else if (g_sort_mode == SORT_FOLDER)
    {
        char fx[KI_NAME_MAX], fy[KI_NAME_MAX];
        parent_name(x->path, fx, sizeof(fx));
        parent_name(y->path, fy, sizeof(fy));
        int r = strcmp(fx, fy);
        if (r) return r;
    }

    /* Byte order over Shift-JIS, not locale collation — kana sort by CP932 code, ASCII first.
     * Predictable and honest; real collation is not on the table. */
    return strcmp(x->name, y->name);
}

static void sort_list(KiList *L, int *order, Sort mode)
{
    g_cmp_list = L;
    g_sort_mode = mode;
    for (int i = 0; i < L->count; i++) order[i] = i;
    qsort(order, (size_t)L->count, sizeof(int), cmp_order);
}

/* Sorting and viewing are two steps and the view must be rebuilt whenever the order moves —
 * g_view holds indices into a specific ordering, so a re-sort without a rebuild leaves it
 * pointing at the old one. Declared up here; defined below with the dedup. */
static void build_view(int use_tags);

static void resort(Sort mode)
{
    sort_list(&g_list, g_order, mode);
    build_view(g_scanned_as == (int)CAT_MUSIC);
}

/* ---- input -------------------------------------------------------------------------------- */

static unsigned int g_prev;
static int g_held_frames;

static int pressed(unsigned int now, unsigned int mask)
{
    return (now & mask) && !(g_prev & mask);
}

/* Autorepeat, or 690 videos is 690 presses. ~0.3s before it runs, then every 4th frame. */
static int repeated(unsigned int now, unsigned int mask)
{
    if (pressed(now, mask)) return 1;
    if (!(now & mask)) return 0;
    return g_held_frames > 18 && (g_held_frames % 4) == 0;
}

/* ---- chrome ------------------------------------------------------------------------------- */

/* Rotated, running along an edge.
 *
 * BOTTOM-TO-TOP, per the photographs: the letters are turned counter-clockwise, their tops
 * facing left, so the word reads upward. That is -90, not +90.
 *
 * I reasoned my way to +90 last time — glyph advance along +x maps to +y at 90 degrees, so text
 * runs down — and then took a blurry smudge sitting below its anchor as confirmation. The
 * reasoning was sound and the conclusion was still wrong, because PMC simply does it the other
 * way. The photo settled in one look what the derivation could not.
 *
 * The anchor follows the sign so the word stays vertically centred either way: at -90 the
 * advance maps to -y, so the run climbs from the anchor and the anchor belongs at the bottom.
 */
#define PMC_WM_ANGLE -90.0f

/* ---- clock and battery ---------------------------------------------------------------------
 *
 * The battery is restoration: PMC's Now Playing photos show one bottom-right, inside its own
 * frame. The clock is Kiyomi's own — the "0:00:00" in the start-screen photo sits in the BLACK
 * BARS beside the blue PMC frame, which makes it the PSP's video player overlaying the demo,
 * not part of PMC at all. Worth having anyway; worth not claiming as theirs.
 *
 * PMC shows an icon, no percentage. The percentage is a Kiyomi addition too.
 */
static void battery_icon(int x, int y, int w, int h, int pct, int charging, unsigned int col)
{
    /* Four one-pixel sides, so the shell is hollow on any background — Now Playing is grey and
     * everything else is blue, and a filled-then-overdrawn icon would only work on one of them. */
    ui_rect(x, y, w, 1, col);
    ui_rect(x, y + h - 1, w, 1, col);
    ui_rect(x, y, 1, h, col);
    ui_rect(x + w - 1, y, 1, h, col);
    ui_rect(x + w, y + h / 2 - 2, 2, 4, col);      /* the terminal nub */

    /* Out of range means the number is not a battery level — either there is no battery, or the
     * scePower import never resolved. An empty shell is the truth in both cases.
     *
     * NOT clamped into looking plausible. psp-fixup-imports warns "stubs out of order" on
     * -lpsppower, and an unpatched PSP stub is `jr ra; nop` — it returns whatever happened to be
     * in v0. Clamping that to 0..100 would paint a confident, wrong battery, and a number that
     * lies quietly is worse than one that admits it. draw_status prints "?" alongside. */
    if (pct < 0 || pct > 100) return;

    int fw = ((w - 4) * pct) / 100;
    if (fw > 0) ui_rect(x + 2, y + 2, fw, h - 4, charging ? PMC_GEL : col);
}

#define ST_BASE 264.0f

static void draw_status(void)
{
    int bx = 440, by = 254, bw = 20, bh = 11;

    int pct = scePowerGetBatteryLifePercent();
    int chg = scePowerIsBatteryCharging();
    int pct_ok = (pct >= 0 && pct <= 100);

    battery_icon(bx, by, bw, bh, pct, chg, PMC_SUB);

    ScePspDateTime t;
    char line[32];
    char bat[8];

    /* "?" rather than a plausible number, if the import came back with nonsense. See the note in
     * battery_icon: an unfixed stub returns garbage, and garbage that reads as "63%" is a lie the
     * screen tells with a straight face. */
    if (pct_ok) snprintf(bat, sizeof(bat), "%d%%", pct);
    else        snprintf(bat, sizeof(bat), "?");

    int clock_ok = (sceRtcGetCurrentClockLocalTime(&t) >= 0);

    if (!clock_ok)     snprintf(line, sizeof(line), "%s", bat);
    else if (g_clock24) snprintf(line, sizeof(line), "%02d:%02d   %s", t.hour, t.minute, bat);
    else
    {
        int h12 = t.hour % 12; if (h12 == 0) h12 = 12;   /* 12-hour with AM/PM */
        snprintf(line, sizeof(line), "%d:%02d %s   %s", h12, t.minute,
                 t.hour < 12 ? "AM" : "PM", bat);
    }

    float w = ui_width(line, PMC_SZ_SUB);
    ui_text_ex((float)bx - 8.0f - w, ST_BASE, PMC_SUB, PMC_SZ_SUB, 0.0f, line);
}

static void watermark(const char *word, int x, unsigned int col, float size)
{
    /* Width is the text's advance and does not depend on the angle, so it can be measured flat
     * and used to centre the rotated run. */
    float w = ui_width(word, size);
    float y = (PMC_WM_ANGLE < 0.0f) ? 136.0f + w / 2.0f : 136.0f - w / 2.0f;
    ui_text_ex((float)x, y, col, size, PMC_WM_ANGLE, word);
}

/* ---- start screen ------------------------------------------------------------------------- */

/* Lowercase, and "my" is dimmer than the noun. The nouns line up in a column and "settings",
 * having no "my", aligns with the nouns rather than the prefix. That hanging prefix is the
 * detail that makes this read as PMC instead of a generic list, so it is load-bearing.
 *
 * "my tv" is omitted: no tuner. "now playing" is added at the top only while something is queued —
 * PMC shows it exactly then, and it is the way back into the player once you have backed out of
 * the list the track came from. The menu is therefore built each time it is shown, not a fixed
 * table: its length changes, and the entries below (Y0, gel, cursor) all key off that length.
 */
#define ROW_NOWPLAYING 99   /* a kind, not a Cat — the four Cat values are 0..3 */

static struct { const char *my; const char *noun; int kind; } g_start[6];
static int g_start_n;

static void build_start_menu(void)
{
    int i = 0;
    if (g_qn > 0)
    {
        g_start[i].my = NULL; g_start[i].noun = "now playing"; g_start[i].kind = ROW_NOWPLAYING;
        i++;
    }
    g_start[i].my = "my";  g_start[i].noun = "music";    g_start[i].kind = CAT_MUSIC;    i++;
    g_start[i].my = "my";  g_start[i].noun = "pictures"; g_start[i].kind = CAT_PICTURES; i++;
    g_start[i].my = "my";  g_start[i].noun = "videos";   g_start[i].kind = CAT_VIDEOS;   i++;
    g_start[i].my = NULL;  g_start[i].noun = "settings"; g_start[i].kind = CAT_SETTINGS; i++;
    g_start_n = i;
}

/* The noun column is the anchor and "my" hangs backwards off it, right-aligned, one space away.
 *
 * The first build gave "my" and the noun each a fixed x, which meant the space between them was
 * whatever the arithmetic happened to leave — a 20px chasm that read as two columns rather than
 * one phrase. "Nouns aligned with the prefix hanging off the front" is a right-alignment, and
 * fixed positions cannot express it: "my" is always the same word here, but the construction
 * being correct is what makes the screen look designed rather than laid out.
 */
#define START_NOUN_X 150
#define START_GAP     10   /* one space. Not a column gutter. */

/* Measured off the photo: five entries span roughly 85..159 on a 240-tall screen — about 18.5px
 * apart with ~16px type. Tight leading, and the block sits CENTRED, not spread.
 *
 * Which inverts my earlier fix. I read "floating in dead space" as "spread the entries out" and
 * pushed DY to 48. PMC clusters them harder than I had them and fills the screen with the
 * watermark instead. The entries were never the problem; the empty left half was.
 *
 * Scaled by 272/240: 18.5 -> 21. Rounded to 24 for the PSP's slightly taller panel.
 */
#define START_DY      24
#define GEL_RISE      18   /* y is the baseline; the gel sits above it */
#define GEL_H         24

/* The block's first baseline, chosen so it stays centred on the 136 midline whatever the count:
 * four entries give 104 (the measured value), five slide up to keep the same centre rather than
 * growing downward off the bottom. */
static float start_y0(void)
{
    return 104.0f - (float)(g_start_n - 4) * (START_DY * 0.5f);
}

static float start_my_x(int i)
{
    if (!g_start[i].my) return (float)START_NOUN_X;
    return (float)START_NOUN_X - START_GAP - ui_width(g_start[i].my, PMC_SZ_START);
}

/* Where the gel wants to be for entry i. Its left edge depends on whether the entry has a "my",
 * so moving between "my videos" and "settings" morphs the bar's left edge as well as its width —
 * which is the whole reason these are eased rather than assigned. */
static void start_gel_target(int i, float *x, float *w)
{
    float noun_w = ui_width(g_start[i].noun, PMC_SZ_START);
    float left   = start_my_x(i) - 12.0f;
    *x = left;
    *w = (float)START_NOUN_X + noun_w + 12.0f - left;
}

static void draw_start(int sel)
{
    ui_gradient(PMC_BG_TOP, PMC_BG_BOT);

    /* The start screen is the exception: "start" runs up the LEFT, in a blue slightly darker
     * than the background rather than the faint white used everywhere else. It ends just where
     * the "my" column begins — in the photo the two are adjacent, near enough to touch, which is
     * what makes the left edge feel occupied instead of empty. */
    watermark("start", 66, PMC_WM_START, PMC_SZ_WM_START);

    float tx, tw;
    start_gel_target(sel, &tx, &tw);
    a_sy = ease(a_sy, start_y0() + (float)(sel * START_DY), EASE_SNAP);
    a_sx = ease(a_sx, tx, EASE_SNAP);
    a_sw = ease(a_sw, tw, EASE_SNAP);

    ui_rect((int)a_sx, (int)a_sy - GEL_RISE, (int)a_sw, GEL_H, PMC_GEL);

    for (int i = 0; i < g_start_n; i++)
    {
        float y = start_y0() + (float)(i * START_DY);

        /* "my" is dimmer than its noun — except on the gel, where the photo shows the whole
         * phrase going bright. The prefix belongs to the selected entry too. */
        if (g_start[i].my)
            ui_text_ex(start_my_x(i), y, (i == sel) ? PMC_BODY : PMC_SUB,
                       PMC_SZ_START, 0.0f, g_start[i].my);

        ui_text_ex((float)START_NOUN_X, y, PMC_BODY, PMC_SZ_START, 0.0f, g_start[i].noun);
    }

    draw_status();
}

/* ---- browse ------------------------------------------------------------------------------- */

#define LIST_TOP   58
#define ROW_X      16
#define ROW_Y0     78     /* first row's baseline at scroll 0 */
#define ROW_DY     40
#define ROW_VIS     5
#define VIS_H     (ROW_VIS * ROW_DY)
#define ROW_MAXW  400     /* leaves the right edge to the watermark */
#define ROW_NUM_W  40     /* the number's gutter, wide enough for "999" */

static const char *cat_word(Cat c)
{
    /* Singular "picture" is what the photo shows. Not a typo of mine — theirs. */
    switch (c) {
        case CAT_MUSIC:    return "music";
        case CAT_PICTURES: return "picture";
        case CAT_VIDEOS:   return "videos";
        default:           return "settings";
    }
}

/* One label of the pivot, offset and faded by how far through the change we are. */
static void pivot_label(const char *s, float dx, float alpha)
{
    float w = ui_width(s, PMC_SZ_PIVOT);
    float x = 240.0f - w / 2.0f + dx;

    ui_text_ex(x, 34.0f, ui_fade(PMC_TITLE, alpha), PMC_SZ_PIVOT, 0.0f, s);

    /* Arrows ride with the label and fade with it, so the whole unit reads as one thing
     * sliding rather than a label moving inside static furniture. */
    unsigned int ac = ui_fade(PMC_TITLE, alpha);
    ui_arrow((int)(x - 16), 28, 6, -1, ac);
    ui_arrow((int)(x + w + 16), 28, 6, +1, ac);
}

/* A neighbour on the strip: SMALLER as well as fainter, and deliberately allowed to run off the
 * screen edge. Both details are in the photo — `ew` is the tail of "new" cut by the left edge and
 * `playlists` runs off the right. The clipping is the message: the strip continues.
 *
 * My first pass drew neighbours at the same size as the current entry, which read as four peers
 * rather than one selection with context either side. */
static void pivot_neighbour(const char *s, float x, float alpha)
{
    ui_text_ex(x, 34.0f, ui_fade(PMC_SUB, alpha), PMC_SZ_PIVOT_N, 0.0f, s);
}

#define PIVOT_TRAVEL 70.0f

/* Takes the label rather than a Sort, because the pivot's axis changes per screen — that is the
 * whole idea of it. Sort modes in a flat list; the sibling FOLDER NAMES once you are inside one,
 * so left/right pages between series without backing out. */
static void draw_pivot(const char *label)
{
    a_pivot = ease(a_pivot, 0.0f, 0.02f);

    /* The strip sits on a band lighter than the body — a real element in every browse photo, and
     * what separates the pivot from the list rather than leaving it floating over them. */
    ui_rect(0, 0, 480, 48, PMC_PIVOT_BAND);

    float w = ui_width(label, PMC_SZ_PIVOT);

    /* Neighbours, clipped by the screen edges on purpose. Drawn before the current entry so the
     * big one wins any overlap. */
    if (a_pivot_neigh_l) pivot_neighbour(a_pivot_neigh_l, 240.0f - w / 2.0f - 96.0f, 1.0f);
    if (a_pivot_neigh_r) pivot_neighbour(a_pivot_neigh_r, 240.0f + w / 2.0f + 34.0f, 1.0f);

    /* Incoming slides in from the side you pressed toward; outgoing carries on past. The strip
     * moves as a unit — that is what makes it a carousel and not a text swap. */
    pivot_label(label, a_pivot * (float)a_pivot_dir * PIVOT_TRAVEL, 1.0f - a_pivot);

    if (a_pivot > 0.0f && a_pivot_prev)
        pivot_label(a_pivot_prev, (a_pivot - 1.0f) * (float)a_pivot_dir * PIVOT_TRAVEL, a_pivot);
}

/* `tags` is parallel to L, or NULL when the list has none (folders, video, pictures). Passed in
 * rather than reached for globally, so a list and the tags claimed to describe it cannot drift
 * apart — which is precisely how the g_scanned_as bug worked. */
/* PMC puts actions in the LIST, not in a menu — `play all` and `add all to portable playlist`
 * are rows, above the content, each with a leading glyph. It is one of the defining idioms and
 * it is why there is no options button anywhere in PMC.
 *
 * `add all to portable playlist` is not here: there is no playlist to add to, and a row that
 * does nothing is worse than a row that is missing. It arrives when playlists do.
 */
static const char *const MUSIC_ACTIONS[] = { "play all", NULL };

static int count_actions(const char *const *a)
{
    int n = 0;
    if (a) while (a[n]) n++;
    return n;
}

/* The scroll, the gel and the clip — everything a row list shares before it draws a single row.
 * Eases a_scroll to keep `cur` in view over `total` rows, draws the selection gel under it, sets
 * the list clip, and returns the first row worth drawing. Shared so the track list and the album
 * list scroll identically rather than two copies drifting apart. */
static int list_frame(int total, int cur)
{
    /* Scroll only as far as it takes to keep the cursor in view, then ease to it. The list
     * follows the cursor rather than the cursor being trapped in a paged window. */
    float target = a_scroll;
    float cy = (float)(cur * ROW_DY);
    if (cy < target)                    target = cy;
    if (cy + ROW_DY > target + VIS_H)   target = cy + ROW_DY - VIS_H;

    float maxs = (float)(total * ROW_DY - VIS_H);
    if (maxs < 0.0f) maxs = 0.0f;
    if (target < 0.0f) target = 0.0f;
    if (target > maxs) target = maxs;

    a_scroll  = ease(a_scroll, target, EASE_SNAP);
    a_gel_row = ease(a_gel_row, (float)cur, 0.01f);

    /* Rows are cut at the window edge, not just skipped: a row halfway out must be sliced, or
     * it draws over the pivot bar and the whole illusion of a moving list collapses. */
    ui_clip(0, LIST_TOP, 480, 272 - LIST_TOP);

    ui_rect(0, (int)((float)ROW_Y0 + a_gel_row * ROW_DY - a_scroll) - GEL_RISE,
            480, GEL_H + 12, PMC_GEL);

    int first = (int)(a_scroll / ROW_DY) - 1;
    if (first < 0) first = 0;
    return first;
}

/* The album / artist list: one row per group, its UCS-2 name over a track count. Shares the
 * chrome and the scroll with draw_browse; only the rows differ — groups have no tags, no number,
 * no second filesystem line, just the name and how many tracks are inside. */
static void draw_group_browse(Cat cat, const char *pivot, Group *g, int n, int cur)
{
    ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
    watermark(cat_word(cat), 436, PMC_WM, PMC_SZ_WM);
    draw_pivot(pivot);

    if (n == 0)
    {
        ui_text_ex(ROW_X, 120.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "nothing here");
        draw_status();
        return;
    }

    int first = list_frame(n, cur);

    for (int i = first; i < first + ROW_VIS + 2 && i < n; i++)
    {
        float y = (float)ROW_Y0 + (float)(i * ROW_DY) - a_scroll;

        ui_text_clip_ucs2((float)ROW_X, y, (float)ROW_MAXW, PMC_BODY, PMC_SZ_ROW, g[i].name);

        char sub[24];
        snprintf(sub, sizeof(sub), "%d %s", g[i].count, g[i].count == 1 ? "track" : "tracks");
        ui_text_clip((float)ROW_X, y + 15.0f, (float)ROW_MAXW, PMC_SUB, PMC_SZ_SUB, sub);
    }

    ui_clip(0, 0, 480, 272);
    draw_status();
}

/* The rows themselves — everything below the pivot band. Split out of draw_browse so the
 * album/artist level-2, whose heading is a UCS-2 tag rather than an ASCII sort label, can reuse
 * the exact row rendering without draw_browse painting an ASCII pivot over its own. */
static void draw_rows(KiList *L, int *order, int n, int cur,
                      KiTags *tags, int numbered, const char *const *actions)
{
    if (n == 0)
    {
        ui_text_ex(ROW_X, 120.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "nothing here");
        draw_status();
        return;
    }

    /* Actions occupy the first rows, so every index below is over `total`, not over the content.
     * The cursor, the gel and the scroll all count them — they are rows like any other, which is
     * the whole point of putting actions in the list. */
    int na = count_actions(actions);
    int total = na + n;

    int first = list_frame(total, cur);

    for (int i = first; i < first + ROW_VIS + 2 && i < total; i++)
    {
        float y = (float)ROW_Y0 + (float)(i * ROW_DY) - a_scroll;

        /* An action row: a glyph and a label, one line. The triangle is drawn rather than typed
         * for the same reason the pivot arrows are — whether ltn8's 324 glyphs include U+25BA is
         * unestablished, and a missing glyph draws as nothing. */
        if (i < na)
        {
            ui_arrow(ROW_X + 5, (int)y - 5, 5, +1, PMC_BODY);
            ui_text_clip((float)(ROW_X + 20), y, (float)(ROW_MAXW - 20),
                         PMC_BODY, PMC_SZ_ROW, actions[i]);
            continue;
        }

        const KiEntry *e = &L->items[order[i - na]];
        float tx = (float)ROW_X;
        float tw = (float)ROW_MAXW;

        /* The row's number is its POSITION IN THIS LIST, not its ID3 track number. PMC shows the
         * tag's number because PMC is looking at one album; this list is the whole library, where
         * a tag number is meaningless (twelve tracks all claiming "01"). The list index is the
         * one number that means something here — and it is what the big numeral on Now Playing
         * shows too, so the two always agree.
         *
         * A knowing divergence from the reference. See docs/pmc-reference.md. */
        if (numbered)
        {
            /* 12, not 8: i+1 cannot exceed 2048 here, but the compiler only knows it is an int
             * and an int prints 11 chars. It is right to insist — bounding the buffer costs
             * nothing and arguing with it has a worse record tonight than listening to it. */
            char num[12];
            snprintf(num, sizeof(num), "%02d", i - na + 1);   /* content position, not row */
            ui_text_ex(tx, y, PMC_SUB, PMC_SZ_ROW, 0.0f, num);
            tx += ROW_NUM_W;
            tw -= ROW_NUM_W;
        }

        /* Tagged music gets what PMC actually shows — title over artist. A file with no tag
         * falls back to its filename rather than rendering an empty row: "Unknown Album /
         * Unknown Artist" is in PMC's own photo, so an untagged file is a normal thing, not an
         * error state. */
        const KiTags *tg = tags ? &tags[order[i - na]] : NULL;

        if (tg && tg->have && tg->title[0])
        {
            ui_text_clip_ucs2(tx, y, tw, PMC_BODY, PMC_SZ_ROW, tg->title);

            if (tg->artist[0])
                ui_text_clip_ucs2(tx, y + 15.0f, tw, PMC_SUB, PMC_SZ_SUB, tg->artist);
            else
                ui_text_clip(tx, y + 15.0f, tw, PMC_SUB, PMC_SZ_SUB, "Unknown Artist");

            continue;
        }

        char t[KI_NAME_MAX], s[KI_NAME_MAX];

        if (e->is_dir_leaf)
        {
            /* A folder row: the series name. No extension to strip and no parent worth showing —
             * you are already looking at the parent. */
            snprintf(t, sizeof(t), "%s", e->name);
            snprintf(s, sizeof(s), "folder");
        }
        else
        {
            stem(e->name, t, sizeof(t));
            parent_name(e->path, s, sizeof(s));
        }

        ui_text_clip(tx, y, tw, PMC_BODY, PMC_SZ_ROW, t);
        ui_text_clip(tx, y + 15.0f, tw, PMC_SUB, PMC_SZ_SUB, s);
    }

    /* Last, and outside the list's clip. The rows are full-width and so is the gel — drawn any
     * earlier, the selected row would paint straight over the clock. */
    ui_clip(0, 0, 480, 272);
    draw_status();
}

static void draw_browse(Cat cat, const char *pivot, KiList *L, int *order, int n, int cur,
                        KiTags *tags, int numbered, const char *const *actions)
{
    ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
    /* Rotated glyphs extend to the +x side of the anchor, so the right-edge watermark is placed
     * by its left edge, not flush against 480 — otherwise it renders half off the panel. */
    watermark(cat_word(cat), 436, PMC_WM, PMC_SZ_WM);
    draw_pivot(pivot);
    draw_rows(L, order, n, cur, tags, numbered, actions);
}

/* The level-2 screen inside an album or artist: the pivot heading is the group's UCS-2 name with
 * arrows, and left/right pages to the sibling group — PMC's actual gesture, the same one the
 * video series screen uses, but the name comes from a tag so it cannot go through the ASCII pivot.
 * No slide animation on the heading (the char* pivot's carousel needs an ASCII prev label); the
 * screen fade on each page carries the change instead. */
static void draw_group_level2(const Group *g, int gi, int n, int cur,
                              int *order, int count, KiTags *tags)
{
    ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
    watermark("music", 436, PMC_WM, PMC_SZ_WM);

    ui_rect(0, 0, 480, 48, PMC_PIVOT_BAND);

    const unsigned short *name = g[gi].name;
    float w = ui_width_ucs2(name, PMC_SZ_PIVOT);
    float x = 240.0f - w / 2.0f;
    ui_text_clip_ucs2(x, 34.0f, w + 8.0f, PMC_TITLE, PMC_SZ_PIVOT, name);

    /* Arrows only where there is somewhere to page to. */
    if (gi > 0)     ui_arrow((int)(x - 16), 28, 6, -1, PMC_TITLE);
    if (gi + 1 < n) ui_arrow((int)(x + w + 16), 28, 6, +1, PMC_TITLE);

    /* The sibling names either side, smaller and clipped by the edges — the strip continues. */
    if (gi > 0)
        ui_text_clip_ucs2(8.0f, 34.0f, x - 28.0f, PMC_SUB, PMC_SZ_PIVOT_N, g[gi - 1].name);
    if (gi + 1 < n)
        ui_text_clip_ucs2(x + w + 28.0f, 34.0f, 472.0f - (x + w + 28.0f),
                          PMC_SUB, PMC_SZ_PIVOT_N, g[gi + 1].name);

    draw_rows(&g_list, order, count, cur, tags, 1, MUSIC_ACTIONS);
}

/* ---- now playing -------------------------------------------------------------------------- */

static void fmt_time(int ms, char *out, int cap)
{
    if (ms < 0) ms = 0;
    int s = ms / 1000;
    snprintf(out, cap, "%02d:%02d", s / 60, s % 60);
}

static float a_prog;   /* the bar eases too, or it stutters once a second */

/* PMC's Now Playing has album art on the left and a huge track number on the right. Neither is
 * here yet: art needs ID3 APIC extraction plus sceJpeg, and PMC's track number comes from a tag,
 * not a filename. Rather than frame an empty square where the art goes, the space carries the
 * spectrum — the one thing about this track we genuinely have.
 */
#define VIZ_X    16
#define VIZ_BOT  212      /* bars grow up from here, just above the progress bar */
#define VIZ_H    72
#define VIZ_BW   12       /* bar width — narrower than the pitch, so the gaps are the rhythm */
#define VIZ_GAP   4
#define VIZ_PKH   2       /* the marker's thickness */

static void draw_viz(void)
{
    float lv[KI_VIZ_BANDS], pk[KI_VIZ_BANDS];
    ki_viz_frame(lv, pk);

    for (int b = 0; b < KI_VIZ_BANDS; b++)
    {
        int x = VIZ_X + b * (VIZ_BW + VIZ_GAP);
        if (x + VIZ_BW > 464) break;

        int h = (int)(lv[b] * (float)VIZ_H);
        if (h < 1) h = 1;   /* a floor, so silence reads as a baseline rather than as nothing */

        /* Graded along the bar, not per-band: every bar shares the same ramp, so height is what
         * carries the level and colour just gives it dimension. Colouring BY level instead would
         * make loud bands a different hue, which reads as a warning light, not a spectrum. */
        ui_rect_grad(x, VIZ_BOT - h, VIZ_BW, h, PMC_VIZ_HI, PMC_VIZ_LO);

        /* The marker only earns its place above the bar it belongs to. Drawn at the peak's
         * height, it holds a transient long enough to see and then sinks. */
        int py = VIZ_BOT - (int)(pk[b] * (float)VIZ_H) - VIZ_PKH;
        if (py < VIZ_BOT - VIZ_H) py = VIZ_BOT - VIZ_H;
        if (py < VIZ_BOT - h - VIZ_PKH)
            ui_rect(x, py, VIZ_BW, VIZ_PKH, PMC_VIZ_PK);
    }
}

#define ART_X    16
#define ART_Y    44
#define ART_SZ  120

static void draw_nowplaying(const char *path, const KiTags *tg, int listno)
{
    /* Loaded here, from the track being drawn, so the cover can never disagree with the track on
     * screen. Guarded internally on the path — a repeat call for the same track is free, so this
     * decodes exactly once per track change despite running every frame. */
    ki_art_load(path);

    ui_gradient(PMC_NP_TOP, PMC_NP_BOT);
    watermark("music", 436, PMC_WM, PMC_SZ_WM);

    /* PMC's Now Playing is built around the cover on the left. When there is one, it goes where
     * the visualiser was standing in; when there is not — no art, or a progressive JPEG sceJpeg
     * cannot read — the visualiser keeps that space rather than leaving a hole. */
    if (ki_art_have())
    {
        ui_rect(ART_X - 2, ART_Y - 2, ART_SZ + 4, ART_SZ + 4, PMC_TITLE);   /* a thin frame */
        ki_art_draw(ART_X, ART_Y, ART_SZ);
    }
    else if (g_viz_on)   /* Effects setting: the spectrum is the no-art fallback; off leaves it blank */
    {
        draw_viz();
    }

    /* "Alex Clare: Three Days at Greenmount" — artist, colon, album, across the top. */
    if (tg && tg->have && tg->album[0])
    {
        float x = 16.0f;
        if (tg->artist[0])
        {
            ui_text_clip_ucs2(x, 34.0f, 200.0f, PMC_SUB, PMC_SZ_ROW, tg->artist);
            x += ui_width_ucs2(tg->artist, PMC_SZ_ROW) + 4.0f;
            ui_text_ex(x, 34.0f, PMC_SUB, PMC_SZ_ROW, 0.0f, ": ");
            x += 10.0f;
        }
        ui_text_clip_ucs2(x, 34.0f, 464.0f - x, PMC_TITLE, PMC_SZ_ROW, tg->album);
    }
    else
    {
        char album[KI_NAME_MAX];
        parent_name(path, album, sizeof(album));
        ui_text_clip(16.0f, 34.0f, 400.0f, PMC_TITLE, PMC_SZ_PIVOT, album);
    }

    /* PMC's track number, dark blue, right. The LIST POSITION, not the ID3 track number: this
     * list is a whole library, where a tag's "01" is meaningless twelve times over. It matches
     * the number on the row you picked, which is the point.
     *
     * Third attempt at this element. 3.2x type was blur — PGF glyphs are bitmaps baked at ~18px
     * and intraFont already asks for GU_LINEAR, so magnification has nowhere to go. Rectangles
     * were crisp and looked awful: PMC's numeral is a rounded grotesque and a rectilinear one
     * next to real type reads as a calculator, not a design.
     *
     * So: type, at 1.4. Not PMC's scale — that scale is simply not available on this hardware
     * without hand-drawing a rounded face, which is a bigger job than the flourish is worth.
     * Large enough to be the element, close enough to native that it stays clean. The honest
     * ceiling rather than a third workaround.
     */
    if (listno > 0)
    {
        char num[12];
        snprintf(num, sizeof(num), "%02d", listno);
        float w = ui_width(num, 1.4f);
        ui_text_ex(464.0f - w, 96.0f, PMC_TITLE, 1.4f, 0.0f, num);
    }

    /* Below the cover when there is one — the art panel occupies y 44..164 on the left, so the
     * title can't share that column. With no art, the visualiser sits lower (its bars top out
     * around y 140) and the title keeps its higher line. */
    float title_y = ki_art_have() ? 190.0f : 110.0f;

    if (tg && tg->have && tg->title[0])
        ui_text_clip_ucs2(16.0f, title_y, 440.0f, PMC_BODY, PMC_SZ_START, tg->title);
    else
    {
        char title[KI_NAME_MAX];
        stem(leaf(path), title, sizeof(title));
        ui_text_clip(16.0f, title_y, 440.0f, PMC_BODY, PMC_SZ_START, title);
    }

    int pos = ki_audio_position_ms();
    int dur = ki_audio_duration_ms();

    float target = (dur > 0) ? (float)pos / (float)dur : 0.0f;
    if (target > 1.0f) target = 1.0f;
    a_prog = a_prog + (target - a_prog) * 0.2f;

    ui_rect(16, 224, 448, 6, PMC_TRACK);
    ui_rect(16, 224, (int)(448.0f * a_prog), 6, PMC_GEL);

    /* 64, not 40: the compiler cannot know fmt_time writes 5 chars, only that it writes into a
     * char[16] — so worst case is 15 + " / " + 15 + "   " + "playing" = 43, and it said so.
     * Silencing that with a cast would be arguing with the one participant that has been right
     * all night. */
    char t[16], d[16], line[64];
    fmt_time(pos, t, sizeof(t));
    fmt_time(dur, d, sizeof(d));

    /* The state is spelled out rather than shown as a glyph: the play/pause triangles are
     * U+25B6/U+23F8 and whether ltn8's 324 glyphs include them is unestablished — a missing one
     * draws as nothing, so the screen would just look broken. */
    snprintf(line, sizeof(line), "%s / %s   %s%s%s", t, d,
             ki_audio_state() == KI_PAUSED ? "paused" : "playing",
             g_shuffle ? "   shuffle" : "",
             REP_LABEL[g_repeat][0] ? "   " : "");
    ui_text_ex(16.0f, ST_BASE, PMC_SUB, PMC_SZ_SUB, 0.0f, line);

    if (REP_LABEL[g_repeat][0])
        ui_text_ex(16.0f + ui_width(line, PMC_SZ_SUB), ST_BASE, PMC_SUB, PMC_SZ_SUB, 0.0f,
                   REP_LABEL[g_repeat]);

    /* Left-aligned against the clock's right-aligned group — the same baseline, no collision. */
    draw_status();

    const char *err = ki_audio_error();
    if (err)
        ui_text_clip(16.0f, 160.0f, 448.0f, PMC_TITLE, PMC_SZ_ROW, err);
}

/* Defined below in the transitions section; used here by the player loop, which sits next to the
 * screen it draws rather than next to the fade helpers it happens to call. */
static void fade_begin(void);
static void fade_draw(void);

/* Snapshots `idxs[0..n)` (g_list indices) into the queue, then plays entry `at`. Copying path and
 * tags out of g_list means the queue no longer depends on g_list holding music — so it survives a
 * trip through pictures or videos, which is the whole reason "now playing" can live on the start
 * menu. Capped at QUEUE_MAX rather than run off the buffer; see the note at g_q. */
static void queue_play(const int *idxs, int n, int at)
{
    if (n > QUEUE_MAX) n = QUEUE_MAX;
    if (n <= 0) return;

    for (int i = 0; i < n; i++)
    {
        snprintf(g_q[i].path, sizeof(g_q[i].path), "%s", g_list.items[idxs[i]].path);
        g_q[i].tags = g_tags[idxs[i]];
    }
    g_qn  = n;
    g_qat = (at >= 0 && at < n) ? at : 0;

    ki_audio_play(g_q[g_qat].path);
    a_prog = 0.0f;
}

/* ---- now playing ---------------------------------------------------------------------------
 *
 * Its own loop, over the queue snapshot rather than over g_list, so it can be entered two ways:
 * pressing X on a track, or picking "now playing" off the start menu while something is already
 * going. Deliberately does NOT stop playback on the way out — a media centre you can browse while
 * the music keeps running is the whole point of the thing.
 */
static void now_playing_loop(void)
{
    if (g_qn <= 0) return;
    if (g_qat < 0 || g_qat >= g_qn) g_qat = 0;
    fade_begin();

    for (;;)
    {
        SceCtrlData p2;
        sceCtrlReadBufferPositive(&p2, 1);
        unsigned int nb = p2.Buttons;

        ui_begin(PMC_NP_BOT);
        draw_nowplaying(g_q[g_qat].path, &g_q[g_qat].tags, g_qat + 1);
        fade_draw();
        ui_end();

        /* Auto-advance walks the queue — a hidden duplicate was never put in it, and a shuffled
         * view was snapshotted already shuffled, so the queue order IS the play order. */
        if (ki_audio_take_finished())
        {
            int next = -1;
            if (g_repeat == REP_ONE)          next = g_qat;
            else if (g_qat + 1 < g_qn)         next = g_qat + 1;
            else if (g_repeat == REP_ALL)      next = 0;     /* wrap */

            if (next >= 0)
            {
                g_qat = next;
                ki_audio_play(g_q[g_qat].path);
                a_prog = 0.0f;
            }
        }

        /* X toggles pause — except at the end of the queue, where playback has stopped and there
         * is nothing to un-pause, so it replays the current track instead. */
        if (pressed(nb, PSP_CTRL_CROSS))
        {
            if (ki_audio_state() == KI_STOPPED) { ki_audio_play(g_q[g_qat].path); a_prog = 0.0f; }
            else                                ki_audio_toggle_pause();
        }

        if (pressed(nb, PSP_CTRL_SQUARE))   g_repeat = (Repeat)((g_repeat + 1) % REP_COUNT);

        if (pressed(nb, PSP_CTRL_LTRIGGER)) ki_audio_seek(ki_audio_position_ms() - 10000);
        if (pressed(nb, PSP_CTRL_RTRIGGER)) ki_audio_seek(ki_audio_position_ms() + 10000);

        if (pressed(nb, PSP_CTRL_RIGHT) && g_qat + 1 < g_qn)
        { g_qat++; ki_audio_play(g_q[g_qat].path); a_prog = 0.0f; }

        if (pressed(nb, PSP_CTRL_LEFT) && g_qat > 0)
        { g_qat--; ki_audio_play(g_q[g_qat].path); a_prog = 0.0f; }

        int leave = pressed(nb, PSP_CTRL_CIRCLE);
        g_prev = nb;
        if (leave) break;
    }

    fade_begin();
}

/* ---- settings ----------------------------------------------------------------------------- */

/* PMC's six from the photo, plus "Hide duplicates" (Kiyomi's own). As of 0.98 every entry is
 * WIRED to a real function — no inert reference rows: Equalizer (MP3 tone control), Display (screen
 * dim), Effects (visualizer), International (clock format), Restore, Information, and Hide
 * duplicates (this card holds each song 2-3x across ms0:/MUSIC, ms0:/PSP/MUSIC and album folders).
 * X cycles or toggles the selected row; the current value shows on the right. */
static const char *const SETTINGS[] = {
    "Equalizer", "Display", "Effects", "International",
    "Restore original settings", "Information",
    "Hide duplicates", NULL,
};
#define SET_EQ      0
#define SET_DISPLAY 1
#define SET_EFFECTS 2
#define SET_INTL    3
#define SET_RESTORE 4
#define SET_INFO  5
#define SET_DEDUP 6

static void draw_settings(int sel)
{
    ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
    watermark("settings", 436, PMC_WM, PMC_SZ_WM);

    /* Title in a blue DARKER than the background, not white. The inversion is deliberate. */
    ui_text_ex(16.0f, 34.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "Settings");


    /* FULL WIDTH here, unlike the start screen's tight bar. The photo is unambiguous: the green
     * runs edge to edge. Tight gels are for the start screen; lists get the whole row. I had this
     * backwards and it was only ever a guess. */
    a_sy = ease(a_sy, (float)(74 + sel * 30), EASE_SNAP);
    ui_rect(0, (int)a_sy - GEL_RISE, 480, GEL_H, PMC_GEL);

    for (int i = 0; SETTINGS[i]; i++)
    {
        float y = (float)(74 + i * 30);
        ui_text_ex(40.0f, y, PMC_BODY, PMC_SZ_ROW, 0.0f, SETTINGS[i]);

        /* Every entry that does something shows its current value on the right. X cycles/toggles it. */
        const char *val = NULL;
        static const char *const EQ_NAME[3] = { "flat", "bass", "treble" };
        char vbuf[16];
        if      (i == SET_EQ)      val = EQ_NAME[g_eq_sel];
        else if (i == SET_EFFECTS) val = g_viz_on ? "on" : "off";
        else if (i == SET_INTL)    val = g_clock24 ? "24-hour" : "12-hour";
        else if (i == SET_DISPLAY) { snprintf(vbuf, sizeof(vbuf), g_bright ? "dim %d" : "full", g_bright); val = vbuf; }
        if (val) ui_text_ex(300.0f, y, PMC_SUB, PMC_SZ_ROW, 0.0f, val);

        if (i == SET_DEDUP)
        {
            char v[48];
            if (g_dropped) snprintf(v, sizeof(v), "%s  (%d hidden)", g_dedup ? "on" : "off", g_dropped);
            else           snprintf(v, sizeof(v), "%s", g_dedup ? "on" : "off");
            ui_text_ex(300.0f, y, PMC_SUB, PMC_SZ_ROW, 0.0f, v);
        }
        else if (i == SET_INFO && g_tag_ms)
        {
            /* The number that decides whether this library needs an index on the stick. It sits
             * next to "Information" rather than along the bottom, where it used to overlap the
             * last settings row. */
            /* cache/read, not just a total: a total cannot tell "the index worked" from "the
             * index quietly missed everything and we re-read the lot in the same time". */
            char v[64];
            snprintf(v, sizeof(v), "%dms  %d cached / %d read", g_tag_ms, g_cached, g_misses);
            ui_text_ex(210.0f, y, PMC_SUB, PMC_SZ_SUB, 0.0f, v);
        }
    }

    draw_status();
}

/* The "Information" entry: an About screen. Just the name, the version (KIYOMI_VERSION comes from
 * the Makefile via -D, so it and the XMB title never disagree), the compile date, and the credit.
 * O or X returns to the settings list. */
static void settings_info(void)
{
    fade_begin();
    for (;;)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;

        ui_begin(PMC_BG_BOT);
        ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
        watermark("information", 436, PMC_WM, PMC_SZ_WM);

        ui_text_ex(16.0f,  34.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "Information");

        ui_text_ex(40.0f,  96.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "Neptune Media Center");
        ui_text_ex(40.0f, 121.0f, PMC_SUB,  PMC_SZ_SUB, 0.0f, "version " KIYOMI_VERSION);
        ui_text_ex(40.0f, 139.0f, PMC_SUB,  PMC_SZ_SUB, 0.0f, "built " __DATE__);

        ui_text_ex(40.0f, 184.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "Created by KiyomiZX");

        ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "O   back");
        fade_draw();
        ui_end();

        int back = pressed(b, PSP_CTRL_CIRCLE) || pressed(b, PSP_CTRL_CROSS);
        g_prev = b;
        if (back) break;
    }
    fade_begin();
}

/* ---- transitions -------------------------------------------------------------------------- */

/* Every screen change fades up from the background colour. Cheap, and it stops a new screen
 * from arriving as a hard cut — which is what made the static build feel like a mockup. */
static void fade_begin(void) { a_fade = 1.0f; }

static void fade_draw(void)
{
    if (a_fade <= 0.0f) return;
    ui_rect(0, 0, 480, 272, ui_fade(PMC_BG_BOT, a_fade));
    a_fade = ease(a_fade, 0.0f, 0.02f);
}

/* ---- scanning ----------------------------------------------------------------------------- */

/* One frame of "working", before a scan that measurably blocks for 400-700ms. */
static void say_scanning(void)
{
    ui_begin(PMC_BG_BOT);
    ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
    ui_text_ex(16.0f, 140.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "reading the memory stick...");
    ui_end();
}

static void reset_list_anim(void)
{
    a_scroll = 0.0f;
    a_gel_row = 0.0f;
}

/* ---- video: folders, then what is inside them ----------------------------------------------
 *
 * 690 videos as one flat list is a filesystem dump. 33 series you page through is a media
 * centre — and it is what PMC actually does: enter an album and the pivot becomes the album
 * names, so left/right moves to the next one without ever going back up. The reference caught
 * that idiom and it is the reason this screen exists.
 *
 * Depth 1 on purpose: the card measures no nesting below VIDEO/<series>/.
 */
static void enter_folder(int fi)
{
    say_scanning();
    ki_scan(&g_list, g_folders.items[g_forder[fi]].path, VIDEO_EXTS, 1);

    /* g_list now holds one series' episodes, so the "what is in g_list" cache is stale. Without
     * this, scan_for(CAT_MUSIC) sees its category still claimed, skips the scan, and My Music
     * shows the episodes of whatever series you were last looking at — which is exactly the bug
     * that got reported.
     *
     * The cache is keyed on a category, but the thing it actually protects is the CONTENTS of
     * g_list, and any code path that refills g_list has to say so. Every writer of g_list must
     * own this line. */
    g_scanned_as = -1;

    sort_list(&g_list, g_order, SORT_NAME);
    build_view(0);          /* video has no tags, so nothing to dedup on */
    reset_list_anim();
}

/* Stage one of video playback made visible: opens the MP4, walks its boxes and sample tables, and
 * puts the result on screen. No decode — this is the probe that proves the demuxer against the
 * real files before sceVideocodec is wired on top of it. The "frame0" line is the self-check: the
 * tables say the first frame is N bytes at an offset, and the NAL length prefix actually read from
 * that offset must fit inside it — green when it does. */
static void video_probe(const char *path)
{
    Mp4 m;
    int ok = ki_mp4_open(path, &m);

    for (;;)
    {
        SceCtrlData p;
        sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;

        ui_begin(PMC_BG_BOT);
        ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
        ui_text_ex(16.0f, 32.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "video probe");
        ui_text_clip(16.0f, 50.0f, 448.0f, PMC_SUB, PMC_SZ_SUB, leaf(path));

        char l[100];

        if (!ok)
        {
            snprintf(l, sizeof(l), "could not read: %s", ki_mp4_error());
            ui_text_ex(16.0f, 96.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, l);
        }
        else
        {
            float y = 84.0f;
            int fps = ki_mp4_fps_milli(&m);
            int keys = (m.vtrk.stss_n > 0) ? m.vtrk.stss_n : m.vtrk.stsz_n;

            snprintf(l, sizeof(l), "video  %s  %dx%d   %d.%03d fps",
                     m.has_video ? m.vcodec : "(none)", m.width, m.height, fps / 1000, fps % 1000);
            ui_text_ex(16.0f, y, PMC_BODY, PMC_SZ_ROW, 0.0f, l); y += 24.0f;

            snprintf(l, sizeof(l), "frames %d   keyframes %d   nal-len %d",
                     m.vtrk.stsz_n, keys, m.nal_len_size);
            ui_text_ex(16.0f, y, PMC_SUB, PMC_SZ_ROW, 0.0f, l); y += 24.0f;

            snprintf(l, sizeof(l), "SPS %dB   PPS %dB   chunks %d",
                     m.sps_len, m.pps_len, m.vtrk.stco_n);
            ui_text_ex(16.0f, y, PMC_SUB, PMC_SZ_ROW, 0.0f, l); y += 24.0f;

            snprintf(l, sizeof(l), "audio  %s  %d Hz  %d ch   ASC %dB",
                     m.has_audio ? m.acodec : "(none)", m.arate, m.achannels, m.asc_len);
            ui_text_ex(16.0f, y, PMC_BODY, PMC_SZ_ROW, 0.0f, l); y += 28.0f;

            unsigned room = (m.v0_size > (unsigned)m.nal_len_size)
                          ? m.v0_size - (unsigned)m.nal_len_size : 0;
            int good = (m.v0_nal > 0 && m.v0_nal <= room);
            snprintf(l, sizeof(l), "frame0 @0x%x  %u bytes  first-nal %u  %s",
                     (unsigned)m.v0_off, m.v0_size, m.v0_nal, good ? "OK" : "??");
            ui_text_ex(16.0f, y, good ? PMC_GEL : PMC_TITLE, PMC_SZ_SUB, 0.0f, l);
        }

        ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "O   back");
        ui_end();

        int leave = pressed(nb, PSP_CTRL_CIRCLE);
        g_prev = nb;
        if (leave) break;
    }

    if (ok) ki_mp4_close(&m);
    fade_begin();
}

/* ---- video playback ------------------------------------------------------------------------
 *
 * The frame itself is not drawn here — ki_video_step colour-converts it straight into the back
 * framebuffer (see video.h on why CSC-to-framebuffer, not a texture). This screen is the overlay:
 * a scrubber PMC's video player showed along the bottom, the clock, and the play state, composited
 * over the frame and auto-hidden a few seconds in so the picture is unobstructed. Any press brings
 * it back. SELECT opens the options menu (repeat, screen mode, A-B, go-to, info, brightness, help);
 * the rest of the map matches the native player:
 *
 *   X / START  pause     L / R tap  seek ∓10s     L / R hold  fast-scan 2/4/8x
 *   ◄ / ►      chapter   △ scenes   □ chapters    SELECT  options     O  stop
 */
#define VP_OVERLAY_FRAMES 180   /* ~3s at 60fps before the scrubber fades out of the way */

/* Player options that persist across videos — the SELECT menu drives all of these. Kept module-wide
 * (not local to video_play) so the choices survive from one episode to the next, the way the native
 * player's screen-mode and repeat settings did. */
typedef enum { VREP_OFF = 0, VREP_ONE, VREP_ALL, VREP_NUM } VRepeat;
static const char *const VREP_LBL[VREP_NUM] = { "off", "one", "all" };
static const char *const ZOOM_LBL[3]        = { "normal", "zoom", "full" };
static VRepeat g_vrepeat;
static int g_autonext = 1;              /* roll into the next episode at a natural end */
static int g_info_on;                   /* stream-info overlay toggle */
static int g_vbright;                   /* in-player brightness 0..3 (reuses ui_set_dim) */
static int g_ab_state, g_ab_a, g_ab_b;  /* A-B repeat: 0 none / 1 A set / 2 looping between A and B */

/* Draws the bottom scrubber + status. `scrub_dir` is 0 normally, or ±1 while fast-scanning, in which
 * case `scrub_speed` (2/4/8) is shown in place of the play state. */
static void draw_video_overlay(const char *path, int scrub_dir, int scrub_speed)
{
    int pos = ki_video_position_ms();
    int dur = ki_video_duration_ms();

    float target = (dur > 0) ? (float)pos / (float)dur : 0.0f;
    if (target > 1.0f) target = 1.0f;
    a_prog = a_prog + (target - a_prog) * 0.2f;

    /* A dark strip behind the chrome so white text survives a bright frame under it. Translucent,
     * so the picture still reads through — this is an overlay, not a letterbox. */
    ui_rect(0, 236, 480, 36, 0xB0000000);

    ui_rect(16, 246, 448, 6, 0x80FFFFFF);
    ui_rect(16, 246, (int)(448.0f * a_prog), 6, PMC_GEL);

    /* Chapter ticks along the scrubber, so the boundaries are visible while seeking. */
    int nch = ki_video_chapter_count();
    if (nch > 0 && dur > 0)
        for (int i = 0; i < nch; i++)
        {
            int cms; if (!ki_video_chapter(i, &cms, 0)) break;
            if (cms <= 0) continue;
            int x = 16 + (int)(448.0f * (float)cms / (float)dur);
            ui_rect(x, 243, 1, 12, 0xC0FFFFFF);
        }

    /* A-B repeat markers on the scrubber. */
    if (g_ab_state >= 1 && dur > 0)
    {
        int xa = 16 + (int)(448.0f * (float)g_ab_a / (float)dur);
        ui_rect(xa, 242, 2, 14, 0xFF20E0FF);
        ui_text_ex((float)xa - 3, 242.0f, 0xFF20E0FF, PMC_SZ_SUB, 0.0f, "A");
    }
    if (g_ab_state == 2 && dur > 0)
    {
        int xb = 16 + (int)(448.0f * (float)g_ab_b / (float)dur);
        ui_rect(xb, 242, 2, 14, 0xFF20E0FF);
        ui_text_ex((float)xb - 3, 242.0f, 0xFF20E0FF, PMC_SZ_SUB, 0.0f, "B");
    }

    /* Active modes, top-right — so what's on is visible without opening the menu. */
    char modes[64]; modes[0] = 0;
    int ml = 0;
    if (g_vrepeat != VREP_OFF) ml += snprintf(modes + ml, sizeof(modes) - ml, "repeat %s  ", VREP_LBL[g_vrepeat]);
    if (ki_video_zoom() != 0)  ml += snprintf(modes + ml, sizeof(modes) - ml, "%s  ", ZOOM_LBL[ki_video_zoom()]);
    if (g_ab_state == 2)       ml += snprintf(modes + ml, sizeof(modes) - ml, "A-B  ");
    if (modes[0])
        ui_text_ex(300.0f, 232.0f, PMC_GEL, PMC_SZ_SUB, 0.0f, modes);

    char t[16], d[16], line[64];
    fmt_time(pos, t, sizeof(t));
    fmt_time(dur, d, sizeof(d));
    if (scrub_dir)
        snprintf(line, sizeof(line), "%s / %s   %s %dx", t, d,
                 scrub_dir < 0 ? "<<" : ">>", scrub_speed);
    else
        snprintf(line, sizeof(line), "%s / %s   %s", t, d,
                 ki_video_state() == KV_PAUSED ? "paused" : "playing");
    ui_text_ex(16.0f, 232.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, line);

    ui_text_clip(16.0f, 26.0f, 448.0f, PMC_TITLE, PMC_SZ_SUB, leaf(path));

    /* Current chapter title, top-right, when the file has chapters. */
    int cc = ki_video_chapter_current();
    if (cc >= 0)
    {
        const char *ct; if (ki_video_chapter(cc, 0, &ct) && ct[0])
            ui_text_ex(300.0f, 26.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, ct);
    }

    const char *err = ki_video_error();
    if (err)
        ui_text_clip(16.0f, 130.0f, 448.0f, PMC_TITLE, PMC_SZ_ROW, err);

    /* A file with sound we could not decode still plays its picture — say so quietly, near the
     * scrubber, so the silence reads as a known limitation rather than a broken track. */
    const char *anote = ki_video_audio_note();
    if (anote)
        ui_text_ex(16.0f, 222.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, anote);
}

/* SELECT overlay: the full button legend, drawn over a dimmed frame. */
static void draw_video_help(void)
{
    ui_rect(40, 40, 400, 192, 0xD0101828);
    ui_rect(40, 40, 400, 2, PMC_GEL);
    ui_text_ex(56.0f, 66.0f, PMC_TITLE, PMC_SZ_ROW, 0.0f, "Controls");

    static const char *const ROWS[] = {
        "X / START      pause / resume",
        "L / R  (tap)   seek back / forward 10s",
        "L / R  (hold)  fast-scan  2x / 4x / 8x",
        "<  /  >        previous / next chapter",
        "Up / Down      volume",
        "Triangle       scene selection",
        "Square         chapter list",
        "SELECT         options menu",
        "O              stop and leave",
        NULL
    };
    float y = 96.0f;
    for (int i = 0; ROWS[i]; i++, y += 17.0f)
        ui_text_ex(56.0f, y, PMC_BODY, PMC_SZ_SUB, 0.0f, ROWS[i]);
}

/* The card keeps reaction/influencer/repost slop in VIDEO/ next to the anime. Opening one earns a
 * roast instead of a player — the one editorial opinion this media centre holds. Matched on the
 * filename: these words show up in that kind of upload and never in a fansub episode name, so the
 * anime is safe. Case-insensitive substring match on the leaf. */
static int is_roast_worthy(const char *path)
{
    const char *name = leaf(path);
    char low[KI_NAME_MAX];
    int i = 0;
    for (; name[i] && i < (int)sizeof(low) - 1; i++)
    {
        char c = name[i];
        low[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    low[i] = '\0';

    static const char *const SLOP[] = {
        "reaction", "unboxing", "scam", "investigation", "showcase", "facepalm",
        "top iq", "top 10", "tier list", "tiktok", "vlog", "prank", "challenge",
        "mrbeast", "exposed", "clickbait", "anti-vaxx", "antivaxx", "compilation",
        "gone wrong", "try not to", "24 hours", "drama", "bootleg", "influencer",
        "asmr", "podcast", "brainrot", NULL
    };
    for (int k = 0; SLOP[k]; k++)
        if (strstr(low, SLOP[k])) return 1;
    return 0;
}

/* Full-screen "no." Shown in place of the player for a roast-worthy file; O or X leaves. */
static void roast_screen(const char *path)
{
    fade_begin();
    for (;;)
    {
        SceCtrlData p;
        sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;

        ui_begin(PMC_BG_BOT);
        ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
        ui_text_ex(16.0f, 60.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "shitty video detected");
        ui_text_ex(16.0f, 98.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "go watch something else.");
        ui_text_clip(16.0f, 150.0f, 448.0f, PMC_SUB, PMC_SZ_SUB, leaf(path));
        ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "O   back");
        fade_draw();
        ui_end();

        int leave = pressed(nb, PSP_CTRL_CIRCLE) || pressed(nb, PSP_CTRL_CROSS);
        g_prev = nb;
        if (leave) break;
    }
    fade_begin();
}

/* Resume prompt, shown over a (paused) first frame. Returns 1 to resume at `saved`, 0 to start over. */
static int resume_prompt(const char *path, int saved)
{
    char ts[16]; fmt_time(saved, ts, sizeof(ts));
    char line[48]; snprintf(line, sizeof(line), "Resume from %s?", ts);
    for (;;)
    {
        SceCtrlData p; sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;

        int had = ki_video_step(ui_backbuffer(), ui_backbuffer_stride());
        if (had) ui_begin_noclear(); else ui_begin(0xFF000000);
        ui_rect(0, 96, 480, 84, 0xD0101828);
        ui_rect(0, 96, 480, 2, PMC_GEL);
        ui_text_clip(40.0f, 120.0f, 400.0f, PMC_SUB, PMC_SZ_SUB, leaf(path));
        ui_text_ex(40.0f, 146.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, line);
        ui_text_ex(40.0f, 168.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "X  resume        O  from start");
        ui_end();

        int r = pressed(nb, PSP_CTRL_CROSS);
        int s = pressed(nb, PSP_CTRL_CIRCLE);
        g_prev = nb;
        if (r) return 1;
        if (s) return 0;
    }
}

/* Chapter list, overlaid on the live (still-playing) frame. X jumps, O closes. When the file carries
 * no chapters it just says so — the □ button still does something rather than nothing. */
#define CH_ROWS 9
static void chapter_menu(const char *path)
{
    (void)path;
    int n = ki_video_chapter_count();
    int sel = ki_video_chapter_current(); if (sel < 0) sel = 0;
    int top = 0;

    for (;;)
    {
        SceCtrlData p; sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;
        g_held_frames = (nb == g_prev) ? g_held_frames + 1 : 0;

        int had = ki_video_step(ui_backbuffer(), ui_backbuffer_stride());
        if (had) ui_begin_noclear(); else ui_begin(0xFF000000);
        ui_rect(0, 0, 480, 272, 0x99000000);   /* dim the picture behind the list */
        ui_text_ex(16.0f, 30.0f, PMC_TITLE, PMC_SZ_ROW, 0.0f, "Chapters");

        if (n == 0)
        {
            ui_text_ex(16.0f, 130.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "no chapters in this file");
            ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "O   back");
        }
        else
        {
            if (sel < top) top = sel;
            if (sel >= top + CH_ROWS) top = sel - CH_ROWS + 1;
            float y = 62.0f;
            for (int i = top; i < n && i < top + CH_ROWS; i++, y += 22.0f)
            {
                int cms; const char *ct = "";
                ki_video_chapter(i, &cms, &ct);
                char tb[16]; fmt_time(cms, tb, sizeof(tb));
                if (i == sel) ui_rect(12, (int)y - 15, 456, 20, 0x40FFFFFF);
                char row[96];
                snprintf(row, sizeof(row), "%2d.  %s   %s", i + 1, tb, ct[0] ? ct : "");
                ui_text_clip(20.0f, y, 448.0f, (i == sel) ? PMC_BODY : PMC_SUB, PMC_SZ_ROW, row);
            }
            ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "X  jump      O  back");
        }
        ui_end();

        int back = pressed(nb, PSP_CTRL_CIRCLE);
        if (n > 0)
        {
            if (repeated(nb, PSP_CTRL_DOWN) && sel < n - 1) sel++;
            if (repeated(nb, PSP_CTRL_UP)   && sel > 0)     sel--;
            if (pressed(nb, PSP_CTRL_CROSS))
            {
                int cms; ki_video_chapter(sel, &cms, 0);
                ki_video_seek(cms);
                g_prev = nb; break;
            }
        }
        g_prev = nb;
        if (back) break;
    }
}

/* ---- scene selection (thumbnail grid) ------------------------------------------------------
 *
 * A 3x4 grid of 12 decoded keyframes at even intervals. The tiles are raw RGBA blitted STRAIGHT into
 * the framebuffer (not GU textures — this panel won't rasterise textured sprites; see art.c/video.h),
 * exactly like the video path: write pixels to VRAM, then draw chrome over them with ui_begin_noclear.
 * The decode is expensive (a session rebuild per keyframe), so the grid is built once per file and
 * cached for the session — reopening is instant. */
#define SCENE_N  12
#define THUMB_W 100
#define THUMB_H  56
static unsigned char g_scene_px[SCENE_N][THUMB_W * THUMB_H * 4] __attribute__((aligned(16)));
static int  g_scene_ms[SCENE_N];
static int  g_scene_ready;
static char g_scene_file[KI_PATH_MAX];

static void scene_cell(int i, int *x, int *y)
{
    *x = 19 + (i % 4) * (THUMB_W + 14);
    *y = 44 + (i / 4) * (THUMB_H + 13);
}

static void blit_tile(unsigned int *bb, int stride, const unsigned char *tile, int tx, int ty)
{
    for (int y = 0; y < THUMB_H; y++)
        memcpy(bb + (size_t)(ty + y) * stride + tx, tile + (size_t)y * THUMB_W * 4, THUMB_W * 4);
}

static void scene_grid(const char *path)
{
    int dur = ki_video_duration_ms();
    if (dur <= 0) return;                       /* can't divide a stream of unknown length */
    int resume = ki_video_position_ms();

    ki_video_thumb_begin();                     /* quiesce the workers; we drive the ME directly */

    if (!g_scene_ready || strncmp(g_scene_file, path, sizeof(g_scene_file)) != 0)
    {
        for (int i = 0; i < SCENE_N; i++)
        {
            int t = (int)((long long)dur * i / SCENE_N);
            g_scene_ms[i] = t;

            /* Progress card while the keyframes decode (~2-3s total). */
            ui_begin(PMC_BG_BOT);
            ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
            ui_text_ex(16.0f, 40.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "scenes");
            char l[48]; snprintf(l, sizeof(l), "building thumbnails  %d/%d", i + 1, SCENE_N);
            ui_text_ex(16.0f, 150.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, l);
            ui_rect(16, 168, 448, 6, 0x80FFFFFF);
            ui_rect(16, 168, 448 * (i + 1) / SCENE_N, 6, PMC_GEL);
            ui_end();

            if (!ki_video_thumb(t, g_scene_px[i], THUMB_W, THUMB_H, THUMB_W))
                memset(g_scene_px[i], 0, sizeof(g_scene_px[i]));   /* black tile on decode failure */
        }
        strncpy(g_scene_file, path, sizeof(g_scene_file) - 1);
        g_scene_file[sizeof(g_scene_file) - 1] = 0;
        g_scene_ready = 1;
    }

    int sel = 0;
    for (int i = 0; i < SCENE_N; i++) if (g_scene_ms[i] <= resume) sel = i;

    int target = resume;
    for (;;)
    {
        SceCtrlData p; sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;

        unsigned int *bb = (unsigned int *)ui_backbuffer();
        int stride = ui_backbuffer_stride();

        /* Background + tiles go in BEFORE ui_begin_noclear — a colour clear would wipe them, and the
         * GU chrome (drawn at ui_end) then composites on top. */
        for (int y = 0; y < 272; y++) memset(bb + (size_t)y * stride, 0, 480 * 4);
        for (int i = 0; i < SCENE_N; i++)
        { int cx, cy; scene_cell(i, &cx, &cy); blit_tile(bb, stride, g_scene_px[i], cx, cy); }

        ui_begin_noclear();
        ui_text_ex(16.0f, 30.0f, PMC_TITLE, PMC_SZ_ROW, 0.0f, "Scene selection");
        for (int i = 0; i < SCENE_N; i++)
        {
            int cx, cy; scene_cell(i, &cx, &cy);
            unsigned col = (i == sel) ? PMC_GEL : 0x80FFFFFF;
            int th = (i == sel) ? 3 : 1;
            ui_rect(cx - th, cy - th, THUMB_W + 2 * th, th, col);              /* top    */
            ui_rect(cx - th, cy + THUMB_H, THUMB_W + 2 * th, th, col);         /* bottom */
            ui_rect(cx - th, cy - th, th, THUMB_H + 2 * th, col);              /* left   */
            ui_rect(cx + THUMB_W, cy - th, th, THUMB_H + 2 * th, col);         /* right  */
            char tb[16]; fmt_time(g_scene_ms[i], tb, sizeof(tb));
            ui_text_ex((float)cx, (float)(cy + THUMB_H + 13),
                       (i == sel) ? PMC_BODY : PMC_SUB, PMC_SZ_SUB, 0.0f, tb);
        }
        ui_text_ex(16.0f, 264.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "X  jump to scene        O  back");
        ui_end();

        int back = pressed(nb, PSP_CTRL_CIRCLE);
        if (pressed(nb, PSP_CTRL_RIGHT) && sel < SCENE_N - 1)  sel++;
        if (pressed(nb, PSP_CTRL_LEFT)  && sel > 0)            sel--;
        if (pressed(nb, PSP_CTRL_DOWN)  && sel + 4 < SCENE_N)  sel += 4;
        if (pressed(nb, PSP_CTRL_UP)    && sel - 4 >= 0)       sel -= 4;
        int pick = pressed(nb, PSP_CTRL_CROSS);
        g_prev = nb;
        if (pick) { target = g_scene_ms[sel]; break; }
        if (back) { target = resume; break; }
    }

    ki_video_thumb_end(target);   /* resumes playback, rebuilding a clean session at `target` */
}

/* Stream-info strip (codec / resolution / fps / audio / bitrate), toggled from the options menu. */
static void draw_video_info(void)
{
    char info[128];
    ki_video_info(info, sizeof(info));
    ui_rect(0, 40, 480, 22, 0xC0000000);
    ui_text_ex(16.0f, 56.0f, PMC_BODY, PMC_SZ_SUB, 0.0f, info);
}

/* Volume OSD — a centred bar shown briefly whenever the (software) volume changes. */
static void draw_video_volume(int pct)
{
    ui_rect(140, 118, 200, 38, 0xD0101828);
    ui_rect(140, 118, 200, 2, PMC_GEL);
    ui_text_ex(152.0f, 138.0f, PMC_BODY, PMC_SZ_SUB, 0.0f, "volume");
    char v[8]; snprintf(v, sizeof(v), "%d", pct);
    ui_text_ex(308.0f, 138.0f, PMC_GEL, PMC_SZ_SUB, 0.0f, v);
    ui_rect(152, 146, 176, 6, 0x80FFFFFF);
    ui_rect(152, 146, 176 * pct / 100, 6, PMC_GEL);
}

/* Go-to-time search, overlaid on the live frame. ◄/► nudge 5s, ▲/▼ nudge 60s, X jumps, O cancels. */
static void goto_screen(const char *path)
{
    (void)path;
    int dur = ki_video_duration_ms();
    if (dur <= 0) return;
    int t = ki_video_position_ms();

    for (;;)
    {
        SceCtrlData p; sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;
        g_held_frames = (nb == g_prev) ? g_held_frames + 1 : 0;

        int had = ki_video_step(ui_backbuffer(), ui_backbuffer_stride());
        if (had) ui_begin_noclear(); else ui_begin(0xFF000000);
        ui_rect(0, 108, 480, 64, 0xD0101828);
        ui_rect(0, 108, 480, 2, PMC_GEL);
        ui_text_ex(40.0f, 132.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "Go to");
        ui_rect(40, 148, 400, 6, 0x80FFFFFF);
        ui_rect(40, 148, 400 * t / dur, 6, PMC_GEL);
        char a[16], b[16], line[48];
        fmt_time(t, a, sizeof(a)); fmt_time(dur, b, sizeof(b));
        snprintf(line, sizeof(line), "%s / %s", a, b);
        ui_text_ex(340.0f, 132.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, line);
        ui_text_ex(40.0f, 166.0f, PMC_SUB, PMC_SZ_SUB, 0.0f,
                   "< >  5s    up/dn  60s    X  go    O  cancel");
        ui_end();

        if (repeated(nb, PSP_CTRL_RIGHT)) t += 5000;
        if (repeated(nb, PSP_CTRL_LEFT))  t -= 5000;
        if (repeated(nb, PSP_CTRL_UP))    t += 60000;
        if (repeated(nb, PSP_CTRL_DOWN))  t -= 60000;
        if (t < 0) t = 0;
        if (t > dur) t = dur;

        int go = pressed(nb, PSP_CTRL_CROSS);
        int cancel = pressed(nb, PSP_CTRL_CIRCLE);
        g_prev = nb;
        if (go) { ki_video_seek(t); break; }
        if (cancel) break;
    }
}

/* The options menu (SELECT) — the native player's △ menu. Overlays the right side while the video
 * keeps playing behind it. ▲/▼ move, ◄/► change a value, X activates an action row, SELECT/O close. */
typedef enum { PM_REPEAT = 0, PM_AUTONEXT, PM_SCREEN, PM_BRIGHT, PM_VOLUME,
               PM_AB, PM_GOTO, PM_INFO, PM_HELP, PM_NUM } PMRow;

static void player_menu(const char *path)
{
    int sel = 0;
    for (;;)
    {
        SceCtrlData p; sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;
        g_held_frames = (nb == g_prev) ? g_held_frames + 1 : 0;

        int had = ki_video_step(ui_backbuffer(), ui_backbuffer_stride());
        if (had) ui_begin_noclear(); else ui_begin(0xFF000000);

        ui_rect(232, 18, 240, 236, 0xE0101828);
        ui_rect(232, 18, 240, 2, PMC_GEL);
        ui_text_ex(248.0f, 44.0f, PMC_TITLE, PMC_SZ_ROW, 0.0f, "Options");

        const char *labels[PM_NUM]; char vals[PM_NUM][20];
        labels[PM_REPEAT]   = "Repeat";     snprintf(vals[PM_REPEAT],   20, "%s", VREP_LBL[g_vrepeat]);
        labels[PM_AUTONEXT] = "Auto-next";  snprintf(vals[PM_AUTONEXT], 20, "%s", g_autonext ? "on" : "off");
        labels[PM_SCREEN]   = "Screen";     snprintf(vals[PM_SCREEN],   20, "%s", ZOOM_LBL[ki_video_zoom()]);
        labels[PM_BRIGHT]   = "Brightness"; snprintf(vals[PM_BRIGHT],   20, "%d", g_vbright);
        labels[PM_VOLUME]   = "Volume";     snprintf(vals[PM_VOLUME],   20, "%d", ki_video_volume());
        labels[PM_AB]       = "A-B repeat"; snprintf(vals[PM_AB],       20, "%s",
                                  g_ab_state == 0 ? "set A" : g_ab_state == 1 ? "set B" : "clear");
        labels[PM_GOTO]     = "Go to time"; vals[PM_GOTO][0] = 0;
        labels[PM_INFO]     = "Info";       snprintf(vals[PM_INFO],     20, "%s", g_info_on ? "on" : "off");
        labels[PM_HELP]     = "Controls";   vals[PM_HELP][0] = 0;

        float y = 70.0f;
        for (int i = 0; i < PM_NUM; i++, y += 20.0f)
        {
            if (i == sel) ui_rect(240, (int)y - 14, 224, 18, 0x40FFFFFF);
            ui_text_ex(248.0f, y, (i == sel) ? PMC_BODY : PMC_SUB, PMC_SZ_ROW, 0.0f, labels[i]);
            if (vals[i][0])
                ui_text_ex(392.0f, y, (i == sel) ? PMC_GEL : PMC_SUB, PMC_SZ_ROW, 0.0f, vals[i]);
        }
        ui_text_ex(240.0f, 250.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "up/dn  < >  X    O close");
        ui_end();

        if (repeated(nb, PSP_CTRL_DOWN) && sel < PM_NUM - 1) sel++;
        if (repeated(nb, PSP_CTRL_UP)   && sel > 0)          sel--;

        int lft = pressed(nb, PSP_CTRL_LEFT);
        int rgt = pressed(nb, PSP_CTRL_RIGHT);
        int x   = pressed(nb, PSP_CTRL_CROSS);

        switch (sel)
        {
        case PM_REPEAT:
            if (rgt || x) g_vrepeat = (VRepeat)((g_vrepeat + 1) % VREP_NUM);
            if (lft)      g_vrepeat = (VRepeat)((g_vrepeat + VREP_NUM - 1) % VREP_NUM);
            break;
        case PM_AUTONEXT:
            if (lft || rgt || x) g_autonext = !g_autonext;
            break;
        case PM_SCREEN:
        {
            int z = ki_video_zoom();
            if (rgt || x) z = (z + 1) % 3;
            if (lft)      z = (z + 2) % 3;
            ki_video_set_zoom(z);
            break;
        }
        case PM_BRIGHT:
            if (rgt && g_vbright < 3) g_vbright++;
            if (lft && g_vbright > 0) g_vbright--;
            if (x) g_vbright = (g_vbright + 1) & 3;
            ui_set_dim(g_vbright);
            break;
        case PM_VOLUME:
            if (rgt || x) ki_video_set_volume(ki_video_volume() + 5);
            if (lft)      ki_video_set_volume(ki_video_volume() - 5);
            break;
        case PM_AB:
            if (x)
            {
                if (g_ab_state == 0)      { g_ab_a = ki_video_position_ms(); g_ab_state = 1; }
                else if (g_ab_state == 1) { int bb = ki_video_position_ms();
                                            if (bb > g_ab_a + 1000) { g_ab_b = bb; g_ab_state = 2; } }
                else                      { g_ab_state = 0; }
            }
            break;
        case PM_GOTO:
            if (x) { g_prev = nb; goto_screen(path); }
            break;
        case PM_INFO:
            if (lft || rgt || x) g_info_on = !g_info_on;
            break;
        case PM_HELP:
            if (x)
                for (;;)   /* show the legend until any fresh press */
                {
                    SceCtrlData q; sceCtrlReadBufferPositive(&q, 1);
                    unsigned int qb = q.Buttons;
                    int h2 = ki_video_step(ui_backbuffer(), ui_backbuffer_stride());
                    if (h2) ui_begin_noclear(); else ui_begin(0xFF000000);
                    draw_video_help();
                    ui_end();
                    int any = (qb && qb != g_prev);
                    g_prev = qb;
                    if (any) break;
                }
            break;
        }

        int close = pressed(nb, PSP_CTRL_SELECT) || pressed(nb, PSP_CTRL_CIRCLE);
        g_prev = nb;
        if (close) break;
    }
}

#define VP_HOLD 16   /* frames a L/R must be held before it becomes a fast-scan instead of a tap */

/* Returns 1 if playback reached a natural end (the caller may auto-advance to the next episode),
 * 0 if the user left with O or it never started. */
static int video_play(const char *path)
{
    /* Slop gets a roast, not a decoder. Checked before anything is opened or stopped, so music
     * keeps playing under it and the file is never touched. */
    if (is_roast_worthy(path)) { roast_screen(path); return 0; }

    /* Free the Media Engine and the single SRC output channel before the video claims them — music
     * on sceMp3 holds both, and the video decoder cannot reserve a channel that is still open. */
    ki_audio_stop();

    if (ki_video_play(path) < 0)
    {
        /* Could not even open/prime the decoders — sit on the reason rather than a black screen. */
        for (;;)
        {
            SceCtrlData p;
            sceCtrlReadBufferPositive(&p, 1);
            unsigned int nb = p.Buttons;

            ui_begin(PMC_BG_BOT);
            ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
            ui_text_ex(16.0f, 32.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "video");
            ui_text_clip(16.0f, 50.0f, 448.0f, PMC_SUB, PMC_SZ_SUB, leaf(path));
            char l[128];
            snprintf(l, sizeof(l), "cannot play: %s",
                     ki_video_error() ? ki_video_error() : "unknown");
            ui_text_clip(16.0f, 100.0f, 448.0f, PMC_BODY, PMC_SZ_ROW, l);
            ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "O   back");
            ui_end();

            int leave = pressed(nb, PSP_CTRL_CIRCLE);
            g_prev = nb;
            if (leave) break;
        }
        fade_begin();
        return 0;
    }

    int dur = ki_video_duration_ms();

    g_ab_state = 0;               /* A-B repeat is per-video */
    ui_set_dim(g_vbright);        /* in-player brightness — restored to the Settings value on exit */

    /* Resume: if we remember a position comfortably inside the file, offer it. Pause first so nothing
     * plays from 0:00 behind the prompt, then act on the choice. */
    int saved = ki_resume_get(path);
    if (saved > 15000 && (dur <= 0 || saved < dur - 15000))
    {
        ki_video_toggle_pause();
        int r = resume_prompt(path, saved);
        ki_video_toggle_pause();
        if (r) ki_video_seek(saved);
        else   ki_resume_clear(path);
    }

    a_prog = 0.0f;
    int overlay = VP_OVERLAY_FRAMES;   /* > 0 means shown; counts down to the auto-hide */
    int ended = 0;
    int vol_osd = 0;                   /* > 0: volume bar visible, counts down */
    int lhold = 0, rhold = 0, scrubbing = 0;
    int scrub_dir = 0, scrub_speed = 0;

    for (;;)
    {
        SceCtrlData p;
        sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;
        g_held_frames = (nb == g_prev) ? g_held_frames + 1 : 0;   /* enables repeated() for volume */

        /* CSC the current frame into the buffer about to be shown. Before ui_begin: it writes VRAM
         * directly, and the overlay then composites on top. Until the first frame lands, clear to
         * black rather than let a swapped-in stale UI buffer flash. */
        int had = ki_video_step(ui_backbuffer(), ui_backbuffer_stride());

        if (had) ui_begin_noclear();
        else     ui_begin(0xFF000000);

        if (overlay > 0) draw_video_overlay(path, scrub_dir, scrub_speed);
        if (g_info_on)   draw_video_info();
        if (vol_osd > 0) draw_video_volume(ki_video_volume());
        ui_end();

        /* A-B repeat: once past B, snap back to A (skip while a jump is already settling). */
        if (g_ab_state == 2 && g_ab_b > g_ab_a &&
            ki_video_position_ms() >= g_ab_b && !ki_video_seeking())
            ki_video_seek(g_ab_a);

        /* ---- fast-scan on L/R: a TAP seeks ±10s, a HOLD ramps a keyframe scan (2/4/8x) ----
         * Distinguished on release by how long the button was down; the scan reuses ki_video_seek's
         * keyframe-snap so audio re-syncs the same proven way. */
        int L = (nb & PSP_CTRL_LTRIGGER) != 0;
        int R = (nb & PSP_CTRL_RTRIGGER) != 0;
        scrub_dir = 0; scrub_speed = 0;

        if (!L && (g_prev & PSP_CTRL_LTRIGGER))
        {
            if (lhold < VP_HOLD)      ki_video_seek(ki_video_position_ms() - 10000);
            else if (scrubbing)     { ki_video_scrub_end(); scrubbing = 0; }
            lhold = 0;
        }
        if (!R && (g_prev & PSP_CTRL_RTRIGGER))
        {
            if (rhold < VP_HOLD)      ki_video_seek(ki_video_position_ms() + 10000);
            else if (scrubbing)     { ki_video_scrub_end(); scrubbing = 0; }
            rhold = 0;
        }
        if (L) lhold++;
        if (R) rhold++;

        int dir = 0, hold = 0;
        if (lhold >= VP_HOLD)      { dir = -1; hold = lhold; }
        else if (rhold >= VP_HOLD) { dir = +1; hold = rhold; }
        if (dir)
        {
            if (!scrubbing) { ki_video_scrub_begin(); scrubbing = dir; }
            int speed = (hold < VP_HOLD + 30) ? 2 : (hold < VP_HOLD + 90) ? 4 : 8;
            if (!ki_video_seeking()) ki_video_scrub_step(dir, speed);
            scrub_dir = dir; scrub_speed = speed;
            overlay = VP_OVERLAY_FRAMES;
        }

        /* ---- discrete buttons ---- */
        /* g_prev = nb BEFORE opening the menu: SELECT is both the open and the close key, so the held
         * opening press must be recorded first or the menu's own pressed(SELECT) fires on frame 1 and
         * it closes instantly. */
        if (pressed(nb, PSP_CTRL_SELECT)) { g_prev = nb; player_menu(path); overlay = VP_OVERLAY_FRAMES; g_prev = nb; continue; }
        if (!scrubbing && (pressed(nb, PSP_CTRL_CROSS) || pressed(nb, PSP_CTRL_START)))
            ki_video_toggle_pause();
        if (!scrubbing)
        {
            if (pressed(nb, PSP_CTRL_RIGHT)) ki_video_chapter_skip(+1);
            if (pressed(nb, PSP_CTRL_LEFT))  ki_video_chapter_skip(-1);
        }
        /* Up/Down: software volume, with an on-screen bar. Held to ramp (repeated()). */
        if (repeated(nb, PSP_CTRL_UP))   { ki_video_set_volume(ki_video_volume() + 5); vol_osd = 90; }
        if (repeated(nb, PSP_CTRL_DOWN)) { ki_video_set_volume(ki_video_volume() - 5); vol_osd = 90; }
        if (vol_osd > 0) vol_osd--;
        if (pressed(nb, PSP_CTRL_TRIANGLE)) { scene_grid(path);   overlay = VP_OVERLAY_FRAMES; g_prev = nb; continue; }
        if (pressed(nb, PSP_CTRL_SQUARE))   { chapter_menu(path); overlay = VP_OVERLAY_FRAMES; g_prev = nb; continue; }

        /* Any fresh press wakes the scrubber and restarts its hide timer; while paused it stays up.
         * Otherwise it counts down and gets out of the way of the picture. */
        if (nb && nb != g_prev)                  overlay = VP_OVERLAY_FRAMES;
        else if (ki_video_state() == KV_PAUSED)  overlay = VP_OVERLAY_FRAMES;
        else if (overlay > 0)                    overlay--;

        int done = ki_video_take_finished();
        int back = pressed(nb, PSP_CTRL_CIRCLE);
        g_prev = nb;
        if (back || done)
        {
            ended = done && !back;

            /* Resume bookkeeping: watched to the end (or within 15s of it) forgets the file; a
             * mid-video exit remembers where we were so it can be offered next time. */
            int pos = ki_video_position_ms();
            if (done || (dur > 0 && pos >= dur - 15000)) ki_resume_clear(path);
            else if (pos > 15000)                        ki_resume_put(path, pos);
            else                                         ki_resume_clear(path);

            /* Natural end into an auto-advance keeps the picture up rather than dissolving to the
             * browser; a real exit (or a plain end with auto-next off) fades out. */
            if (ended && !(g_autonext || g_vrepeat != VREP_OFF))
                for (int f = 1; f <= 15; f++)
                {
                    ki_video_blit_last(ui_backbuffer(), ui_backbuffer_stride());
                    ui_begin_noclear();
                    ui_rect(0, 0, 480, 272, (unsigned int)(f * 255 / 15) << 24);   /* rising black */
                    ui_end();
                }
            break;
        }
    }

    ki_video_stop();
    ui_set_dim(g_bright);   /* restore the browser's Settings brightness */
    fade_begin();
    return ended;
}

/* Next SERIES-folder index from `from` in direction `dir` (+1/-1), skipping any loose files mixed
 * into the top-level list; -1 if there is no folder that way. Left/right paging and the neighbour
 * labels use this so they move series-to-series and never try to "enter" a loose file. */
static int next_series(int from, int dir)
{
    int i = from + dir;
    while (i >= 0 && i < g_folders.count && !g_folders.items[g_forder[i]].is_dir_leaf) i += dir;
    return (i >= 0 && i < g_folders.count) ? i : -1;
}

/* The mirror of next_series: the next LOOSE file (is_dir_leaf == 0) from `from`, or -1. Auto-play-next
 * walks these when a loose top-level video ends. `from = -1, dir = +1` finds the first loose file. */
static int next_loose(int from, int dir)
{
    int i = from + dir;
    while (i >= 0 && i < g_folders.count && g_folders.items[g_forder[i]].is_dir_leaf) i += dir;
    return (i >= 0 && i < g_folders.count) ? i : -1;
}

static void browse_videos(void)
{
    g_folders.items    = g_folder_items;
    g_folders.capacity = 256;

    say_scanning();
    ki_scan_dirs(&g_folders, "ms0:/VIDEO");
    /* Also list the loose videos sitting directly in VIDEO/ (not in a series folder). max_depth 0
     * means root files only — it will not descend into the series folders, which are already listed
     * above. These append with is_dir_leaf = 0, so the row renderer shows them as files and X plays
     * them directly instead of entering them. */
    ki_scan_add(&g_folders, "ms0:/VIDEO", VIDEO_EXTS, 0);
    sort_list(&g_folders, g_forder, SORT_NAME);

    int fcur = 0;
    reset_list_anim();
    fade_begin();

    for (;;)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;
        g_held_frames = (b == g_prev) ? g_held_frames + 1 : 0;

        a_pivot_neigh_l = NULL;
        a_pivot_neigh_r = NULL;

        ui_begin(PMC_BG_BOT);
        draw_browse(CAT_VIDEOS, "series", &g_folders, g_forder, g_folders.count, fcur,
                    NULL, 0, NULL);
        fade_draw();
        ui_end();

        if (repeated(b, PSP_CTRL_DOWN) && fcur < g_folders.count - 1) fcur++;
        if (repeated(b, PSP_CTRL_UP)   && fcur > 0)                   fcur--;

        int enter = pressed(b, PSP_CTRL_CROSS) && g_folders.count > 0;
        int back  = pressed(b, PSP_CTRL_CIRCLE);
        g_prev = b;

        if (back) return;
        if (!enter) continue;

        /* A loose file in VIDEO/ (is_dir_leaf == 0) plays straight away; only a series folder is
         * entered as a sublist of episodes. */
        if (!g_folders.items[g_forder[fcur]].is_dir_leaf)
        {
            int idx = fcur;
            for (;;)
            {
                int ended = video_play(g_folders.items[g_forder[idx]].path);
                if (!ended) break;                                 /* user left with O */
                if (g_vrepeat == VREP_ONE) continue;               /* replay the same file */
                if (!g_autonext && g_vrepeat != VREP_ALL) break;
                int nxt = next_loose(idx, +1);
                if (nxt < 0) { if (g_vrepeat == VREP_ALL) nxt = next_loose(-1, +1); else break; }
                if (nxt < 0 || nxt == idx) break;
                idx = nxt;
            }
            fcur = idx;
            fade_begin();
            continue;
        }

        /* ---- inside a series ---- */
        int fi = fcur;
        int ecur = 0;
        enter_folder(fi);
        fade_begin();

        for (;;)
        {
            SceCtrlData p2;
            sceCtrlReadBufferPositive(&p2, 1);
            unsigned int nb = p2.Buttons;
            g_held_frames = (nb == g_prev) ? g_held_frames + 1 : 0;

            /* The neighbouring SERIES — so the strip shows what left/right pages to, which is
             * the whole reason PMC puts the album names on the pivot in the first place. Skips any
             * loose files between here and the next folder. */
            int nl = next_series(fi, -1), nr = next_series(fi, +1);
            a_pivot_neigh_l = (nl >= 0) ? g_folders.items[g_forder[nl]].name : NULL;
            a_pivot_neigh_r = (nr >= 0) ? g_folders.items[g_forder[nr]].name : NULL;

            ui_begin(PMC_BG_BOT);
            /* The pivot carries the SERIES NAME here, not a sort mode. That is the axis of this
             * screen, and changing the axis per screen is the whole point of a pivot. */
            /* No action row: video cannot play yet, and "play all" that plays nothing is a lie. */
            draw_browse(CAT_VIDEOS, g_folders.items[g_forder[fi]].name,
                        &g_list, g_view, g_view_n, ecur, NULL, 1, NULL);
            fade_draw();
            ui_end();

            if (repeated(nb, PSP_CTRL_DOWN) && ecur < g_list.count - 1) ecur++;
            if (repeated(nb, PSP_CTRL_UP)   && ecur > 0)                ecur--;

            /* Left/right pages to the next series without going back up — PMC's actual
             * behaviour, and the reason the pivot carries folder names here. */
            int target = -1;
            if (pressed(nb, PSP_CTRL_RIGHT) && nr >= 0) target = nr;
            if (pressed(nb, PSP_CTRL_LEFT)  && nl >= 0) target = nl;

            if (target >= 0)
            {
                a_pivot_prev = g_folders.items[g_forder[fi]].name;
                a_pivot_dir  = (target > fi) ? +1 : -1;
                a_pivot      = 1.0f;

                fi = target;
                ecur = 0;
                g_prev = nb;         /* the scan eats frames; do not let the press re-fire */
                enter_folder(fi);
                continue;
            }

            /* X on an episode: play it. The in-RAM MP4->PSMF muxer feeds the proven sceMpeg AVC
             * decode path. video_probe() is kept as a safe container-info fallback. */
            if (pressed(nb, PSP_CTRL_CROSS) && g_view_n > 0)
            {
                int idx = ecur;
                for (;;)
                {
                    int ended = video_play(g_list.items[g_view[idx]].path);
                    if (!ended) break;                             /* user left with O */
                    if (g_vrepeat == VREP_ONE) continue;           /* replay the same episode */
                    if (!g_autonext && g_vrepeat != VREP_ALL) break;
                    int nxt = idx + 1;
                    if (nxt >= g_view_n) { if (g_vrepeat == VREP_ALL) nxt = 0; else break; }
                    if (nxt == idx) break;
                    idx = nxt;
                }
                ecur = idx;
                g_prev = nb;
                fade_begin();
                continue;
            }
            (void)video_probe;  /* retained as a safe demux-info fallback */

            int back2 = pressed(nb, PSP_CTRL_CIRCLE);
            g_prev = nb;
            if (back2) break;
        }

        /* Back out onto the series you were last looking at, not the one you came in on. */
        fcur = fi;
        reset_list_anim();
        fade_begin();
    }
}

/* Reads every track's tag.
 *
 * This is the one step that could overturn the "no index needed" finding. That measurement —
 * 400ms for 236 mp3s — was directory reads only: sceIoDread walks metadata the filesystem
 * already has to hand. Tagging OPENS ALL 236 FILES and seeks through each one's frames, which is
 * a completely different kind of work, and assuming it is "probably fine too" is exactly the
 * move that has been wrong every time tonight.
 *
 * So it is timed, and the time is shown. If it turns out to cost seconds, the answer is a cache
 * on the stick — and we will know, rather than having quietly shipped a UI that stalls.
 */
static unsigned char g_valid[2048];

static void tag_all(void)
{
    unsigned int t0 = ki_millis();
    ki_id3_stats_reset();

    /* The index first: every hit here is a file we do not open, and opening is 8.6ms each. */
    int hits = ki_idx_load(&g_list, g_tags, g_valid);
    if (hits < 0) hits = 0;

    g_cached = hits;
    g_misses = 0;
    g_tagged = 0;

    for (int i = 0; i < g_list.count; i++)
    {
        if (!g_valid[i])
        {
            ki_id3_read(g_list.items[i].path, &g_tags[i]);
            g_misses++;
        }
        if (g_tags[i].have) g_tagged++;
    }

    /* Only rewrite when something actually changed. A save is a 200KB write; doing it every
     * launch to store what is already there would hand back the time the index just saved. */
    if (g_misses > 0) ki_idx_save(&g_list, g_tags);

    g_tag_ms   = (int)(ki_millis() - t0);
    g_open_ms  = (int)(ki_id3_open_us() / 1000);
    g_io_ms    = (int)(ki_id3_io_us() / 1000);
}

/* ---- de-duplication ------------------------------------------------------------------------
 *
 * This card holds each song two or three times — ms0:/MUSIC, ms0:/PSP/MUSIC (Wipeout's custom
 * soundtrack folder), and again inside album folders.
 *
 * "Same song" is judged on TITLE + ARTIST from the tags, never on the path or the file size.
 * The same track ripped twice has two paths, two sizes and two byte counts, but one title — and
 * two files with the same name in different folders are routinely different recordings (every
 * album has a "01 Intro"). The tag is the only thing that means the song.
 *
 * Untagged files fall back to comparing filenames, which is weaker but is all there is; they
 * are only ever compared against other untagged files, so a coincidence there cannot swallow a
 * tagged track.
 */
static int ucs2_eq(const unsigned short *a, const unsigned short *b)
{
    int i = 0;
    while (a[i] && b[i])
    {
        /* Case-folded over ASCII only. Proper Unicode folding needs tables we do not carry, and
         * "Hummingbird" vs "hummingbird" is the case that actually happens. */
        unsigned short x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
        i++;
    }
    return a[i] == b[i];
}

static int same_song(int a, int b)
{
    const KiTags *ta = &g_tags[a], *tb = &g_tags[b];

    int a_named = ta->have && ta->title[0];
    int b_named = tb->have && tb->title[0];

    if (a_named && b_named)
    {
        if (!ucs2_eq(ta->title, tb->title)) return 0;

        /* Same title, different artist, is a cover — a different recording, and dropping it
         * would silently eat music. Only fold them together when both agree, or when neither
         * says. */
        if (ta->artist[0] && tb->artist[0]) return ucs2_eq(ta->artist, tb->artist);
        return 1;
    }

    /* Never fold a tagged track into an untagged one: nothing has been established about
     * whether they are the same. */
    if (a_named != b_named) return 0;

    char sa[KI_NAME_MAX], sb[KI_NAME_MAX];
    stem(g_list.items[a].name, sa, sizeof(sa));
    stem(g_list.items[b].name, sb, sizeof(sb));
    return !strcmp(sa, sb);
}

/* Rebuilds the visible subset from the sorted order. Cheap enough to redo on every sort change:
 * 236 tracks is ~28k comparisons once, not per frame. */
static void build_view(int use_tags)
{
    g_view_n = 0;
    g_dropped = 0;

    for (int i = 0; i < g_list.count; i++)
    {
        int idx = g_order[i];

        if (g_dedup && use_tags)
        {
            int dup = 0;
            for (int j = 0; j < g_view_n && !dup; j++)
                if (same_song(idx, g_view[j])) dup = 1;

            /* Counted, not silently swallowed. If the dedup ever eats something it should not,
             * the number is right there to disagree with. */
            if (dup) { g_dropped++; continue; }
        }

        g_view[g_view_n++] = idx;
    }

    /* Shuffle the VIEW, not the list — so turning it off restores the sorted order for free, and
     * the dedup above has already run, meaning a shuffle cannot deal you the same song twice.
     *
     * Fisher-Yates, because the naive "swap each with any random index" is subtly biased and
     * produces some orders more often than others. Same cost, correct distribution. */
    if (g_shuffle && g_view_n > 1)
    {
        for (int i = g_view_n - 1; i > 0; i--)
        {
            int j = rand() % (i + 1);
            int t = g_view[i]; g_view[i] = g_view[j]; g_view[j] = t;
        }
    }
}

static void scan_for(Cat cat)
{
    if (g_scanned_as == (int)cat) return;

    switch (cat)
    {
        case CAT_MUSIC:
            ki_scan(&g_list, "ms0:/MUSIC", MUSIC_EXTS, 6);
            ki_scan_add(&g_list, "ms0:/PSP/MUSIC", MUSIC_EXTS, 6);
            tag_all();
            break;
        case CAT_PICTURES:
            ki_scan(&g_list, "ms0:/PICTURE", PIC_EXTS, 6);
            break;
        default:
            ki_scan(&g_list, "ms0:/VIDEO", VIDEO_EXTS, 6);
            break;
    }

    g_scanned_as = (int)cat;
    resort(SORT_NAME);
}

/* ---- album / artist grouping ---------------------------------------------------------------
 *
 * PMC's My Music pivot puts albums and artists next to songs, and each is a level of its own: a
 * list of albums, and inside each the tracks. Grouping is over the DEDUPED view — the same track
 * held three times on the card is one row here, exactly as in the flat list — and the key is the
 * tag, never the folder, because "01 Intro" lives in twelve folders under twelve albums.
 */
static int              g_grp_by_artist;
static unsigned short   g_grp_unknown[KI_TAG_SHORT];

/* The grouping key for a track: its album (or artist) tag, or the synthetic "Unknown ..." for
 * anything untagged — so a file with no tag lands in one honest bucket rather than vanishing. */
static const unsigned short *grp_key(int idx)
{
    const KiTags *t = &g_tags[idx];
    const unsigned short *k = g_grp_by_artist ? t->artist : t->album;
    if (t->have && k[0]) return k;
    return g_grp_unknown;
}

/* Case-folded over ASCII, like ucs2_eq — but ordering, so it returns a sign, not a bool. */
static int ucs2_casecmp(const unsigned short *a, const unsigned short *b)
{
    int i = 0;
    while (a[i] && b[i])
    {
        unsigned short x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return (int)x - (int)y;
        i++;
    }
    return (int)a[i] - (int)b[i];
}

/* Orders tracks by group key, then within a group by track number and filename — so an album's
 * rows come out in track order rather than whatever the sort happened to leave. */
static int cmp_group(const void *a, const void *b)
{
    int ia = *(const int *)a, ib = *(const int *)b;
    int r = ucs2_casecmp(grp_key(ia), grp_key(ib));
    if (r) return r;
    if (g_tags[ia].track != g_tags[ib].track) return g_tags[ia].track - g_tags[ib].track;
    return strcmp(g_list.items[ia].name, g_list.items[ib].name);
}

/* Groups the deduped view by album or artist into g_groups over the shared g_gmembers pool.
 * Rebuilt on demand when the pivot lands on the axis — a sort of ~236 ints, cheap enough to redo
 * rather than cache and risk drift. */
static void rebuild_groups(int by_artist)
{
    g_grp_by_artist = by_artist;
    ascii_to_ucs2(g_grp_unknown, KI_TAG_SHORT, by_artist ? "Unknown Artist" : "Unknown Album");

    int n = g_view_n;
    if (n > 2048) n = 2048;
    for (int i = 0; i < n; i++) g_gmembers[i] = g_view[i];
    qsort(g_gmembers, (size_t)n, sizeof(int), cmp_group);

    g_group_n = 0;
    int i = 0;
    while (i < n && g_group_n < 512)
    {
        Group *grp = &g_groups[g_group_n];
        const unsigned short *key = grp_key(g_gmembers[i]);

        int c = 0;
        for (; key[c] && c < KI_TAG_SHORT - 1; c++) grp->name[c] = key[c];
        grp->name[c] = 0;

        grp->off = i;
        int j = i;
        while (j < n && ucs2_eq(grp_key(g_gmembers[j]), key)) j++;
        grp->count = j - i;

        g_group_n++;
        i = j;
    }
}

/* ---- My Music ------------------------------------------------------------------------------
 *
 * The pivot here is not a sort — it is PMC's My Music axis: songs / albums / artists / new. songs
 * and new are the flat track list under two orderings; albums and artists are group levels you
 * enter, and inside one, left/right pages to the sibling group without backing out.
 */
static void browse_music(void)
{
    say_scanning();
    scan_for(CAT_MUSIC);

    Axis axis = AX_SONGS;
    int  cur  = 0;

    reset_list_anim();
    a_pivot = 0.0f;
    a_pivot_prev = NULL;
    a_pivot_dir = 1;
    fade_begin();

    for (;;)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;
        g_held_frames = (b == g_prev) ? g_held_frames + 1 : 0;

        int grouped = (axis == AX_ALBUMS || axis == AX_ARTISTS);

        a_pivot_neigh_l = (axis > 0)             ? AXIS_LABEL[axis - 1] : NULL;
        a_pivot_neigh_r = (axis + 1 < AX_COUNT)  ? AXIS_LABEL[axis + 1] : NULL;

        const char *const *acts = grouped ? NULL : MUSIC_ACTIONS;
        int na = count_actions(acts);

        ui_begin(PMC_BG_BOT);
        if (grouped)
            draw_group_browse(CAT_MUSIC, AXIS_LABEL[axis], g_groups, g_group_n, cur);
        else
            draw_browse(CAT_MUSIC, AXIS_LABEL[axis], &g_list, g_view, g_view_n, cur,
                        g_tags, 1, acts);
        fade_draw();
        ui_end();

        int maxcur = (grouped ? g_group_n : na + g_view_n) - 1;
        if (repeated(b, PSP_CTRL_DOWN) && cur < maxcur) cur++;
        if (repeated(b, PSP_CTRL_UP)   && cur > 0)      cur--;

        /* Shuffle only means something over a flat track list — a shuffled album is just an
         * album out of order. Kept off the grouped axes for that reason. */
        if (!grouped && pressed(b, PSP_CTRL_TRIANGLE))
        {
            g_shuffle = !g_shuffle;
            build_view(1);
            cur = 0;
            reset_list_anim();
        }

        /* Left/right IS the pivot: it changes the axis. That is the whole idea of a pivot, and
         * why the axis label rather than a sort mode rides the strip. */
        int dir = 0;
        if (pressed(b, PSP_CTRL_RIGHT)) dir = +1;
        if (pressed(b, PSP_CTRL_LEFT))  dir = -1;

        if (dir)
        {
            a_pivot_prev = AXIS_LABEL[axis];
            a_pivot_dir  = dir;
            a_pivot      = 1.0f;

            axis = (Axis)((axis + AX_COUNT + dir) % AX_COUNT);

            if (axis == AX_NEW) resort(SORT_NEW);
            else                resort(SORT_NAME);
            if (axis == AX_ALBUMS)       rebuild_groups(0);
            else if (axis == AX_ARTISTS) rebuild_groups(1);

            cur = 0;
            a_scroll = 0.0f;
            a_gel_row = 0.0f;
        }

        if (pressed(b, PSP_CTRL_CROSS))
        {
            /* ---- flat list: X plays ---- */
            if (!grouped && g_view_n > 0)
            {
                int play_at = (cur < na) ? 0 : cur - na;   /* "play all" is row 0 */
                queue_play(g_view, g_view_n, play_at);
                now_playing_loop();
                cur = g_qat + na;                          /* land on whatever ended playing */
                fade_begin();
            }
            /* ---- group list: X enters the group ---- */
            else if (grouped && g_group_n > 0)
            {
                int gi   = cur;
                int ecur = 0;
                reset_list_anim();
                fade_begin();

                for (;;)
                {
                    SceCtrlData p2;
                    sceCtrlReadBufferPositive(&p2, 1);
                    unsigned int nb = p2.Buttons;
                    g_held_frames = (nb == g_prev) ? g_held_frames + 1 : 0;

                    int *order = &g_gmembers[g_groups[gi].off];
                    int  count = g_groups[gi].count;
                    int  na2   = count_actions(MUSIC_ACTIONS);

                    ui_begin(PMC_BG_BOT);
                    draw_group_level2(g_groups, gi, g_group_n, ecur, order, count, g_tags);
                    fade_draw();
                    ui_end();

                    if (repeated(nb, PSP_CTRL_DOWN) && ecur < na2 + count - 1) ecur++;
                    if (repeated(nb, PSP_CTRL_UP)   && ecur > 0)               ecur--;

                    /* Page to the sibling group without backing out — PMC's gesture, and why the
                     * heading carries the album name rather than an axis label at this level. */
                    int d2 = 0;
                    if (pressed(nb, PSP_CTRL_RIGHT) && gi + 1 < g_group_n) d2 = +1;
                    if (pressed(nb, PSP_CTRL_LEFT)  && gi > 0)             d2 = -1;
                    if (d2)
                    {
                        gi += d2;
                        ecur = 0;
                        reset_list_anim();
                        fade_begin();
                        g_prev = nb;
                        continue;
                    }

                    if (pressed(nb, PSP_CTRL_CROSS) && count > 0)
                    {
                        int play_at = (ecur < na2) ? 0 : ecur - na2;
                        queue_play(order, count, play_at);
                        now_playing_loop();
                        ecur = g_qat + na2;
                        g_prev = nb;          /* now_playing ate frames; don't re-fire the press */
                        fade_begin();
                        continue;
                    }

                    int back2 = pressed(nb, PSP_CTRL_CIRCLE);
                    g_prev = nb;
                    if (back2) break;
                }

                cur = gi;                     /* back onto the group you were paging through */
                reset_list_anim();
                fade_begin();
            }
        }

        int back = pressed(b, PSP_CTRL_CIRCLE);
        g_prev = b;
        if (back) return;
    }
}

/* ---- driver ------------------------------------------------------------------------------- */

/* A brief branded title card on launch, before the start menu. Fades in, holds ~2s, then the menu
 * fades in over the same gradient so boot doesn't hard-cut. Any button press skips it. */
static void splash(void)
{
    const char *title = "Neptune Media Center";
    const char *ver   = "version " KIYOMI_VERSION;
    float tx = (480.0f - ui_width(title, PMC_SZ_PIVOT)) * 0.5f;
    float vx = (480.0f - ui_width(ver,   PMC_SZ_SUB))   * 0.5f;

    fade_begin();
    for (int f = 0; ; f++)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;

        ui_begin(PMC_BG_BOT);
        ui_gradient(PMC_BG_TOP, PMC_BG_BOT);
        watermark("neptune", 436, PMC_WM, PMC_SZ_WM);
        ui_text_ex(tx, 118.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, title);
        ui_text_ex(vx, 146.0f, PMC_SUB,   PMC_SZ_SUB,   0.0f, ver);
        fade_draw();
        ui_end();

        int skip = (b != 0 && g_prev == 0);
        g_prev = b;
        if (skip || f >= 120) break;   /* ~2s at 60fps, or any press */
    }
    fade_begin();
}

void pmc_run(KiEntry *items, int capacity)
{
    g_list.items    = items;
    g_list.capacity = capacity > 2048 ? 2048 : capacity;   /* g_order bounds this */
    g_list.count    = 0;

    int start_sel = 0;

    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_DIGITAL);

    splash();

    /* Seed from the clock, or every "shuffle" deals the identical order on every boot — which is
     * the classic bug that makes a shuffle feel broken without ever looking broken. */
    {
        u64 t;
        sceRtcGetCurrentTick(&t);
        srand((unsigned int)t);
    }

    /* Place the start gel where it belongs before the first frame, or it flies in from the
     * top-left corner on boot. The menu is built first because its length sets where. */
    build_start_menu();
    start_gel_target(0, &a_sx, &a_sw);
    a_sy = start_y0();
    fade_begin();

    for (;;)
    {
        /* Rebuilt each time we return here: "now playing" appears the moment a queue exists and
         * disappears if it never did, so the menu length can change between visits. */
        build_start_menu();
        if (start_sel >= g_start_n) start_sel = g_start_n - 1;

        /* ---- start screen ---- */
        for (;;)
        {
            SceCtrlData pad;
            sceCtrlReadBufferPositive(&pad, 1);
            unsigned int b = pad.Buttons;
            g_held_frames = (b == g_prev) ? g_held_frames + 1 : 0;

            ui_begin(PMC_BG_BOT);
            draw_start(start_sel);
            fade_draw();
            ui_end();

            if (repeated(b, PSP_CTRL_DOWN) && start_sel < g_start_n - 1) start_sel++;
            if (repeated(b, PSP_CTRL_UP)   && start_sel > 0)             start_sel--;

            int enter = pressed(b, PSP_CTRL_CROSS);
            int back  = pressed(b, PSP_CTRL_CIRCLE);
            g_prev = b;

            if (back)  return;
            if (enter) break;
        }

        /* "now playing" is not a category — it drops straight back into the player over whatever
         * is queued, then returns here. The menu stays put, so no gel reset is needed. */
        if (g_start[start_sel].kind == ROW_NOWPLAYING)
        {
            now_playing_loop();
            continue;
        }

        Cat cat = (Cat)g_start[start_sel].kind;

        if (cat == CAT_SETTINGS)
        {
            int sel = 0;
            a_sy = 74.0f;
            a_sw = ui_width(SETTINGS[0], PMC_SZ_ROW) + 24.0f;
            fade_begin();

            for (;;)
            {
                SceCtrlData pad;
                sceCtrlReadBufferPositive(&pad, 1);
                unsigned int b = pad.Buttons;
                g_held_frames = (b == g_prev) ? g_held_frames + 1 : 0;

                ui_begin(PMC_BG_BOT);
                draw_settings(sel);
                fade_draw();
                ui_end();

                int n = 0;
                while (SETTINGS[n]) n++;
                if (repeated(b, PSP_CTRL_DOWN) && sel < n - 1) sel++;
                if (repeated(b, PSP_CTRL_UP)   && sel > 0)     sel--;

                if (pressed(b, PSP_CTRL_CROSS))
                {
                    if (sel == SET_EQ)          /* flat -> bass -> treble -> flat */
                    {
                        g_eq_sel = (g_eq_sel + 1) % 3;
                        ki_audio_set_eq(g_eq_sel);
                    }
                    else if (sel == SET_DISPLAY)  /* full -> dim 1 -> dim 2 -> dim 3 -> full */
                    {
                        g_bright = (g_bright + 1) % 4;
                        ui_set_dim(g_bright);
                    }
                    else if (sel == SET_EFFECTS)
                    {
                        g_viz_on = !g_viz_on;
                    }
                    else if (sel == SET_INTL)
                    {
                        g_clock24 = !g_clock24;
                    }
                    else if (sel == SET_DEDUP)
                    {
                        g_dedup = !g_dedup;

                        /* Rebuild now if music is what is loaded; otherwise the next scan picks the
                         * new setting up. Nothing is re-read from the stick either way — the tags
                         * are already in memory, which is the whole reason the view is separate
                         * from the order. */
                        if (g_scanned_as == (int)CAT_MUSIC) build_view(1);
                    }
                    else if (sel == SET_INFO)
                    {
                        /* Seed g_prev with the still-held X first, or settings_info's own
                         * edge-detected close sees this very press as a fresh one and exits on
                         * frame 1 — the "Information won't open" bug. */
                        g_prev = b;
                        settings_info();
                    }
                    else if (sel == SET_RESTORE)
                    {
                        /* Nothing is persisted to the stick, so "restore" just puts every in-memory
                         * toggle back to its default and re-applies the ones with side effects. */
                        g_dedup = 1; g_viz_on = 1; g_bright = 0; g_eq_sel = 0; g_clock24 = 1;
                        ui_set_dim(0);
                        ki_audio_set_eq(0);
                        if (g_scanned_as == (int)CAT_MUSIC) build_view(1);
                    }
                }

                int back = pressed(b, PSP_CTRL_CIRCLE);
                g_prev = b;
                if (back) break;
            }

            /* Coming back to the start screen: put the gel back under the cursor instantly,
             * because settings has been using the same animated variables. */
            start_gel_target(start_sel, &a_sx, &a_sw);
            a_sy = start_y0() + (float)(start_sel * START_DY);
            fade_begin();
            continue;
        }

        /* ---- browse ---- */

        /* Music and video each have their own browser: music because its pivot is the My Music
         * axis (songs/albums/artists/new) with two group levels under it, video because it browses
         * by series folder. Both keep the player and the group paging out of this driver loop,
         * which now handles only pictures. */
        if (cat == CAT_MUSIC || cat == CAT_VIDEOS)
        {
            a_pivot = 0.0f;
            a_pivot_prev = NULL;
            a_pivot_dir = 1;

            if (cat == CAT_MUSIC) browse_music();
            else                  browse_videos();

            start_gel_target(start_sel, &a_sx, &a_sw);
            a_sy = start_y0() + (float)(start_sel * START_DY);
            fade_begin();
            continue;
        }

        /* ---- pictures ---- */
        say_scanning();
        scan_for(cat);

        Sort sort = SORT_NAME;
        int cur = 0;

        reset_list_anim();
        a_pivot = 0.0f;
        a_pivot_prev = NULL;
        a_pivot_dir = 1;
        fade_begin();

        for (;;)
        {
            SceCtrlData pad;
            sceCtrlReadBufferPositive(&pad, 1);
            unsigned int b = pad.Buttons;
            g_held_frames = (b == g_prev) ? g_held_frames + 1 : 0;

            /* The rest of the strip, so the pivot shows what it would move to. */
            a_pivot_neigh_l = (sort > 0) ? SORT_LABEL[sort - 1] : NULL;
            a_pivot_neigh_r = (sort + 1 < SORT_COUNT) ? SORT_LABEL[sort + 1] : NULL;

            ui_begin(PMC_BG_BOT);
            draw_browse(cat, SORT_LABEL[sort], &g_list, g_view, g_view_n, cur,
                        NULL, 1, NULL);
            fade_draw();
            ui_end();

            if (repeated(b, PSP_CTRL_DOWN) && cur < g_view_n - 1) cur++;
            if (repeated(b, PSP_CTRL_UP)   && cur > 0)            cur--;

            /* Sorting IS the pivot — PMC has no separate sort control. */
            int dir = 0;
            if (pressed(b, PSP_CTRL_RIGHT)) dir = +1;
            if (pressed(b, PSP_CTRL_LEFT))  dir = -1;

            if (dir)
            {
                a_pivot_prev = SORT_LABEL[sort];
                a_pivot_dir  = dir;
                a_pivot      = 1.0f;

                sort = (Sort)((sort + SORT_COUNT + dir) % SORT_COUNT);
                resort(sort);

                /* The old index means nothing under a new order. Snap the list home rather than
                 * easing it — a re-sort is a new list, and sliding to the top of a list that
                 * just changed underneath you reads as a glitch, not as motion. */
                cur = 0;
                a_scroll = 0.0f;
                a_gel_row = 0.0f;
            }

            /* ---- pictures: X opens the viewer ---- */
            if (pressed(b, PSP_CTRL_CROSS) && g_view_n > 0)
            {
                int at = cur;
                for (;;)
                {
                    SceCtrlData p2;
                    sceCtrlReadBufferPositive(&p2, 1);
                    unsigned int nb = p2.Buttons;

                    ki_photo_load(g_list.items[g_view[at]].path);

                    ui_begin(0xFF000000u);   /* black mat, like every photo viewer */
                    if (ki_photo_have())
                        ki_photo_draw();
                    else
                    {
                        /* Not a JPEG, or it would not decode. Say which rather than a blank. */
                        char line[80];
                        snprintf(line, sizeof(line), "cannot show this picture: %s",
                                 ki_photo_status());
                        ui_text_ex(20.0f, 130.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, line);
                    }
                    /* Filename along the bottom, on a dim strip so it reads over any photo. */
                    ui_rect(0, 256, 480, 16, 0xA0000000u);
                    ui_text_clip(8.0f, 268.0f, 464.0f, PMC_BODY, PMC_SZ_SUB,
                                 g_list.items[g_view[at]].name);
                    ui_end();

                    if (pressed(nb, PSP_CTRL_RIGHT) && at + 1 < g_view_n) at++;
                    if (pressed(nb, PSP_CTRL_LEFT)  && at > 0)            at--;

                    int leave = pressed(nb, PSP_CTRL_CIRCLE);
                    g_prev = nb;
                    if (leave) break;
                }
                cur = at;
                fade_begin();
            }

            int back = pressed(b, PSP_CTRL_CIRCLE);
            g_prev = b;
            if (back) break;
        }

        start_gel_target(start_sel, &a_sx, &a_sw);
        a_sy = start_y0() + (float)(start_sel * START_DY);
        fade_begin();
    }
}
