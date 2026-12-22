#!/bin/bash
# One line per validation run: Sink87G wireless flash and XRAM bytes, IRAM
# peak and stack need, polls/s, worst poll gap and the 16-phase press and
# release medians and maximum; then the other images' flash bytes.
# usage: summary-rk87.sh <run dir>...
for run in "$@"; do
  m=$(grep '^sink87g_rgb_wireless' "$run/memory.txt")
  flash=$(echo "$m" | sed -E 's/.*FLASH 0x[0-9a-f]+ 0x[0-9a-f]+ ([0-9]+).*/\1/')
  xram=$(echo "$m" | sed -E 's/.*EXTERNAL RAM 0x[0-9a-f]+ 0x[0-9a-f]+ ([0-9]+).*/\1/')
  iram=$(grep '^sink87g_rgb_wireless' "$run/iram.txt" | sed -E "s/.*'peak': ([0-9]+), 'stack_need': ([0-9]+).*/peak \1 stack \2/")
  b=$(grep 'polls/s' "$run/bench.log" | tail -1)
  polls=$(echo "$b" | sed -E 's/^([0-9]+) polls.*/\1/'); gap=$(echo "$b" | sed -E 's/.*worst poll gap ([0-9]+) us.*/\1/')
  lat=$(echo "$b" | sed -E 's/.*medians ([0-9.]+\/[0-9.]+) us, max ([0-9]+) us.*/\1 max \2/')
  others=$(for t in sink87g_rgb_default tri_mode_wireless tri_mode_default; do grep "^$t" "$run/memory.txt" | sed -E 's/.*FLASH 0x[0-9a-f]+ 0x[0-9a-f]+ ([0-9]+).*/\1/'; done | tr '\n' '/')
  rc=$(grep -h '^rc=' "$run"/{rk87,boot,play,bench}.log | tr -d '\n')
  printf '%-14s flash %s xram %s %s | %s polls/s gap %s | press/release %s | others %s | %s\n' \
    "$(basename "$run")" "$flash" "$xram" "$iram" "$polls" "$gap" "$lat" "${others%/}" "$rc"
done
