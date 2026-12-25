#!/usr/bin/env python3
"""Compile generated programs with mcc51, run them, compare with the model.

    check.py --mcc51 build/mcc51 --s51 s51 1-4000
    check.py --mcc51 build/mcc51 --s51 s51 --reduce 1234

Each program is linked with every pipeline in --modes and must print what
progen.py's interpreter predicts. A failing program is saved under --out.
A program that does not fit internal RAM or flash is counted, not failed.
"""
import argparse
import concurrent.futures
import copy
import os
import re
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, "../exec")]
import progen  # noqa: E402
from run import SH68F90_CONFIG, simulate  # noqa: E402

MODES = {"release": [], "reduced": ["--pipeline", "globaldce"], "nopeep": ["--no-peephole"], "demoted": ["--demote-all"],
         "no-outline": ["--no-outline"], "outlined": ["--outline-all"],
         "sh68f90": ["-mcpu=sh68f90"], "hot": ["-mcpu=sh68f90"]}
LIMIT = 100000000  # cycles. Most programs need about 100,000, slow ones with a busy timer 50 million.
FULL = re.compile(r"past the end of internal RAM|past the direct RAM limit|do not fit|does not fit|Insufficient ROM")


def make_hot(args, bc, options, work):
    """Link options with a profile by which all code runs 20 times per pass,
    so that every call that can be is inlined."""
    where, counts, profile = (os.path.join(work, "hot." + e) for e in ("map", "counts", "profile"))
    r = subprocess.run([args.mcc51, "link", "--xram-size", "0x1000", *options, "--profile-map", where, bc,
                        "-o", os.path.join(work, "map.hex")], capture_output=True, text=True)
    if r.returncode:
        return r, options
    lines = [line.split() for line in open(where)]
    at = {line[1]: 20 for line in lines if line[0] == "block"} | {line[1]: 1 for line in lines if line[0] == "pass"}
    with open(counts, "w") as f:
        f.writelines(f"{a} {n}\n" for a, n in at.items())
    r = subprocess.run([args.mcc51, "profile", "-o", profile, f"{where}:{counts}"], capture_output=True, text=True)
    return r, [*options, "--profile", profile]


def attempt(args, source, expected, modes, limit=LIMIT):
    """Returns (mode, outcome, detail) for each mode."""
    out = []
    with tempfile.TemporaryDirectory(prefix="mcc51-gen-") as work:
        c, bc = os.path.join(work, "p.c"), os.path.join(work, "p.bc")
        open(c, "w").write(source)
        r = subprocess.run([args.mcc51, "-c", "-I" + os.path.join(HERE, "../exec"), c, "-o", bc],
                           capture_output=True, text=True)
        if r.returncode:
            return [("compile", "build", r.stderr)]
        for mode in modes:
            image = os.path.join(work, mode + ".hex")
            r, options = make_hot(args, bc, MODES[mode], work) if mode == "hot" else (None, MODES[mode])
            if not r or not r.returncode:
                r = subprocess.run([args.mcc51, "link", "--xram-size", "0x1000", *options, bc, "-o", image],
                                   capture_output=True, text=True)
            if r.returncode:
                out.append((mode, "full" if FULL.search(r.stderr) else "build", r.stderr))
                continue
            try:
                text, reason = simulate(args.s51, image, limit, SH68F90_CONFIG if "-mcpu=sh68f90" in options else "")
            except subprocess.TimeoutExpired:
                text, reason = None, "simulator timeout"
            got = (text or "").split()
            if text is None or "Program stopped itself" not in reason:
                out.append((mode, "stuck", reason[-300:]))
            elif got != expected:
                n = next((i for i, (a, b) in enumerate(zip(got, expected)) if a != b), min(len(got), len(expected)))
                out.append((mode, "wrong", f"line {n}: expected {expected[n:n + 1]}, got {got[n:n + 1]}"))
            else:
                out.append((mode, "ok", ""))
    return out


def one(args, seed):
    p, expected = progen.generate(seed)
    source = progen.render(p)
    results = attempt(args, source, expected, args.modes)
    if args.out and any(o not in ("ok", "full") for _, o, _ in results):
        os.makedirs(args.out, exist_ok=True)
        with open(os.path.join(args.out, f"{seed}.c"), "w") as f:
            f.write(source + "/* expected:\n" + "\n".join(expected) + "\n*/\n")
    return seed, results


def key(result):
    """What must stay the same while reducing: the mode, outcome and message."""
    mode, outcome, detail = result
    m = re.search(r"error: ([^\n]*)", detail)
    return mode, outcome, re.sub(r"[%'_@]?\w*\d\w*'?", "#", m[1])[:60] if m and outcome == "build" else ""


def blocks(p):
    out, work = [], [p.body] + [f.body for f in p.funcs]
    while work:
        b = work.pop()
        out.append(b)
        for s in b:
            work += s.bodies
    return out


