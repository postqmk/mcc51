#!/usr/bin/env python3
"""Startup with zeroed and initialized XRAM of sizes around 256 and 512.

The simulator starts with clear XRAM, so each program first fills it with
0xa5 and jumps to address 0. After that it checks every byte of both areas
and the one behind them.
Usage: startup.py --mcc51 M --s51 S WORKDIR"""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
from run import SH68F90_CONFIG, simulate  # noqa: E402

SIZES = [(0, 0), (1, 0), (0, 1), (255, 256), (256, 255), (256, 257), (257, 256), (257, 512), (512, 257), (513, 511)]
SOURCE = """#include "sim.h"
#define AT(a) (*(volatile __xdata uint8_t *)(a))
volatile __xdata __at(0x0fff) uint8_t restarted;
%(objects)s
void main(void) {
    if (restarted != 0x5a) {
        for (uint16_t a = 1; a < 0xfff; ++a) AT(a) = 0xa5;
        restarted = 0x5a;
        __asm__("ljmp 0");
    }
    restarted = 0;
    uint16_t bad = 0;
%(checks)s
    sim_hex16(bad);
    sim_hex8(AT(%(end)d));
    sim_exit();
}
"""


def value(k):
    return (k * 7 + k // 256 + 1) & 0xff


def one(args, sizes, cpu):
    zeroed, copied = sizes
    objects = checks = ""
    if zeroed:
        objects += f"volatile __xdata uint8_t zeroed[{zeroed}];\n"
        checks += f"    for (uint16_t k = 0; k < {zeroed}; ++k) if (zeroed[k]) ++bad;\n"
    if copied:
        objects += f"volatile __xdata uint8_t copied[{copied}] = {{{', '.join(str(value(k)) for k in range(copied))}}};\n"
        checks += f"    for (uint16_t k = 0; k < {copied}; ++k)\n"
        checks += "        if (copied[k] != (uint8_t)(k * 7 + (k >> 8) + 1)) ++bad;\n"
    base = os.path.join(args.work, f"{zeroed}-{copied}-{cpu}")
    with open(base + ".c", "w") as f:
        f.write(SOURCE % {"objects": objects, "checks": checks, "end": 1 + zeroed + copied})
    subprocess.run([args.mcc51, "-c", "-I" + os.path.dirname(HERE), base + ".c", "-o", base + ".bc"], check=True)
    subprocess.run([args.mcc51, "link", f"-mcpu={cpu}", "--no-promote-data", base + ".bc", "-o", base + ".hex"], check=True)
    out, why = simulate(args.s51, base + ".hex", 4000000, extra=SH68F90_CONFIG if cpu == "sh68f90" else "")
    # Clearing internal RAM takes the first djnz.
    code = re.search(r"__mcc51_start:\n(.*?)\t\w+\t_main\n", open(base + "_crt0.asm").read(), re.S)[1]
    loops = len(re.findall(r"\tdjnz\t", code)) - 1
    want = sum((n > 0) + (n > 256) for n in sizes)
    ok = (out or "").strip() == "0000a5" and loops == want
    return ok, f"{sizes} {cpu}: printed {out!r}, {why}; {loops} djnz, wanted {want}"


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--mcc51", required=True)
    p.add_argument("--s51", required=True)
    p.add_argument("work")
    args = p.parse_args()
    os.makedirs(args.work, exist_ok=True)
    jobs = [(s, c) for s in SIZES for c in ("8051", "sh68f90")]
    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        bad = [text for ok, text in pool.map(lambda j: one(args, *j), jobs) if not ok]
    print("\n".join(bad) if bad else "startup ok")
    sys.exit(bool(bad))


if __name__ == "__main__":
    main()
