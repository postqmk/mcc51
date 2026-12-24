#!/bin/bash
# Relink an archived RK87 image with the current mcc51, on identical bitcode.
# usage: relink.sh <archived target dir> <work dir> [extra link flags...]
# Copies the objects first: mcc51 writes unit assembly beside the bitcode.
set -eu
src=$(cd "$1" && pwd); work=$2; shift 2
mcc51=${MCC51:-$(cd "$(dirname "$0")/.." && pwd)/build/mcc51}
rm -rf "$work" && mkdir -p "$work" && cp -a "$src/." "$work/"
cfg=$(tail -n 1 "$work/mcc51.txt")
# Unit paths in the record are relative to the firmware root (.build/obj_<target>/...).
obj=$(echo "$cfg" | grep -o '\.build/obj_[a-z0-9_]*' | head -1)
mapfile -t bcs < <(echo "$cfg" | grep -o '\.build/obj_[^ ]*\.bc' | sed "s|^$obj/|$work/|")
mapfile -t keep < <(echo "$cfg" | grep -o -- '--keep-function [A-Za-z0-9_]*')
target=$(basename "$obj"); target=${target#obj_}
# Use mcc51's normal tool lookup unless a comparison requests another install.
if [ -n "${SDCC_BIN:-}" ]; then
    export MCC51_SDAS=${MCC51_SDAS:-"$SDCC_BIN/sdas8051"}
    export MCC51_SDLD=${MCC51_SDLD:-"$SDCC_BIN/sdld"}
fi
"$mcc51" link ${keep[@]} "$@" -o "$work/$target.hex" "${bcs[@]}"
grep -E 'EXTERNAL RAM|ROM/EPROM' "$work/$target.mem" | tr -s ' '
python3 -c "import json,sys; d=json.load(open(sys.argv[1])); print('iram', d['iram'], 'xovl', d['xovl'])" "$work/$target.mcc51.json"