def slots(p):
    """Every place that holds an expression, as (container, index)."""
    out, work = [], []
    for f in p.funcs:
        work += [(f.locals, i) for i in range(len(f.locals))] + [(f, "result")]
    for b in blocks(p):
        for s in b:
            skip = {"assign": 1, "update": 1, "step": 1, "call": 1, "overflow": 2}.get(s.kind, 0)
            work += [(s.kids, i) for i in range(skip, len(s.kids))]
            work += [(k.kids, 0) for k in s.kids[:skip] if k.kids]
    while work:
        c, i = work.pop()
        out.append((c, i))
        work += [(get(c, i).kids, n) for n in range(len(get(c, i).kids))]
    return out


def get(c, i):
    if i == "result":
        return c.result
    return c[i][2] if isinstance(c[i], tuple) else c[i]


def put(c, i, e):
    if i == "result":
        c.result = e
    elif isinstance(c[i], tuple):
        c[i] = (*c[i][:2], e)
    else:
        c[i] = e


def edits(p):
    """Functions that make a smaller variant of p, big steps first."""
    def variant(change):
        def build():
            q = copy.deepcopy(p)
            change(q)
            return q
        return build

    def cut(n, at, size):
        def change(q):
            del blocks(q)[n][at:at + size]
        return change

    def unwrap(n, at, k):
        def change(q):
            b = blocks(q)[n]
            b[at:at + 1] = b[at].bodies[k]
        return change

    def replace(n, e):
        return lambda q: put(*slots(q)[n], copy.deepcopy(e))

    if p.isr:
        yield variant(lambda q: setattr(q, "isr", False))
    for size in (16, 8, 4, 2, 1):
        for n, b in enumerate(blocks(p)):
            for at in range(0, len(b) if len(b) >= size else 0, size):
                yield variant(cut(n, at, size))
    for n, b in enumerate(blocks(p)):
        for at, s in enumerate(b):
            for k, inner in enumerate(s.bodies):
                if s.kind != "loop" and inner:
                    yield variant(unwrap(n, at, k))
    for n, (c, i) in enumerate(slots(p)):
        e = get(c, i)
        if e.kind == "const":
            continue
        for v in (0, 1):
            yield variant(replace(n, progen.Node("const", e.t, value=v)))
        if e.kind == "conv" and e.kids[0].kind == "const":
            continue
        for k in e.kids:
            if e.kind != "conv" or k.kids:
                yield variant(replace(n, k if k.t == e.t else progen.Node("conv", e.t, [k.kids[0] if e.kind == "conv" else k])))


def reduce(args, seed):
    p, expected = progen.generate(seed)
    bad = [r for r in attempt(args, progen.render(p), expected, args.modes) if r[1] not in ("ok", "full")]
    if not bad:
        sys.exit(f"{seed} passes")
    want = key(bad[0])
    print(f"{seed}: reducing {want}", file=sys.stderr)
    modes = args.modes if want[0] == "compile" else [want[0]]

    def fails(build):
        q = build()
        try:
            lines = progen.run(q)
        except (progen.TooLong, progen.Leave, AssertionError, IndexError, KeyError):
            return None
        return q if any(key(r) == want for r in attempt(args, progen.render(q), lines, modes, LIMIT // 10)) else None

    deadline = time.monotonic() + args.time
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        at, idle = 0, 0  # resume after a success, stop after a whole pass without one
        while time.monotonic() < deadline:
            todo = list(edits(p))
            if not todo or idle >= len(todo):
                break
            at %= len(todo)
            batch = todo[at:at + args.jobs]
            hit = next(((n, q) for n, q in enumerate(pool.map(fails, batch)) if q), None)
            if hit:
                at, p, idle = at + hit[0], hit[1], 0
            else:
                at, idle = at + len(batch), idle + len(batch)
    print(progen.render(p) + "/* expected: " + " ".join(progen.run(p)) + " */")
    for r in attempt(args, progen.render(p), progen.run(p), modes):
        print(f"/* {r[0]}: {r[1]} {r[2].strip()[-400:]} */")


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("--mcc51", required=True)
    a.add_argument("--s51", required=True)
    a.add_argument("--modes", type=lambda s: s.split(","), default=list(MODES))
    a.add_argument("-j", "--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    a.add_argument("--out", help="directory for failing programs")
    a.add_argument("--reduce", action="store_true", help="shrink one failing seed and print it")
    a.add_argument("--time", type=int, default=60, help="seconds to spend reducing")
    a.add_argument("seeds", help="FIRST-LAST or one seed")
    args = a.parse_args()
    first, _, last = args.seeds.partition("-")
    if args.reduce:
        return reduce(args, int(first))
    count, failed = {}, 0
    with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
        for f in concurrent.futures.as_completed(
                [pool.submit(one, args, s) for s in range(int(first), int(last or first) + 1)]):
            seed, results = f.result()
            for mode, outcome, detail in results:
                count[mode, outcome] = count.get((mode, outcome), 0) + 1
                if outcome not in ("ok", "full"):
                    failed += 1
                    print(f"FAIL seed {seed} {mode} {outcome}: {' '.join(detail.split())[-300:]}", flush=True)
    for (mode, outcome), n in sorted(count.items()):
        print(f"{mode}: {n} {outcome}")
    # Every program too big, or none run, proves nothing.
    if failed or not any(o == "ok" for _, o in count):
        sys.exit(1)
    print("all generated programs agree with the model")


if __name__ == "__main__":
    main()
