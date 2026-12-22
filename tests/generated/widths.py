#!/usr/bin/env python3
"""Integer operations of every width, given to the linker as LLVM IR.

C only has 8, 16 and 32-bit integers, but the optimizer and Clang's overflow
builtins form others, down to i1. Which ones a C program reaches depends on
the optimizer, so this writes the IR itself. Each operation runs on all pairs of
some values with random bits above their width, and its results are compared
with Python's integers.

    widths.py --mcc51 build/mcc51 --s51 s51 [WIDTH...]
"""
import argparse
import concurrent.futures
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "../exec"))
from run import simulate  # noqa: E402

WIDTHS = [1, 2, 3, 5, 7, 8, 9, 12, 15, 16, 17, 20, 24, 25, 31, 32, 33, 40, 63, 64]
MODES = {"release": [], "reduced": ["--pipeline", "globaldce"], "nopeep": ["--no-peephole"], "demoted": ["--demote-all"]}

HARNESS = """#include "sim.h"
volatile uint64_t a, b;
static uint16_t digest;
static union { uint64_t v; uint8_t bytes[8]; } result;
void put(uint64_t v) {
    result.v = v;
    for (uint8_t i = 0; i < 8; i++) digest = (digest ^ result.bytes[i]) * 0x0101u + 0x3d;
}
static const uint64_t values[] = {%s};
#define N (sizeof values / sizeof *values)
#define RUN(f) digest = 0x1234; \\
    for (uint8_t i = 0; i < N; i++) for (uint8_t j = 0; j < N; j++) { a = values[i]; b = values[j]; f(); } \\
    sim_hex16(digest); sim_putc('\\n');
%s
void main(void) {
%s
    sim_exit();
}
"""

M64 = (1 << 64) - 1


def signed(v, n):
    v &= (1 << n) - 1
    return v - (1 << n) if v >> (n - 1) else v


def quotient(x, y):
    q = abs(x) // abs(y)
    return q if (x < 0) == (y < 0) else -q


def resize(op, value, n, m):
    """A conversion from in to im, or a copy if the widths agree."""
    return f"{op} i{n} {value} to i{m}" if n != m else f"freeze i{n} {value}"


class Case:
    """One function: IR text, and a model from (x, y) to the values it reports."""

    def __init__(self, name, body, outs, model, blocks="", extra=()):
        self.name, self.body, self.outs, self.model, self.blocks, self.extra = name, body, outs, model, blocks, extra

    def ir(self, n):
        out = [f"define dso_local void @op_{self.name}() addrspace(1) noinline {{", "entry:",
               "  %a = load volatile i64, ptr @a, align 1", "  %b = load volatile i64, ptr @b, align 1"]
        out += [f"  %x = {resize('trunc', '%a', 64, n)}", f"  %y = {resize('trunc', '%b', 64, n)}"]
        out.append(self.body.rstrip())
        for k, (reg, width, ext) in enumerate(self.outs):
            out += [f"  %out{k} = {resize(ext, reg, width, 64)}", f"  call addrspace(1) void @put(i64 %out{k})"]
        return "\n".join(out + ["  ret void", "}"])


