/* Windows Media Player 8's visualizations, recreated — see wmpvis.h.
 *
 * Matched against the real ones: WMP 8's own effect DLLs (from Hamza's XP disc) were run in a
 * small local host and fed the same music, and every preset here was compared with what they
 * drew (reference/wmp_xp, local only). Nothing of theirs is in this file; the families:
 *
 *   Ambience        one brightness buffer carried from frame to frame through a warp field, white
 *                   "lightning" waveforms drawn into it in each preset's shape, coloured through a
 *                   palette whose two hues drift (the background tint and the smoke colour).
 *   Bars and Waves  drawn at full resolution: thin green bars with peak dots, solid spectrum
 *                   fills, a one-pixel scope.
 *   Musical Colors  a history of the last 32 spectra, painted as ribbons, bands, columns and
 *                   dots with each older one shifted (that is the 3D), plus the star, the fan
 *                   and the dotted road.
 *   Particle        a 3D grid of dots whose heights are that history.
 *   Plenoptic       little gas flames on a blue base, two-colour smoke, the Vox band.
 *   Spikes          the red spectrum star, the dotted amoeba.
 *   Battery         WMP 8 shows only "Randomization", a kaleidoscope engine that never stops
 *                   changing; its 25 named moods here run on a feedback engine of their own.
 *
 * Low-resolution families draw at 240x136 and are smoothed up; the line and column families
 * draw at 480x272 directly. Switching presets blends over 0.4 s. Plain C. */

#include <math.h>
#include <string.h>
#include <stdlib.h>

#include "wmpvis.h"

typedef unsigned int u32;

#define LW 240
#define LH 136
#define NPIX (LW * LH)
#define CX (LW / 2)
#define CY (LH / 2)
#define HW WV_W
#define HH WV_H
#define PI 3.14159265f
#define NB 128          /* spectrum bins for the WMP-style displays */
#define HN 32           /* rows of spectrum history */
#define RGB(r, g, b) ((u32)(((b) << 16) | ((g) << 8) | (r)))

/* ---- the table ------------------------------------------------------------------------------ */

enum { C_AMBIENCE, C_BARS, C_BATTERY, C_MUSICAL, C_PARTICLE, C_PLENOPTIC, C_SPIKES, C_COUNT };
static const char *const COLL[C_COUNT] = {
    "Ambience", "Bars and Waves", "Battery", "Musical Colors", "Particle", "Plenoptic", "Spikes"
};

/* Warp fields: how last frame's picture becomes this frame's background. */
enum { F_CLEAR, F_FADE, F_ZOOMIN, F_ZOOMOUT, F_ROT, F_SWIRL, F_RIPPLE, F_RISE, F_FALL, F_WINDMILL,
       F_XSPOT, F_DRAIN, F_BLENDER, F_BUBBLE, F_THINGUS, F_TUNNEL, F_WAVEX, F_SMOKE, F_BOIL };

/* What moves the field's strength from frame to frame. */
enum { A_CONST, A_BASS, A_SINE, A_BEAT, A_VOL };

/* Battery's elements. */
enum { I_NONE, I_MIST, I_SCOPE, I_RING, I_SPIKES, I_PART, I_FOUNTAIN, I_DOTS, I_CIRCLES, I_LINES,
       I_SPIRO, I_BLOB, I_STAR, I_VOX, I_SPECRING };

/* Renderers. */
enum { K_RANDOM, K_AMB, K_BARS, K_FILL, K_SCOPE, K_MC, K_DOTPLANE, K_FLAME, K_SMOKE2, K_VOX,
       K_SPIKE, K_AMOEBA, K_BATT };

/* Musical Colors styles. */
enum { MC_NIGHT, MC_MOTION, MC_AURORA, MC_RHYTHM, MC_STAR, MC_EGREEN, MC_SOFTFIRE, MC_SILK,
       MC_CUTOUT, MC_ROLLFIRE, MC_SPRAY, MC_ACID, MC_HARDROCK, MC_SWIRL, MC_BLUEFLAME, MC_CRITTER,
       MC_RAINBOW, MC_HIGHWAY, MC_ICE };

/* Ambience waveform shapes. */
enum { W_H2, W_H1, W_X, W_D2, W_RING, W_STAR4, W_VBOT, W_V2, W_RINGS };

/* Palettes: five colour stops, 0xRRGGBB, spread over 256 entries. */
enum { P_BLUEBARS, P_OCEAN, P_FIRE, P_SCOPE, P_RAINBOW, P_GOLD, P_ELECTRIC, P_HOT, P_YELLOW,
       P_NEON, P_ICE, P_SEPIA, P_PURPLE, P_PINK, P_EMERALD, P_HORIZON, P_TOXIC, P_GREY,
       P_STRAWBERRY, P_WORLD, P_LAVENDER, P_TEAL, P_DISCO, P_SPIDER, P_DEEP,
       P_AURORA2, P_SILKWAVE, P_FIREB, P_WATER, P_HOTSPRAY, P_ACID2, P_YELLOW2, P_CRITTER,
       P_PARTICLE, P_AMOEBA, P_SPIKE, P_FLAME, P_COUNT };
static const u32 PAL[P_COUNT][5] = {
    { 0x000000, 0x0A2A8C, 0x1E78E6, 0x78D2FF, 0xFFFFFF },   /* blue bars */
    { 0x000000, 0x002A3C, 0x00788C, 0x50D2C8, 0xE6FFFF },   /* ocean */
    { 0x000000, 0x6E0000, 0xE63C00, 0xFFB400, 0xFFFFC8 },   /* fire */
    { 0x000000, 0x003C00, 0x00B428, 0x78FF78, 0xFFFFFF },   /* scope */
    { 0xFF0000, 0xFFDC00, 0x00E650, 0x0050FF, 0xDC00FF },   /* rainbow */
    { 0x000000, 0x503200, 0xC88C00, 0xFFDC50, 0xFFFFFF },   /* gold */
    { 0x000000, 0x005000, 0x28D200, 0xB4FF50, 0xFFFFFF },   /* electric green */
    { 0x14001E, 0xA0005A, 0xFF3C3C, 0xFFA000, 0xFFF0B4 },   /* hot */
    { 0x000000, 0x5A4600, 0xF0C800, 0xFFF064, 0xFFFFFF },   /* yellow */
    { 0x0A0014, 0xFF00B4, 0x5000FF, 0x00F0FF, 0xFFFFFF },   /* neon */
    { 0x001428, 0x2878B4, 0x8CDCFF, 0xFFFFFF, 0xB4E6FF },   /* ice */
    { 0x0A0500, 0x50321E, 0xA0784B, 0xE6C896, 0xFFF5E1 },   /* sepia */
    { 0x050014, 0x3C0064, 0x9628C8, 0xE68CFF, 0xFFFFFF },   /* purple */
    { 0x14000A, 0x780046, 0xE63C96, 0xFFA0D2, 0xFFFFFF },   /* pink */
    { 0x000A05, 0x005A32, 0x00C878, 0xC81E50, 0xFFFFFF },   /* emerald / ruby */
    { 0x000000, 0x1E0A00, 0xC85000, 0xFFC864, 0xFFFFFF },   /* event horizon */
    { 0x000000, 0x1E5000, 0x8CF000, 0x8C00C8, 0xF0FFDC },   /* toxic */
    { 0x000000, 0x282832, 0x6E6E82, 0xBEBED2, 0xFFFFFF },   /* grey */
    { 0x0A0000, 0x780014, 0xE61E3C, 0xFF8CA0, 0xFFF0F0 },   /* strawberry */
    { 0x000514, 0x003C8C, 0x00A05A, 0x78C8FF, 0xFFFFFF },   /* the world */
    { 0x0A0514, 0x3C2864, 0x8C78C8, 0xD2C8F0, 0xFFFFFF },   /* lavender */
    { 0x000A0A, 0x00463C, 0x28A096, 0x96E6DC, 0xFFFFFF },   /* teal */
    { 0x0A000A, 0xC800C8, 0x00C8FF, 0xFFE600, 0xFFFFFF },   /* disco */
    { 0x000000, 0x3C3C3C, 0x969696, 0xC81414, 0xFFFFFF },   /* spider */
    { 0x00000A, 0x0A0A50, 0x2814A0, 0x8C3CDC, 0xF0DCFF },   /* deep */
    { 0xFFFFFF, 0xFFBEBE, 0xE63C28, 0x780A00, 0x1E0000 },   /* Aurora: new white .. old dark red */
    { 0x00E0FF, 0xFFFFFF, 0xFF2040, 0xC000C0, 0x1010A0 },   /* Silky Wave: new cyan .. old blue */
    { 0x000000, 0x780000, 0xE62800, 0xFF9600, 0xFFF03C },   /* fire, black to yellow */
    { 0x005A6E, 0x00D2F0, 0x96F0FF, 0xFFFFFF, 0xFFFFFF },   /* Water Spray */
    { 0x640000, 0xE61E00, 0xFF7800, 0xFFD200, 0xFFFAB4 },   /* Hot Spray */
    { 0xFF00C8, 0xFF78A0, 0xF0F000, 0x96E600, 0x008C00 },   /* Acid Rock */
    { 0x783C00, 0xF08C00, 0xFFC800, 0xFFF078, 0xFFFFFF },   /* Yellow Swirl */
    { 0x00DCDC, 0x00C83C, 0xF0E600, 0xFF8C00, 0xFF1E1E },   /* Critter Rock */
    { 0xC80028, 0xE6288C, 0xAA28C8, 0x3C50FF, 0x78AAFF },   /* Particle: low red .. high blue */
    { 0x0A3C0A, 0x2E8C2E, 0x50B450, 0x8CDC8C, 0xC8F0C8 },   /* Amoeba greens */
    { 0x3C0000, 0x8C0000, 0xD20A0A, 0xFF2814, 0xFF6450 },   /* Spike reds */
    { 0x000000, 0xB40000, 0xFF5000, 0xFFDC00, 0xFFFFA0 },   /* gas flame */
};

typedef struct {
    unsigned char coll;
    const char *name;
    unsigned char kind, a, b, c;            /* renderer and its small settings */
    float f;
    unsigned char pal;
    /* Battery's own engine */
    unsigned char field, amp, decay, sym;   /* decay /256 per frame; sym 0 / 1 mirror / 2 four-way */
    unsigned char inj[3];
    unsigned char cyc;
    float fk, ik;
} Preset;

#define AMB(n, fld, shape, dec, fk, am)   { C_AMBIENCE, n, K_AMB, fld, shape, dec, fk, 0, 0, am, 0, 0, { 0, 0, 0 }, 0, 0, 0 }
#define MC(n, style, pl, a2, f_)          { C_MUSICAL, n, K_MC, style, a2, 0, f_, pl, 0, 0, 0, 0, { 0, 0, 0 }, 0, 0, 0 }
#define ONE(cl, n, kd, a_, b_, pl)        { cl, n, kd, a_, b_, 0, 0, pl, 0, 0, 0, 0, { 0, 0, 0 }, 0, 0, 0 }
#define BATT(n, fld, am, dec, sy, i1, i2, i3, pl, cy, fk_, ik_) \
                                          { C_BATTERY, n, K_BATT, 0, 0, 0, 0, pl, fld, am, dec, sy, { i1, i2, i3 }, cy, fk_, ik_ }

