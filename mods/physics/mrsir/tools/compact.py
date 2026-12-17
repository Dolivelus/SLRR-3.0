#!/usr/bin/env python3
"""Compact view of a class's trees: per tree, its nodes as 'line: op args' with the cons
references resolved and source lines shown, for writing a byte-identical source."""
import os, sys, re, subprocess
out = subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', '..', 'tools', 'tufa_dump.py'), sys.argv[1]],
                     capture_output=True, text=True).stdout
want = set(int(x) for x in sys.argv[2].split(',')) if len(sys.argv) > 2 else None
cur = None
for l in out.splitlines():
    m = re.match(r'\s+tree (\d+)', l)
    if m:
        cur = int(m.group(1))
        if want is None or cur in want:
            print('--- tree', cur)
        continue
    if cur is None or (want is not None and cur not in want):
        continue
    m = re.match(r'\s+(\d+) (.*?)\s*\[slot (\d+)\]', l)
    if m:
        txt = re.sub(r'#\d+ ', '', m.group(2))
        txt = re.sub(r'java\.game\.parts\.running_gear\.\w+\.\w+\.', 'T.', txt)
        txt = re.sub(r'\s+', ' ', txt)
        print('%4s  %s' % (m.group(3), txt))
