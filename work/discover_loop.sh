#!/bin/sh
# rerun the boot test, feed missing i960 / 68000 entries back to the recompilers, until a run is clean
frames=${1:-3000}; iters=${2:-15}
for i in $(seq 1 $iters); do
  rm -f work/i960_extra_entries.txt work/m68k_extra_entries.txt
  rm -f work/test_eeprom.bin; M2_EEPROM=work/test_eeprom.bin M2_SOUND=1 timeout 600 work/daytona_boot.exe roms $frames > work/boot_last.txt 2>&1
  n=0
  for k in i960 m68k; do
    if [ -s work/${k}_extra_entries.txt ]; then cat work/${k}_extra_entries.txt >> work/${k}_known_entries.txt; n=1; fi
  done
  tail -3 work/boot_last.txt
  [ $n = 0 ] && { echo "clean after $i runs"; exit 0; }
  sort -u -o work/i960_known_entries.txt work/i960_known_entries.txt
  sort -u -o work/m68k_known_entries.txt work/m68k_known_entries.txt
  python tools/build.py boot > work/build_last.txt 2>&1 || { tail -20 work/build_last.txt; exit 1; }
done