static const Preset PRESETS[] = {
    /* ---- Ambience: smoke pushed around, white lightning in it ---- */
    ONE(C_AMBIENCE, "Random", K_RANDOM, 0, 0, 0),
    AMB("Swirl",            F_DRAIN,    W_H2,    253, 1.2f, A_BASS),
    AMB("Warp",             F_TUNNEL,   W_RINGS, 253, 1.0f, A_BASS),
    AMB("Anon",             F_ZOOMIN,   W_H1,    253, 0.8f, A_BASS),
    AMB("Falloff",          F_ZOOMIN,   W_H1,    254, 1.6f, A_CONST),
    AMB("Water",            F_RIPPLE,   W_H1,    253, 1.0f, A_CONST),
    AMB("Bubble",           F_ZOOMIN,   W_RINGS, 238, 1.9f, A_CONST),
    AMB("Dizzy",            F_ROT,      W_H2,    253, 2.0f, A_SINE),
    AMB("Windmill",         F_ROT,      W_D2,    253, 0.6f, A_SINE),
    AMB("Niagara",          F_RISE,     W_VBOT,  234, 1.5f, A_CONST),
    AMB("Blender",          F_BLENDER,  W_H1,    253, 1.0f, A_BASS),
    AMB("X Marks the Spot", F_ZOOMOUT,  W_X,     253, 0.6f, A_BASS),
    AMB("Down the Drain",   F_DRAIN,    W_V2,    253, 1.0f, A_BASS),
    AMB("Thingus",          F_SWIRL,    W_STAR4, 253, 2.0f, A_SINE),

    /* ---- Bars and Waves ---- */
    ONE(C_BARS, "Bars",       K_BARS,  0, 0, 0),
    ONE(C_BARS, "Ocean Mist", K_FILL,  0, 0, 0),
    ONE(C_BARS, "Fire Storm", K_FILL,  1, 0, 0),
    ONE(C_BARS, "Scope",      K_SCOPE, 0, 0, 0),

    /* ---- Battery ---- */
    ONE(C_BATTERY, "Randomization", K_RANDOM, 0, 0, 0),
    BATT("brightsphere",                F_ZOOMIN,   A_BASS,  246, 2, I_BLOB, I_RING, 0,          P_BLUEBARS,  2, 0.8f, 1.2f),
    BATT("cominatcha",                  F_TUNNEL,   A_BEAT,  248, 0, I_STAR, I_SPECRING, I_DOTS, P_HOT,       3, 1.2f, 1.2f),
    BATT("dandelionaid",                F_ZOOMOUT,  A_VOL,   249, 0, I_SPIKES, I_DOTS, 0,        P_YELLOW,    1, 0.7f, 0.9f),
    BATT("drinkdeep",                   F_DRAIN,    A_BASS,  250, 0, I_RING, I_SPECRING, 0,      P_DEEP,      2, 1.3f, 1.2f),
    BATT("eletriarnation",              F_THINGUS,  A_BEAT,  247, 1, I_LINES, I_SCOPE, 0,        P_ICE,       4, 1.4f, 1.2f),
    BATT("cottonstar",                  F_SWIRL,    A_SINE,  248, 2, I_STAR, I_RING, I_DOTS,     P_PINK,      2, 1.2f, 1.0f),
    BATT("gemstonematrix",              F_XSPOT,    A_BASS,  247, 2, I_SPECRING, I_RING, 0,      P_EMERALD,   3, 1.0f, 1.0f),
    BATT("sepiaswirl",                  F_SWIRL,    A_BASS,  250, 0, I_SCOPE, I_RING, 0,         P_SEPIA,     1, 1.3f, 1.2f),
    BATT("event horizon",               F_DRAIN,    A_CONST, 249, 0, I_RING, I_BLOB, 0,          P_HORIZON,   2, 2.0f, 1.4f),
    BATT("illuminator",                 F_ZOOMIN,   A_BEAT,  246, 0, I_STAR, I_BLOB, I_SPIKES,   P_GOLD,      2, 1.2f, 1.2f),
    BATT("i see the truth",             F_RIPPLE,   A_SINE,  248, 1, I_VOX, I_RING, 0,           P_PURPLE,    2, 1.2f, 1.0f),
    BATT("kaleidovision",               F_ROT,      A_SINE,  248, 2, I_LINES, I_SPECRING, I_DOTS,P_RAINBOW,   5, 1.2f, 1.2f),
    BATT("green is not your enemy",     F_WAVEX,    A_BASS,  249, 1, I_SCOPE, I_RING, 0,         P_ELECTRIC,  1, 1.4f, 1.2f),
    BATT("lotus",                       F_SWIRL,    A_BASS,  248, 2, I_SPIKES, I_RING, 0,        P_PINK,      2, 0.8f, 1.0f),
    BATT("relatively calm",             F_ZOOMOUT,  A_CONST, 251, 0, I_SCOPE, 0, 0,              P_TEAL,      1, 0.4f, 1.0f),
    BATT("sleepyspray",                 F_FALL,     A_CONST, 249, 0, I_FOUNTAIN, I_DOTS, I_RING, P_LAVENDER,  1, 0.5f, 1.0f),
    BATT("smoke or water?",             F_RIPPLE,   A_BASS,  250, 0, I_SCOPE, I_CIRCLES, 0,      P_GREY,      1, 1.0f, 1.2f),
    BATT("back to the groove",          F_TUNNEL,   A_BASS,  246, 1, I_MIST, I_RING, 0,          P_DISCO,     3, 1.0f, 1.0f),
    BATT("spider's last moment...",     F_BLENDER,  A_SINE,  248, 0, I_LINES, I_SPECRING, 0,     P_SPIDER,    1, 1.4f, 1.2f),
    BATT("strawberryaid",               F_ZOOMOUT,  A_BEAT,  247, 2, I_BLOB, I_RING, I_DOTS,     P_STRAWBERRY,2, 0.8f, 1.4f),
    BATT("the world",                   F_ROT,      A_CONST, 249, 0, I_RING, I_SPECRING, 0,      P_WORLD,     1, 0.6f, 1.2f),
    BATT("dance of the freaky circles", F_BUBBLE,   A_BEAT,  247, 1, I_CIRCLES, I_RING, 0,       P_RAINBOW,   4, 1.0f, 1.2f),
    BATT("my tornado is resting",       F_DRAIN,    A_SINE,  250, 0, I_SPIRO, I_RING, 0,         P_GREY,      1, 0.7f, 1.0f),
    BATT("hizodge",                     F_THINGUS,  A_BASS,  247, 2, I_SPIKES, I_DOTS, I_RING,   P_RAINBOW,   6, 1.2f, 1.0f),
    BATT("chemicalnova",                F_ZOOMIN,   A_BEAT,  246, 0, I_STAR, I_PART, I_RING,     P_TOXIC,     3, 1.6f, 1.2f),

    /* ---- Musical Colors: the spectrum's recent past, in perspective ---- */
    MC("Night Lights",     MC_NIGHT,     0,           0, 0),
    MC("Colors in Motion", MC_MOTION,    P_RAINBOW,   0, 0),
    MC("Aurora",           MC_AURORA,    P_AURORA2,   0, 0),
    MC("Rhythmic Colors",  MC_RHYTHM,    P_RAINBOW,   0, 0),
    MC("Star Power",       MC_STAR,      0,           0, 0),
    MC("Electric Green",   MC_EGREEN,    0,           0, 0),
    MC("Soft Fire",        MC_SOFTFIRE,  P_FIREB,     0, 0),
    MC("Silky Wave",       MC_SILK,      P_SILKWAVE,  0, 0),
    MC("CutOut",           MC_CUTOUT,    0,           0, 0),
    MC("Rolling Fire",     MC_ROLLFIRE,  P_FIREB,     0, 0),
    MC("Water Spray",      MC_SPRAY,     P_WATER,     0, 0),
    MC("Acid Rock",        MC_ACID,      P_ACID2,     0, 0),
    MC("Hard Rock",        MC_HARDROCK,  0,           0, 0),
    MC("Hot Spray",        MC_SPRAY,     P_HOTSPRAY,  1, 0),
    MC("Yellow Swirl",     MC_SWIRL,     P_YELLOW2,   0, 0),
    MC("Blue Flame",       MC_BLUEFLAME, P_RAINBOW,   0, 0),
    MC("Critter Rock",     MC_CRITTER,   P_CRITTER,   0, 0),
    MC("Electric Rainbow", MC_RAINBOW,   P_RAINBOW,   0, 0),
    MC("Neon Highway",     MC_HIGHWAY,   P_NEON,      0, 0),
    MC("Ice Crystals",     MC_ICE,       0,           0, 0),

    /* ---- Particle ---- */
    ONE(C_PARTICLE, "Particle",          K_DOTPLANE, 0, 0, P_PARTICLE),
    ONE(C_PARTICLE, "Rotating Particle", K_DOTPLANE, 1, 0, P_PARTICLE),

    /* ---- Plenoptic ---- */
    ONE(C_PLENOPTIC, "Random",         K_RANDOM, 0, 0, 0),
    ONE(C_PLENOPTIC, "Smokey Circles", K_SMOKE2, 0, 0, 0),
    ONE(C_PLENOPTIC, "Smokey Lines",   K_SMOKE2, 1, 0, 0),
    ONE(C_PLENOPTIC, "Vox",            K_VOX,    0, 0, 0),
    ONE(C_PLENOPTIC, "Flame",          K_FLAME,  1, 0, P_FLAME),
    ONE(C_PLENOPTIC, "Fountain",       K_FLAME,  2, 0, P_FLAME),
    ONE(C_PLENOPTIC, "Spyro",          K_FLAME,  3, 0, P_FLAME),

    /* ---- Spikes ---- */
    ONE(C_SPIKES, "Spike",  K_SPIKE,  0, 0, P_SPIKE),
    ONE(C_SPIKES, "Amoeba", K_AMOEBA, 0, 0, P_AMOEBA),
};
#define NPRESET ((int)(sizeof(PRESETS) / sizeof(PRESETS[0])))

int wv_count(void) { return NPRESET; }
const char *wv_collection(int i) { return (i >= 0 && i < NPRESET) ? COLL[PRESETS[i].coll] : ""; }
const char *wv_name(int i) { return (i >= 0 && i < NPRESET) ? PRESETS[i].name : ""; }

int wv_next_collection(int i)
{
    int c = PRESETS[i].coll;
    for (int k = 1; k <= NPRESET; k++)
    {
        int j = (i + k) % NPRESET;
        if (PRESETS[j].coll != c && (j == 0 || PRESETS[j - 1].coll != PRESETS[j].coll)) return j;
    }
    return 0;
}

/* ---- state ----------------------------------------------------------------------------------- */

static u32 g_bufA[NPIX], g_bufB[NPIX];             /* low-res colour, current and previous */
static u32 *g_cur = g_bufA, *g_prev = g_bufB;
static unsigned char g_iA[NPIX], g_iB[NPIX];       /* low-res brightness (Ambience, smoke) */
static unsigned char *g_icur = g_iA, *g_iprev = g_iB;
static short g_fdx[NPIX], g_fdy[NPIX];              /* field: source offset, 1/256 px */
static unsigned char g_tang[NPIX];                 /* angle about the centre, 0..255 */
static unsigned short g_trad[NPIX];                /* distance from the centre, 1/4 px */
static unsigned char g_heat[LW * (LH + 2)];        /* Plenoptic flames */
static u32 g_hi[HW * HH];                          /* full-resolution canvas */
static u32 g_last[HW * HH];                        /* the frame before a switch, to blend from */
static u32 g_pal[256], g_ipal[256];
static int g_sel = 1, g_active = -1, g_sub = -1;
static float g_sub_t, g_blend;
static int g_tables;
static unsigned int g_seed = 0x2545F491u;

