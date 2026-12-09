#!/bin/sh
# scripted race in the window build (coin, start, hold gas), feed missing i960 / 68000 entries back, until clean
frames=${1:-9000}; iters=${2:-10}
for i in $(seq 1 $iters); do
  python tools/build.py all > work/build_last.txt 2>&1 || { tail -20 work/build_last.txt; exit 1; }
  rm -f work/i960_extra_entries.txt work/m68k_extra_entries.txt
  M2_SCRIPT="1200-1210:coin,1400-1410:start,1600-$frames:gas" timeout 900 ./daytona.exe --shot $frames work/race_shot.bmp > work/race_last.txt 2>&1
  n=0
  for k in i960 m68k; do
    if [ -s work/${k}_extra_entries.txt ]; then cat work/${k}_extra_entries.txt >> work/${k}_known_entries.txt; n=1; fi
  done
  grep -i "no compiled\|saved\|error" work/race_last.txt | tail -3
  [ $n = 0 ] && { echo "clean after $i runs"; exit 0; }
  sort -u -o work/i960_known_entries.txt work/i960_known_entries.txt
  sort -u -o work/m68k_known_entries.txt work/m68k_known_entries.txt
done
