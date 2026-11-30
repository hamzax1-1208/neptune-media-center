#include <pspkernel.h>
#include <pspiofilemgr.h>
#include <pspctrl.h>
#include <psppower.h>
#include <psprtc.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <strings.h>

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
#include "subs.h"
#include "pmcpack.h"
#include "wmpvis.h"

#ifdef KI_SCRIPT
/* Emulator test builds only (make KI_SCRIPT="200 X 120 R ..."): presses buttons on a schedule
 * instead of reading the pad, so a walkthrough can be captured without driving the emulator's
 * window. Tokens alternate: frames to wait, then a button (X O S T U D L R = cross, circle, square,
 * triangle, up, down, left, right). Each press is held for 2 reads. Compiled out otherwise. */
static int script_read(SceCtrlData *pad, int n)
{
    static const char *s = KI_SCRIPT;
    static int wait = -1, hold = 0;
    static unsigned int btn = 0;
    int r = sceCtrlReadBufferPositive(pad, n);
    pad->Buttons = 0;
    if (hold > 0) { pad->Buttons = btn; hold--; return r; }
    if (wait < 0)
    {
        while (*s == ' ') s++;
        if (!*s) return r;
        wait = 0;
        while (*s >= '0' && *s <= '9') wait = wait * 10 + (*s++ - '0');
        while (*s == ' ') s++;
        switch (*s ? *s++ : 0)
        {
            case 'X': btn = PSP_CTRL_CROSS; break;     case 'O': btn = PSP_CTRL_CIRCLE; break;
            case 'S': btn = PSP_CTRL_SQUARE; break;    case 'T': btn = PSP_CTRL_TRIANGLE; break;
            case 'U': btn = PSP_CTRL_UP; break;        case 'D': btn = PSP_CTRL_DOWN; break;
            case 'L': btn = PSP_CTRL_LEFT; break;      case 'R': btn = PSP_CTRL_RIGHT; break;
            default:  btn = 0; break;
        }
    }
    if (wait-- > 0) return r;
    wait = -1;
    hold = 1;
    pad->Buttons = btn;
    return r;
}
#endif

/* Every screen reads the pad through here, so the newest state is known to pressed() whichever
 * screen read it (a returning screen's own `now` is a frame old). */
static unsigned int g_pad_now;
static int pad_read(SceCtrlData *pad, int n)
{
#ifdef KI_SCRIPT
    int r = script_read(pad, n);
#else
    int r = sceCtrlReadBufferPositive(pad, n);
#endif
    g_pad_now = pad->Buttons;
    return r;
}
#define sceCtrlReadBufferPositive(p, n) pad_read((p), (n))
#include "eq.h"
#include "cp932.h"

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
static int g_eq_sel  = 0;    /* Equalizer: a KI_EQ_* preset (eq.h) */
static int g_clock24 = 1;    /* International: 1 = 24-hour clock, 0 = 12-hour */

/* The player's own state. PMC's photos show no shuffle or repeat control anywhere — its Now
 * Playing has a progress bar, a play/pause glyph and a battery, and that is all. These are
 * Kiyomi's, on the buttons PMC never had. */
typedef enum { REP_OFF = 0, REP_ALL, REP_ONE, REP_COUNT } Repeat;
static const char *const REP_LABEL[REP_COUNT] = { "", "repeat all", "repeat 1" };

static Repeat g_repeat;
static int    g_xfade;          /* crossfade (Now Playing settings), XFADE_MS long */
#define XFADE_MS 5000
static int    g_shuffle;

static const char *const MUSIC_EXTS[] = { "mp3", NULL };
static const char *const VIDEO_EXTS[] = { "mp4", "pmf", NULL };
static const char *const PIC_EXTS[]   = { "jpg", "jpeg", "png", "bmp", NULL };

/* PMC's "my tv": recorded shows. PMC had them synced from a Media Center PC; here they are
 * simply a folder of videos, browsed by series like My Videos. */
#define TV_ROOT "ms0:/TV"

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
typedef enum { AX_SONGS = 0, AX_ALBUMS, AX_ARTISTS, AX_GENRES, AX_PLAYLISTS, AX_NEW, AX_COUNT } Axis;
static const char *const AXIS_LABEL[AX_COUNT] = { "songs", "albums", "artists", "genres", "playlists", "new" };

/* PMC's Portable Playlist: the on-device playlist songs are added to from the list (SQUARE). Kept
 * as an ordinary .m3u8 so a PC can read it too, and always listed first under "playlists". */
#define PORTABLE_PATH "ms0:/MUSIC/Portable Playlist.m3u8"
static const char *const PLAYLIST_EXTS[] = { "m3u", "m3u8", NULL };

/* One line of feedback along the bottom-left for a couple of seconds (PMC's own wording). */
static char g_toast[96];
static int  g_toast_frames;
static void toast(const char *msg) { snprintf(g_toast, sizeof(g_toast), "%s", msg); g_toast_frames = 150; }
static int  confirm(const char *line1, const char *line2);   /* defined with the settings screens */

/* Settings -> Layout. PMC 16:9: PMC's layout reflowed to fill the widescreen at PMC's own sizes.
 * PMC 4:3: PMC's 320x240 exactly, scaled to the PSP's height between black bars. Classic:
 * Neptune's original wide screens. g_layout11 is "one of the PMC layouts". */
enum { LAYOUT_PMC169 = 0, LAYOUT_PMC43, LAYOUT_CLASSIC, LAYOUT_COUNT };
static const char *const LAYOUT_LBL[LAYOUT_COUNT] = { "PMC 16:9", "PMC 4:3", "classic" };
static int g_layout_mode = LAYOUT_PMC169;
static int g_layout11 = 1;
/* PMC Now Playing view (0 Song .. 4 Simple, see the 1:1 section) and its Settings-view cursor. */
static int g_npview;
static int g_npset_sel;
#define NPVIEW_COUNT 6
/* View 5: Windows Media Player 8's visualizations (wmpvis.c), full screen. The preset name and the
 * song show for a few seconds after a change (g_frame stamps). */
static unsigned int g_viz_name_until, g_viz_info_until;
static int g_viz_clk_cpu, g_viz_clk_bus;   /* the clock to go back to; 0 = not raised */
static unsigned int g_viz_last_us;
#define NPSET_ROWS 4
/* Set for the frame when Now Playing began from the composed background + full-size art (see
 * np_compose11); the view then draws only text and bars over it. */
static int g_np_composed;
static int np_compose11(const char *path);
/* The PMC canvas: screen x of PMC's x=0, and the width beyond PMC's 320 (see the 1:1 section). */
static float g_ox11 = 0.0f;
static float g_dw11 = 480.0f / (272.0f / 240.0f) - 320.0f;
static void layout_apply(void);
static void draw_start11(int sel);
static void draw_settings11(int sel);
static void draw_nowplaying11(const char *path, const KiTags *tg, int listno);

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

/* PMC's UI sounds ride on the input helpers, so every screen clicks the same way without each
 * one asking: X is "select", the d-pad, O and the triggers are "move". pk_sound is a no-op with
 * no theme pack, with sounds switched off, and while a video plays (pk_mute). */
static void click_for(unsigned int mask)
{
    if (mask & PSP_CTRL_CROSS) pk_sound(PK_SND_SELECT);
    else if (mask & (PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT |
                     PSP_CTRL_CIRCLE | PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER))
        pk_sound(PK_SND_MOVE);
}

/* A press is used once. Every screen keeps its own g_prev and writes it back at the end of its
 * frame, so when a screen closed on O the screen underneath, whose g_prev still held the frame
 * before, saw the same held O as a fresh press and closed too: one O backed out two screens.
 * Each button's press is remembered with the frame (power_hook counts them) that used it; until
 * the button is let go it is no longer a press on any later frame. Within one frame the same
 * press can still be asked about twice. */
static unsigned int g_frame;
static unsigned int g_used, g_used_at[32];

static int pressed(unsigned int now, unsigned int mask)
{
    g_used &= g_pad_now;                            /* let go: fresh again */
    int p = (now & mask) && !(g_prev & mask);
    if (!p) return 0;
    for (int i = 0; i < 32; i++)
        if ((mask >> i & 1) && (g_used >> i & 1) && g_used_at[i] != g_frame) return 0;
    for (int i = 0; i < 32; i++)
        if ((now & mask) >> i & 1) { g_used |= 1u << i; g_used_at[i] = g_frame; }
    click_for(mask);
    return 1;
}

