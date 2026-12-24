#!/usr/bin/env python3
"""Overflow builtins with 64-bit operands or results, against Python.

Mixing a 64-bit type with another one makes Clang check at 65 bits, and the
optimizer turns some checks into plain products of 33 to 65 bits. This
calls __builtin_add/sub/mul_overflow for every mix of six types in which at
least one of the three is 64-bit, on all pairs of some edge values, and
compares a digest of the results and flags with Python's integers. Each
group (operation, result type and a part of the mixes) is one program.

    checked.py --mcc51 build/mcc51 --s51 s51 [GROUP...]
"""
import argparse
import concurrent.futures
import itertools
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "../exec"))
from run import simulate  # noqa: E402

TYPES = {"int8_t": (8, 1), "uint16_t": (16, 0), "int32_t": (32, 1), "uint32_t": (32, 0), "int64_t": (64, 1),
         "uint64_t": (64, 0)}
OPS = {"add": lambda x, y: x + y, "sub": lambda x, y: x - y, "mul": lambda x, y: x * y}
CHUNK = 12  # cases in one program; 64-bit checked products are large


def all_cases(op, r):
    return [(a, b, r, op) for a, b in itertools.product(TYPES, repeat=2) if 64 in (TYPES[a][0], TYPES[b][0], TYPES[r][0])]


GROUPS = [f"{op}-{r}-{k + 1}" for op in OPS for r in TYPES for k in range((len(all_cases(op, r)) + CHUNK - 1) // CHUNK)]
MODES = {"release": [], "reduced": ["--pipeline", "globaldce"], "nopeep": ["--no-peephole"], "demoted": ["--demote-all"],
         "outlined": ["--outline-all"]}
_r = random.Random(64)
VALUES = [0, 1, 2, (1 << 64) - 1, (1 << 63) - 1, 1 << 63, (1 << 32) - 1, 1 << 32, 1 << 31, 0x7fff,
          (1 << 64) - (1 << 31), _r.getrandbits(64), _r.getrandbits(40)]

HARNESS = """#include "sim.h"
static uint16_t digest;
static union { uint64_t v; uint8_t bytes[8]; } result;
static __attribute__((noinline)) void put(uint64_t v, uint8_t o) {
    result.v = v;
    for (uint8_t i = 0; i < 8; i++) digest = (digest ^ result.bytes[i]) * 0x0101u + 0x3d;
    digest = (digest ^ o) * 0x0101u + 0x3d;
}
static const uint64_t values[] = {%s};
#define N (sizeof values / sizeof *values)
#define CASE(A, B, R, OP) { R r; digest = 0x1234; \\
    for (uint8_t i = 0; i < N; i++) for (uint8_t j = 0; j < N; j++) { \\
        uint8_t o = __builtin_##OP##_overflow((A)values[i], (B)values[j], &r); put((uint64_t)r, o); } \\
    sim_hex16(digest); sim_putc('\\n'); }
void main(void) {
%s
    sim_exit();
}
"""


def wrap(t, v):
    n, s = TYPES[t]
    v &= (1 << n) - 1
    return v - (1 << n) if s and v >> (n - 1) else v


def cases(group):
    op, r, k = group.split("-")
    return all_cases(op, r)[(int(k) - 1) * CHUNK:int(k) * CHUNK]


def expected(a, b, r, op):
    h = 0x1234
    for x, y in itertools.product(VALUES, repeat=2):
        exact = OPS[op](wrap(a, x), wrap(b, y))
        v = wrap(r, exact)
        for byte in (v & ((1 << 64) - 1)).to_bytes(8, "little") + bytes([v != exact]):
            h = ((h ^ byte) * 0x0101 + 0x3D) & 0xFFFF
    return f"{h:04x}"


def check(args, group):
    todo = cases(group)
    want = [expected(*c) for c in todo]
    failures = []
    with tempfile.TemporaryDirectory(prefix="mcc51-checked-") as work:
        path = lambda f: os.path.join(work, f)  # noqa: E731
        open(path("main.c"), "w").write(HARNESS % (", ".join(f"{v:#x}ULL" for v in VALUES),
                                                    "\n".join(f"    CASE({a}, {b}, {r}, {op})" for a, b, r, op in todo)))
        r = subprocess.run([args.mcc51, "-c", "-I" + os.path.join(HERE, "../exec"), path("main.c"), "-o", path("main.bc")],
                           capture_output=True, text=True)
        if r.returncode:
            return [f"FAIL {group} compile: {r.stderr.strip()[:600]}"]
        for mode in args.modes:
            image = path(mode + ".hex")
            r = subprocess.run([args.mcc51, "link", "--code-size", "0x10000", *MODES[mode], path("main.bc"), "-o", image],
                               capture_output=True, text=True)
            if r.returncode:
                failures.append(f"FAIL {group} {mode} link: {r.stderr.strip()[:600]}")
                continue
            text, reason = simulate(args.s51, image)
            got = (text or "").split()
            bad = [f"{a},{b}" for (a, b, _, _), e, g in zip(todo, want, got) if e != g]
            if bad: failures.append(f"FAIL {group} {mode}: wrong result for {' '.join(bad)}")
            elif len(got) != len(want): failures.append(f"FAIL {group} {mode}: stopped early: {reason[-200:]}")
    return failures


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--mcc51", required=True)
    a.add_argument("--s51", required=True)
    a.add_argument("--modes", type=lambda s: s.split(","), default=list(MODES))
    a.add_argument("-j", type=int, default=4)
    a.add_argument("groups", nargs="*", default=GROUPS)
    args = a.parse_args()
    with concurrent.futures.ThreadPoolExecutor(args.j) as pool:
        failures = [f for r in pool.map(lambda g: check(args, g), args.groups) for f in r]
    print("\n".join(failures) or f"all checks agree in {len(args.groups)} groups")
    sys.exit(bool(failures))


if __name__ == "__main__":
    main()
