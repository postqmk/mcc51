#!/bin/bash
# Copy the current RK87 build outputs of $FIRMWARE (default ../pqmk-mcc51)
# into <run-dir>/build, with hashes, memory summary and firmware revision.
# Preliminary wide.* link files are renamed .pre* so lab globs find the final image.
set -eu
run=$1; fw=${FIRMWARE:-$(cd "$(dirname "$0")/../.." && pwd)/pqmk-mcc51}; b=$fw/.build
mkdir -p "$run/build"
for t in tri_mode_default tri_mode_wireless sink87g_rgb_default sink87g_rgb_wireless; do
  n=royal_kludge_rk87_$t
  mkdir -p "$run/build/$t"
  cp -a "$b/obj_$n/." "$run/build/$t/"
  for x in hex map mem; do [ -e "$run/build/$t/wide.$x" ] && mv "$run/build/$t/wide.$x" "$run/build/$t/wide.pre$x"; done
  cp -a "$b/$n".{hex,map,mem,lk} "$run/build/$t/"
  [ -e "$b/$n.mcc51.json" ] && cp -a "$b/$n.mcc51.json" "$run/build/$t/"
done
( cd "$run/build" && sha256sum */*.hex ) > "$run/hashes.txt"
for t in "$run"/build/*/; do echo "$(basename $t): $(tail -n 3 $t/royal*.mem | tr -s ' ' | tr '\n' ' ')"; done > "$run/memory.txt"
git -C $fw rev-parse HEAD > "$run/firmware.rev"; git -C $fw status --porcelain >> "$run/firmware.rev"
