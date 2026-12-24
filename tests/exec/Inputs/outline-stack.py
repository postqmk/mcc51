"""The stack bound with shared fragments. A fragment's own call runs on top
of its return address, which the bound must count; and when that would not
fit in internal RAM, the code stays in place and the program still links.
Usage: outline-stack.py --mcc51 M --s51 S WORKDIR"""
import argparse
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from run import SH68F90_CONFIG, simulate  # noqa: E402

p = argparse.ArgumentParser()
p.add_argument("--mcc51", required=True)
p.add_argument("--s51", required=True)
p.add_argument("work")
args = p.parse_args()


def build(fill, *link):
    """Returns (output, deepest SP, bound, shares code), or None if it does not fit."""
    name = f"{args.work}/fill{fill}{''.join(link).replace('=', '-')}"
    source = f"{name}.c"
    with open(source, "w") as f:
        f.write(f'#define FILL {fill}\n#include "{HERE}/outline-stack.c"\n')
    subprocess.run([args.mcc51, "-c", "-I" + os.path.dirname(HERE), source, "-o", f"{name}.bc"], check=True)
    r = subprocess.run([args.mcc51, "link", "--no-promote-data", *link, f"{name}.bc", "-o", f"{name}.hex"],
                       capture_output=True, text=True)
    if r.returncode:
        assert "internal RAM" in r.stderr, r.stderr
        return None
    out, why = simulate(args.s51, f"{name}.hex", extra=SH68F90_CONFIG if "-mcpu=sh68f90" in link else "")
    assert out and "stopped itself" in why, (name, why)
    iram = json.load(open(f"{name}.mcc51.json"))["iram"]
    deepest, rest = out.strip().split(" ", 1)
    return rest, int(deepest, 16), iram["stack_start"] + iram["stack_need"] - 1, "__mcc51_of" in open(f"{name}.asm").read()


os.makedirs(args.work, exist_ok=True)
expected = "0e 0408" "0c16"
for link in ([], ["--no-outline"], ["-mcpu=sh68f90"]):
    out, deepest, bound, shares = build(0, *link)
    assert out == expected, (link, out)
    assert deepest == bound, (link, "deepest SP", hex(deepest), "bound", hex(bound))
    assert shares == ("--no-outline" not in link), link
    print(link, "bound is exact")

# The most internal RAM the program can give away without sharing code.
low, high = 1, 255
while high - low > 1:
    middle = (low + high) // 2
    low, high = (middle, high) if build(middle, "--no-outline") else (low, middle)
got = build(low)
assert got, f"does not link with {low} bytes in use"
assert got[0] == expected and got[2] == 0xff and not got[3], got
print("no stack to spare: links, nothing shared")
got = build(low - 2)
assert got and got[0] == expected and got[3] and got[1] == got[2] == 0xff, got
print("two bytes to spare: shared")
