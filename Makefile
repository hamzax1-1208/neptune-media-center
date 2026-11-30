# Kiyomi for PSP — milestone 1: boot, scan the stick, list what you own, exit cleanly.
#
# Build (no local toolchain needed):
#   docker run --rm -v "%cd%":/src -w /src pspdev/pspdev make
# Then copy EBOOT.PBP to F:/PSP/GAME/KIYOMI/ and launch it from the XMB.
#
# PSPSDK's build.mak does the real work: compiles, links, then packs the ELF plus
# PARAM.SFO into EBOOT.PBP. There is no separate packaging step to get wrong.

TARGET = kiyomi
# cp932_table.c is generated (scratchpad/gen_cp932.ps1) — 22KB of CP932->UCS-2 built from
# Windows' own codec. It is checked in rather than generated at build time: the build runs in a
# Linux container that has no CP932 codec to generate it from.
OBJS = src/main.o src/scan.o src/ui.o src/pmc.o src/subs.o src/pmcpack.o src/eq.o src/audio.o src/viz.o src/wmpvis.o src/id3.o \
       src/tagidx.o src/art.o src/mp4.o src/video.o src/resume.o src/cp932.o src/cp932_table.o

INCDIR   =
CFLAGS   = -O2 -G0 -Wall
CXXFLAGS = $(CFLAGS) -fno-exceptions -fno-rtti
ASFLAGS  = $(CFLAGS)

LIBDIR =
LDFLAGS =
# libintrafont ships in the pspdev image already (psp-pacman: pspdev/libintrafont 4.1-3), so
# there is nothing to vendor. It renders the firmware's own PGF fonts out of flash0:/font/,
# which is how Japanese gets on screen at all, and it needs the GU — hence -lpspgu.
#
# Nothing links or calls libccc any more. It ships inside libintrafont.a, but it reads its
# codepage tables from flash0:/vsh/etc/cptbl.dat, and that file is MISSING on this PSP 3000 —
# measured. See src/cp932.h.
# -lpspmp3 is the firmware's MP3 decoder and it runs on the Media Engine — the PSP's second CPU —
# so the main CPU keeps its frame budget and the UI still animates while music plays. libmad is
# in the toolchain too, but that would decode in software on the CPU we are trying to protect.
# -lpsputility loads the AV modules sceMp3 depends on; -lpspaudio is the output.
# -lpsppower is the battery. libpsppower.a really is in the image — the earlier claim that it did
# not exist was made from a header name rather than from `ls`.
#
# No -lpsprtc: the clock links without it, because build.mak already pulls it in — scan.c has
# been calling sceRtcGetCurrentTick since milestone 1 with no such flag. Naming it again
# duplicated its stubs and psp-fixup-imports said so ("stubs out of order"), which is the kind of
# warning that produces an EBOOT that will not load rather than one that misbehaves visibly.
# -ljpeg decodes cover art and JPEG photos; -lpng16 -lz the card's PNG screenshots. Both are
# software decoders (not -lpspjpeg, the hardware MJPEG unit, which refused a real hi-res cover
# with UNSUPPORT_IMAGE_SIZE). -lz must come after -lpng16 — libpng calls into zlib.
#
# The video stack (src/video.c), milestone 5, added next to the audio libs. -lpspvideocodec is the
# ME's H.264 decoder; -lpspaudiocodec its AAC decoder; -lpspmpegbase the YCbCr->RGBA colour
# conversion (sceMpegBaseCscVme) that lands a decoded frame straight in the framebuffer. The AVCODEC
# and AAC PRXs themselves are loaded at runtime by ki_video_init via -lpsputility, already listed.
# No -lpspmpeg: nothing here calls a sceMpeg function, only sceMpegBase*, which -lpspmpegbase owns.
#
# On the "stubs out of order" warning psp-fixup-imports prints: it is NOT caused by these three
# libraries and reordering them does not silence it. Measured — the 0.6d baseline, with none of
# them linked, emits the identical warning and runs on the hardware regardless (psp-fixup-imports
# exits 0: "Continuing, your binary may or not work" — and it does). The genuinely fatal form of
# that message is a DUPLICATE module import (the -lpsprtc incident the note above records); the
# import table here was checked and has no duplicates. So the proven baseline order is kept as-is
# and the three stubs are simply inserted by the other AV libs.
LIBS = -lintrafont -lpspgu -lpspdebug -lpspdisplay -lpspge -lpspctrl \
       -lpspmp3 -lpspaudio -lpspmpeg -lpspaudiocodec -lpspmpegbase \
       -ljpeg -lpng16 -lz -lpsputility -lpsppower -lm

# TEST BUILDS ONLY: `make KI_DIRECT=1` adds the experimental direct H.264 path (see the KI_DIRECT
# block in src/video.c). It brings two NEW import libraries into the EBOOT — sceMpegbase (one
# function, src/mpegbase_avc.S) and the custom firmware's KUBridge — which is exactly the kind of
# change the notes above say to be careful with, so it is kept out of the normal build entirely:
# without KI_DIRECT=1 the import table is unchanged. Neither library is a duplicate of one already
# imported (nothing else here references sceMpegbase any more, and KUBridge is new).
ifdef KI_DIRECT
CFLAGS += -DKI_DIRECT
OBJS   += src/mpegbase_avc.o
LIBS   += -lpspkubridge
endif