/* audio, per frame */
static float a_wave[256], a_w512[512], a_spec[64], a_lin[NB], a_raw[256];
static float a_soft[NB];
static float a_bass, a_mid, a_treb, a_vol, a_beat, a_bavg = 0.05f, a_t;
static int a_beat_new;
static float g_hist[HN][NB], g_whist[HN][64];
static int g_hhead;
static float g_hacc;

static unsigned int rnd(void)
{
    g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5;
    return g_seed;
}
static float frnd(void) { return (float)(rnd() & 0xFFFF) / 65535.0f; }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static const float *hrow(int age) { return g_hist[((g_hhead - age) % HN + HN) % HN]; }

/* the WMP-style spectrum at 0..1 across its width, interpolated */
static float lin_at(const float *row, float f)
{
    float p = clampf(f, 0.0f, 1.0f) * (float)(NB - 1);
    int i = (int)p;
    if (i >= NB - 1) return row[NB - 1];
    return row[i] + (row[i + 1] - row[i]) * (p - (float)i);
}

/* ---- colour ----------------------------------------------------------------------------------- */

static u32 abgr(u32 rgb) { return ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF); }

static void make_pal(int p)
{
    for (int i = 0; i < 256; i++)
    {
        int seg = i * 4 / 256, f = (i * 4) & 255;
        u32 a = abgr(PAL[p][seg]), b = abgr(PAL[p][seg + 1 > 4 ? 4 : seg + 1]);
        u32 c = 0;
        for (int k = 0; k < 24; k += 8)
        {
            int ca = (int)((a >> k) & 0xFF), cb = (int)((b >> k) & 0xFF);
            c |= (u32)(ca + (cb - ca) * f / 256) << k;
        }
        g_pal[i] = c;
    }
}

static u32 hsv(float h, float s, float v)
{
    h = fmodf(h, 360.0f);
    if (h < 0.0f) h += 360.0f;
    float c = v * s, x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f)), m = v - c, r, g, b;
    if (h < 60)       { r = c; g = x; b = 0; }
    else if (h < 120) { r = x; g = c; b = 0; }
    else if (h < 180) { r = 0; g = c; b = x; }
    else if (h < 240) { r = 0; g = x; b = c; }
    else if (h < 300) { r = x; g = 0; b = c; }
    else              { r = c; g = 0; b = x; }
    return RGB((int)((r + m) * 255.0f), (int)((g + m) * 255.0f), (int)((b + m) * 255.0f));
}

/* a*(256-w)/256 + b*w/256, per channel, alpha dropped */
static inline u32 lerp2(u32 a, u32 b, u32 w)
{
    u32 rb = ((a & 0xFF00FF) * (256 - w) + (b & 0xFF00FF) * w) >> 8;
    u32 g  = ((a & 0x00FF00) * (256 - w) + (b & 0x00FF00) * w) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}
static inline u32 scale(u32 c, u32 k) { return lerp2(0, c, k > 256 ? 256 : k); }

static inline u32 addc(u32 a, u32 b)
{
    u32 r = (a & 0xFF) + (b & 0xFF), g = ((a >> 8) & 0xFF) + ((b >> 8) & 0xFF);
    u32 bl = ((a >> 16) & 0xFF) + ((b >> 16) & 0xFF);
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (bl > 255) bl = 255;
    return (bl << 16) | (g << 8) | r;
}

static inline u32 maxc(u32 a, u32 b)
{
    u32 r = (a & 0xFF) > (b & 0xFF) ? (a & 0xFF) : (b & 0xFF);
    u32 g = (a & 0xFF00) > (b & 0xFF00) ? (a & 0xFF00) : (b & 0xFF00);
    u32 bl = (a & 0xFF0000) > (b & 0xFF0000) ? (a & 0xFF0000) : (b & 0xFF0000);
    return r | g | bl;
}

static u32 pcol(int i) { i &= 511; return g_pal[i < 256 ? i : 511 - i]; }

/* ---- drawing at 240x136 (colour) ------------------------------------------------------------- */

static inline void plot(int x, int y, u32 c)
{
    if ((unsigned)x < LW && (unsigned)y < LH) g_cur[y * LW + x] = addc(g_cur[y * LW + x], c);
}

static void line(float x0, float y0, float x1, float y1, u32 c)
{
    float dx = x1 - x0, dy = y1 - y0;
    int n = (int)(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy)) + 1;
    if (n > 600) n = 600;
    float sx = dx / (float)n, sy = dy / (float)n;
    for (int i = 0; i <= n; i++) { plot((int)(x0 + 0.5f), (int)(y0 + 0.5f), c); x0 += sx; y0 += sy; }
}

static void circle(float cx, float cy, float r, u32 c)
{
    int n = (int)(r * 6.3f) + 8;
    if (n > 800) n = 800;
    for (int i = 0; i < n; i++)
    {
        float a = (float)i * 2.0f * PI / (float)n;
        plot((int)(cx + r * cosf(a)), (int)(cy + r * sinf(a)), c);
    }
}

static void blob(float cx, float cy, float r, u32 c)
{
    int x0 = (int)(cx - r) - 1, x1 = (int)(cx + r) + 1, y0 = (int)(cy - r) - 1, y1 = (int)(cy + r) + 1;
    float r2 = r * r;
    if (r2 < 1.0f) return;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
        {
            float d = ((float)x - cx) * ((float)x - cx) + ((float)y - cy) * ((float)y - cy);
            if (d < r2) plot(x, y, scale(c, (u32)(256.0f * (1.0f - d / r2))));
        }
}

/* ---- drawing at 240x136 (brightness) --------------------------------------------------------- */

static inline void iplot(int x, int y, int v)
{
    if ((unsigned)x < LW && (unsigned)y < LH && g_icur[y * LW + x] < v) g_icur[y * LW + x] = (unsigned char)v;
}

static void iline(float x0, float y0, float x1, float y1, int v)
{
    float dx = x1 - x0, dy = y1 - y0;
    int n = (int)(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy)) + 1;
    if (n > 600) n = 600;
    float sx = dx / (float)n, sy = dy / (float)n;
    for (int i = 0; i <= n; i++) { iplot((int)(x0 + 0.5f), (int)(y0 + 0.5f), v); x0 += sx; y0 += sy; }
}

/* ---- drawing at 480x272 ------------------------------------------------------------------------ */

static inline void hput(int x, int y, u32 c) { if ((unsigned)x < HW && (unsigned)y < HH) g_hi[y * HW + x] = c; }
static inline void hmax(int x, int y, u32 c) { if ((unsigned)x < HW && (unsigned)y < HH) g_hi[y * HW + x] = maxc(g_hi[y * HW + x], c); }
static inline void hadd(int x, int y, u32 c) { if ((unsigned)x < HW && (unsigned)y < HH) g_hi[y * HW + x] = addc(g_hi[y * HW + x], c); }

static void hclear(void) { memset(g_hi, 0, sizeof(g_hi)); }
static void hfade(u32 k) { for (int i = 0; i < HW * HH; i++) g_hi[i] = scale(g_hi[i], k); }

/* a vertical run from y0 to y1 (either order), one colour */
static void hspan(int x, int y0, int y1, u32 c)
{
    if ((unsigned)x >= HW) return;
    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
    if (y0 < 0) y0 = 0;
    if (y1 > HH - 1) y1 = HH - 1;
    for (int y = y0; y <= y1; y++) g_hi[y * HW + x] = c;
}

/* a vertical run from ya (palette index ia) to yb (index ib) */
static void hspan_pal(int x, int ya, int yb, int ia, int ib)
{
    if ((unsigned)x >= HW || ya == yb) return;
    int y0 = ya < yb ? ya : yb, y1 = ya < yb ? yb : ya;
    int c0 = y0 < 0 ? 0 : y0, c1 = y1 > HH - 1 ? HH - 1 : y1;
    for (int y = c0; y <= c1; y++)
    {
        int t = (y - ya) * 256 / (yb - ya);
        g_hi[y * HW + x] = pcol(ia + (ib - ia) * t / 256);
    }
}

static void hline(float x0, float y0, float x1, float y1, u32 c)
{
    float dx = x1 - x0, dy = y1 - y0;
    int n = (int)(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy)) + 1;
    if (n > 1200) n = 1200;
    float sx = dx / (float)n, sy = dy / (float)n;
    for (int i = 0; i <= n; i++) { hadd((int)(x0 + 0.5f), (int)(y0 + 0.5f), c); x0 += sx; y0 += sy; }
}

/* ---- the field ------------------------------------------------------------------------------- */

static void make_field(int type, float k)
{
    float rmax = sqrtf((float)(CX * CX + CY * CY));
    for (int y = 0, i = 0; y < LH; y++)
        for (int x = 0; x < LW; x++, i++)
        {
            float px = (float)(x - CX), py = (float)(y - CY);
            float r = sqrtf(px * px + py * py), a = atan2f(py, px);
            float sx = px, sy = py, rot = 0.0f, sc = 1.0f;
            switch (type)
            {
                case F_ZOOMIN:   sc = 1.0f - 0.03f * k; break;
                case F_ZOOMOUT:  sc = 1.0f + 0.03f * k; break;
                case F_ROT:      rot = 0.025f * k; break;
                case F_SWIRL:    { float q = 1.0f - r / rmax; rot = 0.09f * k * q * q; sc = 0.992f; break; }
                case F_RIPPLE:   if (r > 0.5f) sc = (r + 1.6f * k * sinf(r * 0.28f)) / r; break;
                case F_RISE:     sy = py + 1.1f * k; break;
                case F_FALL:     sy = py - 1.2f * k; break;
                case F_WINDMILL: rot = 0.06f * k * sinf(4.0f * a) * (0.4f + r / rmax); break;
                case F_XSPOT:    sc = 1.0f - 0.045f * k * (0.5f - 0.5f * cosf(4.0f * a)); break;
                case F_DRAIN:    rot = 0.035f * k; sc = 1.0f + 0.022f * k; break;
                case F_BLENDER:  rot = 0.3f * k / (1.0f + r * 0.09f); sc = 1.006f; break;
                case F_BUBBLE:   sc = 1.0f - 0.018f * k; if (r > 0.5f) sc += 1.0f * k * sinf(r * 0.35f) / r; break;
                case F_THINGUS:  sx = px + 1.3f * k * sinf(py * 0.09f); sy = py + 1.3f * k * sinf(px * 0.07f); break;
                case F_TUNNEL:   rot = 0.03f * k; sc = 1.0f - 0.035f * k; break;
                case F_WAVEX:    sx = px + 1.1f * k * sinf(py * 0.12f); sy = py * 0.996f; break;
                case F_SMOKE:    sy = py + 0.9f * k; sx = px + 0.7f * k * sinf(py * 0.15f + px * 0.05f); break;
                case F_BOIL:     sx = px + 0.9f * k * sinf(py * 0.21f + px * 0.03f); sy = py + 0.9f * k * cosf(px * 0.17f - py * 0.05f); break;
                default: break;
            }
            if (rot != 0.0f || sc != 1.0f)
            {
                float c = cosf(rot), s = sinf(rot);
                float qx = sx * sc, qy = sy * sc;
                sx = qx * c - qy * s;
                sy = qx * s + qy * c;
            }
            float dx = (sx - px) * 256.0f, dy = (sy - py) * 256.0f;
            g_fdx[i] = (short)(dx > 30000 ? 30000 : dx < -30000 ? -30000 : dx);
            g_fdy[i] = (short)(dy > 30000 ? 30000 : dy < -30000 ? -30000 : dy);
        }
}