def cases(n):
    mask, top = (1 << n) - 1, 1 << (n - 1)
    lo, hi = -top, top - 1
    s = lambda v: signed(v, n)  # noqa: E731
    out = []

    def value(name, body, model, reg="%r"):
        """A result of width n, seen both ways."""
        out.append(Case(name, body, [(reg, n, "zext"), (reg, n, "sext")],
                        lambda x, y: [model(x, y) & mask, s(model(x, y)) & M64]))

    def flags(name, body, regs, model):
        out.append(Case(name, body, [(r, 1, "zext") for r in regs], model))

    for op, f in {"add": lambda x, y: x + y, "sub": lambda x, y: x - y, "and": lambda x, y: x & y,
                  "or": lambda x, y: x | y, "xor": lambda x, y: x ^ y, "mul": lambda x, y: x * y}.items():
        value(op, f"  %r = {op} i{n} %x, %y", f)
    k = (1 << n) // 3 | 1
    value("mulconst", f"  %r = mul i{n} %x, {s(k)}", lambda x, y, k=k: x * k)
    if n > 1:
        # Counts below the width: some low bits of y.
        room = 1
        while room * 2 <= n:
            room *= 2
        count = f"  %c = and i{n} %y, {room - 1}\n"
        for op, f in {"shl": lambda x, c: x << c, "lshr": lambda x, c: x >> c, "ashr": lambda x, c: s(x) >> c}.items():
            value(op, count + f"  %r = {op} i{n} %x, %c", lambda x, y, f=f: f(x, y & room - 1))
            for c in sorted({1, n // 2, n - 1}):
                value(f"{op}{c}", f"  %r = {op} i{n} %x, {c}", lambda x, y, f=f, c=c: f(x, c))
        for c in sorted({1, n - 1}):
            for op in ("fshl", "fshr"):
                left = c if op == "fshl" else n - c
                value(f"{op}{c}", f"  %r = call i{n} @llvm.{op}.i{n}(i{n} %x, i{n} %y, i{n} {c})",
                      lambda x, y, left=left: x << left | y >> (n - left))
    if 1 < n:
        value("udiv", f"  %d = or i{n} %y, 1\n  %r = udiv i{n} %x, %d", lambda x, y: x // (y | 1))
        value("urem", f"  %d = or i{n} %y, 1\n  %r = urem i{n} %x, %d", lambda x, y: x % (y | 1))
    if 2 < n:
        # A divisor of -1 could overflow: 1 or 3 plus the sign bit.
        div = f"  %e = and i{n} %y, {s(top | 2)}\n  %d = or i{n} %e, 1\n"
        d = lambda y: s(y & (top | 2) | 1)  # noqa: E731
        value("sdiv", div + f"  %r = sdiv i{n} %x, %d", lambda x, y: quotient(s(x), d(y)))
        value("srem", div + f"  %r = srem i{n} %x, %d", lambda x, y: s(x) - d(y) * quotient(s(x), d(y)))
    preds = {"eq": lambda x, y: x == y, "ne": lambda x, y: x != y, "ult": lambda x, y: x < y, "ule": lambda x, y: x <= y,
             "ugt": lambda x, y: x > y, "uge": lambda x, y: x >= y, "slt": lambda x, y: s(x) < s(y),
             "sle": lambda x, y: s(x) <= s(y), "sgt": lambda x, y: s(x) > s(y), "sge": lambda x, y: s(x) >= s(y)}
    flags("compare", "\n".join(f"  %{p} = icmp {p} i{n} %x, %y" for p in preds), [f"%{p}" for p in preds],
          lambda x, y: [int(f(x, y)) for f in preds.values()])
    k = s(mask // 3)
    flags("compareconst", "\n".join(f"  %{p} = icmp {p} i{n} %x, {k}" for p in preds), [f"%{p}" for p in preds],
          lambda x, y: [int(f(x, k & mask)) for f in preds.values()])
    for p in ("ult", "slt"):
        value(f"select_{p}", f"  %c = icmp {p} i{n} %x, %y\n  %r = select i1 %c, i{n} %x, i{n} {s(mask // 3)}",
              lambda x, y, p=p: x if preds[p](x, y) else mask // 3)
        value(f"branch_{p}", f"  %c = icmp {p} i{n} %x, %y\n  br i1 %c, label %yes, label %no\nyes:\n"
              f"  %t = xor i{n} %y, -1\n  br label %no\nno:\n  %r = phi i{n} [ %x, %entry ], [ %t, %yes ]",
              lambda x, y, p=p: ~y if preds[p](x, y) else x)
    value("freeze", f"  %r = freeze i{n} %x", lambda x, y: x)
    value("memory", f"  %p = alloca i{n}, align 1\n  store volatile i{n} %x, ptr %p, align 1\n"
          f"  %r = load volatile i{n}, ptr %p, align 1", lambda x, y: x)
    if n > 1:
        half = (n + 1) // 2
        value("narrow", f"  %h = trunc i{n} %x to i{half}\n  %r = zext i{half} %h to i{n}", lambda x, y: x & (1 << half) - 1)
        value("narrowsigned", f"  %h = trunc i{n} %x to i{half}\n  %r = sext i{half} %h to i{n}",
              lambda x, y: signed(x, half))
        value("fromflag", f"  %c = icmp ult i{n} %x, %y\n  %r = sext i1 %c to i{n}", lambda x, y: -(x < y))
        value("fromaddress", f"  %p = trunc i64 %a to i16\n  %q = inttoptr i16 %p to ptr\n  %r = ptrtoint ptr %q to i{n}",
              None)
        out[-1].model = lambda x, y: [x & 0xffff & mask, s(x & 0xffff) & M64]
        value("loop", f"""  br label %body
body:
  %i = phi i8 [ 5, %entry ], [ %i2, %body ]
  %s = phi i{n} [ %x, %entry ], [ %r, %body ]
  %h = lshr i{n} %s, 1
  %r = add i{n} %h, %y
  %i2 = add i8 %i, -1
  %c = icmp eq i8 %i2, 0
  br i1 %c, label %done, label %body
done:""", lambda x, y: loop(x, y, mask))
        labels = sorted({0, 1, mask // 2, mask})
        value("switch", f"  switch i{n} %x, label %other [" + " ".join(f"i{n} {s(v)}, label %l{v}" for v in labels) + "]\n"
              + "".join(f"l{v}:\n  br label %other\n" for v in labels)
              + f"other:\n  %r = phi i{n} [ %y, %entry ]" + "".join(f", [ {s(v ^ 1)}, %l{v} ]" for v in labels),
              lambda x, y: x ^ 1 if x in labels else y)
    if n > 2:
        value("index", f"  %i = ashr i{n} %x, {n - 3}\n  %p = getelementptr i8, ptr getelementptr (i8, ptr @table, i16 4), i{n} %i\n"
              f"  %v = load i8, ptr %p, align 1\n  %r = {resize('zext' if n > 8 else 'trunc', '%v', 8, n)}",
              lambda x, y: 11 * (4 + (s(x) >> (n - 3))) + 7)
    clamp = lambda v: max(lo, min(hi, v))  # noqa: E731
    for op, f in {"umin": min, "umax": max, "smin": lambda x, y: min(s(x), s(y)), "smax": lambda x, y: max(s(x), s(y)),
                  "uadd.sat": lambda x, y: min(mask, x + y), "usub.sat": lambda x, y: max(0, x - y),
                  "sadd.sat": lambda x, y: clamp(s(x) + s(y)), "ssub.sat": lambda x, y: clamp(s(x) - s(y))}.items():
        value(op.replace(".", ""), f"  %r = call i{n} @llvm.{op}.i{n}(i{n} %x, i{n} %y)", f)
    value("abs", f"  %r = call i{n} @llvm.abs.i{n}(i{n} %x, i1 false)", lambda x, y: abs(s(x)))
    value("ctpop", f"  %r = call i{n} @llvm.ctpop.i{n}(i{n} %x)", lambda x, y: bin(x).count("1"))
    value("ctlz", f"  %r = call i{n} @llvm.ctlz.i{n}(i{n} %x, i1 false)", lambda x, y: n - x.bit_length())
    value("cttz", f"  %r = call i{n} @llvm.cttz.i{n}(i{n} %x, i1 false)",
          lambda x, y: (x & -x).bit_length() - 1 if x else n)
    value("bitreverse", f"  %r = call i{n} @llvm.bitreverse.i{n}(i{n} %x)", lambda x, y: int(f"{x:0{n}b}"[::-1], 2))
    for op, c in {"ucmp": lambda x, y: (x > y) - (x < y), "scmp": lambda x, y: (s(x) > s(y)) - (s(x) < s(y))}.items():
        out.append(Case(op, f"  %r = call i5 @llvm.{op}.i5.i{n}(i{n} %x, i{n} %y)", [("%r", 5, "sext")],
                        lambda x, y, c=c: [c(x, y) & M64]))
    for op, f in {"add": lambda x, y: x + y, "sub": lambda x, y: x - y, "mul": lambda x, y: x * y}.items():
        if op == "mul" and n > 33:
            continue  # not supported
        for sign in "us":
            def model(x, y, f=f, sign=sign):
                r = f(s(x), s(y)) if sign == "s" else f(x, y)
                fits = lo <= r <= hi if sign == "s" else 0 <= r <= mask
                return [r & mask, int(not fits)]
            out.append(Case(f"{sign}{op}overflow", f"  %p = call {{ i{n}, i1 }} @llvm.{sign}{op}.with.overflow.i{n}(i{n} %x, i{n} %y)\n"
                            f"  %v = extractvalue {{ i{n}, i1 }} %p, 0\n  %o = extractvalue {{ i{n}, i1 }} %p, 1",
                            [("%v", n, "zext"), ("%o", 1, "zext")], model))
    return out


def loop(x, y, mask):
    for _ in range(5):
        x = (x >> 1) + y & mask
    return x


def values(n):
    """Edge values of width n under random higher bits."""
    r = random.Random(n)
    mask, top = (1 << n) - 1, 1 << (n - 1)
    pick = {0, 1, mask, top, top - 1, top + 1, mask // 3, 1 << n // 2, (1 << n // 2) - 1} | {r.getrandbits(n) for _ in range(2)}
    return [v & mask | r.getrandbits(64) >> n << n for v in sorted(pick)]


def check(args, n):
    """Failures for one width, as text."""
    todo, vs = cases(n), values(n)
    mask = (1 << n) - 1
    expected = []
    for c in todo:
        h = 0x1234
        for x in vs:
            for y in vs:
                for v in c.model(x & mask, y & mask) if c.name != "fromaddress" else c.model(x, y):
                    for b in v.to_bytes(8, "little"):
                        h = ((h ^ b) * 0x0101 + 0x3D) & 0xFFFF
        expected.append(f"{h:04x}")
    ir = ['target datalayout = "e-P1-p:16:8-i8:8-i16:8-i32:8-i64:8-f32:8-f64:8-n8:16-a:8"', 'target triple = "avr"',
          "@a = external dso_local global i64", "@b = external dso_local global i64",
          "@table = internal constant [8 x i8] [" + ", ".join(f"i8 {11 * i + 7}" for i in range(8)) + "]",
          "declare void @put(i64) addrspace(1)", '!mcc51.frontend = !{!0}', '!0 = !{!"mcc51 test", !"widths.ll"}']
    ir += [c.ir(n) for c in todo]
    failures = []
    with tempfile.TemporaryDirectory(prefix="mcc51-widths-") as work:
        path = lambda f: os.path.join(work, f)  # noqa: E731
        open(path("main.c"), "w").write(HARNESS % (", ".join(f"{v:#x}ULL" for v in vs),
                                                    "\n".join(f"void op_{c.name}(void);" for c in todo),
                                                    "\n".join(f"    RUN(op_{c.name})" for c in todo)))
        open(path("ops.ll"), "w").write("\n".join(ir) + "\n")
        for cmd in ([args.mcc51, "-c", "-I" + os.path.join(HERE, "../exec"), path("main.c"), "-o", path("main.bc")],
                    ["llvm-as", path("ops.ll"), "-o", path("ops.bc")]):
            r = subprocess.run(cmd, capture_output=True, text=True)
            if r.returncode:
                return [f"FAIL i{n} compile: {r.stderr.strip()[:600]}"]
        for mode in args.modes:
            image = path(mode + ".hex")
            r = subprocess.run([args.mcc51, "link", "--code-size", "0x10000", *MODES[mode], path("main.bc"), path("ops.bc"), "-o", image],
                               capture_output=True, text=True)
            if r.returncode:
                failures.append(f"FAIL i{n} {mode} link: {r.stderr.strip()[:600]}")
                continue
            text, reason = simulate(args.s51, image)
            got = (text or "").split()
            bad = [c.name for c, e, g in zip(todo, expected, got) if e != g]
            if bad: failures.append(f"FAIL i{n} {mode}: wrong result from {' '.join(bad)}")
            elif len(got) != len(expected): failures.append(f"FAIL i{n} {mode}: stopped early: {reason[-200:]}")
    return failures


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--mcc51", required=True)
    a.add_argument("--s51", required=True)
    a.add_argument("--modes", type=lambda s: s.split(","), default=list(MODES))
    a.add_argument("-j", type=int, default=4)
    a.add_argument("widths", nargs="*", type=int, default=WIDTHS)
    args = a.parse_args()
    with concurrent.futures.ThreadPoolExecutor(args.j) as pool:
        failures = [f for r in pool.map(lambda n: check(args, n), args.widths) for f in r]
    print("\n".join(failures) or f"all operations agree on {len(args.widths)} widths")
    sys.exit(bool(failures))


if __name__ == "__main__":
    main()
