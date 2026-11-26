#!/usr/bin/env python3
"""SLRR 3.0, on the PC's side (copied to checks\\, run there): per run in jobs.txt, the frames
whose memory hash or screenshot hash differs from the translation's run b_<last part of the name>
(det_jobs.sh names them so). Prints the run, how many hashes it logged and the differing frames.
    det_diff.py [BASE]   BASE: one run to compare all with instead"""
import re, sys
S = re.compile(r'\[(state|shot)\] frame (\d+) ([0-9a-f]{16})(?![0-9a-z])')   # not a hash cut off by another line


def hashes(run):
    d = {}
    for l in open(run + '.log', errors='replace'):
        for m in S.finditer(l): d[(m.group(1), int(m.group(2)))] = m.group(3)
    return d


for j in [l.split()[0] for l in open('jobs.txt') if l.strip()]:
    if j.startswith('b_'): continue
    b = hashes(sys.argv[1] if len(sys.argv) > 1 else 'b_' + j.rsplit('_', 1)[1]); x = hashes(j)
    print(j, len(x), sorted(k[1] for k in b if k in x and x[k] != b[k]))
