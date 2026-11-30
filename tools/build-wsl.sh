#!/bin/bash
# Clean build with a pspdev toolchain installed in WSL (or any Linux), no Docker needed.
# Usage (from Windows):  wsl -e bash tools/build-wsl.sh
# PSPDEV defaults to /root/pspdev; override it in the environment if yours lives elsewhere.
set -u
export PSPDEV="${PSPDEV:-/root/pspdev}"
export PATH="$PSPDEV/bin:$PATH"
cd "$(dirname "$0")/.." || exit 1
rm -f src/*.o kiyomi.elf kiyomi_strip.elf PARAM.SFO EBOOT.PBP
make > build.log 2>&1
status=$?
echo "make exit: $status"
echo "compiler warnings: $(grep -c 'warning:' build.log)"
grep -E "error|warning:|mksfoex|undefined reference" build.log | cut -c1-220 | head -40
ls -l EBOOT.PBP 2>&1
exit $status