# One place. It reaches the XMB via PSP_EBOOT_TITLE and the module header via PSP_MODULE_INFO in
# main.c — which said "1.0" from the day it was typed and was never touched again. A version that
# lives in two places is a version that disagrees with itself.
KIYOMI_VERSION = 1.85

# Pin PARAM.SFO's MEMSIZE to 1, the value every hardware-tested build has carried. pspsdk
# releases from August 2026 on default it to 2 for firmware above 3.90; left unpinned, the same
# source gives a different memory layout depending on the toolchain's age. (The newer build.mak
# prints a "flag is not necessary" note about this line. It is necessary here, for that reason.)
PSP_LARGE_MEMORY = 1

EXTRA_TARGETS   = EBOOT.PBP
PSP_EBOOT_TITLE = Neptune Media Center $(KIYOMI_VERSION)
# The test build says so in the XMB, so it cannot be mistaken for the normal one sitting beside it.
ifdef KI_DIRECT
PSP_EBOOT_TITLE = Neptune $(KIYOMI_VERSION) DIRECT TEST
endif
# The XMB game-list icon (144x80). Committed as a PNG because the build environment has no SVG
# rasteriser — regenerate from docs/img/icon.svg if the art changes. build.mak packs it, and so
# does the kiyomi-boot-fix repack below (both read $(PSP_EBOOT_ICON)).
PSP_EBOOT_ICON  = ICON0.PNG
CFLAGS += -DKIYOMI_VERSION=\"$(KIYOMI_VERSION)\"

# Emulator test builds only: `make KI_EMU=1` leaves out the pictures the CPU writes straight into
# video memory (theme background, startup picture), which PPSSPP never displays. See pmcpack.c.
ifdef KI_EMU
CFLAGS += -DKI_EMU
endif
# Emulator test builds only: a scripted button sequence, see KI_SCRIPT in pmc.c.
ifdef KI_SCRIPT
CFLAGS += -DKI_SCRIPT="\"$(KI_SCRIPT)\""
endif

# Test builds only: `make KI_AUTOPLAY=ms0:/VIDEO/clip.mp4` plays that one file straight after the
# splash, so a change to the player can be watched in an emulator without driving the menus by
# keyboard. Never set for a release build; with it unset the hook compiles to nothing.
ifdef KI_AUTOPLAY
CFLAGS += -DKI_AUTOPLAY=\"$(KI_AUTOPLAY)\"
endif

PSPSDK = $(shell psp-config --pspsdk-path)
include $(PSPSDK)/lib/build.mak

# ---- boot fix: weaken the sceVideocodec import stub -----------------------------------------
#
# THE BUG this undoes: pspsdk's libpspvideocodec ships its import stub as a STRONG import (flags
# 0x4001). The PSP loader resolves strong imports at LOAD time, but the video codec module is only
# brought up later, at runtime, by sceUtilityLoadModule(PSP_MODULE_AV_AVCODEC). So on real hardware
# the unresolved strong import makes the ENTIRE EBOOT fail to load — a black screen at launch,
# before a line of Kiyomi runs. sceMp3, sceAudiocodec and sceMpegbase all ship WEAK (deferred,
# 0x_009), which is exactly why music always booted and video killed the app. PPSSPP never showed
# it because the emulator pre-loads every firmware module. Measured: the stub table read straight
# out of the linked ELF had sceVideocodec alone at 0x4001 while its three siblings were weak.
#
# tools/weaken-videocodec-stub.sh flips that one stub to 0x4009 (finding it by name and asserting
# before it writes, so a future link change aborts loudly instead of corrupting another stub). The
# fixup has to land on $(TARGET).elf AFTER psp-fixup-imports and BEFORE the pack, so the EBOOT is
# re-stripped and re-packed here. build.mak has already packed an unpatched EBOOT by this point;
# this overwrites it. Idempotent — safe to run on every build.
all: kiyomi-boot-fix

.PHONY: kiyomi-boot-fix
kiyomi-boot-fix: $(PSP_EBOOT)
	@bash tools/weaken-videocodec-stub.sh $(TARGET).elf
	@$(STRIP) $(TARGET).elf -o $(TARGET)_strip.elf
	@$(PACK_PBP) $(PSP_EBOOT) $(PSP_EBOOT_SFO) $(PSP_EBOOT_ICON) $(PSP_EBOOT_ICON1) \
		$(PSP_EBOOT_PIC0) $(PSP_EBOOT_PIC1) $(PSP_EBOOT_SND0) $(TARGET)_strip.elf $(PSP_EBOOT_PSAR)
	@rm -f $(TARGET)_strip.elf
	@echo "kiyomi: sceVideocodec stub weakened to a deferred import; EBOOT.PBP repacked"

# PARAM.SFO carries the XMB title (PSP_EBOOT_TITLE). build.mak's rule has no dependency on this
# Makefile, so once the SFO existed a title/version bump here never regenerated it — the XMB kept
# showing the very first title through every rebuild. Depending on the Makefile forces mksfo to
# re-run whenever the title or version changes. (Requires a rebuild of the SFO's consumers too, but
# the EBOOT already repacks every build via kiyomi-boot-fix.)
$(PSP_EBOOT_SFO): Makefile
