#!/bin/bash
# Build the DIRECT-DECODE TEST copy of Neptune (make KI_DIRECT=1) in a throwaway copy of the tree,
# so the normal build's objects and EBOOT.PBP are left alone. Output: EBOOT_DIRECT_TEST.PBP next
# to the Makefile, plus a listing of its import libraries.
# Usage (from Windows):  wsl -e bash tools/build-direct-test.sh
set -u
export PSPDEV="${PSPDEV:-/root/pspdev}"
export PATH="$PSPDEV/bin:$PATH"
repo="$(cd "$(dirname "$0")/.." && pwd)"
work=/tmp/nmc-direct-test
rm -rf "$work" && mkdir -p "$work"
cp -r "$repo/src" "$repo/tools" "$repo/Makefile" "$repo/ICON0.PNG" "$work/"
cd "$work" || exit 1
rm -f src/*.o

# A second ELF with the imports as the linker left them (before fixup and weakening), so the
# check below can show what an unlinked stub contains.
make KI_DIRECT=1 > build.log 2>&1
status=$?
echo "make exit: $status; compiler warnings: $(grep -c 'warning:' build.log)"
grep -E "error|warning:|undefined reference|weaken-stub|mksfoex" build.log | cut -c1-200 | head -30
[ $status -eq 0 ] || exit $status

cp EBOOT.PBP "$repo/EBOOT_DIRECT_TEST.PBP"
ls -l "$repo/EBOOT_DIRECT_TEST.PBP"
echo "--- import libraries of the test build ---"
python3 tools/check_imports.py kiyomi.elf sceMpegBaseCscAvc kuKernelLoadModule sceMpegInit
