"""Test --profile-map, `mcc51 profile` and --profile: rates replace the
estimate, survive edits elsewhere and are not used for changed code."""

import argparse
import json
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

BUSY = "NOINLINE void busy(void) { WORK(2); }\n"
SELDOM = "NOINLINE void seldom(void) { WORK(4); }\n"


def mcc51(*command, fails=False):
    done = subprocess.run([args.mcc51, *map(str, command)], capture_output=True, text=True)
    assert (done.returncode != 0) == fails, (command, done)
    return done.stderr


def link(name, functions, *options):
    """Build, check the result in the simulator, and return the message
    and which functions share their work."""
    out = args.out / name
    out.mkdir()
    (out / "profile.h").write_text(functions)
    unit, image = out / "profile.bc", out / "prog.hex"
    mcc51("-c", f"-I{out}", f"-I{here.parent}", f"-I{here}", here / "profile.c", "-o", unit)
    message = mcc51("link", "--no-promote-data", *options, unit, "-o", image)
    code = re.split(r"(?m)^_(\w+):\n", (out / "profile.asm").read_text())
    bodies = dict(zip(code[1::2], code[2::2]))
    return message, {n for n, body in bodies.items() if "__mcc51_of" in body}


def counted(name, functions, rates, rest=0):
    """A profile with rates by function, as a simulator would count them."""
    where = args.out / f"{name}.map"
    link(f"{name}-map", functions, "--profile-map", where)
    lines = [line.split() for line in where.read_text().splitlines()]
    at = {int(line[1], 16): 100 * rest for line in lines if line[0] == "block"}
    for kind, address, *block in lines:
        if kind == "pass":
            pass_address = int(address, 16)
        elif kind == "block":
            for function, rate in rates.items():
                if re.search(rf"(^|:){function}/", block[0]):
                    at[int(address, 16)] = max(at[int(address, 16)], round(100 * rate))
    # The pass counter stays at 100 even when other blocks of main
    # are weighted more heavily.
    at[pass_address] = 100
    counts, profile = args.out / f"{name}.counts", args.out / f"{name}.profile"
    counts.write_text("".join(f"{a:x} {n}\n" for a, n in at.items()))
    mcc51("profile", "-o", profile, f"{where}:{counts}")
    return profile


ALL = {"once", "busy", "seldom", "loops"}
# The estimate: only the first runs seldom enough.
message, shared = link("estimate", BUSY + SELDOM)
assert not message and shared & ALL <= {"once", "seldom"}, (message, shared)

# Counts say that main rarely gets to busy() and seldom(), and often to
# what loops() inlined.
profile = counted("counted", BUSY + SELDOM, {"loops": 4, "step": 4, "main": 1})
message, shared = link("with", BUSY + SELDOM, "--profile", profile)
assert not message and shared & ALL == {"once", "busy", "seldom"}, (message, shared)
# The other way around.
turned = counted("turned", BUSY + SELDOM, {"once": 9, "seldom": 9})
message, shared = link("turned", BUSY + SELDOM, "--profile", turned)
assert not message and shared & ALL <= {"busy", "loops"} and "busy" in shared, (message, shared)

# The busiest load takes the first eight bytes of direct RAM. The next
# one takes four, competing with a full RAM's worth of cold read/writes.
settings = ", ".join(f"setting{i}" for i in range(128))
updates = " ".join(f"++setting{i};" for i in range(128))
objects = f"""
volatile uint64_t ticks;
volatile uint32_t sample;
volatile uint8_t {settings};
NOINLINE void init_settings(void) {{ {updates} }}
NOINLINE void busy(void) {{ (void)ticks; }}
NOINLINE void seldom(void) {{ (void)sample; init_settings(); }}
"""


def check_promotion(name, rate, expected, weight=1):
    counts = counted(name, objects, {"main": weight, "busy": 10 * weight, "seldom": rate * weight})
    image = args.out / f"{name}.hex"
    mcc51("link", "--profile", counts, args.out / f"{name}-map/profile.bc", "-o", image)
    direct = {d["symbol"] for d in json.loads(image.with_suffix(".mcc51.json").read_text())["direct"]}
    assert "_ticks" in direct and ("_sample" in direct) == expected, (name, direct)


check_promotion("read", 6, True)
check_promotion("unused", 0, False)
# The four-byte sample scores 1/4 + 4 * rate per byte against 2 for
# each setting. Weighting the same run must not change the winner.
for weight in (1, 4, 8):
    check_promotion(f"below{weight}", 0.4, False, weight)
    check_promotion(f"above{weight}", 0.5, True, weight)

# Of two runs the higher rates count.
for a, b in ((0, 1), (1, 0)):
    both = args.out / f"both{a}.profile"
    runs = [f"{args.out / n}.map:{args.out / n}.counts" for n in ("counted", "turned")]
    mcc51("profile", "-o", both, runs[a], runs[b])
    message, shared = link(f"both{a}", BUSY + SELDOM, "--profile", both)
    assert not message and shared & ALL <= {"busy"}, (message, shared)

# Code moved by an edit elsewhere is still the same code.
message, shared = link("moved", "// A line more.\n\n" + SELDOM + BUSY, "--profile", profile)
assert not message and shared & ALL == {"once", "busy", "seldom"}, (message, shared)

# A changed function goes back to the estimate, the others do not.
changed = BUSY.replace("WORK(2)", "WORK(5)")
message, shared = link("changed", changed + SELDOM, "--profile", profile)
assert "is older than 1 function: busy" in message, message
assert shared & ALL == {"once", "seldom"}, shared

# The loop of main runs once per pass, also when it starts with changed code
# and the counts say that startup, before it, never ran.
FIRST = "static inline void first(void) { WORK(6); }\n#define FIRST first();\n"
started = counted("started", BUSY + SELDOM + FIRST, {})
for name, first in (("first", FIRST), ("first-changed", FIRST.replace("WORK(6)", "WORK(7)"))):
    message, shared = link(name, BUSY + SELDOM + first, "--profile", started)
    assert ("is older than 1 function: first" in message) == (name != "first"), message
    assert "main" not in shared and "once" in shared, (name, shared)

text = profile.read_text()
assert text.startswith("mcc51 profile 1\nfunctions\n") and "\nruns per pass\n" in text

# Damaged files are errors.
for name, bad, expected in (
    ("empty", "", "not a profile"),
    ("version", text.replace("profile 1", "profile 2"), "not a profile"),
    ("rate", text.replace("\nruns per pass\n", "\nruns per pass\nmain\n fast 1.2\n"), "expected a rate"),
    ("depth", text.replace("\nruns per pass\n", "\nruns per pass\nmain\n   1 1.2\n"), "indented too far"),
    ("cut", text.split("runs per pass")[0], "expected 'runs per pass'"),
):
    path = args.out / f"{name}.profile"
    path.write_text(bad)
    message = mcc51("link", "--profile", path, args.out / "with/profile.bc", "-o", args.out / "bad.hex", fails=True)
    assert expected in message, (name, message)
assert "missing.profile" in mcc51(
    "link", "--profile", args.out / "missing.profile", args.out / "with/profile.bc", "-o", args.out / "bad.hex", fails=True
)
# So are counts from another image: main's loop did not run there.
(args.out / "none.counts").write_text("1 5\n")
message = mcc51("profile", "-o", args.out / "none.profile", f"{args.out}/counted.map:{args.out}/none.counts", fails=True)
assert "did not run" in message, message
