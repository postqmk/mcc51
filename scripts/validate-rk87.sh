#!/bin/bash
# Validate an mcc51 binary against the RK87 lab and archive the run.
# usage: validate-rk87.sh <run dir> [mcc51]
# Builds and checks all four images from a clean RK87 build directory,
# then runs the Sink87G boot comparison, a wireless play trace and the
# lab's HEX-only timing benchmark at the historical offsets and 16 phases.
# Each step's log ends with its exit code. FIRMWARE defaults to ../pqmk-mcc51.
# MCC51_LDFLAGS reaches every build, for example -mcpu=sh68f90.
set -u
here=$(cd "$(dirname "$0")/.." && pwd); root=$(dirname "$here")
run=$(mkdir -p "$1" && cd "$1" && pwd); mcc=$(realpath "${2:-$here/build/mcc51}")
fw=${FIRMWARE:-$root/pqmk-mcc51}; lab=$root/lab
{ git -C "$here" rev-parse HEAD; git -C "$here" status --porcelain; } > "$run/mcc51.rev"
echo "MCC51_LDFLAGS=${MCC51_LDFLAGS:-}" > "$run/ldflags.txt"
# A unit inlined away leaves no listing, but another compiler's might remain.
rm -rf "$fw"/.build/obj_royal_kludge_rk87_* "$fw"/.build/royal_kludge_rk87_*
cd "$lab"
FIRMWARE=$fw MCS51_CC=mcc51 MCC51=$mcc make rk87 > "$run/rk87.log" 2>&1; echo "rc=$?" >> "$run/rk87.log"
FIRMWARE=$fw "$here/scripts/archive-rk87.sh" "$run"
for t in "$run"/build/*/; do
    echo "$(basename "$t") $(python3 -c "import json,sys; d=json.load(open(sys.argv[1])); print('cpu', d.get('cpu', '8051'), 'iram', d['iram'], 'xovl', d['xovl'], 'direct', len(d.get('direct', [])))" "$t"/*.mcc51.json)"
done > "$run/iram.txt"
FIRMWARE=$fw MCS51_CC=mcc51 MCC51=$mcc make sink87g-boot > "$run/boot.log" 2>&1; echo "rc=$?" >> "$run/boot.log"
uv run lab.py play --firmware "$fw" --keymap wireless sink87g A:8 A+S:8 S:8 - > "$run/play.log" 2>&1
echo "rc=$?" >> "$run/play.log"
hex=$(echo "$run"/build/sink87g_rgb_wireless/royal_kludge_rk87_sink87g_rgb_wireless.hex)
{ make sh68f90 && python3 -m rk87.benchmark "$hex" && python3 -m rk87.benchmark --phases 16 "$hex"; } > "$run/bench.log" 2>&1
echo "rc=$?" >> "$run/bench.log"
grep -H '^rc=' "$run"/{rk87,boot,play,bench}.log
