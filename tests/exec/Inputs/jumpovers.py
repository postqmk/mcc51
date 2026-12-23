#!/usr/bin/env python3
"""Print the conditional branches in an mcc51 unit listing that only skip
the unconditional jump after them, one per line, then their count."""
import re
import sys

code = []  # ("label", name) or ("op", mnemonic, operands)
for line in open(sys.argv[1]):
    if m := re.match(r"([A-Za-z_$][\w$]*):", line):
        code.append(("label", m.group(1)))
    elif m := re.match(r"\s+([a-z]+)\s*([^;]*)", line):
        code.append(("op", m.group(1), m.group(2).strip()))
used = {name for c in code if c[0] == "op" for name in re.findall(r"[\w]+\$\d+", c[2])}
code = [c for c in code if c[0] == "op" or c[1] in used]
count = 0
for branch, jump, label in zip(code, code[1:], code[2:]):
    if (
        branch[1] in ("jz", "jnz", "jc", "jnc", "jb", "jnb")
        and jump[1] in ("sjmp", "ajmp", "ljmp")
        and label == ("label", branch[2].split(",")[-1].strip())
        and "$" in jump[2]
    ):
        print(f"{branch[1]} {branch[2]}; {jump[1]} {jump[2]}")
        count += 1
print(f"jump overs: {count}")