static void warp(int amp256, u32 decay)
{
    const u32 *src = g_prev;
    u32 *dst = g_cur;
    const int xmax = (LW - 2) << 8, ymax = (LH - 2) << 8;
    for (int y = 0, i = 0; y < LH; y++)
        for (int x = 0; x < LW; x++, i++)
        {
            int sx = (x << 8) + ((g_fdx[i] * amp256) >> 8);
            int sy = (y << 8) + ((g_fdy[i] * amp256) >> 8);
            if (sx < 0) sx = 0; else if (sx > xmax) sx = xmax;
            if (sy < 0) sy = 0; else if (sy > ymax) sy = ymax;
            const u32 *q = src + (sy >> 8) * LW + (sx >> 8);
            u32 fx = (u32)(sx & 255), fy = (u32)(sy & 255);
            u32 c = lerp2(lerp2(q[0], q[1], fx), lerp2(q[LW], q[LW + 1], fx), fy);
            dst[i] = scale(c, decay);
        }
}

/* the same for the brightness buffer */
static void warp8(int amp256, int decay)
{
    const unsigned char *src = g_iprev;
    unsigned char *dst = g_icur;
    const int xmax = (LW - 2) << 8, ymax = (LH - 2) << 8;
    for (int y = 0, i = 0; y < LH; y++)
        for (int x = 0; x < LW; x++, i++)
        {
            int sx = (x << 8) + ((g_fdx[i] * amp256) >> 8);
            int sy = (y << 8) + ((g_fdy[i] * amp256) >> 8);
            if (sx < 0) sx = 0; else if (sx > xmax) sx = xmax;
            if (sy < 0) sy = 0; else if (sy > ymax) sy = ymax;
            const unsigned char *q = src + (sy >> 8) * LW + (sx >> 8);
            int fx = sx & 255, fy = sy & 255;
            int top = q[0] * (256 - fx) + q[1] * fx, bot = q[LW] * (256 - fx) + q[LW + 1] * fx;
            int v = (top * (256 - fy) + bot * fy) >> 16;
            dst[i] = (unsigned char)((v * decay) >> 8);
        }
}

/* ---- audio ----------------------------------------------------------------------------------- */

static void fft(float *re, float *im, int n)
{
    for (int i = 1, j = 0; i < n; i++)
    {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j)
        {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1)
    {
        float ang = -2.0f * PI / (float)len, wr = cosf(ang), wi = sinf(ang);
        for (int i = 0; i < n; i += len)
        {
            float cr = 1.0f, ci = 0.0f;
            for (int k = 0; k < len / 2; k++)
            {
                int a = i + k, b = a + len / 2;
                float xr = re[b] * cr - im[b] * ci, xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr; im[b] = im[a] - xi;
                re[a] += xr; im[a] += xi;
                float t = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = t;
            }
        }
    }
}

static void analyse(const short *pcm, int n, float dt)
{
    static float re[512], im[512], hann[512];
    static int edge[65], ready;
    if (!ready)
    {
        for (int i = 0; i < 512; i++) hann[i] = 0.5f - 0.5f * cosf(2.0f * PI * (float)i / 511.0f);
        for (int b = 0; b <= 64; b++)                 /* bins 1..255, log-spaced */
        {
            int e = (int)(powf(255.0f, (float)b / 64.0f) + 0.5f);
            if (b > 0 && e <= edge[b - 1]) e = edge[b - 1] + 1;
            edge[b] = e;
        }
        if (edge[64] > 256) edge[64] = 256;
        ready = 1;
    }
    float fall = powf(0.86f, dt * 60.0f), lfall = powf(0.80f, dt * 60.0f);
    float sum2 = 0.0f;
    for (int i = 0; i < 512; i++)
    {
        float s = (n > 0) ? (float)pcm[(long)i * n / 512] / 32768.0f : 0.0f;
        a_w512[i] = s;
        sum2 += s * s;
        re[i] = s * hann[i];
        im[i] = 0.0f;
    }
    for (int i = 0; i < 256; i++) a_wave[i] = a_w512[i * 2];
    fft(re, im, 512);
    for (int b = 0; b < 64; b++)
    {
        float m = 0.0f;
        for (int k = edge[b]; k < edge[b + 1] && k < 256; k++)
        {
            float v = re[k] * re[k] + im[k] * im[k];
            if (v > m) m = v;
        }
        float v = sqrtf(sqrtf(m)) * (0.14f + 0.006f * (float)b);   /* gentle compression, tilt up */
        if (v > 1.0f) v = 1.0f;
        a_spec[b] = v > a_spec[b] * fall ? v : a_spec[b] * fall;
    }
    /* The WMP-style spectrum: linear in frequency up to ~17 kHz, in decibels, the way WMP hands
     * its effects bytes — loud music reads as a high plateau that drops off at the top end. */
    for (int k = 1; k < 256; k++)
    {
        float m = sqrtf(re[k] * re[k] + im[k] * im[k]) / 128.0f;
        float v = (20.0f * log10f(m + 1e-6f) + 4.5f * log2f((float)k / 12.0f) + 78.0f) / 70.0f;
        a_raw[k] = clampf(v, 0.0f, 1.0f);
    }
    a_raw[0] = a_raw[1];
    for (int i = 0; i < NB; i++)
    {
        int k = 1 + i * 253 / NB;
        float v = a_raw[k] > a_raw[k + 1 < 256 ? k + 1 : k] ? a_raw[k] : a_raw[k + 1 < 256 ? k + 1 : k];
        a_lin[i] = v > a_lin[i] * lfall ? v : a_lin[i] * lfall;
    }
    for (int i = 0; i < NB; i++)
    {
        float s5 = 0.0f;
        for (int k = -3; k <= 3; k++) s5 += a_lin[i + k < 0 ? 0 : i + k >= NB ? NB - 1 : i + k];
        a_soft[i] = s5 / 7.0f;
    }
    g_hacc += dt;
    if (g_hacc >= 1.0f / 30.0f)
    {
        g_hacc = g_hacc > 0.2f ? 0.0f : g_hacc - 1.0f / 30.0f;
        g_hhead = (g_hhead + 1) % HN;
        memcpy(g_hist[g_hhead], a_soft, sizeof(a_soft));
        for (int j = 0; j < 64; j++)
        {
            float m = 0.0f;
            for (int q = 0; q < 32; q++) m += a_w512[(j * 8 + q) & 511];
            g_whist[g_hhead][j] = m / 32.0f * 3.0f;
        }
    }
    float b0 = 0, m0 = 0, t0 = 0;
    for (int b = 0; b < 10; b++) b0 += a_spec[b];
    for (int b = 10; b < 36; b++) m0 += a_spec[b];
    for (int b = 36; b < 64; b++) t0 += a_spec[b];
    a_bass = b0 / 10.0f; a_mid = m0 / 26.0f; a_treb = t0 / 28.0f;
    a_vol = sqrtf(sum2 / 512.0f) * 3.0f;
    if (a_vol > 1.0f) a_vol = 1.0f;
    a_beat_new = 0;
    if (a_bass > a_bavg * 1.3f + 0.04f && a_beat < 0.5f) { a_beat = 1.0f; a_beat_new = 1; }
    else a_beat *= powf(0.88f, dt * 60.0f);
    a_bavg += (a_bass - a_bavg) * 0.03f * dt * 60.0f;
    a_t += dt;
}

/* ---- Ambience -------------------------------------------------------------------------------- */

/* A waveform along p0->p1, pushed sideways by the samples: WMP's white lightning. */
static void iwave(float x0, float y0, float x1, float y1, float gain, int from)
{
    float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
    if (len < 1.0f) return;
    float nx = -dy / len, ny = dx / len, px = x0, py = y0;
    for (int i = 1; i <= 96; i++)
    {
        float s = (float)i / 96.0f, w = a_w512[(from + i * 4) & 511] * gain;
        float x = x0 + dx * s + nx * w, y = y0 + dy * s + ny * w;
        iline(px, py, x, y, 255);
        px = x; py = y;
    }
}

static void iring(float r, float gain)
{
    float px = 0, py = 0;
    for (int i = 0; i <= 96; i++)
    {
        float a = (float)i * 2.0f * PI / 96.0f, rr = r + a_w512[(i * 5) & 511] * gain;
        float x = (float)CX + rr * cosf(a), y = (float)CY + rr * 0.86f * sinf(a);
        if (i) iline(px, py, x, y, 255);
        px = x; py = y;
    }
}

static void r_ambience(const Preset *p)
{
    float amp;
    switch (p->amp)
    {
        case A_BASS: amp = 0.6f + a_bass * 1.0f; break;
        case A_SINE: amp = sinf(a_t * 0.45f) * (0.8f + a_bass * 0.6f); break;
        default:     amp = 1.0f; break;
    }
    unsigned char *t = g_iprev; g_iprev = g_icur; g_icur = t;
    warp8((int)(amp * 256.0f), p->c + 1);

    float g = 20.0f + a_vol * 16.0f;
    switch (p->b)
    {
        case W_H2:    iwave(0, LH * 0.25f, LW, LH * 0.25f, g, 0); iwave(0, LH * 0.75f, LW, LH * 0.75f, g, 256); break;
        case W_H1:    iwave(0, CY, LW, CY, g * 1.2f, 0); break;
        case W_X:     iwave(0, 0, LW, LH, g, 0); iwave(0, LH, LW, 0, g, 256); break;
        case W_D2:    iwave(0, LH * 0.55f, LW, LH * 0.05f, g, 0); iwave(0, LH * 0.95f, LW, LH * 0.45f, g, 256); break;
        case W_RING:  iring(38.0f + a_bass * 6.0f, g * 0.5f); break;
        case W_RINGS: iring(9.0f + a_bass * 8.0f, g * 0.35f); break;
        case W_VBOT:  iwave(CX, LH - 1, CX, LH - 38, g * 0.45f, 0); break;
        case W_V2:    iwave(LW * 0.20f, 0, LW * 0.32f, LH, g, 0); iwave(LW * 0.80f, LH, LW * 0.68f, 0, g, 256); break;
        case W_STAR4:
            for (int k = 0; k < 4; k++)
            {
                float a = a_t * 0.3f + (float)k * PI * 0.5f;
                iwave(CX, CY, CX + cosf(a) * 150.0f, CY + sinf(a) * 150.0f, g * 0.8f, k * 128);
            }
            break;
        default: break;
    }
    /* brightness through a palette whose two hues drift: dark tint, smoke colour, white */
    float h1 = 216.0f + a_t * 3.6f, h2 = 211.0f + a_t * 4.75f;
    u32 c0 = hsv(h2, 0.85f, 0.30f), c1 = hsv(h1, 0.62f, 0.95f), c2 = RGB(255, 255, 255);
    for (int i = 0; i < 128; i++) g_ipal[i] = lerp2(c0, c1, (u32)(i * 2));
    for (int i = 128; i < 256; i++) g_ipal[i] = lerp2(c1, c2, (u32)((i - 128) * 2));
    for (int i = 0; i < NPIX; i++) g_cur[i] = g_ipal[g_icur[i]];
}

