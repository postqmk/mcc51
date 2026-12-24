#!/bin/bash
# Build mcc51 from a revision with some commits reverted, to measure one
# optimization alone. Uses the tool paths of ./build.
# usage: variant-build.sh <dir> <rev> [commit to revert]...
set -e
dir=$1 rev=$2; shift 2
rm -rf "$dir" && mkdir -p "$dir/src"
git archive "$rev" | tar -x -C "$dir/src"
for c in "$@"; do git show --no-prefix "$c" -- src runtime | git -C "$dir/src" apply -p0 -R; done
args=()
for v in MCC51_CLANG MCC51_SDAS MCC51_SDCC MCC51_SDLD MCC51_S51; do
  tool=$(grep -m1 "^$v:" build/CMakeCache.txt | cut -d= -f2)
  if [ -x "$tool" ]; then args+=("-D$v=$tool"); fi
done
cmake -S "$dir/src" -B "$dir/build" -G Ninja "${args[@]}" >/dev/null
ninja -C "$dir/build" | tail -1