/* Autorepeat, or 690 videos is 690 presses. ~0.3s before it runs, then every 4th frame. */
static int repeated(unsigned int now, unsigned int mask)
{
    if (pressed(now, mask)) return 1;
    if (!(now & mask)) return 0;
    int r = g_held_frames > 18 && (g_held_frames % 4) == 0;
    if (r) click_for(mask);
    return r;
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
#define ST_BASE_I 264

static void draw_status(void)
{
    int bx = 440, by = 254, bw = 20, bh = 11;

    int pct = scePowerGetBatteryLifePercent();
    int chg = scePowerIsBatteryCharging();
    int pct_ok = (pct >= 0 && pct <= 100);

    /* With the PMC theme: its own white battery (four levels, a charging row beneath) and, while
     * music plays, its play/pause glyph beside it. The text then ends left of both. */
    int tx_right = bx - 8;
    {
        int lvl = !pct_ok ? 0 : pct >= 67 ? 3 : pct >= 34 ? 2 : pct >= 10 ? 1 : 0;
        if (pk_cell(PK_BATT_WHITE, 4, 2, (chg > 0 ? 4 : 0) + lvl, 452, ST_BASE_I - 18))
        {
            tx_right = 444;
            KiPlayState ps = ki_audio_state();
            if (ps != KI_STOPPED &&
                pk_cell(PK_STATE_WHITE, 3, 1, ps == KI_PAUSED ? 1 : 0, 430, ST_BASE_I - 14))
                tx_right = 424;
        }
        else battery_icon(bx, by, bw, bh, pct, chg, PMC_SUB);
    }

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
    ui_text_ex((float)tx_right - w, ST_BASE, PMC_SUB, PMC_SZ_SUB, 0.0f, line);

    if (g_toast_frames > 0)
    {
        g_toast_frames--;
        ui_text_clip(16.0f, ST_BASE, (float)tx_right - w - 32.0f, PMC_BODY, PMC_SZ_SUB, g_toast);
    }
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
#define ROW_TV         98   /* PMC's "my tv": recorded shows, browsed like videos from TV_ROOT */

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
    /* PMC's own order puts "my tv" first (the photographs); the wide layout keeps it last. */
    if (g_layout11) { g_start[i].my = "my"; g_start[i].noun = "tv"; g_start[i].kind = ROW_TV; i++; }
    g_start[i].my = "my";  g_start[i].noun = "music";    g_start[i].kind = CAT_MUSIC;    i++;
    g_start[i].my = "my";  g_start[i].noun = "pictures"; g_start[i].kind = CAT_PICTURES; i++;
    g_start[i].my = "my";  g_start[i].noun = "videos";   g_start[i].kind = CAT_VIDEOS;   i++;
    if (!g_layout11) { g_start[i].my = "my"; g_start[i].noun = "tv"; g_start[i].kind = ROW_TV; i++; }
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
    if (g_layout11) { draw_start11(sel); return; }
    pmc_bg();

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

    /* The theme's own start-screen bar is rounded at both ends; its caps stay native width. */
    if (!pk_img(PK_GEL_TIGHT, (int)a_sx, (int)a_sy - GEL_RISE, (int)a_sw, GEL_H, 4, 4))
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

/* The video browser serves both "my videos" and "my tv"; this is the word on its watermark. */
static const char *g_videos_word = "videos";

static const char *cat_word(Cat c)
{
    /* Singular "picture" is what the photo shows. Not a typo of mine — theirs. */
    switch (c) {
        case CAT_MUSIC:    return "music";
        case CAT_PICTURES: return "picture";
        case CAT_VIDEOS:   return g_videos_word;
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
    pmc_band(48);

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
static const char *const PIC_ACTIONS[]   = { "play slide show", NULL };   /* PMC's string 29445 */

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

    {
        int gy = (int)((float)ROW_Y0 + a_gel_row * ROW_DY - a_scroll) - GEL_RISE;
        if (!pk_img(PK_GEL_LIST, 0, gy, 480, GEL_H + 12, 1, 8))
            ui_rect(0, gy, 480, GEL_H + 12, PMC_GEL);
    }

    int first = (int)(a_scroll / ROW_DY) - 1;
    if (first < 0) first = 0;
    return first;
}

/* The album / artist list: one row per group, its UCS-2 name over a track count. Shares the
 * chrome and the scroll with draw_browse; only the rows differ — groups have no tags, no number,
 * no second filesystem line, just the name and how many tracks are inside. */
static void draw_group_browse11(Cat cat, const char *pivot, Group *g, int n, int cur);

static void draw_group_browse(Cat cat, const char *pivot, Group *g, int n, int cur)
{
    if (g_layout11) { draw_group_browse11(cat, pivot, g, n, cur); return; }
    pmc_bg();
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

static void draw_browse11(Cat cat, const char *pivot, KiList *L, int *order, int n, int cur,
                          KiTags *tags, const char *const *actions);

static void draw_browse(Cat cat, const char *pivot, KiList *L, int *order, int n, int cur,
                        KiTags *tags, int numbered, const char *const *actions)
{
    if (g_layout11) { draw_browse11(cat, pivot, L, order, n, cur, tags, actions); return; }
    pmc_bg();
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
static void draw_group_level2_11(const Group *g, int gi, int n, int cur, int *order, int count, KiTags *tags);

static void draw_group_level2(const Group *g, int gi, int n, int cur,
                              int *order, int count, KiTags *tags)
{
    if (g_layout11) { draw_group_level2_11(g, gi, n, cur, order, count, tags); return; }
    pmc_bg();
    watermark("music", 436, PMC_WM, PMC_SZ_WM);

    pmc_band(48);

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

/* Whether Now Playing shows the theme's default art for a song without a cover. */
static int np_default_art(void) { return !ki_art_have() && !g_viz_on && pk_noart() != NULL; }

static void draw_nowplaying(const char *path, const KiTags *tg, int listno)
{
    if (g_layout11) { draw_nowplaying11(path, tg, listno); return; }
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
    else if (np_default_art())
    {
        /* PMC's own stand-in for a song with no cover: the headphones. Only with the theme on
         * and Effects off — with Effects on, the visualiser keeps this space as before. */
        ui_rect(ART_X - 2, ART_Y - 2, ART_SZ + 4, ART_SZ + 4, PMC_TITLE);
        ki_art_draw_rgba(pk_noart(), ART_X, ART_Y, ART_SZ);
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
    float title_y = (ki_art_have() || np_default_art()) ? 190.0f : 110.0f;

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
/* 333 MHz while a visualization runs (it paints every pixel of every frame on this CPU, like a
 * film does); back to what it was afterwards. */
static void viz_clock(int on)
{
    if (on && !g_viz_clk_cpu)
    {
        g_viz_clk_cpu = scePowerGetCpuClockFrequencyInt();
        g_viz_clk_bus = scePowerGetBusClockFrequencyInt();
        if (g_viz_clk_cpu < 333) scePowerSetClockFrequency(333, 333, 166);
    }
    else if (!on && g_viz_clk_cpu)
    {
        if (g_viz_clk_cpu < 333) scePowerSetClockFrequency(g_viz_clk_cpu, g_viz_clk_cpu, g_viz_clk_bus);
        g_viz_clk_cpu = 0;
    }
}

static void now_playing_loop(void)
{
    if (g_qn <= 0) return;
    if (g_qat < 0 || g_qat >= g_qn) g_qat = 0;
    fade_begin();

    /* The X that started this track is usually still held on the first frame here. Seed g_prev
     * with what is down now, or that press reads as a fresh one and pauses the song at once. */
    {
        SceCtrlData p0;
        sceCtrlReadBufferPositive(&p0, 1);
        g_prev = p0.Buttons;
    }

    for (;;)
    {
        SceCtrlData p2;
        sceCtrlReadBufferPositive(&p2, 1);
        unsigned int nb = p2.Buttons;

        g_np_composed = g_layout11 && np_compose11(g_q[g_qat].path);
        if (!g_np_composed) ui_begin(PMC_NP_BOT);
        draw_nowplaying(g_q[g_qat].path, &g_q[g_qat].tags, g_qat + 1);
        g_np_composed = 0;
        fade_draw();
        ui_end();

        /* The queue advances in queue_tick (run from the frame hook), so music carries on to
         * the next song on every screen, not only this one. */

        /* Triangle: PMC's view switch, through its five Now Playing views (PMC layout only). */
        if (g_layout11 && pressed(nb, PSP_CTRL_TRIANGLE))
        {
            g_npview = (g_npview + 1) % NPVIEW_COUNT;
            if (g_npview == 5) g_viz_name_until = g_frame + 180;
            fade_begin();
        }
        viz_clock(g_layout11 && g_npview == 5);

        /* The visualization view: up/down step through WMP's list, SELECT jumps to the next
         * collection. The name shows for three seconds, the song for four after any press. */
        if (g_layout11 && g_npview == 5)
        {
            int v = wv_current(), n = wv_count(), moved = 0;
            if (repeated(nb, PSP_CTRL_DOWN))  { v = (v + 1) % n; moved = 1; }
            if (repeated(nb, PSP_CTRL_UP))    { v = (v + n - 1) % n; moved = 1; }
            if (pressed(nb, PSP_CTRL_SELECT)) { v = wv_next_collection(v); moved = 1; }
            if (moved) { wv_select(v); g_viz_name_until = g_frame + 180; }
            if (nb && nb != g_prev) g_viz_info_until = g_frame + 240;
        }

        /* In the Settings view the list has the d-pad and X: shuffle play, repeat play, equalizer. */
        int npset = g_layout11 && g_npview == 3;
        if (npset)
        {
            if (repeated(nb, PSP_CTRL_DOWN) && g_npset_sel < NPSET_ROWS - 1) g_npset_sel++;
            if (repeated(nb, PSP_CTRL_UP) && g_npset_sel > 0) g_npset_sel--;
            if (pressed(nb, PSP_CTRL_CROSS))
            {
                if (g_npset_sel == 0)
                {
                    /* shuffle the rest of the queue (the playing track stays where it is) */
                    g_shuffle = !g_shuffle;
                    if (g_shuffle)
                        for (int i = g_qn - 1; i > g_qat + 1; i--)
                        {
                            int j = g_qat + 1 + rand() % (i - g_qat);
                            NpTrack tmp = g_q[i]; g_q[i] = g_q[j]; g_q[j] = tmp;
                        }
                }
                else if (g_npset_sel == 1) g_repeat = (g_repeat == REP_OFF) ? REP_ALL : REP_OFF;
                else if (g_npset_sel == 2) { g_eq_sel = (g_eq_sel + 1) % KI_EQ_COUNT; ki_audio_set_eq(g_eq_sel); }
                else g_xfade = !g_xfade;
            }
        }

        /* X toggles pause — except at the end of the queue, where playback has stopped and there
         * is nothing to un-pause, so it replays the current track instead. */
        if (!npset && pressed(nb, PSP_CTRL_CROSS))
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

    viz_clock(0);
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
    "Hide duplicates", "Theme", "Backlight", "Auto power off", "About contents", "Layout",
    "Visualization", NULL,
};
/* More rows than fit since the PMC settings joined, so the list scrolls: SET_VIS rows at a 26px
 * pitch from 72, the window following the cursor. */
#define SET_Y0 72
#define SET_DY 26
#define SET_VIS 7
#define SET_THEME     7
#define SET_BACKLIGHT 8
#define SET_AUTOOFF   9
#define SET_ABOUT     10
#define SET_LAYOUT    11
#define SET_VISUAL    12   /* WMP 8's visualizations: X moves to the next collection */
static int g_set_top;

/* PMC's power settings. Backlight: 0 = whatever the PSP's own settings say, 1 = always on.
 * Auto power off: minutes of no input and nothing playing before the PSP is put to sleep. */
static int g_backlight_on;
static int g_autooff_sel;
static volatile int g_in_video;   /* a film is playing: keep the screen awake, never sleep */
static const int AUTOOFF_MIN[4] = { 0, 5, 10, 30 };
static const char *const AUTOOFF_LBL[4] = { "never", "5 minutes", "10 minutes", "30 minutes" };

/* A small up (up=1) or down triangle from one-pixel rows; ui_arrow only points sideways. */
static void vtri(int cx, int cy, int half, int up, unsigned int col)
{
    for (int k = 0; k <= half; k++)
        ui_rect(cx - k, up ? cy - half + k : cy + half - k, 2 * k + 1, 1, col);
}

/* The Theme row's value. Cycles PMC -> PMC without sounds -> Neptune's own drawing. */
static const char *theme_label(void)
{
    if (!pk_present()) return "Neptune (no PMC pack)";
    if (!pk_on())      return "Neptune";
    return pk_sounds_on() ? "PMC" : "PMC, no sounds";
}

/* Re-points the frame background at the theme's picture (or none) after the theme changes. */
static void theme_apply(void);

/* Switches layout: the canvas the PMC screens draw on, and the background that goes with it. */
static void layout_apply(void)
{
    g_layout11 = (g_layout_mode != LAYOUT_CLASSIC);
    if (g_layout_mode == LAYOUT_PMC43) { g_ox11 = 58.5f; g_dw11 = 0.0f; }
    else                               { g_ox11 = 0.0f;  g_dw11 = 480.0f / (272.0f / 240.0f) - 320.0f; }
    theme_apply();
}

static void theme_apply(void)
{
    ui_set_backdrop(g_layout_mode == LAYOUT_PMC43 ? pk_backdrop11() : pk_backdrop(), PMC_BG_BOT);
}
#define SET_EQ      0
#define SET_DISPLAY 1
#define SET_EFFECTS 2
#define SET_INTL    3
#define SET_RESTORE 4
#define SET_INFO  5
#define SET_DEDUP 6

static void draw_settings(int sel)
{
    if (g_layout11) { draw_settings11(sel); return; }
    pmc_bg();
    watermark("settings", 436, PMC_WM, PMC_SZ_WM);

    /* Title in a blue DARKER than the background, not white. The inversion is deliberate. */
    ui_text_ex(16.0f, 34.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "Settings");


    /* FULL WIDTH here, unlike the start screen's tight bar. The photo is unambiguous: the green
     * runs edge to edge. Tight gels are for the start screen; lists get the whole row. I had this
     * backwards and it was only ever a guess. */
    int nrows = 0;
    while (SETTINGS[nrows]) nrows++;
    if (sel < g_set_top) g_set_top = sel;
    if (sel >= g_set_top + SET_VIS) g_set_top = sel - SET_VIS + 1;

    a_sy = ease(a_sy, (float)(SET_Y0 + (sel - g_set_top) * SET_DY), EASE_SNAP);
    if (!pk_img(PK_GEL_LIST, 0, (int)a_sy - GEL_RISE, 480, GEL_H, 1, 8))
        ui_rect(0, (int)a_sy - GEL_RISE, 480, GEL_H, PMC_GEL);

    /* More above / below: small arrows at the left margin, in the title blue. */
    if (g_set_top > 0)
        vtri(20, SET_Y0 - 22, 5, 1, PMC_TITLE);
    if (g_set_top + SET_VIS < nrows)
        vtri(20, SET_Y0 + (SET_VIS - 1) * SET_DY + 12, 5, 0, PMC_TITLE);

    for (int i = g_set_top; SETTINGS[i] && i < g_set_top + SET_VIS; i++)
    {
        float y = (float)(SET_Y0 + (i - g_set_top) * SET_DY);
        ui_text_ex(40.0f, y, PMC_BODY, PMC_SZ_ROW, 0.0f, SETTINGS[i]);

        /* Every entry that does something shows its current value on the right. X cycles/toggles it. */
        const char *val = NULL;

        char vbuf[16], vvis[96];
        if      (i == SET_EQ)      val = ki_eq_name(g_eq_sel);
        else if (i == SET_VISUAL)  { snprintf(vvis, sizeof(vvis), "%s: %s", wv_collection(wv_current()), wv_name(wv_current())); val = vvis; }
        else if (i == SET_EFFECTS) val = g_viz_on ? "on" : "off";
        else if (i == SET_INTL)    val = g_clock24 ? "24-hour" : "12-hour";
        else if (i == SET_DISPLAY) { snprintf(vbuf, sizeof(vbuf), g_bright ? "dim %d" : "full", g_bright); val = vbuf; }
        else if (i == SET_THEME)   val = theme_label();
        else if (i == SET_BACKLIGHT) val = g_backlight_on ? "always on" : "PSP setting";
        else if (i == SET_AUTOOFF) val = AUTOOFF_LBL[g_autooff_sel];
        else if (i == SET_LAYOUT)  val = LAYOUT_LBL[g_layout_mode];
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


/* ==== PMC 1:1 layout ==============================================================================
 *
 * The same screens, drawn in Portable Media Center's own 320x240 coordinates and scaled by 272/240
 * into the middle of the PSP's 480x272, black either side. Every number below is PMC's, from the
 * theme's METRICS and DRAWMODE tables (reference/pmc/README.md) or, where those do not say, from
 * docs/pmc-reference.md's photographs:
 *
 *   header band     0..35            list            x 0..270, y 40..240
 *   single row      19               double row      38 (32px icon at x 18, text at x 56)
 *   watermark strip x 280..320       selection bar   the theme's 265x19 bitmap
 *   start entries   Segoe Light 18, 19 apart, PMC's rounded 93x18 bar
 *   pivot           Segoe Light 21 dark blue, neighbours Segoe Light 13
 *   rows            Tahoma 9 bold over Tahoma 9
 *   Now Playing     art 140 at (18,38), number Segoe Light 60 right at 270 / 144, title at
 *                   (18,208), progress x 18..242 y 221..228, time right at 285 / 229, play icon
 *                   at (288,217), battery at (306,214)
 *
 * Without the theme pack the shapes are the same and the firmware font stands in for PMC's. */

#define S11  (272.0f / 240.0f)
/* The canvas. PMC 4:3: PMC's own 320 wide, pillarboxed (origin 58.5 on screen). PMC 16:9: the
 * same scale but 480/S11 = 423.5 wide, so the screen is filled the way Microsoft's own ports
 * reflowed PMC for other screens (the Gigabeat S firmware carries 320x240 and 240x320 themes):
 * sizes never change, left-anchored elements stay put, right-anchored ones follow the right edge,
 * centred ones the centre, and bands, lists and bars stretch. DW11 is the extra width. */
#define DW11 g_dw11
#define W11  (320.0f + g_dw11)
#define OX11 g_ox11
static int   X11(float x)  { return (int)(OX11 + x * S11 + 0.5f); }
static int   Y11(float y)  { return (int)(y * S11 + 0.5f); }
static float XF11(float x) { return OX11 + x * S11; }
static float YF11(float y) { return y * S11; }
static int   L11(float l)  { return (int)(l * S11 + 0.5f); }

static void r11(float x, float y, float w, float h, unsigned int col)
{
    int x0 = X11(x), y0 = Y11(y), x1 = X11(x + w), y1 = Y11(y + h);
    if (x1 > x0 && y1 > y0) ui_rect(x0, y0, x1 - x0, y1 - y0, col);
}

static void clip11(float x, float y, float w, float h)
{
    ui_clip(X11(x), Y11(y), X11(x + w) - X11(x), Y11(y + h) - Y11(y));
}

/* The firmware font's size that matches a PMC face's x-height (intraFont 1.0 measures ~6.5px). */
static float isize11(int key)
{
    int px = pk_face_px(key);
    float em = px > 0 ? (float)px : (float)(key >= 6000 ? 9 : key - 5000) * S11;
    return em * (key >= 6000 ? 0.545f : 0.5f) / 6.5f;
}

static float w11(int key, const char *s)
{
    float w;
    if (pk_width_key(key, s, &w)) return w / S11;
    return ui_width(s, isize11(key)) / S11;
}

static int ulen11(const unsigned short *u) { int n = 0; while (u[n]) n++; return n; }

static float wu11(int key, const unsigned short *u)
{
    float w;
    if (pk_width_key_u(key, u, ulen11(u), &w)) return w / S11;
    return ui_width_ucs2(u, isize11(key)) / S11;
}

/* align: 0 left, 1 right, 2 centre on x. y is the baseline. */
static void t11(int key, float x, float y, unsigned int col, int align, const char *s)
{
    if (align) { float w = w11(key, s); x -= (align == 1) ? w : w * 0.5f; }
    if (!pk_text_key(key, XF11(x), YF11(y), col, 0.0f, s, NULL))
        ui_text_ex(XF11(x), YF11(y), col, isize11(key), 0.0f, s);
}

/* UCS-2 text cut to maxw (PMC units) with "...": PMC's face when every character is ASCII,
 * otherwise the firmware font (which also covers Japanese) and its own clipping. */
static void tcu11(int key, float x, float y, float maxw, unsigned int col, const unsigned short *u)
{
    int n = ulen11(u);
    float w;
    if (!pk_width_key_u(key, u, n, &w))
    {
        ui_text_clip_ucs2(XF11(x), YF11(y), maxw * S11, col, isize11(key), u);
        return;
    }
    if (w <= maxw * S11) { pk_text_key_u(key, XF11(x), YF11(y), col, u, n, NULL); return; }
    float dots = 0.0f;
    pk_width_key(key, "...", &dots);
    int lo = 0, hi = n;                           /* longest prefix that fits with the dots */
    while (lo < hi)
    {
        int mid = (lo + hi + 1) / 2;
        float ww = 0.0f;
        pk_width_key_u(key, u, mid, &ww);
        if (ww + dots <= maxw * S11) lo = mid; else hi = mid - 1;
    }
    unsigned short buf[KI_PATH_MAX + 4];
    if (lo > KI_PATH_MAX) lo = KI_PATH_MAX;
    for (int i = 0; i < lo; i++) buf[i] = u[i];
    buf[lo] = buf[lo + 1] = buf[lo + 2] = '.';
    pk_text_key_u(key, XF11(x), YF11(y), col, buf, lo + 3, NULL);
}

/* The same for Shift-JIS strings (file names): converted, then as above. */
static void tc11(int key, float x, float y, float maxw, unsigned int col, const char *s)
{
    unsigned short u[KI_PATH_MAX];
    int bad = 0;
    ki_cp932_to_ucs2(s, u, KI_PATH_MAX, &bad);
    tcu11(key, x, y, maxw, col, u);
}

static void arrow11(float x, float y, int dir, unsigned int col)
{
    ui_arrow(X11(x), Y11(y), L11(4), dir, col);
}

/* Black bars, then the PMC background in the 4:3 middle — unless the frame already started from
 * the theme's own picture (which carries the bars too). */
static void bg11(void)
{
    if (ui_backdrop_on()) return;
    ui_rect(0, 0, 480, 272, 0xFF000000);
    ui_rect_grad4(X11(0), 0, X11(W11) - X11(0), 272, PMC_BG_TL, PMC_BG_TR, PMC_BG_BL, PMC_BG_BR);
}

/* The rotated word: the right-hand strip (x 280..320) on browse screens, or "start" on the left
 * of the start screen. Reads bottom to top, as the photographs show. */
static void wm11(const char *word, float baseline_x, float centre_y, unsigned int col)
{
    float w = w11(PK_SEGOE(39), word);
    float y = centre_y + w * 0.5f;
    if (!pk_text_key(PK_SEGOE(39), XF11(baseline_x), YF11(y), col, -90.0f, word, NULL))
        ui_text_ex(XF11(baseline_x), YF11(y), col, isize11(PK_SEGOE(39)), -90.0f, word);
}

/* Bottom right: PMC's play-state glyph and battery. `light` picks the blue icons for Now Playing's
 * pale background; the time (Now Playing only) is drawn by its screen, right-aligned at 285. */
static void status11(int light)
{
    int pct = scePowerGetBatteryLifePercent();
    int chg = scePowerIsBatteryCharging();
    int ok = (pct >= 0 && pct <= 100);
    int lvl = !ok ? 0 : pct >= 67 ? 3 : pct >= 34 ? 2 : pct >= 10 ? 1 : 0;
    if (!pk_cell_sz(light ? 21 : PK_BATT_WHITE, 4, 2, (chg > 0 ? 4 : 0) + lvl,
                    X11(306 + DW11), Y11(214), L11(13), L11(20)))
        battery_icon(X11(304 + DW11), Y11(220), 20, 11, pct, chg, light ? PMC_TITLE : PMC_SUB);

    KiPlayState ps = ki_audio_state();
    if (ps != KI_STOPPED)
        pk_cell_sz(light ? 10 : PK_STATE_WHITE, 3, 1, ps == KI_PAUSED ? 1 : 0,
                   X11(288 + DW11), Y11(217), L11(15), L11(15));

    if (g_toast_frames > 0)
    {
        g_toast_frames--;
        unsigned short u[96];
        int bad = 0;
        ki_cp932_to_ucs2(g_toast, u, 96, &bad);
        r11(0, 214, 284 + DW11, 22, 0xA0000000);
        tcu11(PK_TAHOMA_B, 8, 229, 270 + DW11, PMC_BODY, u);
    }
}

/* ---- start ------------------------------------------------------------------------------------ */

static float b_sy, b_sx, b_sw;   /* the start bar, eased, in PMC units */

static void draw_start11(int sel)
{
    /* From PMC's own start-screen code (pmcshell.exe 0x1e41c / 0x1d998, see
     * reference/pmc/README.md): the menu is a list box in METRICS rectangle 28 = (63,69)-(196,165)
     * with its row height set to METRICS[22] = 19, five rows filling it; "start" is the window's
     * text drawn in rectangle 32 = (37,15)-(64,205) in font 5200 (Segoe Light 39), colour 130.
     * A sixth row ("now playing") grows the list upward rather than off its box. In the 16:9
     * layout the whole composition moves with the centre. */
    bg11();
    const float dx = DW11 * 0.5f, dy = 19.0f;
    float top0 = 69.0f - (float)((g_start_n > 5 ? g_start_n - 5 : 0) * 19);
    float my_w = w11(PK_SEGOE(18), "my");
    float my_x = 63.0f + dx + 4.0f;
    float noun_x = my_x + my_w + 5.0f;

    /* "start", rotated, centred along rectangle 32; baseline near the rectangle's right edge so
     * the glyph tops face left as the photographs show. */
    wm11("start", 60.0f + dx, 110.0f, PMC_WM_START);

    float gx = (g_start[sel].my ? my_x : noun_x) - 4.0f;
    float gw = (noun_x - gx) + w11(PK_SEGOE(18), g_start[sel].noun) + 4.0f;
    float gy = top0 + (float)sel * dy + 0.5f;
    if (b_sw <= 0.0f) { b_sx = gx; b_sy = gy; b_sw = gw; }
    b_sx = ease(b_sx, gx, EASE_SNAP);
    b_sy = ease(b_sy, gy, EASE_SNAP);
    b_sw = ease(b_sw, gw, EASE_SNAP);
    if (!pk_img(PK_GEL_TIGHT, X11(b_sx), Y11(b_sy), L11(b_sw), L11(18), 4, 4))
        r11(b_sx, b_sy, b_sw, 18, PMC_GEL);

    for (int i = 0; i < g_start_n; i++)
    {
        float y = top0 + (float)i * dy + 15.0f;     /* baseline inside the 19px row */
        if (g_start[i].my)
            t11(PK_SEGOE(18), my_x, y, (i == sel) ? PMC_BODY : PMC_SUB, 0, g_start[i].my);
        t11(PK_SEGOE(18), noun_x, y, PMC_BODY, 0, g_start[i].noun);
    }
    status11(0);
}

/* ---- the pivot strip ------------------------------------------------------------------------ */

static void band11(void)
{
    ui_rect_grad4(X11(0), 0, X11(W11) - X11(0), Y11(35), PMC_BAND_L, PMC_BAND_R, PMC_BAND_L, PMC_BAND_R);
}

static void pivot11(const char *label, const char *nl, const char *nr)
{
    band11();
    clip11(0, 0, W11, 35);
    float w = w11(PK_SEGOE(21), label), x = W11 * 0.5f - w * 0.5f, base = 27.0f;
    unsigned int dim = ui_fade(PMC_TITLE, 0.45f);
    if (nl) t11(PK_SEGOE(13), x - 18.0f, base, dim, 1, nl);
    if (nr) t11(PK_SEGOE(13), x + w + 18.0f, base, dim, 0, nr);
    t11(PK_SEGOE(21), x, base, PMC_TITLE, 0, label);
    arrow11(x - 8.0f, base - 7.0f, -1, PMC_TITLE);
    arrow11(x + w + 8.0f, base - 7.0f, +1, PMC_TITLE);
    ui_clip(0, 0, 480, 272);
}

static void pivotu11(const unsigned short *label, const unsigned short *nl, const unsigned short *nr)
{
    band11();
    clip11(0, 0, W11, 35);
    float w = wu11(PK_SEGOE(21), label);
    if (w > 220.0f) w = 220.0f;
    float x = W11 * 0.5f - w * 0.5f, base = 27.0f;
    unsigned int dim = ui_fade(PMC_TITLE, 0.45f);
    if (nl) { float wl = wu11(PK_SEGOE(13), nl); tcu11(PK_SEGOE(13), x - 18.0f - wl, base, wl, dim, nl); }
    if (nr) tcu11(PK_SEGOE(13), x + w + 18.0f, base, 200.0f, dim, nr);
    tcu11(PK_SEGOE(21), x, base, 220.0f, PMC_TITLE, label);
    if (nl) arrow11(x - 8.0f, base - 7.0f, -1, PMC_TITLE);
    if (nr) arrow11(x + w + 8.0f, base - 7.0f, +1, PMC_TITLE);
    ui_clip(0, 0, 480, 272);
}

/* ---- lists ------------------------------------------------------------------------------------ */

static float a11_scroll, a11_gel;

/* Offset of row i from the list top: action rows are single (19), content rows `h` high. */
static float rowoff11(int i, int na, int h) { return i < na ? (float)(i * 19) : (float)(na * 19 + (i - na) * h); }

/* Scroll, clip and selection bar for a list of `total` rows; returns the first row to draw. */
static int frame11(int total, int na, int h, int cur, float width)
{
    float top = rowoff11(cur, na, h), bot = top + (float)(cur < na ? 19 : h);
    float target = a11_scroll;
    if (top < target) target = top;
    if (bot > target + 200.0f) target = bot - 200.0f;
    float maxs = rowoff11(total, na, h) - 200.0f;
    if (target > maxs) target = maxs;
    if (target < 0.0f) target = 0.0f;
    a11_scroll = ease(a11_scroll, target, EASE_SNAP);
    a11_gel = ease(a11_gel, 40.0f + top - a11_scroll, EASE_SNAP);

    clip11(0, 40, W11, 200);
    float gh = (float)(cur < na ? 19 : h);
    if (!pk_img(PK_GEL_LIST, X11(0), Y11(a11_gel), L11(width), L11(gh), 1, 8))
        r11(0, a11_gel, width, gh, PMC_GEL);

    int first = 0;
    while (first < total && rowoff11(first + 1, na, h) < a11_scroll) first++;
    return first;
}

static void nothing11(void)
{
    t11(PK_TAHOMA_B, 18, 60, PMC_BODY, 0, "No items available");
}

/* One row of a list. Double rows: optional 32px icon, title over second line. */
static void row2_11(float top, int icon, const unsigned short *a, const unsigned short *b)
{
    float tx = 18.0f;
    if (icon) { pk_img(icon, X11(18), Y11(top + 3), L11(32), L11(32), 0, 0); tx = 56.0f; }
    tcu11(PK_TAHOMA_B, tx, top + 17.0f, 266.0f + DW11 - tx, PMC_BODY, a);
    if (b) tcu11(PK_TAHOMA, tx, top + 32.0f, 266.0f + DW11 - tx, PMC_SUB, b);
}

static void action11(float top, const char *label)
{
    arrow11(22.0f, top + 10.0f, +1, PMC_BODY);
    t11(PK_TAHOMA_B, 32.0f, top + 14.0f, PMC_BODY, 0, label);
}

static void ascii16(unsigned short *d, int cap, const char *s)
{
    int bad = 0;
    ki_cp932_to_ucs2(s, d, cap, &bad);
}

/* PMC's message box (pmcshell 0x240fc, "PmcMessageBox"): a window in METRICS rectangle 86 =
 * (0,168)-(320,240) across the lower part of the screen. What mctrls.dll paints inside it is not
 * decoded; here it wears the header band's light blue with dark-blue text (#214C86 and the
 * shell's #1C4279), and the choices sit on the start screen's tight bar. */
static void msgbox11(const char *line1, const char *line2, const char *const *choices, int nch, int sel)
{
    ui_rect_grad4(X11(0), Y11(168), X11(W11) - X11(0), 272 - Y11(168),
                  PMC_BAND_L, PMC_BAND_R, PMC_BAND_L, PMC_BAND_R);
    r11(0, 168, W11, 1, PMC_TITLE);
    if (line1 && line1[0]) tc11(PK_TAHOMA_B, 18.0f, 186.0f, 284.0f + DW11, PMC_TITLE, line1);
    if (line2 && line2[0]) tc11(PK_TAHOMA, 18.0f, 201.0f, 284.0f + DW11, 0xFF79421Cu, line2);
    float x = 22.0f;
    for (int i = 0; i < nch; i++)
    {
        float w = w11(PK_SEGOE(18), choices[i]);
        if (i == sel && !pk_img(PK_GEL_TIGHT, X11(x - 4.0f), Y11(213.0f), L11(w + 8.0f), L11(18), 4, 4))
            r11(x - 4.0f, 213.0f, w + 8.0f, 18, PMC_GEL);
        t11(PK_SEGOE(18), x, 228.0f, i == sel ? PMC_BODY : PMC_TITLE, 0, choices[i]);
        x += w + 28.0f;
    }
}

/* Flat lists: songs (tags), videos, pictures. `single` gives PMC's one-line album-detail rows. */
static void rows11(KiList *L, int *order, int n, int cur, KiTags *tags,
                   const char *const *actions, int single, int folder_icon)
{
    int na = count_actions(actions), total = na + n, h = single ? 19 : 38;
    if (n == 0) { nothing11(); return; }
    int first = frame11(total, na, h, cur, 265.0f + DW11);
    for (int i = first; i < total; i++)
    {
        float top = 40.0f + rowoff11(i, na, h) - a11_scroll;
        if (top > 240.0f) break;
        if (i < na) { action11(top, actions[i]); continue; }

        int idx = order[i - na];
        const KiEntry *e = &L->items[idx];
        const KiTags *tg = tags ? &tags[idx] : NULL;
        unsigned short a[KI_PATH_MAX], b[KI_NAME_MAX];

        if (single)
        {
            char num[12];
            snprintf(num, sizeof(num), "%02d", i - na + 1);
            t11(PK_TAHOMA, 18.0f, top + 14.0f, PMC_SUB, 0, num);
            if (tg && tg->have && tg->title[0]) tcu11(PK_TAHOMA_B, 40.0f, top + 14.0f, 222.0f + DW11, PMC_BODY, tg->title);
            else { char t[KI_NAME_MAX]; stem(e->name, t, sizeof(t)); tc11(PK_TAHOMA_B, 40.0f, top + 14.0f, 222.0f + DW11, PMC_BODY, t); }
            continue;
        }
        if (tg && tg->have && tg->title[0])
        {
            if (tg->artist[0]) row2_11(top, PK_HEADPHONES, tg->title, tg->artist);
            else { ascii16(b, KI_NAME_MAX, "Unknown Artist"); row2_11(top, PK_HEADPHONES, tg->title, b); }
            continue;
        }
        char t[KI_NAME_MAX], s2[KI_NAME_MAX];
        if (e->is_dir_leaf) { snprintf(t, sizeof(t), "%s", e->name); snprintf(s2, sizeof(s2), "folder"); }
        else { stem(e->name, t, sizeof(t)); parent_name(e->path, s2, sizeof(s2)); }
        ascii16(a, KI_PATH_MAX, t);
        ascii16(b, KI_NAME_MAX, s2);
        row2_11(top, (e->is_dir_leaf && folder_icon) ? 8 : (tags ? PK_HEADPHONES : 0), a, b);
    }
    ui_clip(0, 0, 480, 272);
}

static void draw_browse11(Cat cat, const char *pivot, KiList *L, int *order, int n, int cur,
                          KiTags *tags, const char *const *actions)
{
    bg11();
    wm11(cat_word(cat), 310.0f + DW11, 121.0f, PMC_WM);
    pivot11(pivot, a_pivot_neigh_l, a_pivot_neigh_r);
    rows11(L, order, n, cur, tags, actions, 0, cat == CAT_VIDEOS);
    status11(0);
}

static void draw_group_browse11(Cat cat, const char *pivot, Group *g, int n, int cur)
{
    bg11();
    wm11(cat_word(cat), 310.0f + DW11, 121.0f, PMC_WM);
    pivot11(pivot, a_pivot_neigh_l, a_pivot_neigh_r);
    if (n == 0) nothing11();
    else
    {
        int first = frame11(n, 0, 38, cur, 265.0f + DW11);
        for (int i = first; i < n; i++)
        {
            float top = 40.0f + (float)(i * 38) - a11_scroll;
            if (top > 240.0f) break;
            char sub[24];
            unsigned short u[24];
            snprintf(sub, sizeof(sub), "%d %s", g[i].count, g[i].count == 1 ? "song" : "songs");
            ascii16(u, 24, sub);
            row2_11(top, PK_HEADPHONES, g[i].name, u);
        }
        ui_clip(0, 0, 480, 272);
    }
    status11(0);
}

static void draw_group_level2_11(const Group *g, int gi, int n, int cur, int *order, int count, KiTags *tags)
{
    bg11();
    wm11("music", 310.0f + DW11, 121.0f, PMC_WM);
    pivotu11(g[gi].name, gi > 0 ? g[gi - 1].name : NULL, gi + 1 < n ? g[gi + 1].name : NULL);
    rows11(&g_list, order, count, cur, tags, MUSIC_ACTIONS, 1, 0);
    status11(0);
}

/* ---- now playing ------------------------------------------------------------------------------ */

/* PMC's five music Now Playing views, each from its own class in pmcshell.exe (names are PMC's):
 *   0 Song        0x13620  art rect 52, big number DRAWMODE 103, title line rect 40 (font 5102 =
 *                          Segoe Light 13, two-tone, shadow colour 100), top line rect 44 (font
 *                          5101 = Tahoma 9 bold), progress rect 56 in colours 110/111
 *   1 Big Album   0x13dc0  art fills rect 36 (0,0)-(240,240), number DRAWMODE 101 top right
 *   2 Track List  0x13e98  art at rect 48 (-120,0)-(120,240), half off-screen; the queue in rect
 *                          69, rows METRICS[98] = 22, Tahoma 9 bold, the playing row on bitmap 112
 *                          with play/pause glyph 116/117 and its elapsed time
 *   3 Settings    0x13fb8  art at rect 48; rect 73; a check list from rect 77 down, rows
 *                          METRICS[221] = 24, font 5400, colours 200/210 (PMC's rows: shuffle
 *                          play, repeat play, equalizer, crossfade - PMC's strings 33024-33028)
 *   4 Simple      0x13cf0  no art: title line rect 133, progress rect 60, bottom line rect 137
 * Triangle cycles them, as PMC's view switch did. What is NOT decoded: how PMC colours the
 * Now Playing background from the art; np_tint mixes the cover's average colour into it. */

static void np_art11(float x, float y, float sz)
{
    if (g_np_composed) return;               /* already painted at full resolution */
    if (ki_art_have())   ki_art_draw(X11(x), Y11(y), L11(sz));
    else if (pk_noart()) ki_art_draw_rgba(pk_noart(), X11(x), Y11(y), L11(sz));
    else                 r11(x, y, sz, sz, 0xFF5A6E8C);
}

/* A line in two colours: `a` then `b`, optional shadow (PMC's PmcStatic two-tone text). */
static void np_line11(int key, float x, float y, float maxw, unsigned int ca, const unsigned short *a,
                      unsigned int cb, const unsigned short *b, int shadow)
{
    float wa = a ? wu11(key, a) : 0.0f;
    if (wa > maxw) wa = maxw;
    if (shadow)
    {
        if (a) tcu11(key, x + 0.9f, y + 0.9f, maxw, 0xA0373737, a);
        if (b) tcu11(key, x + wa + 0.9f, y + 0.9f, maxw - wa, 0xA0373737, b);
    }
    if (a) tcu11(key, x, y, maxw, ca, a);
    if (b && maxw - wa > 8.0f) tcu11(key, x + wa, y, maxw - wa, cb, b);
}

static void np_progress11(float x, float y, float w)
{
    int pos = ki_audio_position_ms(), dur = ki_audio_duration_ms();
    float target = (dur > 0) ? (float)pos / (float)dur : 0.0f;
    if (target > 1.0f) target = 1.0f;
    a_prog = a_prog + (target - a_prog) * 0.2f;
    r11(x, y, w, 7, 0xFF484848);                     /* colour 111, the trough */
    r11(x, y, w * a_prog, 7, 0xFF686868);             /* colour 110, the bar */
}

static void np_time11(void)
{
    char t[16];
    fmt_time(ki_audio_position_ms(), t, sizeof(t));
    t11(PK_TAHOMA_B, 285.0f + DW11, 229.0f, PMC_TITLE, 1, t);   /* DRAWMODE 102 */
}

/* "artist: album" as UCS-2, into a and b (b keeps the album). */
static void np_artist_album(const char *path, const KiTags *tg, unsigned short *a, unsigned short *b)
{
    a[0] = b[0] = 0;
    if (tg && tg->have && tg->album[0])
    {
        int n = 0;
        for (; tg->artist[n] && n < KI_TAG_SHORT - 3; n++) a[n] = tg->artist[n];
        if (n) { a[n++] = ':'; a[n++] = ' '; }
        a[n] = 0;
        for (n = 0; tg->album[n] && n < KI_TAG_SHORT - 1; n++) b[n] = tg->album[n];
        b[n] = 0;
    }
    else
    {
        char album[KI_NAME_MAX];
        parent_name(path, album, sizeof(album));
        ascii16(b, KI_TAG_SHORT, album);
    }
}

static void np_title_u(const char *path, const KiTags *tg, unsigned short *out, int cap)
{
    if (tg && tg->have && tg->title[0])
    {
        int n = 0;
        for (; tg->title[n] && n < cap - 1; n++) out[n] = tg->title[n];
        out[n] = 0;
    }
    else
    {
        char t[KI_NAME_MAX];
        stem(leaf(path), t, sizeof(t));
        ascii16(out, cap, t);
    }
}

/* Paints the Now Playing background and the album art at full resolution into one frame image
 * on the CPU, then starts the frame from it — the same route as the theme background and video.
 * Rebuilt only when the track, the view, the art or the layout changes; every other frame is a
 * copy. Returns 0 (and the view falls back to the GPU gradient and the 128 mosaic) when memory
 * is short. Emulator builds show the same picture through ui_begin_image's texture path. */
static unsigned int *g_npbuf;
static char g_npkey[KI_PATH_MAX + 48];

static unsigned int lerp_abgr(unsigned int a, unsigned int b, int t, int n)
{
    unsigned int out = 0xFF000000u;
    for (int k = 0; k < 24; k += 8)
    {
        int ca = (int)((a >> k) & 0xFF), cb = (int)((b >> k) & 0xFF);
        out |= (unsigned int)(ca + (cb - ca) * t / n) << k;
    }
    return out;
}

/* The cover's average colour mixed into both ends of the Now Playing gradient: a quarter into the
 * pale top, so the dark-blue text there keeps its contrast, and over half (darkened to 60%) into
 * the deep bottom under the white title. */
static void np_tint(const unsigned int *art, int sz, unsigned int *top, unsigned int *bot)
{
    unsigned int r = 0, g = 0, b = 0, n = 0;
    int step = sz / 16 > 0 ? sz / 16 : 1;
    for (int y = step / 2; y < sz; y += step)
        for (int x = step / 2; x < sz; x += step)
        {
            unsigned int px = art[y * sz + x];
            r += px & 0xFF; g += (px >> 8) & 0xFF; b += (px >> 16) & 0xFF; n++;
        }
    if (!n) return;
    unsigned int avg  = 0xFF000000u | ((b / n) << 16) | ((g / n) << 8) | (r / n);
    unsigned int deep = lerp_abgr(avg, 0xFF000000u, 2, 5);
    *top = lerp_abgr(PMC_NP_TOP, avg, 1, 4);
    *bot = lerp_abgr(PMC_NP_BOT, deep, 11, 20);
}

static int np_compose11(const char *path)
{
    if (!g_npbuf) g_npbuf = (unsigned int *)memalign(64, 480 * 272 * 4);
    if (!g_npbuf) return 0;
    if (g_npview == 5)
    {
        static short pcm[KI_VIZ_SAMPLES];
        int n = ki_audio_peek(pcm, KI_VIZ_SAMPLES);
        unsigned int now = sceKernelGetSystemTimeLow();
        float dt = g_viz_last_us ? (float)(now - g_viz_last_us) / 1000000.0f : 1.0f / 60.0f;
        g_viz_last_us = now;
        wv_render(pcm, n, dt, g_npbuf);
        g_npkey[0] = 0;              /* whichever view comes next paints itself again */
        ui_begin_image(g_npbuf);
        return 1;
    }
    ki_art_load(path);
    const unsigned int *art = ki_art_hi();
    int asz = ART_HI;
    if (!art) { art = pk_noart_hi(); asz = 272; }
    if (!art) { art = pk_noart(); asz = 128; }

    char key[sizeof(g_npkey)];
    snprintf(key, sizeof(key), "%d|%d|%p|%s", g_npview, (int)g_dw11, (const void *)art, path);
    if (strcmp(key, g_npkey))
    {
        int c0 = X11(0), c1 = X11(W11);
        unsigned int top = PMC_NP_TOP, bot = PMC_NP_BOT;
        if (ki_art_hi()) np_tint(ki_art_hi(), ART_HI, &top, &bot);
        for (int y = 0; y < 272; y++)
        {
            unsigned int col = lerp_abgr(top, bot, y, 271);
            unsigned int *row = g_npbuf + y * 480;
            for (int x = 0; x < 480; x++) row[x] = (x >= c0 && x < c1) ? col : 0xFF000000u;
        }
        float ax = 0, ay = 0, as = 0;
        if (g_npview == 0)      { ax = 18;   ay = 38; as = 140; }      /* rect 52 */
        else if (g_npview == 1) { ax = 0;    ay = 0;  as = 240; }      /* rect 36 */
        else if (g_npview <= 3) { ax = -120; ay = 0;  as = 240; }      /* rect 48 */
        if (as > 0)
        {
            if (g_npview == 0)                                          /* the thin frame */
                for (int y = Y11(37); y < Y11(179) && y < 272; y++)
                    for (int x = X11(17); x < X11(159); x++) g_npbuf[y * 480 + x] = PMC_TITLE;
            if (art)
                ki_img_blit(art, asz, asz, g_npbuf, 480, X11(ax), Y11(ay), L11(as), L11(as), c0, c1);
            else                                                        /* no cover, no pack */
                for (int y = Y11(ay); y < Y11(ay) + L11(as) && y < 272; y++)
                    for (int x = X11(ax); x < X11(ax) + L11(as); x++)
                        if (y >= 0 && x >= c0 && x < c1) g_npbuf[y * 480 + x] = 0xFF5A6E8C;
        }
        snprintf(g_npkey, sizeof(g_npkey), "%s", key);
    }
    ui_begin_image(g_npbuf);
    return 1;
}

static void draw_nowplaying11(const char *path, const KiTags *tg, int listno)
{
    ki_art_load(path);
    if (!g_np_composed)
    {
        ui_rect(0, 0, 480, 272, 0xFF000000);
        ui_rect_grad(X11(0), 0, X11(W11) - X11(0), 272, PMC_NP_TOP, PMC_NP_BOT);
    }

    unsigned short aa[KI_TAG_SHORT], bb[KI_TAG_SHORT], title[KI_TAG_TITLE];
    unsigned short num[8];
    char nbuf[12];
    snprintf(nbuf, sizeof(nbuf), "%02d ", listno > 0 ? listno : 1);
    ascii16(num, 8, nbuf);
    np_artist_album(path, tg, aa, bb);
    np_title_u(path, tg, title, KI_TAG_TITLE);
    unsigned int dim = ui_fade(PMC_TITLE, 0.6f);

    if (g_npview == 0)                               /* Song */
    {
        np_line11(PK_TAHOMA_B, 18.0f, 26.0f, 272.0f + DW11, dim, aa, PMC_TITLE, bb, 0);   /* rect 44 */
        if (!g_np_composed) r11(17, 37, 142, 142, PMC_TITLE);
        np_art11(18, 38, 140);                                                        /* rect 52 */
        if (listno > 0)
        {
            snprintf(nbuf, sizeof(nbuf), "%02d", listno);
            t11(PK_SEGOE(60), 270.0f + DW11, 144.0f, PMC_TITLE, 1, nbuf);             /* DRAWMODE 103 */
        }
        np_line11(PK_SEGOE(13), 18.0f, 206.0f, 272.0f + DW11, 0xFFD0D8E4, num, 0xFFF0F0F0, title, 1); /* rect 40 */
        np_progress11(18, 221, 224 + DW11);                                           /* rect 56 */
        np_time11();
    }
    else if (g_npview == 1)                          /* Big Album */
    {
        np_art11(0, 0, 240);                                                          /* rect 36 */
        if (listno > 0)
        {
            snprintf(nbuf, sizeof(nbuf), "%02d", listno);
            t11(PK_SEGOE(36), 310.0f + DW11, 37.0f, PMC_BODY, 1, nbuf);                /* DRAWMODE 101 */
        }
        np_time11();
    }
    else if (g_npview == 2)                          /* Track List */
    {
        np_art11(-120, 0, 240);                                                       /* rect 48 */
        const float lx = 132.0f, ly = 15.0f, lw = 158.0f + DW11, lh = 209.0f, rh = 22.0f;  /* rect 69 */
        int vis = (int)(lh / rh);
        int first = g_qat - vis / 2;
        if (first > g_qn - vis) first = g_qn - vis;
        if (first < 0) first = 0;
        clip11(lx, ly, lw, lh);
        for (int i = first; i < g_qn && i < first + vis + 1; i++)
        {
            float top = ly + (float)(i - first) * rh;
            float base = top + 15.0f;
            unsigned short t[KI_TAG_TITLE];
            np_title_u(g_q[i].path, &g_q[i].tags, t, KI_TAG_TITLE);
            if (i == g_qat)
            {
                /* bitmap 112 (167x19), inflated in by 2 as the code does */
                if (!pk_img(112, X11(lx + 2), Y11(top + 1.5f), L11(lw - 4), L11(19), 2, 2))
                    r11(lx + 2, top + 1.5f, lw - 4, 19, 0xFF686868);
                int paused = ki_audio_state() == KI_PAUSED;
                if (!pk_img(paused ? 117 : 116, X11(lx + 6), Y11(top + 5), L11(8), L11(12), 0, 0))
                    arrow11(lx + 10, top + 11, +1, PMC_BODY);
                char tm[16];
                fmt_time(ki_audio_position_ms(), tm, sizeof(tm));
                float tw = w11(PK_TAHOMA_B, tm);
                t11(PK_TAHOMA_B, lx + lw - 6.0f, base, PMC_BODY, 1, tm);
                tcu11(PK_TAHOMA_B, lx + 24.0f, base, lw - 34.0f - tw, PMC_BODY, t);
            }
            else
            {
                char n2[12];
                snprintf(n2, sizeof(n2), "%02d", i + 1);
                t11(PK_TAHOMA_B, lx + 4.0f, base, 0xFF686868, 0, n2);
                tcu11(PK_TAHOMA_B, lx + 24.0f, base, lw - 30.0f, 0xFF373737, t);
            }
        }
        ui_clip(0, 0, 480, 272);
    }
    else if (g_npview == 3)                          /* Settings */
    {
        np_art11(-120, 0, 240);                                                       /* rect 48 */
        tcu11(PK_TAHOMA_B, 141.0f, 38.0f, 149.0f + DW11, PMC_TITLE, title);           /* rect 73 */
        static const char *const ROWS[NPSET_ROWS] = { "shuffle play", "repeat play", "equalizer", "crossfade" };
        for (int i = 0; i < NPSET_ROWS; i++)
        {
            float top = 52.0f + (float)i * 24.0f;                                     /* rect 77, rows 24 */
            int sel = (i == g_npset_sel);
            if (sel && !pk_img(PK_GEL_LIST, X11(137), Y11(top), L11(153 + DW11), L11(19), 1, 8))
                r11(137, top, 153 + DW11, 19, PMC_GEL);
            unsigned int col = sel ? 0xFFFFFFFF : 0xFF373737;                          /* 210 / (200) */
            float base = top + 14.0f;
            if (i != 2)
            {
                int on = (i == 0) ? g_shuffle : (i == 1) ? (g_repeat != REP_OFF) : g_xfade;
                if (!pk_cell_sz(115, 4, 1, (sel ? 2 : 0) + (on ? 1 : 0), X11(141), Y11(top + 4), L11(11), L11(11)))
                    r11(141, top + 4, 11, 11, on ? col : 0x40000000);
                t11(PK_TAHOMA_B, 158.0f, base, col, 0, ROWS[i]);
            }
            else
            {
                t11(PK_TAHOMA_B, 158.0f, base, col, 0, ROWS[i]);
                t11(PK_TAHOMA, 286.0f + DW11, base, col, 1, ki_eq_name(g_eq_sel));
            }
        }
        np_time11();
    }
    else if (g_npview == 5)                          /* Visualization (Neptune's: WMP 8's set) */
    {
        if (!g_np_composed)
            t11(PK_TAHOMA_B, 18.0f, 124.0f, PMC_TITLE, 0, "The visualizations are painted by the PSP itself.");
        if ((int)(g_viz_info_until - g_frame) > 0)
        {
            np_line11(PK_TAHOMA_B, 18.0f, 26.0f, 272.0f + DW11, 0xFFFFFFFF, title, 0xFFFFFFFF, NULL, 1);
            np_line11(PK_TAHOMA, 18.0f, 41.0f, 272.0f + DW11, 0xFFD1D1D1, aa, 0xFFD1D1D1, bb, 1);
            status11(0);
        }
        if ((int)(g_viz_name_until - g_frame) > 0)
        {
            char nm[112];
            const char *sub = wv_playing_name();
            if (sub) snprintf(nm, sizeof(nm), "%s: %s (%s)", wv_collection(wv_current()), wv_name(wv_current()), sub);
            else     snprintf(nm, sizeof(nm), "%s: %s", wv_collection(wv_current()), wv_name(wv_current()));
            t11(PK_TAHOMA_B, 18.9f, 229.9f, 0xC0000000u, 0, nm);
            t11(PK_TAHOMA_B, 18.0f, 229.0f, 0xFFFFFFFFu, 0, nm);
        }
        return;
    }
    else                                             /* Simple */
    {
        np_line11(PK_SEGOE(13), 18.0f, 114.0f, 272.0f + DW11, 0xFFD0D8E4, num, 0xFFF0F0F0, title, 1); /* rect 133 */
        np_progress11(18, 129, 267 + DW11);                                           /* rect 60 */
        np_line11(PK_TAHOMA_B, 18.0f, 229.0f, 222.0f + DW11, dim, aa, PMC_TITLE, bb, 0);  /* rect 137 */
    }
    status11(1);
}

/* ---- settings, 1:1 ------------------------------------------------------------------------- */

static int g_set_top11;

static void draw_settings11(int sel)
{
    /* PMC's own Settings (pmcshell classes "Settings: Unknown" 0x12958 and "Settings: Menu"
     * 0x13410): a PmcHeader in rectangle 6 carrying the title, the menu as the same list box as
     * the library in rectangle 2 (270 wide, rows of METRICS[22] = 19) and the watermark strip. */
    bg11();
    wm11("settings", 310.0f + DW11, 121.0f, PMC_WM);
    band11();
    t11(PK_SEGOE(21), 16.0f, 27.0f, PMC_TITLE, 0, "Settings");

    int nrows = 0;
    while (SETTINGS[nrows]) nrows++;
    const int vis = 10;
    if (sel < g_set_top11) g_set_top11 = sel;
    if (sel >= g_set_top11 + vis) g_set_top11 = sel - vis + 1;

    float gy = 40.0f + (float)((sel - g_set_top11) * 19);
    a11_gel = ease(a11_gel, gy, EASE_SNAP);
    if (!pk_img(PK_GEL_LIST, X11(0), Y11(a11_gel), L11(265.0f + DW11), L11(19), 1, 8))
        r11(0, a11_gel, 265.0f + DW11, 19, PMC_GEL);
    if (g_set_top11 > 0) vtri(X11(258 + DW11), Y11(46), 4, 1, PMC_TITLE);
    if (g_set_top11 + vis < nrows) vtri(X11(258 + DW11), Y11(232), 4, 0, PMC_TITLE);

    for (int i = g_set_top11; SETTINGS[i] && i < g_set_top11 + vis; i++)
    {
        float y = 40.0f + (float)((i - g_set_top11) * 19) + 14.0f;
        t11(PK_TAHOMA_B, 18.0f, y, PMC_BODY, 0, SETTINGS[i]);
        char v[48];
        v[0] = 0;
        if      (i == SET_EQ)        snprintf(v, sizeof(v), "%s", ki_eq_name(g_eq_sel));
        else if (i == SET_EFFECTS)   snprintf(v, sizeof(v), "%s", g_viz_on ? "on" : "off");
        else if (i == SET_INTL)      snprintf(v, sizeof(v), "%s", g_clock24 ? "24-hour" : "12-hour");
        else if (i == SET_DISPLAY)   snprintf(v, sizeof(v), g_bright ? "dim %d" : "full", g_bright);
        else if (i == SET_THEME)     snprintf(v, sizeof(v), "%s", theme_label());
        else if (i == SET_BACKLIGHT) snprintf(v, sizeof(v), "%s", g_backlight_on ? "always on" : "PSP setting");
        else if (i == SET_AUTOOFF)   snprintf(v, sizeof(v), "%s", AUTOOFF_LBL[g_autooff_sel]);
        else if (i == SET_DEDUP)     snprintf(v, sizeof(v), "%s", g_dedup ? "on" : "off");
        else if (i == SET_LAYOUT)    snprintf(v, sizeof(v), "%s", LAYOUT_LBL[g_layout_mode]);
        else if (i == SET_VISUAL)    snprintf(v, sizeof(v), "%s: %s", wv_collection(wv_current()), wv_name(wv_current()));
        if (v[0]) t11(PK_TAHOMA, 170.0f + DW11 * 0.5f, y, PMC_SUB, 0, v);
    }
    status11(0);
}

/* ---- About, 1:1 --------------------------------------------------------------------------
 * PMC's "Settings: About PMC" (pmcshell 0x129c8): the logo in METRICS rectangle 181 (39,43) 54x40,
 * the product name in rectangle 201 (101,39)-(284,87) in font 5003 (Tahoma 9 bold) and colour 12,
 * three version lines in rectangles 189/193/197 (x 58 at y 91, 108, 125) and the notice in 185
 * (58,149)-(270,240), in colour 10. The words are Neptune's; the logo's place holds the theme's
 * headphones, since PMC's own (bitmap 140) is the Windows flag. */
static void draw_about11(void)
{
    bg11();
    wm11("settings", 310.0f + DW11, 121.0f, PMC_WM);
    band11();
    t11(PK_SEGOE(21), 16.0f, 27.0f, PMC_TITLE, 0, "Information");

    if (!pk_img(PK_HEADPHONES, X11(50), Y11(47), L11(32), L11(32), 0, 0))
        r11(50, 47, 32, 32, PMC_SUB);
    t11(PK_TAHOMA_B, 101.0f, 59.0f, PMC_BODY, 0, "Neptune Media Center");
    t11(PK_TAHOMA_B, 101.0f, 73.0f, PMC_BODY, 0, "for PlayStation Portable");

    t11(PK_TAHOMA, 58.0f, 104.0f, PMC_SUB, 0, "Version " KIYOMI_VERSION " (" __DATE__ ")");
    t11(PK_TAHOMA, 58.0f, 121.0f, PMC_SUB, 0, pk_present() ? "PMC theme pack loaded" : "PMC theme pack not found");
    t11(PK_TAHOMA, 58.0f, 138.0f, PMC_SUB, 0, "Created by KiyomiZX");

    static const char *const NOTE[] = {
        "Free software under the MIT License.",
        "The PMC look comes from a theme pack built on",
        "your own computer; it is not part of Neptune.",
        NULL };
    for (int i = 0; NOTE[i]; i++)
        tc11(PK_TAHOMA, 58.0f, 163.0f + (float)i * 14.0f, 212.0f + DW11, PMC_SUB, NOTE[i]);
#ifdef KI_DIRECT
    {
        char l[160];
        snprintf(l, sizeof(l), "TEST BUILD - decoder next start: %s   [] switch",
                 ki_video_decoder_pref() ? "direct" : "classic");
        tc11(PK_TAHOMA_B, 58.0f, 212.0f, 226.0f + DW11, PMC_BODY, l);
        snprintf(l, sizeof(l), "this run: %s", ki_video_decoder_state());
        tc11(PK_TAHOMA, 58.0f, 226.0f, 226.0f + DW11, PMC_SUB, l);
    }
#endif
    status11(0);
}

/* "Settings: About Contents" (0x12b68): the shell's own lines, in its order (strings 41984-41988):
 * tv programs, songs, albums, pictures, videos from rectangle 169 (58,42) down, then "GB used" and
 * "GB free" in rectangles 173 and 177 (y 160, 180). Each string is two parts split by a tab: the
 * number, then the words. */
static void two_tone11(float x, float base, const char *num, const char *words)
{
    t11(PK_TAHOMA_B, x, base, PMC_BODY, 0, num);
    t11(PK_TAHOMA, x + w11(PK_TAHOMA_B, num) + 4.0f, base, PMC_SUB, 0, words);
}

static void draw_about_contents11(const int *val, const int *cap, const char *used, const char *avail)
{
    bg11();
    wm11("settings", 310.0f + DW11, 121.0f, PMC_WM);
    band11();
    t11(PK_SEGOE(21), 16.0f, 27.0f, PMC_TITLE, 0, "About Contents");

    static const char *const WHAT[5] = { "tv programs", "songs", "albums", "pictures", "videos" };
    for (int i = 0; i < 5; i++)
    {
        char n[16];
        if (val[i] < 0) snprintf(n, sizeof(n), "---");
        else            snprintf(n, sizeof(n), "%d%s", val[i], cap[i] ? "+" : "");
        two_tone11(58.0f, 42.0f + (float)i * 20.0f + 14.0f, n, WHAT[i]);
    }
    const char *lines[2] = { used, avail };
    for (int i = 0; i < 2; i++)
    {
        char num[16];
        const char *sp = strchr(lines[i], ' ');
        int k = sp ? (int)(sp - lines[i]) : 0;
        if (k <= 0 || k >= (int)sizeof(num)) { t11(PK_TAHOMA, 58.0f, 174.0f + (float)i * 20.0f, PMC_SUB, 0, lines[i]); continue; }
        memcpy(num, lines[i], (size_t)k); num[k] = 0;
        two_tone11(58.0f, 174.0f + (float)i * 20.0f, num, sp + 1);
    }
    status11(0);
}

static void settings_info11(void)
{
    fade_begin();
    for (;;)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;
        ui_begin(PMC_BG_BOT);
        draw_about11();
        fade_draw();
        ui_end();
#ifdef KI_DIRECT
        if (pressed(b, PSP_CTRL_SQUARE)) ki_video_set_decoder_pref(!ki_video_decoder_pref());
#endif
        int back = pressed(b, PSP_CTRL_CIRCLE) || pressed(b, PSP_CTRL_CROSS);
        g_prev = b;
        if (back) break;
    }
    fade_begin();
}

/* The "Information" entry: an About screen. Just the name, the version (KIYOMI_VERSION comes from
 * the Makefile via -D, so it and the XMB title never disagree), the compile date, and the credit.
 * O or X returns to the settings list. */
static void settings_info(void)
{
    if (g_layout11) { settings_info11(); return; }
    fade_begin();
    for (;;)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;

        ui_begin(PMC_BG_BOT);
        pmc_bg();
        watermark("information", 436, PMC_WM, PMC_SZ_WM);

        ui_text_ex(16.0f,  34.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "Information");

        ui_text_ex(40.0f,  96.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "Neptune Media Center");
        ui_text_ex(40.0f, 121.0f, PMC_SUB,  PMC_SZ_SUB, 0.0f, "version " KIYOMI_VERSION);
        ui_text_ex(40.0f, 139.0f, PMC_SUB,  PMC_SZ_SUB, 0.0f, "built " __DATE__);

        ui_text_ex(40.0f, 184.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, "Created by KiyomiZX");
        ui_text_ex(260.0f, 139.0f, PMC_SUB, PMC_SZ_SUB, 0.0f,
                   pk_present() ? "PMC theme pack: loaded" : "PMC theme pack: not found");

#ifdef KI_DIRECT
        /* Test builds only: the experimental decoder's switch lives here, out of the way. It is
         * read once at start, so the line says what is saved for NEXT time and what THIS run got. */
        {
            char l[160];
            snprintf(l, sizeof(l), "TEST BUILD   decoder next start: %s",
                     ki_video_decoder_pref() ? "direct" : "classic");
            ui_text_ex(40.0f, 210.0f, PMC_BODY, PMC_SZ_SUB, 0.0f, l);
            snprintf(l, sizeof(l), "this run: %s", ki_video_decoder_state());
            ui_text_clip(40.0f, 226.0f, 420.0f, PMC_SUB, PMC_SZ_SUB, l);
            ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "O   back        []   switch decoder (then restart)");
        }
        if (pressed(b, PSP_CTRL_SQUARE)) ki_video_set_decoder_pref(!ki_video_decoder_pref());
#else
        ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "O   back");
#endif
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
    pmc_bg();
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
        pmc_bg();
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
/* PMC's "Now Playing: TV/Video, Info" (pmcshell 0x137e0): METRICS rectangle 81 = (0,187)-(320,240)
 * across the bottom, the title in DRAWMODE 112 (Tahoma 9 bold white at 18,208) and a second line
 * in 113 (Tahoma 9 #D1D1D1 at 18,224); its timeline box ("PmcTimelineBox", 0x13768) takes the
 * same rectangle (90). The band's fill is mctrls.dll's and not decoded: it is drawn like PMC's
 * picture and music bars, colour #484848 at alpha 127. The timeline runs under the second line. */
static void draw_video_overlay11(const char *path, int scrub_dir, int scrub_speed)
{
    int pos = ki_video_position_ms(), dur = ki_video_duration_ms();
    float target = (dur > 0) ? (float)pos / (float)dur : 0.0f;
    if (target > 1.0f) target = 1.0f;
    a_prog = a_prog + (target - a_prog) * 0.2f;

    r11(0, 187, W11, 53, 0x7F484848u);

    char name[KI_NAME_MAX];
    stem(leaf(path), name, sizeof(name));
    tc11(PK_TAHOMA_B, 18.0f, 208.0f, 264.0f + DW11, PMC_BODY, name);

    char t[16], d[16], line[200];
    fmt_time(pos, t, sizeof(t));
    fmt_time(dur, d, sizeof(d));
    int ll = 0;
    if (scrub_dir)
        ll = snprintf(line, sizeof(line), "%s / %s   %s %dx", t, d, scrub_dir < 0 ? "<<" : ">>", scrub_speed);
    else
        ll = snprintf(line, sizeof(line), "%s / %s%s", t, d, ki_video_state() == KV_PAUSED ? "   paused" : "");
    if (g_vrepeat != VREP_OFF && ll < (int)sizeof(line)) ll += snprintf(line + ll, sizeof(line) - ll, "   repeat %s", VREP_LBL[g_vrepeat]);
    if (ki_video_zoom() != 0 && ll < (int)sizeof(line))  ll += snprintf(line + ll, sizeof(line) - ll, "   %s", ZOOM_LBL[ki_video_zoom()]);
    if (g_ab_state == 2 && ll < (int)sizeof(line))       ll += snprintf(line + ll, sizeof(line) - ll, "   A-B");
    int cc = ki_video_chapter_current();
    const char *ct = NULL;
    if (cc >= 0 && ki_video_chapter(cc, 0, &ct) && ct && ct[0] && ll < (int)sizeof(line))
        ll += snprintf(line + ll, sizeof(line) - ll, "   %s", ct);
    tc11(PK_TAHOMA, 18.0f, 224.0f, 264.0f + DW11, 0xFFD1D1D1u, line);

    const float bx = 18.0f, by = 229.0f, bw = 264.0f + DW11;
    r11(bx, by, bw, 4, 0xFF484848u);
    r11(bx, by, bw * a_prog, 4, 0xFFD1D1D1u);
    int nch = ki_video_chapter_count();
    if (nch > 0 && dur > 0)
        for (int i = 0; i < nch; i++)
        {
            int cms;
            if (!ki_video_chapter(i, &cms, 0)) break;
            if (cms > 0) r11(bx + bw * (float)cms / (float)dur, by - 1.5f, 0.9f, 7, 0xC0FFFFFFu);
        }
    if (g_ab_state >= 1 && dur > 0) r11(bx + bw * (float)g_ab_a / (float)dur, by - 2.5f, 1.5f, 9, 0xFF20E0FFu);
    if (g_ab_state == 2 && dur > 0) r11(bx + bw * (float)g_ab_b / (float)dur, by - 2.5f, 1.5f, 9, 0xFF20E0FFu);

    status11(0);
    pk_cell_sz(PK_STATE_WHITE, 3, 1, ki_video_state() == KV_PAUSED ? 1 : 0,
               X11(288 + DW11), Y11(217), L11(15), L11(15));

    const char *err = ki_video_error();
    if (err) tc11(PK_TAHOMA_B, 18.0f, 120.0f, 284.0f + DW11, PMC_BODY, err);
    const char *anote = ki_video_audio_note();
    if (anote) tc11(PK_TAHOMA, 18.0f, 182.0f, 284.0f + DW11, PMC_BODY, anote);
}

static void draw_video_overlay(const char *path, int scrub_dir, int scrub_speed)
{
    if (g_layout11) { draw_video_overlay11(path, scrub_dir, scrub_speed); return; }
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
        pmc_bg();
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
    int rsel = 0;
    for (;;)
    {
        SceCtrlData p; sceCtrlReadBufferPositive(&p, 1);
        unsigned int nb = p.Buttons;

        int had = ki_video_step(ui_backbuffer(), ui_backbuffer_stride());
        if (had) ui_begin_noclear(); else ui_begin(0xFF000000);
        if (g_layout11)
        {
            static const char *const C[2] = { "resume", "from start" };
            msgbox11(line, leaf(path), C, 2, rsel);
        }
        else
        {
            ui_rect(0, 96, 480, 84, 0xD0101828);
            ui_rect(0, 96, 480, 2, PMC_GEL);
            ui_text_clip(40.0f, 120.0f, 400.0f, PMC_SUB, PMC_SZ_SUB, leaf(path));
            ui_text_ex(40.0f, 146.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, line);
            ui_text_ex(40.0f, 168.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "X  resume        O  from start");
        }
        ui_end();

        if (g_layout11 && (pressed(nb, PSP_CTRL_LEFT) || pressed(nb, PSP_CTRL_RIGHT))) rsel = !rsel;
        int r = pressed(nb, PSP_CTRL_CROSS) && rsel == 0;
        int s = pressed(nb, PSP_CTRL_CIRCLE) || (pressed(nb, PSP_CTRL_CROSS) && rsel == 1);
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
            pmc_bg();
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
    /* The bar spans 0..200%; the stretch past 100 (boost) is drawn amber so it reads as "louder
     * than the source", with a tick where 100 sits. */
    ui_rect(152, 146, 176, 6, 0x80FFFFFF);
    int full = 176 * (pct > 100 ? 100 : pct) / KI_VIDEO_VOL_MAX;
    ui_rect(152, 146, full, 6, PMC_GEL);
    if (pct > 100) ui_rect(152 + full, 146, 176 * (pct - 100) / KI_VIDEO_VOL_MAX, 6, 0xFF20A0F0);
    ui_rect(152 + 176 * 100 / KI_VIDEO_VOL_MAX, 143, 1, 12, PMC_BODY);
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
               PM_SUBS, PM_AUDIO, PM_AB, PM_GOTO, PM_INFO, PM_HELP, PM_NUM } PMRow;

/* Subtitles (1.85). On by default: a .srt sitting beside a video is there to be read. The switch
 * persists across videos for the session, like the other player options. */
static int g_subs_on = 1;

/* The cue for the current position, centred along the bottom. White with a one-pixel black
 * outline (four offset draws) so it survives both a bright frame and a dark one — the firmware
 * fonts have no outline of their own. `lift` raises it clear of the scrubber strip. */
static void draw_subs(int lift)
{
    const unsigned short *ln[KI_SUBS_MAX_LINES];
    static const float OX[4] = { -1.0f, 1.0f, 0.0f, 0.0f };
    static const float OY[4] = { 0.0f, 0.0f, -1.0f, 1.0f };
    int n;

    if (!g_subs_on || ki_subs_count() == 0) return;
    n = ki_subs_at(ki_video_position_ms(), ln, KI_SUBS_MAX_LINES);

    float y = 262.0f - (float)lift - (float)(n - 1) * 17.0f;
    for (int i = 0; i < n; i++, y += 17.0f)
    {
        float w = ui_width_ucs2(ln[i], PMC_SZ_ROW);
        if (w > 464.0f) w = 464.0f;
        float x = (480.0f - w) * 0.5f;
        for (int k = 0; k < 4; k++)
            ui_text_clip_ucs2(x + OX[k], y + OY[k], 464.0f, 0xFF000000, PMC_SZ_ROW, ln[i]);
        ui_text_clip_ucs2(x, y, 464.0f, 0xFFFFFFFF, PMC_SZ_ROW, ln[i]);
    }
}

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
        labels[PM_SUBS]     = "Subtitles";  snprintf(vals[PM_SUBS],     20, "%s",
                                  ki_subs_count() == 0 ? "none" : g_subs_on ? "on" : "off");
        labels[PM_AUDIO]    = "Audio track";
        if (ki_video_audio_tracks() <= 1) snprintf(vals[PM_AUDIO], 20, "only one");
        else
        {
            const char *lg = ki_video_audio_lang(ki_video_audio_track());
            snprintf(vals[PM_AUDIO], 20, "%d/%d %s", ki_video_audio_track() + 1,
                     ki_video_audio_tracks(), lg);
        }
        labels[PM_AB]       = "A-B repeat"; snprintf(vals[PM_AB],       20, "%s",
                                  g_ab_state == 0 ? "set A" : g_ab_state == 1 ? "set B" : "clear");
        labels[PM_GOTO]     = "Go to time"; vals[PM_GOTO][0] = 0;
        labels[PM_INFO]     = "Info";       snprintf(vals[PM_INFO],     20, "%s", g_info_on ? "on" : "off");
        labels[PM_HELP]     = "Controls";   vals[PM_HELP][0] = 0;

        float y = 62.0f;   /* eleven rows since Audio track joined: 16px pitch */
        for (int i = 0; i < PM_NUM; i++, y += 16.0f)
        {
            if (i == sel) ui_rect(240, (int)y - 12, 224, 15, 0x40FFFFFF);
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
        case PM_SUBS:
            if ((lft || rgt || x) && ki_subs_count() > 0) g_subs_on = !g_subs_on;
            break;
        case PM_AUDIO:
            if ((lft || rgt || x) && ki_video_audio_tracks() > 1)
            {
                /* Re-open the file on the other track and pick up where it was. */
                int n = ki_video_audio_tracks();
                int next = (ki_video_audio_track() + (lft ? n - 1 : 1)) % n;
                int at = ki_video_position_ms();
                ki_video_set_audio_track(next);
                if (ki_video_play(path) == 0) ki_video_seek(at);
            }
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
            pmc_bg();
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

    /* A same-named .srt beside the video, if there is one. Read here, after the decoders are up
     * but before the first frame is pulled, so the card read does not land inside playback. No
     * file is the ordinary case and not an error. */
    ki_subs_set_fps(ki_video_fps_milli());
    ki_subs_load(path);
    pk_mute(1);   /* no UI clicks over a film */
    g_in_video = 1;
    /* Full speed for the film (PMPlayer runs at 333 too): the muxer, the frame copy and the
     * subtitle draw all run on this CPU. Put back as it was afterwards. */
    int clk_cpu = scePowerGetCpuClockFrequencyInt(), clk_bus = scePowerGetBusClockFrequencyInt();
    scePowerSetClockFrequency(333, 333, 166);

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

        draw_subs(overlay > 0 ? (g_layout11 ? 64 : 40) : 0);   /* lifted clear of the scrubber strip while it shows */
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
    ki_subs_free();
    pk_mute(0);
    g_in_video = 0;
    if (clk_cpu > 0 && clk_bus > 0) scePowerSetClockFrequency(clk_cpu, clk_cpu, clk_bus);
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

static void browse_videos_in(const char *root);

static void browse_videos(void) { browse_videos_in("ms0:/VIDEO"); }

/* "my tv": the same browser over TV_ROOT, with "tv" on the watermark. */
static void browse_tv(void)
{
    g_videos_word = "tv";
    browse_videos_in(TV_ROOT);
    g_videos_word = "videos";
}

static void browse_videos_in(const char *root)
{
    g_folders.items    = g_folder_items;
    g_folders.capacity = 256;

    say_scanning();
    ki_scan_dirs(&g_folders, root);
    /* Also list the loose videos sitting directly in VIDEO/ (not in a series folder). max_depth 0
     * means root files only — it will not descend into the series folders, which are already listed
     * above. These append with is_dir_leaf = 0, so the row renderer shows them as files and X plays
     * them directly instead of entering them. */
    ki_scan_add(&g_folders, root, VIDEO_EXTS, 0);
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
static int              g_grp_by_artist;   /* 0 album, 1 artist, 2 genre */
static unsigned short   g_grp_unknown[KI_TAG_SHORT];

/* The grouping key for a track: its album (or artist) tag, or the synthetic "Unknown ..." for
 * anything untagged — so a file with no tag lands in one honest bucket rather than vanishing. */
static const unsigned short *grp_key(int idx)
{
    const KiTags *t = &g_tags[idx];
    const unsigned short *k = g_grp_by_artist == 1 ? t->artist :
                              g_grp_by_artist == 2 ? t->genre : t->album;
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
    ascii_to_ucs2(g_grp_unknown, KI_TAG_SHORT, by_artist == 1 ? "Unknown Artist" :
                                              by_artist == 2 ? "Unknown Genre" : "Unknown Album");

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
/* ---- playlists --------------------------------------------------------------------------- */

/* UTF-8 -> UCS-2, '\' turned into '/', stopping at the end of the line. */
static int utf8_line_to_ucs2(const unsigned char *p, const unsigned char *e, unsigned short *d, int cap)
{
    int o = 0;
    while (p < e && o < cap - 1)
    {
        unsigned c = *p++;
        if (c >= 0xC0 && c < 0xE0 && p < e) c = ((c & 0x1F) << 6) | (*p++ & 0x3F);
        else if (c >= 0xE0 && c < 0xF0 && p + 1 < e) { c = ((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F); p += 2; }
        else if (c >= 0xF0) { c = '?'; while (p < e && (*p & 0xC0) == 0x80) p++; }
        if (c == '\\') c = '/';
        d[o++] = (unsigned short)c;
    }
    d[o] = 0;
    return o;
}

/* The file-name part of a UCS-2 path, lower-cased over ASCII, into `d`. */
static void ucs2_leaf_lower(const unsigned short *path, unsigned short *d, int cap)
{
    const unsigned short *leaf = path;
    for (const unsigned short *q = path; *q; q++) if (*q == '/' || *q == ':') leaf = q + 1;
    int o = 0;
    for (; leaf[o] && o < cap - 1; o++)
        d[o] = (leaf[o] >= 'A' && leaf[o] <= 'Z') ? (unsigned short)(leaf[o] + 32) : leaf[o];
    d[o] = 0;
}

static int ucs2_same(const unsigned short *a, const unsigned short *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Builds the "playlists" groups: the Portable Playlist first (even when empty), then every .m3u /
 * .m3u8 under MUSIC, PSP/MUSIC and PLAYLIST. A playlist entry is matched to a song by its file
 * name, which survives the playlist having been written on a PC with PC paths. Entries for songs
 * that are not on the stick are skipped. */
#define LEAF_MAX 96
static void rebuild_playlists(void)
{
    g_grp_by_artist = 3;
    g_group_n = 0;
    int used = 0;

    int nv = g_view_n > 2048 ? 2048 : g_view_n;
    unsigned short (*leaves)[LEAF_MAX] = malloc(sizeof(*leaves) * (size_t)(nv ? nv : 1));
    KiList pl;
    memset(&pl, 0, sizeof(pl));
    pl.capacity = 128;
    pl.items = (KiEntry *)malloc(sizeof(KiEntry) * (size_t)pl.capacity);
    unsigned char *buf = (unsigned char *)malloc(65536);
    if (!leaves || !pl.items || !buf) { free(leaves); free(pl.items); free(buf); return; }

    for (int i = 0; i < nv; i++)
    {
        unsigned short full[KI_PATH_MAX];
        int bad = 0;
        ki_cp932_to_ucs2(g_list.items[g_view[i]].path, full, KI_PATH_MAX, &bad);
        ucs2_leaf_lower(full, leaves[i], LEAF_MAX);
    }

    ki_scan(&pl, "ms0:/MUSIC", PLAYLIST_EXTS, 6);
    ki_scan_add(&pl, "ms0:/PSP/MUSIC", PLAYLIST_EXTS, 6);
    ki_scan_add(&pl, "ms0:/PLAYLIST", PLAYLIST_EXTS, 6);

    /* slot 0 is the Portable Playlist whether or not its file exists yet */
    int portable_at = -1;
    for (int i = 0; i < pl.count; i++)
        if (!strcasecmp(pl.items[i].path, PORTABLE_PATH)) portable_at = i;

    for (int k = -1; k < pl.count && g_group_n < 512; k++)
    {
        const char *path;
        if (k < 0) path = PORTABLE_PATH;
        else if (k == portable_at) continue;
        else path = pl.items[k].path;

        Group *grp = &g_groups[g_group_n];
        grp->off = used;
        grp->count = 0;
        if (k < 0) ascii_to_ucs2(grp->name, KI_TAG_SHORT, "Portable Playlist");
        else
        {
            int bad = 0;
            ki_cp932_to_ucs2(pl.items[k].name, grp->name, KI_TAG_SHORT, &bad);
            for (int c = 0; grp->name[c]; c++)                 /* drop the extension */
                if (grp->name[c] == '.') { int dot = c; for (int d = c + 1; grp->name[d]; d++) if (grp->name[d] == '.') dot = d; grp->name[dot] = 0; break; }
        }

        SceUID fd = sceIoOpen(path, PSP_O_RDONLY, 0777);
        int len = 0;
        if (fd >= 0) { len = sceIoRead(fd, buf, 65535); sceIoClose(fd); }
        if (len < 0) len = 0;
        const unsigned char *p = buf, *end = buf + len;
        if (len >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) p += 3;
        while (p < end && used < 2048)
        {
            const unsigned char *e = p;
            while (e < end && *e != '\n' && *e != '\r') e++;
            while (p < e && (*p == ' ' || *p == '\t')) p++;
            if (p < e && *p != '#')
            {
                unsigned short line[KI_PATH_MAX], leaf[LEAF_MAX];
                utf8_line_to_ucs2(p, e, line, KI_PATH_MAX);
                ucs2_leaf_lower(line, leaf, LEAF_MAX);
                for (int i = 0; i < nv; i++)
                    if (ucs2_same(leaf, leaves[i])) { g_gmembers[used++] = g_view[i]; grp->count++; break; }
            }
            p = e;
            while (p < end && (*p == '\n' || *p == '\r')) p++;
        }
        g_group_n++;
    }
    free(leaves); free(pl.items); free(buf);
}

/* SQUARE on a song: append it to the Portable Playlist (as a UTF-8 line, like any .m3u8). */
static void portable_add(int list_idx)
{
    unsigned short u[KI_PATH_MAX];
    int bad = 0, n = ki_cp932_to_ucs2(g_list.items[list_idx].path, u, KI_PATH_MAX, &bad);
    char line[KI_PATH_MAX * 3 + 2];
    int o = 0;
    for (int i = 0; i < n && u[i] && o < (int)sizeof(line) - 4; i++)
    {
        unsigned c = u[i];
        if (c < 0x80) line[o++] = (char)c;
        else if (c < 0x800) { line[o++] = (char)(0xC0 | (c >> 6)); line[o++] = (char)(0x80 | (c & 0x3F)); }
        else { line[o++] = (char)(0xE0 | (c >> 12)); line[o++] = (char)(0x80 | ((c >> 6) & 0x3F)); line[o++] = (char)(0x80 | (c & 0x3F)); }
    }
    line[o++] = '\r'; line[o++] = '\n';
    sceIoMkdir("ms0:/MUSIC", 0777);
    SceUID fd = sceIoOpen(PORTABLE_PATH, PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (fd < 0) { toast("Could not write the Portable Playlist."); return; }
    sceIoWrite(fd, line, (SceSize)o);
    sceIoClose(fd);
    toast("1 song was added to the Portable Playlist.");
}

static void portable_clear(void)
{
    sceIoRemove(PORTABLE_PATH);
    toast("All songs were removed from the Portable Playlist.");
}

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

        int grouped = (axis == AX_ALBUMS || axis == AX_ARTISTS || axis == AX_GENRES ||
                       axis == AX_PLAYLISTS);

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

        /* SQUARE: add the song under the cursor to the Portable Playlist (PMC's "add to portable
         * playlist"). Not on the "play all" row, and not on the grouped axes. */
        if (!grouped && pressed(b, PSP_CTRL_SQUARE) && cur >= na && cur - na < g_view_n)
            portable_add(g_view[cur - na]);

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
            if (axis == AX_ALBUMS)         rebuild_groups(0);
            else if (axis == AX_ARTISTS)   rebuild_groups(1);
            else if (axis == AX_GENRES)    rebuild_groups(2);
            else if (axis == AX_PLAYLISTS) rebuild_playlists();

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

                    if (axis == AX_PLAYLISTS && gi == 0 && count > 0 && pressed(nb, PSP_CTRL_SQUARE))
                    {
                        g_prev = nb;
                        if (confirm("Remove all songs from the Portable Playlist?", ""))
                        {
                            portable_clear();
                            rebuild_playlists();
                            ecur = 0;
                        }
                        reset_list_anim();
                        fade_begin();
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
/* ---- pictures: PMC's Now Playing for pictures -------------------------------------------
 * pmcshell's own views: "Pictures, Exclusive" (0x13ab0) is the picture alone; "Pictures, Info"
 * (0x13b80) lays METRICS rectangle 109 = (0,4)-(320,32) over its top, filled with colour 250
 * (#484848) at alpha 127, the name left in DRAWMODE 121 (Tahoma 9 bold white at 16,24) and a
 * right-aligned field in 122 (Tahoma 9 at 304,24), then calls the mini now-playing bar (0x43ff0).
 * Class 0x13c48 is the slide show's settings: check boxes from rectangle 121 (45,44)-(255,63),
 * colours 200/210/252, and the shell's strings "Shuffle", "Transitions: %d sec", "Show music".
 * Triangle cycles Info, Exclusive and the settings, as it cycles the music views. The picture
 * is painted by the CPU at full resolution; emulator builds keep the mosaic. */

static unsigned int *g_picbuf;
static char g_pickey[KI_PATH_MAX];
static int g_picview;                          /* 0 Info, 1 Exclusive, 2 slide-show settings */
static int g_ss_shuffle, g_ss_secs = 1, g_ss_music = 1, g_ss_sel;
static const int SS_SECS[5] = { 3, 5, 10, 15, 30 };
static volatile int g_in_slideshow;            /* keeps the screen awake (power_hook) */

/* PMC's mini now-playing bar (0x43ff0): colour 251 (#484848) at alpha 127, the headphones in
 * rectangle 157 (18,194) 32x32, the song in DRAWMODE 123 (Tahoma 9 bold white, 56,208), artist
 * and album in 124 (Tahoma 9 #D1D1D1, 56,224), white status icons. The band is rectangle 113,
 * (0,212)-(320,236) by the METRICS segmentation, which would leave the title above it; it is
 * drawn here over everything the bar holds, as rectangle 153 (0,185)-(320,236) spans it. */
static void minibar11(void)
{
    if (g_qn <= 0 || ki_audio_state() == KI_STOPPED) return;
    const NpTrack *t = &g_q[g_qat];
    unsigned short title[KI_TAG_TITLE], aa[KI_TAG_SHORT], bb[KI_TAG_SHORT], ab[KI_TAG_SHORT * 2];
    np_title_u(t->path, &t->tags, title, KI_TAG_TITLE);
    np_artist_album(t->path, &t->tags, aa, bb);
    int n = 0;
    for (int i = 0; aa[i] && n < KI_TAG_SHORT * 2 - 1; i++) ab[n++] = aa[i];
    for (int i = 0; bb[i] && n < KI_TAG_SHORT * 2 - 1; i++) ab[n++] = bb[i];
    ab[n] = 0;
    r11(0, 185, W11, 51, 0x7F484848u);
    if (!pk_img(PK_HEADPHONES, X11(18), Y11(194), L11(32), L11(32), 0, 0))
        r11(18, 194, 32, 32, PMC_SUB);
    tcu11(PK_TAHOMA_B, 56.0f, 208.0f, 226.0f + DW11, PMC_BODY, title);
    tcu11(PK_TAHOMA, 56.0f, 224.0f, 226.0f + DW11, 0xFFD1D1D1u, ab);
    status11(0);
}

/* Starts the frame from the picture: the CPU-painted full-resolution copy when it can, else the
 * mosaic, else a line saying why there is no picture. */
static void pic_frame(const char *path)
{
    ki_photo_load(path);
    if (ki_photo_have())
    {
        if (!g_picbuf) g_picbuf = (unsigned int *)memalign(64, 480 * 272 * 4);
        if (g_picbuf && (!strcmp(g_pickey, path) || ki_photo_frame(g_picbuf)))
        {
            snprintf(g_pickey, sizeof(g_pickey), "%s", path);
            ui_begin_image(g_picbuf);
            return;
        }
    }
    ui_begin(0xFF000000u);   /* black mat, like every photo viewer */
    if (ki_photo_have()) ki_photo_draw();
    else
    {
        char line[80];
        snprintf(line, sizeof(line), "cannot show this picture: %s", ki_photo_status());
        ui_text_ex(20.0f, 130.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, line);
    }
}

static void pic_settings11(void)
{
    r11(0, 0, W11, 240, 0xA0373737u);                 /* rectangle 117, colour 252 */
    const float x0 = 45.0f + DW11 * 0.5f, w = 210.0f;
    for (int i = 0; i < 3; i++)
    {
        float top = 44.0f + (float)i * 24.0f;           /* rectangle 121, then 24 apart as in music */
        int sel = (i == g_ss_sel);
        if (sel && !pk_img(PK_GEL_LIST, X11(x0), Y11(top), L11(w), L11(19), 1, 8))
            r11(x0, top, w, 19, PMC_GEL);
        unsigned int col = sel ? 0xFFFFFFFFu : 0xFFD1D1D1u;   /* colours 210 / 200 */
        float base = top + 14.0f;
        if (i == 1)
        {
            char s[32];
            snprintf(s, sizeof(s), "Transitions: %d sec", SS_SECS[g_ss_secs]);
            t11(PK_TAHOMA_B, x0 + 17.0f, base, col, 0, s);
            continue;
        }
        int on = (i == 0) ? g_ss_shuffle : g_ss_music;
        if (!pk_cell_sz(115, 4, 1, (sel ? 2 : 0) + (on ? 1 : 0), X11(x0 + 4), Y11(top + 4), L11(11), L11(11)))
            r11(x0 + 4, top + 4, 11, 11, on ? col : 0x40000000u);
        t11(PK_TAHOMA_B, x0 + 21.0f, base, col, 0, i == 0 ? "Shuffle" : "Show music");
    }
}

/* Views pictures from g_view[at]; `slideshow` starts it playing. Returns where it ended. */
static int photo_view(int at, int slideshow)
{
    if (g_view_n <= 0) return 0;
    int playing = slideshow, frames = 0, last = -1;
    float fade = 1.0f;
    if (slideshow && g_ss_shuffle && g_view_n > 1) at = rand() % g_view_n;
    {
        SceCtrlData p0;
        sceCtrlReadBufferPositive(&p0, 1);
        g_prev = p0.Buttons;
    }
    for (;;)
    {
        SceCtrlData p2;
        sceCtrlReadBufferPositive(&p2, 1);
        unsigned int nb = p2.Buttons;
        g_held_frames = (nb == g_prev) ? g_held_frames + 1 : 0;
        g_in_slideshow = playing;

        const KiEntry *e = &g_list.items[g_view[at]];
        if (at != last) { fade = 1.0f; frames = 0; last = at; }
        pic_frame(e->path);

        char name[KI_NAME_MAX], pos[32];
        stem(e->name, name, sizeof(name));
        snprintf(pos, sizeof(pos), "%d of %d", at + 1, g_view_n);
        if (g_layout11)
        {
            if (g_picview == 0)
            {
                r11(0, 4, W11, 28, 0x7F484848u);
                tc11(PK_TAHOMA_B, 16.0f, 24.0f, 224.0f + DW11 - w11(PK_TAHOMA, pos), PMC_BODY, name);
                t11(PK_TAHOMA, 304.0f + DW11, 24.0f, PMC_BODY, 1, pos);
                if (!playing || g_ss_music) minibar11();
            }
            else if (g_picview == 2) pic_settings11();
        }
        else
        {
            /* Filename along the bottom, on a dim strip so it reads over any photo. */
            ui_rect(0, 256, 480, 16, 0xA0000000u);
            ui_text_clip(8.0f, 268.0f, 380.0f, PMC_BODY, PMC_SZ_SUB, name);
            char r[48];
            snprintf(r, sizeof(r), "%s%s", playing ? "slide show   " : "", pos);
            ui_text_ex(472.0f - ui_width(r, PMC_SZ_SUB), 268.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, r);
        }
        if (fade > 0.0f)
        {
            ui_rect(0, 0, 480, 272, ((unsigned int)(fade * 255.0f) << 24));
            fade -= 0.08f;
        }
        ui_end();

        int step = 0;
        if (g_layout11 && pressed(nb, PSP_CTRL_TRIANGLE)) g_picview = (g_picview + 1) % 3;
        if (g_layout11 && g_picview == 2)
        {
            if (repeated(nb, PSP_CTRL_DOWN) && g_ss_sel < 2) g_ss_sel++;
            if (repeated(nb, PSP_CTRL_UP) && g_ss_sel > 0) g_ss_sel--;
            int dir = pressed(nb, PSP_CTRL_RIGHT) ? 1 : pressed(nb, PSP_CTRL_LEFT) ? -1 : 0;
            if (pressed(nb, PSP_CTRL_CROSS) || dir)
            {
                if (g_ss_sel == 0) g_ss_shuffle = !g_ss_shuffle;
                else if (g_ss_sel == 2) g_ss_music = !g_ss_music;
                else g_ss_secs = (g_ss_secs + (dir < 0 ? 4 : 1)) % 5;
            }
        }
        else
        {
            if (pressed(nb, PSP_CTRL_RIGHT)) step = +1;
            if (pressed(nb, PSP_CTRL_LEFT))  step = -1;
            if (pressed(nb, PSP_CTRL_CROSS) || pressed(nb, PSP_CTRL_START)) { playing = !playing; frames = 0; }
        }
        if (playing && ++frames >= SS_SECS[g_ss_secs] * 60) step = +2;   /* +2: the slide show's own step */

        if (step)
        {
            if (step == 2 && g_ss_shuffle && g_view_n > 1)
            {
                int n = rand() % (g_view_n - 1);
                at = n >= at ? n + 1 : n;
            }
            else if (step > 0) at = (at + 1 < g_view_n) ? at + 1 : (playing ? 0 : at);
            else               at = (at > 0) ? at - 1 : (playing ? g_view_n - 1 : 0);
            frames = 0;
        }

        int leave = pressed(nb, PSP_CTRL_CIRCLE);
        g_prev = nb;
        if (leave) break;
    }
    g_in_slideshow = 0;
    return at;
}

static void splash(void)
{
    const char *title = "Neptune Media Center";
    const char *ver   = "version " KIYOMI_VERSION;
    float tx = (480.0f - ui_width(title, PMC_SZ_PIVOT)) * 0.5f;
    float vx = (480.0f - ui_width(ver,   PMC_SZ_SUB))   * 0.5f;

    /* With the PMC theme the splash is PMC's own startup picture and chime, the name and version
     * set low over it; without, Neptune's drawn one. */
    const unsigned int *pic = (g_layout_mode == LAYOUT_PMC43) ? pk_splash11() : pk_splash();
    if (pic) pk_sound(PK_SND_START);

    fade_begin();
    for (int f = 0; ; f++)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;

        if (pic)
        {
            ui_begin_image(pic);
            ui_rect(0, 222, 480, 50, 0x60000000);
            ui_text_ex(tx, 246.0f, PMC_BODY, PMC_SZ_PIVOT, 0.0f, title);
            ui_text_ex(vx, 264.0f, PMC_BODY, PMC_SZ_SUB,   0.0f, ver);
            if (g_layout11) status11(0);   /* PMC's "Now Playing: Welcome" (0x37a08) draws them */
        }
        else
        {
            ui_begin(PMC_BG_BOT);
            pmc_bg();
            watermark("neptune", 436, PMC_WM, PMC_SZ_WM);
            ui_text_ex(tx, 118.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, title);
            ui_text_ex(vx, 146.0f, PMC_SUB,   PMC_SZ_SUB,   0.0f, ver);
        }
        fade_draw();
        ui_end();

        int skip = (b != 0 && g_prev == 0);
        g_prev = b;
        if (skip || f >= 120) break;   /* ~2s at 60fps, or any press */
    }
    fade_begin();
}

/* ---- PMC: confirmation, About contents, power ------------------------------------------- */

/* PMC asks before anything it cannot undo. Two choices, "no" first so a stray X is harmless.
 * Returns 1 for yes. */
static int confirm(const char *line1, const char *line2)
{
    int sel = 1;   /* 0 yes, 1 no */
    fade_begin();
    for (;;)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;
        g_held_frames = (b == g_prev) ? g_held_frames + 1 : 0;

        ui_begin(PMC_BG_BOT);
        if (g_layout11)
        {
            static const char *const YN[2] = { "yes", "no" };
            bg11();
            wm11("settings", 310.0f + DW11, 121.0f, PMC_WM);
            band11();
            t11(PK_SEGOE(21), 16.0f, 27.0f, PMC_TITLE, 0, "Settings");
            msgbox11(line1, line2, YN, 2, sel);
        }
        else
        {
            pmc_bg();
            watermark("settings", 436, PMC_WM, PMC_SZ_WM);
            ui_text_ex(16.0f, 34.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "Settings");
            ui_text_ex(40.0f, 96.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, line1);
            ui_text_ex(40.0f, 118.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, line2);
            for (int i = 0; i < 2; i++)
            {
                int y = 170 + i * 30;
                if (i == sel && !pk_img(PK_GEL_LIST, 0, y - GEL_RISE, 480, GEL_H, 1, 8))
                    ui_rect(0, y - GEL_RISE, 480, GEL_H, PMC_GEL);
                ui_text_ex(40.0f, (float)y, PMC_BODY, PMC_SZ_ROW, 0.0f, i == 0 ? "yes" : "no");
            }
            draw_status();
        }
        fade_draw();
        ui_end();

        if (repeated(b, PSP_CTRL_DOWN) || repeated(b, PSP_CTRL_UP) ||
            (g_layout11 && (pressed(b, PSP_CTRL_LEFT) || pressed(b, PSP_CTRL_RIGHT)))) sel = !sel;
        int go = pressed(b, PSP_CTRL_CROSS);
        int back = pressed(b, PSP_CTRL_CIRCLE);
        g_prev = b;
        if (back) { fade_begin(); return 0; }
        if (go)   { fade_begin(); return sel == 0; }
    }
}

/* Free and total space on the memory stick, in bytes. 0/0 if the stick will not say. */
static void stick_space(unsigned long long *total, unsigned long long *free_b)
{
    struct { unsigned max_clusters, free_clusters, max_sectors, sector_size, sectors_per_cluster; } info;
    void *arg = &info;
    memset(&info, 0, sizeof(info));
    *total = *free_b = 0;
    if (sceIoDevctl("ms0:", 0x02425818, &arg, sizeof(arg), NULL, 0) < 0) return;
    unsigned long long cl = (unsigned long long)info.sector_size * info.sectors_per_cluster;
    *total  = cl * info.max_clusters;
    *free_b = cl * info.free_clusters;
}

static void gb_text(char *out, int cap, unsigned long long bytes, const char *what)
{
    unsigned long long tenths = bytes * 10ULL / (1024ULL * 1024ULL * 1024ULL);
    snprintf(out, (size_t)cap, "%u.%u GB %s", (unsigned)(tenths / 10), (unsigned)(tenths % 10), what);
}

/* Distinct albums among the songs the tag index knows (case-insensitive), or -1 without an index. */
static int cmp_album_ptr(const void *a, const void *b)
{
    return ucs2_casecmp(*(const unsigned short *const *)a, *(const unsigned short *const *)b);
}

static int count_albums(const KiList *L)
{
    KiTags *tags = (KiTags *)calloc((size_t)L->count, sizeof(KiTags));
    unsigned char *valid = (unsigned char *)calloc((size_t)L->count, 1);
    const unsigned short **al = (const unsigned short **)malloc(sizeof(*al) * (size_t)L->count);
    int albums = -1;
    if (tags && valid && al && ki_idx_load(L, tags, valid) >= 0)
    {
        int n = 0;
        for (int i = 0; i < L->count; i++)
            if (valid[i] && tags[i].have && tags[i].album[0]) al[n++] = tags[i].album;
        qsort(al, (size_t)n, sizeof(*al), cmp_album_ptr);
        albums = 0;
        for (int i = 0; i < n; i++)
            if (i == 0 || ucs2_casecmp(al[i - 1], al[i])) albums++;
    }
    free(tags); free(valid); free(al);
    return albums;
}

/* PMC's "About contents": how much of each kind is on the stick, and how full it is. Counts come
 * from a scan into a scratch list, so the list the browser is showing is not disturbed. */
static void about_contents(void)
{
    int counts[4] = { -1, -1, -1, -1 };     /* songs, pictures, videos, tv programs */
    int capped[4] = { 0, 0, 0, 0 };
    int albums = -1;                        /* PMC lists albums too: from the tag index */
    KiList tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.capacity = 2048;
    tmp.items = (KiEntry *)malloc(sizeof(KiEntry) * (size_t)tmp.capacity);

    say_scanning();
    if (tmp.items)
    {
        ki_scan(&tmp, "ms0:/MUSIC", MUSIC_EXTS, 6);
        ki_scan_add(&tmp, "ms0:/PSP/MUSIC", MUSIC_EXTS, 6);
        counts[0] = tmp.count; capped[0] = tmp.truncated;
        if (g_layout11 && tmp.count > 0) albums = count_albums(&tmp);
        ki_scan(&tmp, "ms0:/PICTURE", PIC_EXTS, 6);
        counts[1] = tmp.count; capped[1] = tmp.truncated;
        ki_scan(&tmp, "ms0:/VIDEO", VIDEO_EXTS, 6);
        counts[2] = tmp.count; capped[2] = tmp.truncated;
        ki_scan(&tmp, TV_ROOT, VIDEO_EXTS, 6);
        counts[3] = tmp.count; capped[3] = tmp.truncated;
        free(tmp.items);
    }
    unsigned long long total = 0, free_b = 0;
    stick_space(&total, &free_b);

    static const char *const WHAT[4] = { "songs", "pictures", "videos", "tv programs" };
    char line[4][48], used[32], avail[32];
    for (int i = 0; i < 4; i++)
    {
        if (counts[i] < 0) snprintf(line[i], sizeof(line[i]), "---  %s", WHAT[i]);
        else snprintf(line[i], sizeof(line[i]), "%d%s  %s", counts[i], capped[i] ? "+" : "", WHAT[i]);
    }
    if (total) { gb_text(used, sizeof(used), total - free_b, "used"); gb_text(avail, sizeof(avail), free_b, "free"); }
    else       { snprintf(used, sizeof(used), "--- GB used"); snprintf(avail, sizeof(avail), "--- GB free"); }

    fade_begin();
    for (;;)
    {
        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);
        unsigned int b = pad.Buttons;

        ui_begin(PMC_BG_BOT);
        if (g_layout11)
        {
            int val[5] = { counts[3], counts[0], albums, counts[1], counts[2] };
            int cap[5] = { capped[3], capped[0], 0, capped[1], capped[2] };
            draw_about_contents11(val, cap, used, avail);
            fade_draw();
            ui_end();
            int back11 = pressed(b, PSP_CTRL_CIRCLE) || pressed(b, PSP_CTRL_CROSS);
            g_prev = b;
            if (back11) break;
            continue;
        }
        pmc_bg();
        watermark("settings", 436, PMC_WM, PMC_SZ_WM);
        ui_text_ex(16.0f, 34.0f, PMC_TITLE, PMC_SZ_PIVOT, 0.0f, "About contents");
        for (int i = 0; i < 4; i++)
            ui_text_ex(40.0f, 86.0f + (float)i * 26.0f, PMC_BODY, PMC_SZ_ROW, 0.0f, line[i]);
        ui_text_ex(40.0f, 206.0f, PMC_SUB, PMC_SZ_ROW, 0.0f, used);
        ui_text_ex(40.0f, 230.0f, PMC_SUB, PMC_SZ_ROW, 0.0f, avail);
        if (total)
        {
            int w = (int)(300ULL * (total - free_b) / total);
            ui_rect(220, 200, 240, 8, 0x60FFFFFF);
            ui_rect(220, 200, w * 240 / 300, 8, PMC_GEL);
        }
        ui_text_ex(16.0f, 256.0f, PMC_SUB, PMC_SZ_SUB, 0.0f, "O   back");
        fade_draw();
        ui_end();

        int back = pressed(b, PSP_CTRL_CIRCLE) || pressed(b, PSP_CTRL_CROSS);
        g_prev = b;
        if (back) break;
    }
    fade_begin();
}

/* Runs once per frame from ui_end. Keeps the screen awake through a film (PMPlayer does the
 * same), keeps it on everywhere when Backlight says "always on", and puts the PSP to sleep after
 * the Auto power off time with no input and nothing playing. */

static unsigned int g_last_input_us;

/* Which queue entry plays after the current one, by the repeat mode; -1 = none. */
static int queue_next_index(void)
{
    if (g_qn <= 0) return -1;
    if (g_repeat == REP_ONE)   return g_qat;
    if (g_qat + 1 < g_qn)      return g_qat + 1;
    if (g_repeat == REP_ALL)   return 0;     /* wrap */
    return -1;
}

/* Every frame (power_hook): moves the music queue on when a song ends — on any screen, so a
 * slide show with music keeps going — and keeps the decoder told which song a crossfade would
 * go into. The queue walks in order: a hidden duplicate was never put in it, and a shuffled view
 * was snapshotted already shuffled, so the queue order IS the play order. */
static void queue_tick(void)
{
    if (g_in_video || g_qn <= 0) return;
    if (ki_audio_take_advanced())
    {
        const char *now = ki_audio_now_path();
        for (int k = 0; k < g_qn; k++)
        {
            int i = (g_qat + 1 + k) % g_qn;
            if (!strcmp(g_q[i].path, now)) { g_qat = i; break; }
        }
        a_prog = 0.0f;
        g_viz_info_until = g_frame + 240;
    }
    else if (ki_audio_take_finished())
    {
        int next = queue_next_index();
        if (next >= 0)
        {
            g_qat = next;
            ki_audio_play(g_q[g_qat].path);
            a_prog = 0.0f;
            g_viz_info_until = g_frame + 240;
        }
    }
    int nx = g_xfade ? queue_next_index() : -1;
    ki_audio_set_next(nx >= 0 ? g_q[nx].path : NULL);
    ki_audio_set_crossfade(g_xfade ? XFADE_MS : 0);
}

static void power_hook(void)
{
    g_frame++;
    SceCtrlData p;
    sceCtrlPeekBufferPositive(&p, 1);
    unsigned int now = sceKernelGetSystemTimeLow();
    if (p.Buttons) g_last_input_us = now;

    queue_tick();

    if (g_in_video)          scePowerTick(PSP_POWER_TICK_ALL);
    else if (g_backlight_on || g_in_slideshow) scePowerTick(PSP_POWER_TICK_DISPLAY);

    int mins = AUTOOFF_MIN[g_autooff_sel];
    if (mins > 0 && !g_in_video && !g_in_slideshow && ki_audio_state() != KI_PLAYING &&
        now - g_last_input_us > (unsigned int)mins * 60u * 1000000u)
    {
        g_last_input_us = now;          /* so waking up does not put it straight back to sleep */
        scePowerRequestSuspend();
    }
}

void pmc_run(KiEntry *items, int capacity)
{
    g_list.items    = items;
    g_list.capacity = capacity > 2048 ? 2048 : capacity;   /* g_order bounds this */
    g_list.count    = 0;

    int start_sel = 0;

    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_DIGITAL);

    /* The PMC theme pack, if the stick has one. Without it everything below draws Neptune's own
     * way, exactly as before. */
    pk_load();
    theme_apply();
    g_last_input_us = sceKernelGetSystemTimeLow();
    ui_set_frame_hook(power_hook);

    splash();

#ifdef KI_AUTOPLAY
    /* Test builds only — see the Makefile. Plays one file, then carries on into the normal UI. */
    video_play(KI_AUTOPLAY);
#endif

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
        if (g_start[start_sel].kind == ROW_TV)
        {
            a_pivot = 0.0f;
            a_pivot_prev = NULL;
            a_pivot_dir = 1;
            browse_tv();
            start_gel_target(start_sel, &a_sx, &a_sw);
            a_sy = start_y0() + (float)(start_sel * START_DY);
            fade_begin();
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
                        g_eq_sel = (g_eq_sel + 1) % KI_EQ_COUNT;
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
                    else if (sel == SET_BACKLIGHT)
                    {
                        g_backlight_on = !g_backlight_on;
                    }
                    else if (sel == SET_AUTOOFF)
                    {
                        g_autooff_sel = (g_autooff_sel + 1) % 4;
                    }
                    else if (sel == SET_VISUAL)
                    {
                        wv_select(wv_next_collection(wv_current()));
                    }
                    else if (sel == SET_LAYOUT)
                    {
                        /* PMC 16:9 and classic. (The 4:3 PMC layout stays in the code for
                         * reference but is no longer offered.) */
                        g_layout_mode = (g_layout_mode == LAYOUT_PMC169) ? LAYOUT_CLASSIC : LAYOUT_PMC169;
                        layout_apply();
                    }
                    else if (sel == SET_ABOUT)
                    {
                        g_prev = b;
                        about_contents();
                    }
                    else if (sel == SET_THEME && pk_present())
                    {
                        /* PMC -> PMC without sounds -> Neptune -> PMC */
                        if (pk_on() && pk_sounds_on())  pk_set_sounds(0);
                        else if (pk_on())               pk_set_on(0);
                        else                            { pk_set_on(1); pk_set_sounds(1); }
                        theme_apply();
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
                    else if (sel == SET_RESTORE &&
                             (g_prev = b, confirm("This restores the original settings.",
                                                  "Do you want to continue?")))
                    {
                        /* Nothing is persisted to the stick, so "restore" just puts every in-memory
                         * toggle back to its default and re-applies the ones with side effects. */
                        g_dedup = 1; g_viz_on = 1; g_bright = 0; g_eq_sel = 0; g_clock24 = 1;
                        pk_set_on(1); pk_set_sounds(1); theme_apply();
                        g_backlight_on = 0; g_autooff_sel = 0;
                        g_layout_mode = LAYOUT_PMC169; layout_apply();
                        wv_select(1);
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
                        NULL, 1, PIC_ACTIONS);
            fade_draw();
            ui_end();

            const int pna = count_actions(PIC_ACTIONS);
            if (repeated(b, PSP_CTRL_DOWN) && cur < g_view_n + pna - 1) cur++;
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

            /* ---- pictures: X opens the viewer; "play slide show" starts one ---- */
            if (pressed(b, PSP_CTRL_CROSS) && g_view_n > 0)
            {
                int at = (cur < pna) ? photo_view(0, 1) : photo_view(cur - pna, 0);
                cur = at + pna;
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
