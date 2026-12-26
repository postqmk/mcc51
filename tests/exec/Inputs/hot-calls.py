"""Test that calls a profile counts often are inlined, and only those."""

import argparse
import re
import subprocess
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("--mcc51")
parser.add_argument("--s51")
parser.add_argument("out", type=Path)
args = parser.parse_args()
here = Path(__file__).resolve().parent
args.out.mkdir(parents=True)


def mcc51(*command):
    return subprocess.run([args.mcc51, *map(str, command)], capture_output=True, text=True, check=True).stderr


def run(image):
    done = subprocess.run([args.s51, "-t", "52", "-I", "if=xram[0x7654]", "-G", str(image)],
                          capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL)
    return re.search(r"[0-9a-f]{22}", done.stdout)[0]


def link(name, *options):
    """Which functions each function calls or jumps to."""
    out = args.out / name
    out.mkdir()
    unit, image = out / "hot-calls.bc", out / "prog.hex"
    mcc51("-c", f"-I{here.parent}", here / "hot-calls.c", "-o", unit)
    mcc51("link", *options, unit, "-o", image)
    results.add(run(image))
    code = re.split(r"(?m)^_(\w+(?:\.\w+)?):\n", (out / "hot-calls.asm").read_text())
    return {f: set(re.findall(r"\b(?:lcall|acall|ljmp|ajmp)\s+_(\w+)", body)) for f, body in zip(code[1::2], code[2::2])}


def profile(name, rates, weight=1):
    """A profile in which these functions run at these rates per pass. With a
    weight all of it counts that many times, but for the start of a pass."""
    where = args.out / f"{name}.map"
    link(f"{name}-map", "--profile-map", where)
    lines = [line.split() for line in where.read_text().splitlines()]
    counts = {}
    for kind, address, *block in lines:
        if kind == "block":
            path = block[0].split("/")
            function = path[-2].split(":")[-1]
            counts[int(address, 16)] = round(100 * rates.get(function, 0))
    for kind, address, *_ in lines:
        if kind == "pass":
            counts[int(address, 16)] = 100 // weight
    file, out = args.out / f"{name}.counts", args.out / f"{name}.profile"
    file.write_text("".join(f"{a:x} {n}\n" for a, n in counts.items()))
    mcc51("profile", "-o", out, f"{where}:{file}")
    return out


results = set()
SMALL = {"helper", "leaf", "narrow", "wide", "large", "shared", "rare"}
CALLED = SMALL - {"leaf"}

# Without a profile each stays one function.
calls = link("plain", "--no-outline")
assert calls["often"] & SMALL == calls["seldom"] & SMALL == CALLED, calls

# often() and what it calls run 0.75 times a pass, the rest does not run. Its
# calls are inlined unless the callee is too large, works on more bytes, is
# cold or is needed by a handler too. leaf() runs as often in the copy of
# helper(), but no longer in helper() itself.
rates = {f: 0.75 for f in SMALL | {"often"}}
usual = profile("usual", rates)
hot = ("--profile", usual, "--no-outline")
calls = link("hot", *hot)
assert calls["often"] & SMALL == {"wide", "large", "shared", "rare"}, calls["often"]
assert calls["seldom"] & SMALL == CALLED, calls["seldom"]
assert calls["helper"] & SMALL == calls["other"] & SMALL == {"leaf"}, calls

# Ten times as often pays for the large ones as well, and rarely for none.
calls = link("more", "--profile", profile("more", {f: n * 10 for f, n in rates.items()}), "--no-outline")
assert calls["often"] & SMALL == {"shared", "rare"}, calls["often"]
calls = link("less", "--profile", profile("less", {f: n / 10 for f, n in rates.items()}), "--no-outline")
assert calls["often"] & SMALL == CALLED, calls["often"]

# A profile may count some of its runs several times. That shows in main's
# loop and makes no call hotter than it is.
calls = link("weighted", "--profile", profile("weighted", rates | {"main": 1}, weight=10), "--no-outline")
assert calls["often"] & SMALL == {"wide", "large", "shared", "rare"}, calls["often"]

# The options that keep calls.
calls = link("off", *hot, "--no-inline-hot")
assert calls["often"] & SMALL == CALLED, calls["often"]
calls = link("keep", *hot, "--keep-function", "helper")
assert "helper" in calls["often"] and "narrow" not in calls["often"], calls["often"]

# An image to profile keeps them, so that the next profile has their counts.
calls = link("again", *hot, "--profile-map", args.out / "again.map")
assert calls["often"] & SMALL == CALLED, calls["often"]
assert (args.out / "again.map").read_text() == (args.out / "usual.map").read_text()

# All of these do the same, also with everything on for the SH68F90.
link("all", "--profile", usual, "-mcpu=sh68f90")
link("nopeep", "--profile", usual, "--no-peephole")
assert len(results) == 1, results
