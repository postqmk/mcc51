#!/usr/bin/env python3
"""Slide a run of short calls across a 2 KiB page boundary, byte by byte.

ajmp and acall take their page from the address after the instruction. On
the last two bytes of a page that is the next page. The callee lies before
the calls, so only that rule decides. Shortening the calls in before()
pulls add() and the first calls to it back over the boundary. Every call
runs, and each short one is decoded and compared with its label.
"""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from run import simulate  # noqa: E402

CALLS = 60
SOURCE = """#include "sim.h"
volatile uint16_t out;
__attribute__((noinline)) void pad(void) {
    __asm
        ljmp 00001$
        .ds PAD
00001$:
    __endasm;
}
volatile uint16_t other;
__attribute__((noinline)) void count(uint16_t v) { other += v; }
__attribute__((noinline)) void before(void) {
""" + "".join(f"    count({k * 263 + 257});\n" for k in range(CALLS)) + """}
__attribute__((noinline)) void add(uint16_t v) { out += v; }
__attribute__((noinline)) void calls(void) {
""" + "".join(f"    add({k * 263 + 257});\n" for k in range(CALLS)) + """}
void main(void) {
    pad();
    before();
    calls();
    sim_hex16(other);
    sim_hex16(out);
    sim_exit();
}
"""
EXPECTED = f"{sum(k * 263 + 257 for k in range(CALLS)) & 0xffff:04x}" * 2


def decode(work):
    """The address of add(), and the short jumps in the image as (address,
    label address, decoded target)."""
    mem, labels, sites = {}, {}, []
    for line in open(os.path.join(work, "p.hex")):
        n, at = int(line[1:3], 16), int(line[3:7], 16)
        if line[7:9] == "00":
            mem.update((at + k, int(line[9 + 2 * k:11 + 2 * k], 16)) for k in range(n))
    for line in open(os.path.join(work, "p.rst")):
        if m := re.match(r" +([0-9A-F]+) +\d+ ([\w$]+):", line):
            labels[m[2]] = int(m[1], 16)
        if m := re.match(r" +([0-9A-F]+) .*\t(ajmp|acall)\t(\S+)", line):
            sites.append((int(m[1], 16), m[3]))
    return labels["_add"], [(at, labels[t], (at + 2 & 0xF800) | mem[at] >> 5 << 8 | mem[at + 1]) for at, t in sites if t in labels]


def one(args, pad):
    with tempfile.TemporaryDirectory(prefix="mcc51-edge-") as work:
        c, bc, image = (os.path.join(work, "p." + x) for x in ("c", "bc", "hex"))
        open(c, "w").write(SOURCE.replace("PAD", str(pad)))
        include = "-I" + os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
        subprocess.run([args.mcc51, "-c", include, c, "-o", bc], check=True)
        subprocess.run([args.mcc51, "link", "--xram-size", "0x1000", bc, "-o", image], check=True)
        out, reason = simulate(args.s51, image, 2000000)
        callee, sites = decode(work)
    wrong = [f"{at:04x} goes to {got:04x}, not {want:04x}" for at, want, got in sites if want != got]
    return pad, len(sites), callee, wrong, (out or "").strip()


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--mcc51", required=True)
    a.add_argument("--s51", required=True)
    args = a.parse_args()
    ok, callees = True, []
    # The sweep starts where add() lies at 0x7a7, whatever comes before pad().
    first = 1400 + 0x7a7 - one(args, 1400)[2]
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for pad, n, callee, wrong, out in pool.map(lambda p: one(args, p), range(first, first + 64)):
            callees.append(callee)
            if wrong or out != EXPECTED or not n:
                ok = False
                print(f"pad {pad}: {n} short calls, printed {out!r}, wanted {EXPECTED}; {'; '.join(wrong)}")
    # Across the sweep, add() has to end up on both sides of the place where
    # the calls after it straddle the boundary.
    if not (any(0x780 <= c < 0x7B0 for c in callees) and any(0x7E0 <= c < 0x800 for c in callees)):
        ok = False
        print(f"add() moved to {min(callees):04x}-{max(callees):04x}; adjust the padding")
    print("page edge ok" if ok else "page edge FAILED")
    sys.exit(not ok)


if __name__ == "__main__":
    main()