/* ---- Plenoptic ------------------------------------------------------------------------------- */

/* WMP's Plenoptic fire: a round blob, yellow with a red rim and a ragged edge, floating over a
 * blue base. 1 Flame (wide), 2 Fountain (small), 3 Spyro (big, sparks). */
static void r_flame(int style)
{
    static const float RX[4] = { 6.0f, 14.0f, 4.0f, 15.0f }, RY[4] = { 7.0f, 6.0f, 6.0f, 18.0f };
    float sz = 0.6f + a_vol * 1.1f + a_beat * 0.25f;
    float rx = RX[style & 3] * sz, ry = RY[style & 3] * sz, bx = (float)CX, baseY = (float)LH * 0.86f;
    float cy = baseY - 7.0f - ry;
    for (int i = 0; i < NPIX; i++) g_cur[i] = 0;
    for (int y = (int)(cy - ry - 4); y <= (int)(cy + ry + 4); y++)
        for (int x = (int)(bx - rx - 4); x <= (int)(bx + rx + 4); x++)
        {
            if ((unsigned)x >= LW || (unsigned)y >= LH) continue;
            float qx = ((float)x - bx) / rx, qy = ((float)y - cy) / ry, d = sqrtf(qx * qx + qy * qy);
            unsigned hsh = ((unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ (unsigned)(a_t * 12.0f) * 83492791u) >> 26;
            d += ((float)hsh / 63.0f - 0.5f) * 0.22f;
            if (d < 0.72f) g_cur[y * LW + x] = RGB(255, 236, 0);
            else if (d < 0.86f) g_cur[y * LW + x] = RGB(255, 150, 0);
            else if (d < 1.0f) g_cur[y * LW + x] = RGB(230, 20, 0);
        }
    if (style == 3)
        for (int k = 0; k < 8; k++)
        {
            int x = (int)(bx + (frnd() - 0.5f) * rx * 2.6f), y = (int)(cy - ry - 3.0f - frnd() * 14.0f);
            if ((unsigned)x < LW - 1 && (unsigned)y < LH - 1)
            {
                g_cur[y * LW + x] = g_cur[y * LW + x + 1] = RGB(230, 30, 0);
                g_cur[(y + 1) * LW + x] = RGB(255, 200, 0);
            }
        }
    float brx = rx * 0.75f + 2.0f, bry = 4.0f;
    for (int y = (int)(baseY - bry); y <= (int)(baseY + bry); y++)
        for (int x = (int)(bx - brx); x <= (int)(bx + brx); x++)
        {
            float qx = ((float)x - bx) / brx, qy = ((float)y - baseY) / bry;
            if (qx * qx + qy * qy <= 1.0f && (unsigned)x < LW && (unsigned)y < LH) g_cur[y * LW + x] = RGB(0, 0, 255);
        }
}

/* Two-colour smoke: 0 blue | green halves with dark circles, 1 blue over red with a line between. */
static void r_smoke2(int lines)
{
    unsigned char *t = g_iprev; g_iprev = g_icur; g_icur = t;
    warp8((int)((0.8f + a_bass) * 256.0f * sinf(a_t * 0.7f)), 252);
    int n = 40 + (int)(a_vol * 160.0f);
    for (int k = 0; k < n; k++)
    {
        int x = (int)(rnd() % LW), y = (int)(rnd() % LH), v = 120 + (int)(rnd() % 136);
        v = v * 3 / 4;
        iplot(x, y, v); iplot(x + 1, y, v); iplot(x, y + 1, v); iplot(x + 1, y + 1, v);
    }
    if (!lines)
        for (int s = 0; s < 2; s++)
        {
            float cx = s ? LW * 0.75f : LW * 0.25f, r = 7.0f + a_bass * 14.0f;
            for (int y = (int)(CY - r); y <= (int)(CY + r); y++)
                for (int x = (int)(cx - r); x <= (int)(cx + r); x++)
                    if ((unsigned)x < LW && (unsigned)y < LH &&
                        ((float)x - cx) * ((float)x - cx) + ((float)y - CY) * ((float)y - CY) < r * r)
                        g_icur[y * LW + x] = (unsigned char)(g_icur[y * LW + x] / 3);
        }
    u32 ca = RGB(0, 0, 255), cb = lines ? RGB(230, 0, 0) : RGB(0, 210, 0);
    for (int y = 0, i = 0; y < LH; y++)
    {
        int edge = lines ? CY + (int)(5.0f * sinf((float)y * 0.0f + a_t * 2.0f)) : 0;
        for (int x = 0; x < LW; x++, i++)
        {
            int second;
            if (lines) second = y > CY + (int)(4.0f * sinf((float)x * 0.11f + a_t * 2.0f) + a_w512[(x * 2) & 511] * 14.0f);
            else       second = x > CX + (int)(5.0f * sinf((float)y * 0.13f + a_t * 1.7f));
            (void)edge;
            u32 v = g_icur[i];
            u32 c = scale(second ? cb : ca, 80 + v * 2 / 3);
            g_cur[i] = c;
        }
    }
}

/* Vox: the waveform's envelope as a yellow band, mirrored about the middle. */
static void r_vox(void)
{
    hfade(140);
    for (int x = 48; x < HW - 48; x++)
    {
        float d = (float)(x - 48) / (float)(HW - 96);
        int k = (int)(d * 500.0f);
        float env = 0.0f;
        for (int q = -20; q < 20; q++) env += fabsf(a_w512[(k + q) & 511]);
        env /= 40.0f;
        float half = 40.0f + env * 210.0f * (1.0f - fabsf(d - 0.5f) * 0.6f);
        if (d < 0.04f) half *= d / 0.04f;
        if (d > 0.96f) half *= (1.0f - d) / 0.04f;
        for (int dy = -(int)half; dy <= (int)half; dy++)
        {
            float f = fabsf((float)dy) / (half + 0.01f);
            u32 c = f < 0.25f ? lerp2(RGB(240, 120, 0), RGB(255, 200, 0), (u32)(f * 4.0f * 255.0f))
                              : scale(RGB(255, 215, 0), (u32)((1.0f - f) * 1.33f * 256.0f));
            hmax(x, HH / 2 + dy, c);
        }
    }
}

/* ---- Bars and Waves ----------------------------------------------------------------------- */

static void r_bars(float dt)
{
    static float peak[48];
    hclear();
    for (int b = 0; b < 48; b++)
    {
        float v = (a_raw[2 + b * 4] + a_raw[3 + b * 4]) * 0.5f;
        int h = (int)(v * (float)HH * 0.86f), x = 86 + b * 6;
        for (int k = 0; k < 5; k++) hspan(x + k, HH - 1 - h, HH - 1, k == 0 ? RGB(60, 200, 70) : RGB(24, 160, 40));
        if ((float)h > peak[b]) peak[b] = (float)h;
        else peak[b] -= 0.7f * dt * 60.0f;
        if (peak[b] < 0.0f) peak[b] = 0.0f;
        int py = HH - 5 - (int)peak[b];
        for (int k = 0; k < 5; k++) { hput(x + k, py, RGB(40, 70, 255)); hput(x + k, py - 1, RGB(40, 70, 255)); }
    }
}

/* Ocean Mist (0) and Fire Storm (1): the spectrum as one solid shape, a pixel per column. */
static void r_fill(int fire)
{
    hclear();
    u32 body = fire ? RGB(255, 165, 0) : RGB(0, 0, 255);
    u32 edge = fire ? RGB(150, 20, 0) : RGB(210, 210, 230), edge2 = fire ? RGB(210, 70, 0) : RGB(90, 90, 255);
    for (int x = 0; x < HW; x++)
    {
        float q = 1.0f + (float)x * 252.0f / (float)(HW - 1);
        int qi = (int)q; if (qi > 253) qi = 253;
        float v = a_raw[qi] + (a_raw[qi + 1] - a_raw[qi]) * (q - (float)qi);
        int top = HH - 1 - (int)(v * (float)HH * 0.80f);
        hspan(x, top + 2, HH - 1, body);
        if (((x * 7 + (int)(a_t * 30.0f)) % 3) != 0) hput(x, top, edge);
        hput(x, top + 1, edge2);
    }
}

static void r_scope(void)
{
    hclear();
    float px = 0.0f, py = (float)HH * 0.5f - a_w512[0] * 90.0f;
    for (int x = 1; x < HW; x++)
    {
        float y = (float)HH * 0.5f - a_w512[x * 511 / (HW - 1)] * 90.0f;
        hline(px, py, (float)x, y, RGB(110, 230, 130));
        px = (float)x; py = y;
    }
}

/* ---- Spikes -------------------------------------------------------------------------------- */

static void r_spike(void)
{
    hclear();
    float rot = a_t * 0.25f, cx = HW * 0.5f, cy = HH * 0.5f;
    for (int k = 0; k < 400; k++)
    {
        float a = (float)k * 2.0f * PI / 400.0f + rot, c = cosf(a), s = sinf(a) * 0.95f;
        int q = (k / 2) % 25, m = q < 13 ? q : 24 - q;                 /* eight round petals */
        float lobe = powf(fabsf(sinf((float)k * PI / 50.0f)), 0.6f);
        float L = (30.0f + 90.0f * lobe) * (0.55f + 0.6f * lin_at(a_soft, (float)m / 12.0f * 0.6f));
        for (int t = 0; t < (int)L; t++)
        {
            float f = (float)t / L;
            hput((int)(cx + c * (float)t), (int)(cy + s * (float)t), f < 0.35f ? RGB(120, 0, 0) : f < 0.8f ? RGB(215, 14, 14) : RGB(255, 40, 30));
        }
    }
}

static void r_amoeba(void)
{
    hfade(90);
    float sm[64], raw[64];
    for (int b = 0; b < 64; b++) raw[b] = lin_at(a_lin, (float)(b < 32 ? b : 63 - b) / 32.0f * 0.8f);
    for (int b = 0; b < 64; b++) sm[b] = (raw[(b + 63) & 63] + 2.0f * raw[b] + raw[(b + 1) & 63]) * 0.25f;
    for (int k = 0; k < 360; k++)
    {
        if ((k % 3) == 2) continue;
        float a = (float)k * 2.0f * PI / 360.0f + a_t * 0.2f, p = (float)((k * 8) % 360) * 64.0f / 360.0f;
        int b0 = (int)p & 63;
        float v = sm[b0] + (sm[(b0 + 1) & 63] - sm[b0]) * (p - (float)(int)p);
        float r = 44.0f + v * 62.0f;
        int x = (int)(HW * 0.5f + r * cosf(a)), y = (int)(HH * 0.5f + r * 0.92f * sinf(a));
        u32 c = pcol(150 + (int)(v * 100.0f));
        hput(x, y, c); hput(x + 1, y, c);
        if (k & 1) hput(x + (int)(rnd() & 1), y + 1, pcol(230));
    }
}

/* ---- Particle: the spectrum's history as a 3D grid of dots ------------------------------------ */

static void r_dotplane(int rot)
{
    hclear();
    float yaw = rot ? a_t * 0.6f : 0.8f + 0.2f * sinf(a_t * 0.35f);
    float pit = rot ? 0.9f + 0.3f * sinf(a_t * 0.4f) : 0.95f;
    float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pit), sp = sinf(pit);
    for (int r = 0; r < 24; r++)
    {
        const float *row = hrow(r);
        for (int j = 0; j < 32; j++)
        {
            float v = row[j * 3 + 1];
            float X = ((float)j - 15.5f) * 5.0f, Z = ((float)r - 11.5f) * 5.0f, Y = 40.0f - v * v * 110.0f;
            float x1 = X * cy - Z * sy, z1 = X * sy + Z * cy;
            float y2 = Y * cp - z1 * sp, z2 = Y * sp + z1 * cp;
            float s = 330.0f / (z2 + 360.0f);
            int px = (int)(HW * 0.5f + x1 * s), py = (int)(HH * 0.55f + y2 * s);
            u32 c = pcol((int)(v * 255.0f));
            hput(px, py, c); hput(px + 1, py, c); hput(px, py + 1, c);
        }
    }
}

