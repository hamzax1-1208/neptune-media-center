/* Neptune Media Center for PSP (internally "Kiyomi" — the ki_ prefixes and source names predate
 * the rename and stay as-is).
 *
 * Boots straight into the UI. It loads the firmware PGF fonts (the one hard dependency — if they
 * fail there is nothing to draw with, so it says why on the debug screen and stops), brings up the
 * audio / art / video decoders (each non-fatal — a failure just disables that one feature), then
 * runs the Portable-Media-Center-style front end. HOME quits cleanly via the exit callback.
 *
 * 0.98: scans, reads Shift-JIS, renders PMC, plays MP3 off the Media Engine, reads ID3 tags,
 * hides duplicates. My Music pivots songs/albums/artists/new — the last two group by tag into
 * their own list level — and "now playing" sits on the start menu whenever a queue exists. Video
 * plays in-app: X on an episode (or a loose file in VIDEO/) muxes the card's H.264 MP4 into a
 * per-GOP PSMF and decodes it on the Media Engine via user-mode sceMpeg (a fresh session per
 * keyframe — the ME decodes one GOP at a time), colour-converts each frame straight into an RGBA
 * framebuffer, and decodes the AAC alongside it on sceAudiocodec into a decode-ahead PCM ring —
 * see src/video.c. 4:3 clips are pillarboxed; 16:9 fills the screen. L/R seek re-syncs picture to
 * the audio clock. Settings are all wired; reaction-slop filenames get roasted.
 *
 * 0.98, not 1.0: everything above is proven on a PSP-3000, but cross-model (PSP-1000's 32MB, the
 * Go's ef0: storage) is not yet verified on hardware. 1.0 waits on that — and on stripping the PMF
 * self-test + vlog scaffolding, kept in for now precisely to debug those bring-ups.
 *
 * The app is "Neptune Media Center" — after Microsoft's Windows Neptune (the 2000 codename for a
 * consumer NT that became Whistler/XP), not the Sailor Scout. The XMB title string comes from the
 * Makefile so it and this header cannot drift apart; the (0, 98) is major/minor and the module
 * header takes no suffix, so any letter suffix would live only in the visible title. */

#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <stdio.h>

#include "scan.h"
#include "ui.h"
#include "pmc.h"
#include "audio.h"
#include "art.h"
#include "video.h"

PSP_MODULE_INFO("NeptuneMediaCenter", 0, 0, 99);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
/* Everything but 1MB. The default heap is small and the entry table below is not. */
PSP_HEAP_SIZE_KB(-1024);

#define printf pspDebugScreenPrintf

/* 2048 against a measured ~932 leaves room to grow without pretending the cap is not there —
 * KiList.truncated reports it rather than quietly showing a subset. pmc_run fills this. */
#define MAX_ENTRIES 2048
static KiEntry g_items[MAX_ENTRIES];

/* Without this, HOME does not quit and you get the homebrew classic: the app that will not
 * die. sceKernelSleepThreadCB, not SleepThread — the CB is what lets callbacks fire. */
static int exit_callback(int arg1, int arg2, void *common)
{
    (void)arg1; (void)arg2; (void)common;
    sceKernelExitGame();
    return 0;
}

static int callback_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    int id = sceKernelCreateCallback("exit", exit_callback, NULL);
    sceKernelRegisterExitCallback(id);
    sceKernelSleepThreadCB();
    return 0;
}

static void setup_callbacks(void)
{
    int t = sceKernelCreateThread("cb", callback_thread, 0x11, 0xFA0, 0, 0);
    if (t >= 0) sceKernelStartThread(t, 0, 0);
}

int main(void)
{
    setup_callbacks();

    /* Fonts are the one hard dependency: intraFont over the firmware's PGF faces is what puts any
     * text — Latin or Japanese — on screen. Load them before ui_init takes the display. If it
     * fails there is nothing to render the UI with, so fall back to the debug screen, say why, and
     * stop. This is the ONLY place the debug screen is used now; a good boot goes straight into the
     * front end, where the splash is the title card. */
    const char *why = NULL;
    if (ui_fonts(&why) != 0)
    {
        pspDebugScreenInit();
        printf("Neptune Media Center\n\n");
        printf("Font load failed: %s\n", why ? why : "unknown");
        printf("The firmware PGF fonts at flash0:/font/ could not be loaded,\n");
        printf("so there is nothing to draw the interface with.\n");
        sceKernelSleepThread();
        return 1;
    }

    /* Decoders. Each is non-fatal — a refused module or a decoder that will not reserve disables
     * that one feature and the rest of the app still runs; the UI surfaces the error where it
     * matters (a video that will not open shows its reason instead of a black screen). Order kept:
     * art's sceJpeg rides on the AVCODEC module that ki_audio_init loads. */
    const char *awhy = NULL; ki_audio_init(&awhy);
    ki_art_init();
    const char *vwhy = NULL; ki_video_init(&vwhy);
    (void)awhy; (void)vwhy;

    ui_init();
    pmc_run(g_items, MAX_ENTRIES);
    ui_shutdown();
    ki_video_shutdown();
    ki_audio_shutdown();
    sceKernelExitGame();
    return 0;
}
