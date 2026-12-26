"""Place the loads in gap and once in the same SH68F90 MOVX window.

The first listing contains once, but gap precedes it in flash. Filler
before gap must protect both, without a second insertion before once.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

inputs = Path(__file__).resolve().parent
sys.path.insert(0, str(inputs.parent))
from run import SH68F90_CONFIG, simulate  # noqa: E402


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mcc51", required=True)
    parser.add_argument("--s51", required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="mcc51-groups-") as tmp:
        work = Path(tmp)
        gap = (inputs / "page-gap.c").read_text()
        sources = [inputs.parent / "page-groups.c", work / "gap.c", inputs / "page-step.c"]
        units = [work / p.with_suffix(".bc").name for p in sources]
        image = work / "test.hex"

        def compile_unit(i):
            subprocess.run([args.mcc51, "-c", sources[i], "-o", units[i]], check=True)

        compile_unit(0)
        compile_unit(2)

        def link(pad, *options, asm=""):
            sources[1].write_text(re.sub(r"\.ds \d+", f".ds {pad}\n        {asm}", gap))
            compile_unit(1)
            cmd = [args.mcc51, "link", "-v", "-mcpu=sh68f90", "--no-promote-data", *options, *units, "-o", image]
            log = subprocess.run(cmd, check=True, text=True, capture_output=True).stderr
            movx = []
            for bc in units:
                listing = bc.with_suffix(".rst").read_text()
                movx.append([int(at, 16) for at in re.findall(r"^ +([0-9A-F]+) .*\smovx\s", listing, re.M)])
            return movx, re.findall(r"bytes before (\S+) for movx", log)

        # A hand-written paged jump or explicit area prevents splitting.
        for directive in ("ajmp 00001$", ".area CSEG (CODE)"):
            link(2200, asm=directive)
            assert "lcall\t_step" in units[0].with_suffix(".asm").read_text(), directive

        initial, _ = link(2200, "-mno-movx-gap")
        pad = 2200 + 0x10fe - initial[1][0]
        window = range(0x10fe, 0x1108)
        raw, _ = link(pad, "-mno-movx-gap")
        assert raw[1][0] in window and raw[0][0] in window and raw[1][0] < raw[0][0], raw
        placed, fillers = link(pad)
        assert fillers == ["_gap"], fillers
        assert all(at not in window for unit in placed for at in unit), placed
        out, reason = simulate(args.s51, str(image), extra=SH68F90_CONFIG)
        if out is None:
            sys.exit(reason)
        print(out)


if __name__ == "__main__":
    main()