/* ---- Musical Colors --------------------------------------------------------------------------- */

static void r_star(void)   /* 240x136 */
{
    u32 bg = hsv(25.0f + a_t * 18.0f, 0.75f, 0.85f);
    float rout = (0.80f + 0.5f * a_bass) * (float)LH, rin = rout * 0.30f, rot = a_t * 0.15f;
    u32 cc = hsv(150.0f + 30.0f * sinf(a_t * 0.3f), 0.9f, 1.0f), ce = hsv(120.0f, 0.8f, 0.7f);
    for (int i = 0; i < NPIX; i++)
    {
        float r = (float)g_trad[i] * 0.25f, s = (float)g_tang[i] / 256.0f * 14.0f + rot;
        s -= floorf(s);
        float edge = rin + (rout - rin) * (1.0f - fabsf(s * 2.0f - 1.0f));
        g_cur[i] = r < edge ? lerp2(cc, ce, (u32)(r / edge * 255.0f)) : bg;
    }
}

static void r_mc(const Preset *p)
{
    const float cx = HW * 0.5f;
    switch (p->a)
    {
        case MC_NIGHT:
            hfade(215);
            for (int x = 48; x < HW - 48; x++)
            {
                float d = fabsf((float)x - cx) / 192.0f;
                int h = (int)(lin_at(a_soft, d * 0.92f) * (float)HH * 0.82f);
                for (int k = 0; k < h; k++)
                {
                    float f = (float)k / (float)h;
                    u32 c = f < 0.45f ? lerp2(RGB(0, 235, 255), RGB(255, 255, 255), (u32)(f / 0.45f * 255.0f))
                                      : scale(RGB(255, 255, 255), (u32)((1.0f - f) / 0.55f * 200.0f));
                    hmax(x, HH - 1 - k, c);
                }
            }
            break;
        case MC_MOTION:
        {
            hfade(110);
            float yaw = a_t * 0.45f, pit = 0.45f + 0.3f * sinf(a_t * 0.27f);
            float cyw = cosf(yaw), syw = sinf(yaw), cp = cosf(pit), sp = sinf(pit);
            for (int r = 0; r < HN; r++)
            {
                const float *w = hrow(r);
                for (int j = 0; j < 64; j++)
                {
                    float X = ((float)j - 31.5f) * 9.0f, Y = (0.5f - w[j * 2]) * 160.0f, Z = ((float)r - 15.5f) * 11.0f;
                    float x1 = X * cyw - Z * syw, z1 = X * syw + Z * cyw;
                    float y2 = Y * cp - z1 * sp, z2 = Y * sp + z1 * cp, s = 300.0f / (z2 + 340.0f);
                    int sx = (int)(cx + x1 * s * 1.5f), sy = (int)(136.0f + y2 * s * 1.2f);
                    u32 c = pcol(r * 8 + j + (int)(a_t * 20.0f));
                    hput(sx, sy, c); hput(sx + 1, sy, c); hput(sx, sy + 1, c); hput(sx + 1, sy + 1, c);
                }
            }
            break;
        }
        case MC_AURORA:
            hclear();
            for (int a = HN - 1; a >= 0; a--)
            {
                const float *row = hrow(a);
                float yb = (float)HH * 0.46f - (float)a * 2.2f;
                for (int x = 0; x < HW; x++)
                {
                    int y = (int)(yb + (float)x * 0.04f - lin_at(row, (float)x / HW) * 36.0f);
                    hspan(x + a, y, y + 14, pcol(a * 8));
                }
            }
            break;
        case MC_RHYTHM:
            hfade(170);
            for (int r = 0; r < 4; r++)
            {
                const float *row = hrow(r * 3);
                for (int x = 20; x < HW - 20; x++)
                {
                    if ((x + r) % 3) continue;
                    float f = (float)(x - 20) / (float)(HW - 40);
                    int y = (int)((float)HH * 0.75f - lin_at(row, f) * 90.0f - (float)(r * 9) + (float)(x * r) * 0.02f);
                    u32 c = scale(pcol((int)(f * 200.0f) + r * 50 + (int)(a_t * 40.0f)), r ? 110 : 256);
                    hput(x, y, c); hput(x, y + 1, c); hput(x + 1, y, scale(c, 180));
                }
            }
            break;
        case MC_EGREEN:
            hclear();
            for (int k = 2; k >= 0; k--)
            {
                const float *row = hrow(k * 5);
                float y0 = (float)HH * (0.16f + 0.30f * (float)k);
                int thick = k == 0 ? 5 : k == 1 ? 9 : 13;
                for (int x = 0; x < HW; x++)
                {
                    float f = (float)x / HW, y = y0 + 34.0f - lin_at(row, f) * 40.0f;
                    for (int dy = -thick; dy <= thick; dy++)
                    {
                        int ad = dy < 0 ? -dy : dy;
                        hmax(x, (int)y + dy, ad <= 2 ? RGB(60, 255, 70) : scale(RGB(30, 220, 40), (u32)(256 - ad * 256 / (thick + 1))));
                    }
                }
            }
            break;
        case MC_SOFTFIRE:
            memmove(g_hi, g_hi + HW, (size_t)(HH - 1) * HW * sizeof(u32));
            hfade(232);
            for (int x = 0; x < HW; x++)
            {
                float v = lin_at(a_soft, (float)x / HW);
                hspan_pal(x, HH - 1, HH - 1 - (int)(powf(v, 1.6f) * (float)HH * 1.05f), 255, 70);
            }
            break;
        case MC_SILK:
            hclear();
            for (int a = 20; a >= 0; a--)
            {
                const float *row = hrow(a);
                float yb = (float)HH * 0.40f + (float)a * 5.0f;
                for (int x = 0; x < HW; x++)
                {
                    int y = (int)(yb + (float)x * 0.03f - lin_at(row, (float)x / HW) * 34.0f);
                    hspan(x, y, y + 16, pcol(a * 12));
                }
            }
            break;
        case MC_CUTOUT:
        {
            hclear();
            u32 c = hsv(185.0f - 70.0f * (0.5f + 0.5f * sinf(a_t * 0.2f)), 0.85f, 0.95f);
            for (int x = 0; x < HW; x++)
            {
                float d = fabsf((float)x - cx) / (HW * 0.47f);
                int h = d >= 1.0f ? HH - 1 : (int)((float)HH * clampf(0.57f - 1.35f * (lin_at(a_soft, d * 0.9f) - 0.62f), 0.12f, 0.9f));
                hspan(x, 0, h - 6, c);
                for (int k = 0; k < 6; k++) hput(x, h - 6 + k, scale(c, (u32)(220 - k * 36)));
            }
            break;
        }
        case MC_ROLLFIRE:
            hclear();
            for (int a = 23; a >= 0; a--)
            {
                const float *row = hrow(a);
                float base = (float)HH * 0.97f - (float)a * 3.4f, half = HW * 0.38f * (1.0f - (float)a * 0.006f);
                for (int x = (int)(cx - half); x <= (int)(cx + half); x++)
                {
                    float d = fabsf((float)x - cx) / half;
                    int h = (int)(lin_at(row, d * 0.85f) * 96.0f * (0.6f + 0.8f * (float)((x * 37 + a * 11) % 13) / 13.0f) * (1.0f - d * 0.5f));
                    hspan_pal(x, (int)base, (int)base - h, 120 + (23 - a) * 4, 250 - a * 3);
                    if (((x * 13 + a * 7) % 11) == 0) hput(x, (int)base - h / 2, 0);
                }
            }
            break;
        case MC_SPRAY:
        {
            hclear();
            int hot = p->b;
            for (int a = 23; a >= 0; a--)
            {
                const float *row = hrow(a);
                float base = (float)HH * 0.99f - (float)a * 3.0f, xo = (float)a * 2.2f;
                for (int x = 0; x < (int)(HW * 0.86f); x++)
                {
                    float v = lin_at(row, (float)x / (HW * 0.86f));
                    if (hot) v *= 0.75f + 0.5f * (float)((x * 73 + a * 31) % 17) / 17.0f;
                    int h = (int)(v * (float)HH * 0.52f), top = (int)base - h;
                    if (hot) hspan_pal((int)((float)x + xo), top + 16, top, 40, 235);
                    else     { hspan_pal((int)((float)x + xo), (int)base, top, 70 + (a % 3) * 30, 235); hput((int)((float)x + xo), top + 6 + (x * 7 + a) % 9, RGB(0, 70, 90)); }
                }
            }
            for (int k = 0; k < 220; k++)
            {
                int x = (int)(rnd() % (unsigned)(HW * 0.9f)), y = (int)(rnd() % (HH / 2));
                if (g_hi[(y + 6) * HW + x]) hput(x, y, pcol(hot ? 230 : 250));
            }
            break;
        }
        case MC_ACID:
        {
            hclear();
            float ang = a_t * 0.5f;
            for (int a = 23; a >= 0; a--)
            {
                const float *row = hrow(a);
                float xo = (float)a * 4.5f * cosf(ang), base = (float)HH * 0.98f - (float)a * 2.5f - (float)a * 3.5f * sinf(ang);
                for (int x = 0; x < (int)(HW * 0.8f); x++)
                {
                    int h = (int)(lin_at(row, (float)x / (HW * 0.8f)) * (float)HH * 0.8f * (0.7f + 0.6f * (float)((x * 29 + a * 13) % 11) / 11.0f));
                    hspan_pal((int)((float)x + xo), (int)base, (int)base - h, 10 + a * 5, 160 + a * 3);
                }
            }
            break;
        }
        case MC_HARDROCK:
            hclear();
            for (int k = 0; k < 3; k++)
            {
                const float *row = hrow(k * 6);
                float y0 = (float)HH * (0.10f + 0.22f * (float)k);
                for (int x = 20; x < HW - 20; x++)
                {
                    float d = fabsf((float)x - cx) / (cx - 20.0f);
                    int y = (int)(y0 + (1.0f - d) * 34.0f - lin_at(row, d * 0.85f) * 26.0f);
                    if (d < 0.02f) for (int q = y + 24; q < y + 60; q += 3) hput(x, q, RGB(255, 200, 80));
                    for (int dy = 0; dy < 24; dy++)
                    {
                        unsigned hsh = ((unsigned)x * 2654435761u + (unsigned)dy * 40503u + (unsigned)(a_t * 20.0f) * 977u) >> 24;
                        u32 c = dy < 4 ? ((hsh & 1) ? RGB(255, 255, 255) : RGB(160, 200, 255)) : dy < 14 ? ((hsh & 1) ? RGB(255, 170, 30) : RGB(255, 220, 90))
                                                                     : ((hsh & 3) == 0 ? RGB(40, 80, 200) : RGB(20, 20, 40));
                        if ((hsh & 7) != 0 || dy < 14) hput(x, y + dy, c);
                    }
                }
            }
            break;
        case MC_SWIRL:
            hclear();
            for (int a = 23; a >= 0; a--)
            {
                const float *row = hrow(a);
                float xo = -(float)(a * a) * 0.30f, base = (float)HH * 0.99f - (float)a * 4.2f;
                for (int x = 0; x < (int)(HW * 0.82f); x++)
                {
                    int h = (int)(lin_at(row, (float)x / (HW * 0.82f)) * (float)HH * 0.62f);
                    hspan_pal((int)((float)x + xo), (int)base, (int)base - (int)((float)h * 1.15f), 10 + (23 - a) * 4, 90 + (23 - a) * 5);
                }
            }
            break;
        case MC_BLUEFLAME:
        {
            hfade(150);
            float bx = cx, by = (float)HH * 0.86f;
            for (int a = 0; a < 16; a++)
            {
                const float *row = hrow(a * 2);
                for (int s = -1; s <= 1; s += 2)
                {
                    float al = (float)s * (0.03f + (float)a * (float)a * 0.0065f), dx = sinf(al), dy = -cosf(al);
                    float L = 150.0f - (float)a * 5.0f;
                    u32 c = scale(pcol(a * 12), a < 2 ? 200 : 120);
                    for (int i = 0; i < NB; i += 2)
                    {
                        float u = (float)i / NB, d = u * L, w = row[i] * 16.0f * (1.0f - u);
                        float ba = al * (1.0f - 0.55f * u);
                        float x = bx + sinf(ba) * d, y = by - cosf(ba) * d;
                        hadd((int)(x - dy * w), (int)(y + dx * w), c);
                        hadd((int)(x + dy * w), (int)(y - dx * w), c);
                    }
                }
            }
            break;
        }
        case MC_CRITTER:
        {
            hclear();
            int base = (int)((float)HH * 0.80f);
            for (int x = 0; x < HW; x++) hput(x, base, RGB(220, 0, 200));
            hspan((int)cx, base, HH - 1, RGB(220, 0, 200));
            for (int x = 20; x < HW - 20; x++)
                if (x & 1) hput(x, (int)((float)HH * 0.58f - lin_at(a_lin, fabsf((float)x - cx) / (cx - 20.0f) * 0.9f) * 26.0f), RGB(60, 230, 230));
            for (int a = 22; a >= 0; a--)
            {
                const float *row = hrow(a);
                float y = (float)HH * 0.66f - (float)a * 6.0f, half = (HW * 0.16f) * (1.0f - (float)a / 23.0f);
                for (int i = 0; i < NB; i += 2)
                {
                    float f = (float)i / NB, yy = y - row[i] * 22.0f;
                    u32 c = pcol(a * 11);
                    hput((int)(cx + f * half), (int)yy, c);
                    hput((int)(cx - f * half), (int)yy, c);
                }
            }
            break;
        }
        case MC_RAINBOW:
            hclear();
            for (int a = HN - 1; a >= 0; a--)
            {
                const float *row = hrow(a);
                float yb = 6.0f + (float)a * 5.6f;
                for (int x = 0; x < HW; x++)
                {
                    float d = fabsf((float)x - cx) / cx;
                    int y = (int)(yb + d * 44.0f - lin_at(row, d * 0.9f) * 26.0f);
                    hspan(x, y, y + 12, pcol(a * 14 + (int)(a_t * 25.0f)));
                }
            }
            break;
        case MC_HIGHWAY:
            hfade(120);
            for (int lane = 0; lane < 10; lane++)
            {
                u32 c = pcol(lane * 36 + (int)(a_t * 30.0f));
                for (int q = 0; q < 160; q++)
                {
                    float depth = (float)q / 160.0f * (float)(HN - 1);
                    int r = (int)depth;
                    float z = 1.0f + depth * 0.32f, yb = (float)HH * 0.36f + (float)HH * 0.64f / z;
                    float curve = sinf(depth * 0.23f - a_t * 1.1f) * 260.0f;
                    float lift = -hrow(r)[(lane * 12) & 127] * 40.0f / z;
                    float x = cx + (((float)lane - 4.5f) * 64.0f + curve) / z;
                    if ((q + lane) & 1) continue;
                    hput((int)x, (int)(yb + lift), c);
                    hput((int)x + 1, (int)(yb + lift), c);
                    if (z < 3.0f) { hput((int)x, (int)(yb + lift) + 1, c); hput((int)x + 1, (int)(yb + lift) + 1, c); }
                }
            }
            break;
        case MC_ICE:
            hclear();
            for (int y = (int)((float)HH * 0.90f); y < HH; y++)
                for (int x = (int)(HW * 0.30f) + (HH - y) * 4; x < HW; x++) hput(x, y, RGB(225, 228, 232));
            for (int a = 23; a >= 0; a--)
            {
                const float *row = hrow(a);
                float xo = (float)a * 5.0f, base = (float)HH * 0.92f - (float)a * 2.6f;
                u32 body = scale(RGB(0, 225, 235), (u32)(256 - a * 5));
                for (int x = 0; x < (int)(HW * 0.6f); x += 2)
                {
                    int h = (int)(lin_at(row, (float)x / (HW * 0.6f)) * (float)HH * 0.62f), xx = (int)((float)x + xo);
                    hspan(xx, (int)base - h, (int)base, body);
                    hspan(xx + 1, (int)base - h, (int)base, scale(body, 200));
                    hput(xx, (int)base - h, RGB(255, 255, 255));
                    hput(xx + 1, (int)base - h, RGB(255, 255, 255));
                }
            }
            break;
        default:
            hclear();
            break;
    }
}

