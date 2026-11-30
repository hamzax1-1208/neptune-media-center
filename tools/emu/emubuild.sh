#!/bin/bash
# Emulator test build: KI_EMU + a scripted pad (see KI_SCRIPT in src/pmc.c), copied to <outdir>.
# Usage (from Windows): wsl -e bash tools/emu/emubuild.sh <outdir as /mnt/c/...> "<script>"
# The tree is rebuilt with these flags, so run tools/build-wsl.sh afterwards for a real EBOOT.
set -u
export PSPDEV="${PSPDEV:-/root/pspdev}"
export PATH="$PSPDEV/bin:$PATH"
out="$1"; script="${2:-}"   # empty: no scripted pad (a build to play by hand)
cd "$(dirname "$0")/../.." || exit 1
rm -f src/*.o kiyomi.elf kiyomi_strip.elf PARAM.SFO EBOOT.PBP
make KI_EMU=1 KI_SCRIPT="$script" > build_emu.log 2>&1
st=$?
echo "make exit: $st, warnings: $(grep -c 'warning:' build_emu.log)"
grep -E "error|warning:" build_emu.log | head -20
mkdir -p "$out" && cp EBOOT.PBP "$out/EBOOT.PBP" && ls -l "$out/EBOOT.PBP"
exit $st
