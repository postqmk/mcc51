#!/usr/bin/env python3
"""Steady-state matrix rate and press-to-EP2 latency of Sink87G builds.

Reproduces the M4 to m5l timing on their archived images only. It breaks at
matrix_task, action_exec, rgb_task_flush, protocol_pre_task and
process_record, which those builds kept out of line. Release builds inline
them. Measure new images with the lab's HEX-only benchmark instead
(scripts/validate-rk87.sh runs it).

Adapted from the lab's out/sink-boot/idle-tick-2026-12-20/steady.py, whose
SH68F90 uCsim build it runs. Each argument is an archived object directory
holding the HEX and map (scripts/archive-rk87.sh). Breakpoints come from the
map, so SDCC and mcc51 images are measured the same way. The memcpy entry
counter is diagnostic only; mcc51 inlines or renames copies, so it may be
absent. Windows are in absolute simulated time. The simulation ends
SH_SETTLE after enumeration, so the settle time covers the input sequence
even for an image that enumerates early. The instruction budget is generous
for the same reason.
"""
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from statistics import median

LAB = Path(os.environ.get('LAB', Path(__file__).resolve().parents[2] / 'lab'))
SIM = LAB / 'out/sink-boot/idle-tick-2026-12-20/sim/src/sims/s51.src/ucsim_51'
NEVER = 0xFFFF  # outside application flash


def run(arg):
    path, offset = arg
    symbols = next(path.glob('*.map')).read_text()

    def addr(sym, optional=False):
        # Globals are in the map; SDCC statics only in their unit's listing.
        found = re.findall(r'^C:\s+([0-9A-F]+)\s+_' + re.escape(sym) + r'\s', symbols, re.M)
        if not found:
            found = [hit for rst in path.rglob('*.rst') if '.wide.' not in rst.name
                     for hit in re.findall(r'^ +([0-9A-F]+)\s+\d+ _' + re.escape(sym) + ':', rst.read_text(), re.M)]
        if not found and optional:
            return hex(NEVER)
        assert len(found) == 1, (path, sym, found)
        return hex(int(found[0], 16))

    copy = addr('__memcpy', optional=True)
    env = dict(os.environ, SH_SETTLE='2500000', SH_LIMIT='4200000', LAB_MATRIX=addr('matrix_task'),
               LAB_ACTION=addr('action_exec'), LAB_COPY=copy, LAB_FLUSH=addr('rgb_task_flush'),
               LAB_USB=addr('protocol_pre_task'), LAB_PROC=addr('process_record'), LAB_OFFSET=str(offset))
    trace = path / f'steady{offset}.log'
    with trace.open('wb') as stream:
        subprocess.run([SIM, '-t', 'sh68f90', '-X', '48M', '-q', '-b', '-c', '-', next(path.glob('*.hex'))],
                       input=b'step 200000000\nstate\nquit\n', env=env, stdout=stream,
                       stderr=subprocess.STDOUT, check=True, timeout=600)
    log = trace.read_text()
    assert 'end enumerated' in log, path
    rows = [(int(l[1]) / 48, l[2], l[3]) for line in log.splitlines()
            if line.startswith('SH ') and len(l := line.split()) > 3]
    starts = [t for t, k, v in rows if k == 'input']
    reports = [(t, v) for t, k, v in rows if k == 'ready' and t >= starts[0]]

    def events(n):
        return [t for t, k, v in rows if k == 'enter' and v == str(n) and 1800000 <= t < 2300000]

    scans = events(0)
    assert len(starts) == len(reports) == 16
    latency = [round(r[0] - s) for s, r in zip(starts, reports)]
    assert min(latency) > 0 and max(latency) < 32000
    for i, (_, payload) in enumerate(reports):
        expect = bytearray(32)
        expect[0] = 6
        if not i % 2:
            expect[9] = 4
        assert bytes.fromhex(payload) == expect, (path, i, payload)
    return (path, offset, [len(events(n)) for n in range(6)],
            round(max(b - a for a, b in zip(scans, scans[1:]))), latency)


if __name__ == '__main__':
    paths = [Path(p).resolve() for p in sys.argv[1:]]
    with ThreadPoolExecutor(4) as pool:
        data = list(pool.map(run, [(p, offset) for offset in (0, 906, 1871, 2970) for p in paths]))
    for p in paths:
        sample = [r for r in data if r[0] == p]
        assert all(r[2] == sample[0][2] and r[3] == sample[0][3] for r in sample)
        latency = sum([r[4] for r in sample], [])
        print(p, 'scans/s', sample[0][2][0] * 2, 'counts over 500 ms', sample[0][2], 'max gap us', sample[0][3],
              'medians us', median(latency[::2]), median(latency[1::2]), 'max us', max(latency))