/* ---- Battery's elements ----------------------------------------------------------------------- */

#define NPART 600
static struct { float x, y, vx, vy, life; unsigned char c; } g_part[NPART];
static int g_np;
#define NRING 12
static struct { float x, y, r, life; unsigned char c; } g_ring[NRING];
static float g_spiro, g_ring_t;

static void spawn(float x, float y, float vx, float vy, float life, int c)
{
    if (g_np >= NPART) return;
    g_part[g_np].x = x; g_part[g_np].y = y; g_part[g_np].vx = vx; g_part[g_np].vy = vy;
    g_part[g_np].life = life; g_part[g_np].c = (unsigned char)c;
    g_np++;
}

static void particles(float grav, float dt)
{
    float f = dt * 60.0f;
    for (int i = 0; i < g_np;)
    {
        g_part[i].x += g_part[i].vx * f;
        g_part[i].y += g_part[i].vy * f;
        g_part[i].vy += grav * f;
        g_part[i].life -= dt;
        if (g_part[i].life <= 0.0f || g_part[i].x < -4 || g_part[i].x > LW + 4 || g_part[i].y > LH + 4 || g_part[i].y < -60)
        {
            g_part[i] = g_part[--g_np];
            continue;
        }
        u32 c = scale(pcol(g_part[i].c), (u32)(80.0f + 176.0f * (g_part[i].life > 1.0f ? 1.0f : g_part[i].life)));
        int x = (int)g_part[i].x, y = (int)g_part[i].y;
        plot(x, y, c);
        plot(x + 1, y, scale(c, 120));
        plot(x, y + 1, scale(c, 120));
        i++;
    }
}

static float band(float f)   /* the log spectrum at 0..1 across its width, interpolated */
{
    float p = f * 63.0f;
    int i = (int)p;
    if (i >= 63) return a_spec[63];
    if (i < 0) return a_spec[0];
    return a_spec[i] + (a_spec[i + 1] - a_spec[i]) * (p - (float)i);
}

