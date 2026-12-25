#!/usr/bin/env python3
"""Slide code full of movx across two of the gaps, byte by byte.

The gaps are 0x10fe-0x1107 and 0x30fe-0x3107. Every function runs and adds
to a sum, through a short call that filler may push out of its page.
"""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from run import SH68F90_CONFIG, simulate  # noqa: E402

FUNCTIONS = 400
# Reads through R0 and R1 are movx too. There are enough to fill a gap.
ASM = '__asm__("mov r0,#0x10\\n' + " movx a,@r0\\n mov r1,#0x11\\n movx a,@r1\\n" * 4 + '");'
GAPS = [range(0x10FE + b, 0x1108 + b) for b in range(0, 0x10000, 0x2000)]
SOURCE = """#include "sim.h"
#define NOINLINE __attribute__((noinline))
volatile uint8_t a, b, c, d;
volatile uint16_t sum;
NOINLINE void pad(void) {
    __asm
        SKIP
        .ds PAD
00001$:
    __endasm;
}
""" + "".join((f"NOINLINE void add{k // 12}(uint8_t v) {{ sum += v; b = {k // 12}; }}\n" if k % 12 == 0 else "") +
              f"NOINLINE void f{k}(void) {{ a = {k * 7 & 255}; b = a; c = b + {k % 5}; d = c; {ASM if k % 2 else ''} add{k // 12}(d); }}\n"
              for k in range(FUNCTIONS)) + """
void main(void) {
    pad();
""" + "".join(f"    f{k}();\n" for k in range(FUNCTIONS)) + """
    sim_hex16(sum);
    sim_exit();
}
"""
# save_left runs into the store it shares with save_right. Code that makes
# the argument runs into put, and in two steps into take. No filler may go
# in between.
JOINED = """#include "sim.h"
#define COLD __attribute__((noinline, cold))
volatile uint16_t left, right, input = 0x1234;
__code const uint8_t digits[] = "0123456789abcdef";
COLD void pad(void) {
    __asm
        SKIP
        .ds PAD
00001$:
    __endasm;
}
COLD void put(uint8_t c) { *(volatile __xdata uint8_t *)0x7654 = 'p'; *(volatile __xdata uint8_t *)0x7654 = c; }
COLD void nibbles(uint8_t v) { put(digits[v >> 4]); put(digits[v & 15]); }
COLD void take(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { left += a; right += b; left ^= c; right ^= d; }
COLD void save_left(uint16_t x) { left = x; }
COLD void save_right(uint16_t x) { right = x; }
void main(void) {
    pad();
    save_left(input);
    save_right(input + 1);
    take(1, 9, 8, 7);
    take(1, 9, 8, 7);
    take(1, 3, 8, 7);
    take(1, 3, 8, 7);
    take(3, 4, 5, 2);
    nibbles(left >> 8);
    nibbles(left);
    nibbles(right);
    sim_exit();
}
"""
EXPECTED = f"{sum((k * 7 & 255) + k % 5 & 255 for k in range(FUNCTIONS)) & 0xffff:04x}"


def run(args, pad, *options, skip="ljmp 00001$", source=SOURCE, outline="--no-outline"):
    """What the image printed, its movx in a gap, its last movx, and
    what the link said."""
    with tempfile.TemporaryDirectory(prefix="mcc51-gap-") as work:
        c, bc, image = (os.path.join(work, "p." + x) for x in ("c", "bc", "hex"))
        open(c, "w").write(source.replace("PAD", str(pad)).replace("SKIP", skip))
        include = "-I" + os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
        subprocess.run([args.mcc51, "-c", include, c, "-o", bc], check=True)
        link = [args.mcc51, "link", "-v", outline, "--no-promote-data", *options, bc, "-o", image]
        log = subprocess.run(link, check=True, capture_output=True, text=True).stderr
        out, _ = simulate(args.s51, image, 4000000, SH68F90_CONFIG if "-mcpu=sh68f90" in options else "")
        code = [int(m[1], 16) for m in re.finditer(r"^ +([0-9A-F]{6}) [^;\n]*\smovx\s", open(os.path.join(work, "p.rst")).read(), re.M)]
    return (out or "").strip(), [f"{at:04x}" for at in code if any(at in g for g in GAPS)], max(code), log


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--mcc51", required=True)
    a.add_argument("--s51", required=True)
    args = a.parse_args()
    ok = True

    def check(what, good):
        nonlocal ok
        if not good:
            ok = False
            print("wrong:", what)

    fillers = 0
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for pad, (out, bad, end, log) in zip(range(24), pool.map(lambda p: run(args, p, "-mcpu=sh68f90"), range(24))):
            check(f"pad {pad}: printed {out!r}, wanted {EXPECTED}, movx at {bad}", out == EXPECTED and not bad)
            check(f"pad {pad}: the last movx is at {end:04x}", end > 0x3108)
            fillers += log.count("for movx")
    check(f"{fillers} fillers in 24 links", fillers >= 24)

    # Slide it over the first gap, from just before to just behind.
    joined = lambda p: run(args, p, "-mcpu=sh68f90", source=JOINED, outline="--outline-all")  # noqa: E731
    first = 0x1000 + 0x10F0 - joined(0x1000)[2]
    names = set()
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        for pad, (out, bad, _, log) in zip(range(first, first + 128), pool.map(joined, range(first, first + 128))):
            check(f"joined, pad {pad}: printed {out!r}, movx at {bad}", out == "124e5b" and not bad)
            names.update(re.findall(r"bytes before (\S+) for movx", log))
    check(f"joined: filler before {names}", {"_save_left"} < names)

    # Only this CPU needs it, and an option turns it off.
    for options in (["-mcpu=8051"], ["-mcpu=sh68f90", "-mno-movx-gap"]):
        out, bad, _, log = run(args, 0, *options)
        check(f"{options}: printed {out!r}, movx at {bad}", out == EXPECTED and bad and "for movx" not in log)

    # Code with a short jump written by hand stays where it is.
    out, bad, _, log = run(args, 0, "-mcpu=sh68f90", skip="ajmp 00001$")
    check(f"by hand: printed {out!r}, movx at {bad}, {log[-300:]}",
          out == EXPECTED and bad and "for movx" not in log and "warning: movx in " in log)

    print("movx gap ok" if ok else "movx gap FAILED")
    sys.exit(not ok)


if __name__ == "__main__":
    main()
