#!/usr/bin/env python3
"""Print the branches in an mcc51 unit listing whose target label leads
only to an unconditional jump, one per line, then their count."""
import re
import sys

lines = open(sys.argv[1]).read().splitlines()
target, pending = {}, []
for line in lines:
    m = re.match(r'^([A-Za-z_$][\w$]*):', line)
    if m:
        pending.append(m.group(1))
        continue
    s = line.strip()
    if not s or s.startswith((';', '.')):
        continue
    jump = re.match(r'(sjmp|ljmp|ajmp)\s+(\S+)$', s)
    for p in pending:
        target[p] = jump.group(2) if jump else None
    pending = []
count = 0
for line in lines:
    m = re.match(r'\s+(jz|jnz|jc|jnc|jb|jnb|cjne|djnz|sjmp|ljmp|ajmp)\s+(.*)$', line)
    if m and target.get(m.group(2).split(',')[-1].strip()):
        print(line.strip())
        count += 1
print(f"chains: {count}")