static void inject(int what, const Preset *p, int cyc, float dt)
{
    float k = p->ik > 0.0f ? p->ik : 1.0f;
    switch (what)
    {
        case I_MIST:
            for (int x = 0; x < LW; x++)
            {
                int h = (int)(band((float)x / (float)(LW - 1)) * k * (float)CY);
                for (int d = 0; d <= h; d++)
                {
                    u32 c = scale(pcol(255 - d * 200 / (CY + 1) + cyc), 44);
                    plot(x, CY - d, c);
                    if (d) plot(x, CY + d, c);
                }
            }
            break;
        case I_SCOPE:
        {
            float g = (float)LH * 0.42f * k, px = 0, py = (float)CY + a_wave[0] * g;
            u32 c = pcol(200 + cyc);
            for (int i = 1; i < 256; i++)
            {
                float x = (float)i * (float)(LW - 1) / 255.0f, y = (float)CY + a_wave[i] * g;
                line(px, py, x, y, c);
                line(px, py + 1, x, y + 1, scale(c, 90));
                px = x; py = y;
            }
            break;
        }
        case I_RING:
        {
            float r0 = (18.0f + a_bass * 26.0f) * k, lx = 0, ly = 0;
            for (int i = 0; i <= 128; i++)
            {
                float a = (float)i * 2.0f * PI / 128.0f, r = r0 + a_wave[(i * 2) & 255] * 22.0f * k;
                float x = (float)CX + r * cosf(a), y = (float)CY + r * sinf(a);
                if (i) { line(lx, ly, x, y, pcol(i * 2 + cyc)); line(lx + 1, ly, x + 1, y, scale(pcol(i * 2 + cyc), 120)); }
                lx = x; ly = y;
            }
            break;
        }
        case I_SPIKES:
            for (int i = 0; i < 64; i++)
            {
                float a = (float)i * 2.0f * PI / 64.0f + a_t * 0.4f, v = a_spec[i < 32 ? i * 2 : (63 - i) * 2];
                float r1 = 6.0f, r2 = 8.0f + v * 70.0f * k;
                line((float)CX + r1 * cosf(a), (float)CY + r1 * sinf(a), (float)CX + r2 * cosf(a), (float)CY + r2 * sinf(a), pcol(i * 4 + cyc));
            }
            break;
        case I_SPECRING:
            for (int i = 0; i < 96; i++)
            {
                float a = (float)i * 2.0f * PI / 96.0f, v = band((float)(i < 48 ? i : 95 - i) / 47.0f);
                float r1 = 26.0f * k, r2 = r1 + v * 40.0f * k;
                line((float)CX + r1 * cosf(a), (float)CY + r1 * sinf(a), (float)CX + r2 * cosf(a), (float)CY + r2 * sinf(a), pcol((int)(v * 255.0f) + cyc));
            }
            break;
        case I_PART:
        {
            int n = (int)((a_vol * 14.0f + a_beat * 30.0f) * dt * 60.0f * k);
            for (int i = 0; i < n; i++)
            {
                float a = frnd() * 2.0f * PI, s = 0.6f + frnd() * (1.0f + a_bass * 3.5f);
                spawn((float)CX, (float)CY, s * cosf(a), s * sinf(a), 1.2f + frnd(), (int)(frnd() * 255.0f));
            }
            particles(0.0f, dt);
            break;
        }
        case I_FOUNTAIN:
        {
            int n = (int)((2.0f + a_vol * 10.0f + a_beat * 14.0f) * dt * 60.0f);
            for (int i = 0; i < n; i++)
                spawn((float)CX + (frnd() - 0.5f) * 6.0f, (float)LH - 2.0f, (frnd() - 0.5f) * 1.6f,
                      -(1.8f + frnd() * 1.4f + a_bass * 2.0f), 3.0f, 120 + (int)(frnd() * 135.0f));
            particles(0.05f, dt);
            break;
        }
        case I_DOTS:
        {
            int n = (int)((a_treb * 40.0f + 2.0f) * dt * 60.0f);
            for (int i = 0; i < n; i++)
            {
                int x = (int)(rnd() % LW), y = (int)(rnd() % LH);
                u32 c = pcol((int)(rnd() & 255));
                plot(x, y, c);
                plot(x + 1, y, scale(c, 100));
            }
            break;
        }
        case I_CIRCLES:
            g_ring_t -= dt;
            if (a_beat_new || g_ring_t <= 0.0f)
            {
                g_ring_t = 0.35f;
                for (int r = 0; r < NRING; r++)
                    if (g_ring[r].life <= 0.0f)
                    {
                        g_ring[r].x = 30.0f + frnd() * (float)(LW - 60);
                        g_ring[r].y = 20.0f + frnd() * (float)(LH - 40);
                        g_ring[r].r = 2.0f;
                        g_ring[r].life = 1.2f;
                        g_ring[r].c = (unsigned char)(rnd() & 255);
                        break;
                    }
            }
            for (int r = 0; r < NRING; r++)
                if (g_ring[r].life > 0.0f)
                {
                    u32 rc = scale(pcol(g_ring[r].c + cyc), (u32)(g_ring[r].life * 200.0f));
                    circle(g_ring[r].x, g_ring[r].y, g_ring[r].r * k, rc);
                    circle(g_ring[r].x, g_ring[r].y, g_ring[r].r * k + 1.0f, scale(rc, 128));
                    g_ring[r].r += (0.6f + a_bass) * dt * 60.0f;
                    g_ring[r].life -= dt;
                }
            break;
        case I_LINES:
        {
            int n = 1 + (int)(a_vol * 5.0f + a_beat * 4.0f);
            for (int i = 0; i < n; i++)
            {
                float x = frnd() * (float)LW, y = frnd() * (float)LH, a = frnd() * 2.0f * PI, l = (10.0f + a_vol * 60.0f) * k;
                line(x, y, x + l * cosf(a), y + l * sinf(a), pcol((int)(rnd() & 255) + cyc));
            }
            break;
        }
        case I_SPIRO:
        {
            float R = 50.0f, r = 50.0f * (0.25f + 0.2f * sinf(a_t * 0.07f)), d = 30.0f + a_bass * 25.0f;
            for (int i = 0; i < 24; i++)
            {
                float t0 = g_spiro, t1 = g_spiro + 0.04f * (1.0f + a_vol * 3.0f);
                float x0 = (R - r) * cosf(t0) + d * cosf((R - r) / r * t0), y0 = (R - r) * sinf(t0) - d * sinf((R - r) / r * t0);
                float x1 = (R - r) * cosf(t1) + d * cosf((R - r) / r * t1), y1 = (R - r) * sinf(t1) - d * sinf((R - r) / r * t1);
                line((float)CX + x0 * 0.8f * k, (float)CY + y0 * 0.62f * k, (float)CX + x1 * 0.8f * k, (float)CY + y1 * 0.62f * k,
                     pcol((int)(g_spiro * 8.0f) + cyc));
                g_spiro = t1;
            }
            break;
        }
        case I_BLOB:
            blob((float)CX, (float)CY, (5.0f + a_bass * 26.0f) * k, pcol(180 + cyc));
            break;
        case I_STAR:
            if (a_beat > 0.6f)
                for (int i = 0; i < 24; i++)
                {
                    float a = (float)i * 2.0f * PI / 24.0f + a_t, l = (20.0f + a_spec[(i * 5) & 63] * 80.0f) * k;
                    line((float)CX, (float)CY, (float)CX + l * cosf(a), (float)CY + l * sinf(a) * 0.8f,
                         scale(pcol(i * 10 + cyc), (u32)(a_beat * 256.0f)));
                }
            break;
        case I_VOX:
            for (int d = 0; d < CY; d++)
            {
                int w = (int)(band((float)d / (float)(CY - 1)) * (float)CX * 0.9f * k);
                u32 c = scale(pcol(255 - d * 255 / CY + cyc), 30);
                for (int x = -w; x <= w; x++) { plot(CX + x, CY - d, c); if (d) plot(CX + x, CY + d, c); }
            }
            break;
        default:
            break;
    }
}

static void r_battery(const Preset *p, float dt)
{
    float amp;
    switch (p->amp)
    {
        case A_BASS: amp = 0.5f + a_bass * 1.2f; break;
        case A_SINE: amp = sinf(a_t * 0.45f) * (0.8f + a_bass * 0.6f); break;
        case A_BEAT: amp = 0.6f + a_beat * 1.2f; break;
        case A_VOL:  amp = 0.4f + a_vol * 1.6f; break;
        default:     amp = 1.0f; break;
    }
    u32 *t = g_prev; g_prev = g_cur; g_cur = t;
    warp((int)(amp * 256.0f), (u32)p->decay + 1);
    int cyc = (int)(a_t * (float)p->cyc * 12.0f);
    for (int k = 0; k < 3; k++)
        if (p->inj[k]) inject(p->inj[k], p, cyc, dt);
    if (p->sym)
        for (int y = 0; y < LH; y++)
        {
            u32 *row = g_cur + y * LW;
            for (int x = 0; x < CX; x++) row[LW - 1 - x] = row[x];
            if (p->sym == 2 && y < CY) memcpy(g_cur + (LH - 1 - y) * LW, row, LW * sizeof(u32));
        }
}

/* ---- running a preset ---------------------------------------------------------------------- */

static int random_pick(int coll)
{
    int n = 0, pick[40];
    for (int i = 0; i < NPRESET && n < 40; i++)
        if (PRESETS[i].coll == coll && PRESETS[i].kind != K_RANDOM && i != g_sub) pick[n++] = i;
    return n ? pick[rnd() % (unsigned)n] : 1;
}

static void activate(int i)
{
    const Preset *p = &PRESETS[i];
    if (!g_tables)
    {
        for (int y = 0, k = 0; y < LH; y++)
            for (int x = 0; x < LW; x++, k++)
            {
                float px = (float)(x - CX), py = (float)(y - CY);
                g_trad[k] = (unsigned short)(sqrtf(px * px + py * py) * 4.0f);
                g_tang[k] = (unsigned char)((int)((atan2f(py, px) + PI) * 256.0f / (2.0f * PI)) & 255);
            }
        g_tables = 1;
    }
    make_pal(p->pal);
    switch (p->kind)
    {
        case K_AMB:    make_field(p->a, p->f); memset(g_iA, 0, sizeof(g_iA)); memset(g_iB, 0, sizeof(g_iB)); break;
        case K_BATT:   make_field(p->field, p->fk); break;
        case K_SMOKE2: make_field(F_BOIL, 1.0f);
                       for (int k = 0; k < NPIX; k++) g_iA[k] = g_iB[k] = (unsigned char)(90 + rnd() % 120);
                       break;
        case K_FLAME:  memset(g_heat, 0, sizeof(g_heat)); break;
        default:       hclear(); break;
    }
    g_np = 0;
    for (int r = 0; r < NRING; r++) g_ring[r].life = 0.0f;
    g_active = i;
}

void wv_select(int i)
{
    if (i < 0 || i >= NPRESET) i = 0;
    g_sel = i;
    g_sub = -1;
}

int wv_current(void) { return g_sel; }

const char *wv_playing_name(void)
{
    return (PRESETS[g_sel].kind == K_RANDOM && g_sub >= 0) ? PRESETS[g_sub].name : NULL;
}

/* 240x136 to the 480x272 frame, each new pixel the average of its neighbours */
static void up2(unsigned int *fb)
{
    for (int y = 0; y < LH; y++)
    {
        const u32 *r0 = g_cur + y * LW, *r1 = g_cur + (y + 1 < LH ? y + 1 : y) * LW;
        unsigned int *o0 = fb + (y * 2) * WV_W, *o1 = o0 + WV_W;
        for (int x = 0; x < LW; x++)
        {
            int x1 = x + 1 < LW ? x + 1 : x;
            u32 a = r0[x], b = r0[x1], c = r1[x], d = r1[x1];
            u32 ab = (((a ^ b) & 0xFEFEFE) >> 1) + (a & b & 0xFFFFFF), cd = (((c ^ d) & 0xFEFEFE) >> 1) + (c & d & 0xFFFFFF);
            u32 ac = (((a ^ c) & 0xFEFEFE) >> 1) + (a & c & 0xFFFFFF);
            u32 m = (((ab ^ cd) & 0xFEFEFE) >> 1) + (ab & cd);
            o0[x * 2] = 0xFF000000u | a;
            o0[x * 2 + 1] = 0xFF000000u | ab;
            o1[x * 2] = 0xFF000000u | ac;
            o1[x * 2 + 1] = 0xFF000000u | m;
        }
    }
}

void wv_render(const short *pcm, int n, float dt, unsigned int *fb)
{
    if (dt <= 0.0f) dt = 1.0f / 60.0f;
    if (dt > 0.1f) dt = 0.1f;
    analyse(pcm, n, dt);

    int run = g_sel;
    if (PRESETS[g_sel].kind == K_RANDOM)
    {
        g_sub_t -= dt;
        if (g_sub < 0 || g_sub_t <= 0.0f) { g_sub = random_pick(PRESETS[g_sel].coll); g_sub_t = 12.0f; }
        run = g_sub;
    }
    if (g_active != run)
    {
        if (g_active >= 0) { memcpy(g_last, fb, sizeof(g_last)); g_blend = 1.0f; }
        activate(run);
    }
    const Preset *p = &PRESETS[run];

    int lo = 1;
    switch (p->kind)
    {
        case K_AMB:      r_ambience(p); break;
        case K_BATT:     r_battery(p, dt); break;
        case K_FLAME:    r_flame(p->a); break;
        case K_SMOKE2:   r_smoke2(p->a); break;
        case K_MC:       if (p->a == MC_STAR) r_star(); else { r_mc(p); lo = 0; } break;
        case K_BARS:     r_bars(dt); lo = 0; break;
        case K_FILL:     r_fill(p->a); lo = 0; break;
        case K_SCOPE:    r_scope(); lo = 0; break;
        case K_DOTPLANE: r_dotplane(p->a); lo = 0; break;
        case K_VOX:      r_vox(); lo = 0; break;
        case K_SPIKE:    r_spike(); lo = 0; break;
        case K_AMOEBA:   r_amoeba(); lo = 0; break;
        default:         break;
    }
    if (lo) up2(fb);
    else for (int i = 0; i < HW * HH; i++) fb[i] = 0xFF000000u | g_hi[i];

    /* a change of preset fades across in 0.4 s instead of cutting */
    if (g_blend > 0.0f)
    {
        u32 w = (u32)((1.0f - g_blend) * 255.0f);
        for (int i = 0; i < HW * HH; i++) fb[i] = 0xFF000000u | lerp2(g_last[i], fb[i], w);
        g_blend -= dt / 0.4f;
    }
}
