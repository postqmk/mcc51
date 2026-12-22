#!/usr/bin/env python3
"""Build C sources with mcc51 or SDCC and run the image in uCsim s51.

Prints what the program writes to the simulator interface (see sim.h) and
fails unless the program stops itself. Both compilers are checked against
the same explicit expectations in each test.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

SIM_COMMANDS = """set error non-classified off
set error unknown_code off
set error memory off
set error stack off
set opt selfjump_stop 0
set hw simif xram 0x7654
{extra}step {limit} vclk
quit
"""

# The SH68F90's second data pointer (DPL1 0x84, DPH1 0x85, selected by
# INSCON 0x86 bit 0), for images linked with -mcpu=sh68f90. s51 models it
# as its "multi DPTR, SFR style"; the selector is set last. Paged MOVX uses XPAGE instead of P2.
SH68F90_CONFIG = """expression cpu_mask_mdps=1
expression cpu_aof_mdps1l=0x84
expression cpu_aof_mdps1h=0x85
expression cpu_aof_mdps=0x86
expression cpu_movxri_addr=0xf7
"""


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode != 0:
        sys.stderr.write(" ".join(cmd) + "\n" + r.stdout + r.stderr)
        sys.exit(1)
    return r


def build_mcc51(args, work):
    bcs = []
    for i, src in enumerate(args.sources):
        bc = os.path.join(work, f"u{i}_{os.path.basename(src)[:-2]}.bc")
        run([args.mcc51, "-c", *args.include, src, "-o", bc])
        bcs.append(bc)
    hex_ = os.path.join(work, "prog.hex")
    run([args.mcc51, "link", "--xram-size", "0x1000", *args.link, *bcs, "-o", hex_])
    return hex_


def build_sdcc(args, work):
    flags = ["-mmcs51", "--model-large", "--stack-auto", "--std-c2x"]
    rels = []
    for i, src in enumerate(args.sources):
        rel = os.path.join(work, f"u{i}_{os.path.basename(src)[:-2]}.rel")
        run([args.sdcc, *flags, "-c", *args.include, src, "-o", rel])
        rels.append(rel)
    ihx = os.path.join(work, "prog.ihx")
    run([args.sdcc, *flags, "--xram-loc", "0x0001", "--xram-size", "0x0fff", "--code-size", "0xc000",
         *rels, "-o", ihx])
    return ihx


def simulate(s51, image, limit=400000000, extra=""):
    """Run an image for up to limit cycles. Returns what it printed and why it
    stopped, or None and the log."""
    r = subprocess.run([s51, "-t32", "-S", "in=/dev/null,out=/dev/null", image],
                       input=SIM_COMMANDS.format(limit=limit, extra=extra), capture_output=True, text=True, errors="replace", timeout=120)
    log = r.stdout
    m = re.search(r"words read from [^\n]*\n", log)
    stop = log.rfind("\nStop at 0x")
    if not m or stop < 0:
        return None, log + r.stderr
    return log[m.end():stop], log[stop + 1:].splitlines()[0]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", choices=["mcc51", "sdcc"], default="mcc51")
    p.add_argument("--mcc51", required=True)
    p.add_argument("--sdcc", default="sdcc")
    p.add_argument("--s51", required=True)
    p.add_argument("-I", dest="include", action="append", default=[], type=lambda d: "-I" + d)
    p.add_argument("--link", action="append", default=[], help="extra mcc51 link option")
    p.add_argument("--keep", help="keep build products in this directory")
    p.add_argument("sources", nargs="+")
    args = p.parse_args()

    with tempfile.TemporaryDirectory(prefix="mcc51-exec-") as tmp:
        work = args.keep or tmp
        os.makedirs(work, exist_ok=True)
        image = (build_mcc51 if args.cc == "mcc51" else build_sdcc)(args, work)
        extra = SH68F90_CONFIG if args.cc == "mcc51" and "-mcpu=sh68f90" in args.link else ""
        out, reason = simulate(args.s51, image, extra=extra)
    if out is None:
        sys.stderr.write(reason)
        print("RUN: simulator did not stop")
        sys.exit(1)
    sys.stdout.write(out)
    if "Program stopped itself" not in reason:
        print(f"\nRUN: {reason}")
        sys.exit(1)


if __name__ == "__main__":
    main()
