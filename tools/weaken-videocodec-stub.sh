#!/bin/bash
# Weaken the import stubs of lazily-loaded AV modules: flags 0x_001 (strong) -> 0x_009 (deferred).
#
# WHY. pspsdk ships some AV stubs as STRONG imports. The PSP loader resolves strong imports at LOAD
# time, but these modules are only brought up later by sceUtilityLoadModule (AVCODEC/MPEGBASE/...) —
# so on real hardware an unresolved strong import makes the ENTIRE EBOOT fail to load: a black
# screen at launch, before a line of our code runs. Measured: libpspvideocodec shipped its stub
# strong (0x4001) while sceMp3/sceAudiocodec/sceMpegbase were weak (0x_009) — that alone was the
# black screen. sceMpeg (the current decode path) is another lazily-loaded module in the same class,
# so every stub in MODS below is checked and weakened if present and strong. PPSSPP hides the bug
# because the emulator pre-loads every firmware module.
#
# Each stub is found BY NAME. Modules not linked are simply skipped (the set changes as the decode
# path evolves); already-weak stubs are left alone. Idempotent, and never aborts the build.
set -e
ELF="${1:?usage: weaken-videocodec-stub.sh <elf>}"

# The lazily-loaded modules whose stubs must be deferred. Absent ones are skipped.
# KUBridge (KI_DIRECT test builds only) is the custom firmware's own library: present on ARK/PRO/ME,
# absent anywhere else, so it must not be able to stop the EBOOT loading either.
MODS="sceMpeg sceMpegbase sceVideocodec sceAudiocodec sceMp3 KUBridge"

info=$(psp-readelf -S "$ELF")
read so ss < <(echo "$info" | awk '/ \.lib\.stub /{
  for(i=1;i<=NF;i++) if($i ~ /^[0-9a-f]{8}$/){print "0x"$(i+1), "0x"$(i+2); exit}}')
[ -n "$so" ] || { echo "weaken-stub: .lib.stub not found"; exit 0; }
so=$((so)); ss=$((ss))

# vaddr -> file offset, over every PROGBITS section.
addrmap=$(echo "$info" | awk '/PROGBITS/{
  for(i=1;i<=NF;i++) if($i ~ /^[0-9a-f]{8}$/){print "0x"$i, "0x"$(i+1), "0x"$(i+2); break}}')
v2o(){ local v=$1 a o s; while read a o s; do a=$((a)); o=$((o)); s=$((s));
  if [ "$v" -ge "$a" ] && [ "$v" -lt $((a+s)) ]; then echo $((o+v-a)); return; fi
  done <<<"$addrmap"; }

# BusyBox od has no --endian, so read raw bytes and assemble little-endian by hand.
rd32(){ local h=$(dd if="$ELF" bs=1 skip=$1 count=4 2>/dev/null | od -An -tx1 | tr -d ' \n')
        printf '%d' 0x${h:6:2}${h:4:2}${h:2:2}${h:0:2}; }
rd16(){ local h=$(dd if="$ELF" bs=1 skip=$1 count=2 2>/dev/null | od -An -tx1 | tr -d ' \n')
        printf '%d' 0x${h:2:2}${h:0:2}; }

want() { for m in $MODS; do [ "$m" = "$1" ] && return 0; done; return 1; }

pos=$so; end=$((so+ss))
while [ $((pos+20)) -le $end ]; do
  nameptr=$(rd32 $pos)
  noff=$(v2o $nameptr)
  IFS= read -r -d '' name < <(dd if="$ELF" bs=1 skip=$noff count=32 2>/dev/null) || true
  if want "$name"; then
    foff=$((pos+6)); flags=$(rd16 $foff)
    if [ $((flags & 0x0008)) -eq 0 ]; then
      new=$((flags | 0x0008))
      lo=$(printf '%02x' $((new & 0xff))); hi=$(printf '%02x' $(((new>>8) & 0xff)))
      printf "\\x$lo\\x$hi" | dd of="$ELF" bs=1 seek=$foff count=2 conv=notrunc 2>/dev/null
      echo "weaken-stub: $name 0x$(printf %04x $flags) -> 0x$(printf %04x $new)"
    fi
  fi
  pos=$((pos+20))
done
exit 0
