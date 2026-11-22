#!/usr/bin/env python3
"""Map an SLRR_HOSTPROF sample file (offset count) to host functions.

usage: hostprof.py PROFILE BINARY [N]
"""
import bisect, subprocess, sys, collections
prof, binary = sys.argv[1], sys.argv[2]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
syms = []
for line in subprocess.run(['nm', '-C', '--defined-only', binary], capture_output=True, text=True).stdout.splitlines():
    p = line.split(' ', 2)
    if len(p) == 3 and p[1] in 'tTwW': syms.append((int(p[0], 16), p[2]))
syms.sort()
addrs = [a for a, _ in syms]
c = collections.Counter(); tot = 0
for line in open(prof):
    a, n = line.rsplit(' ', 1); n = int(n); tot += n
    if '!' in a: c[a] += n; continue
    a = int(a, 16)
    i = bisect.bisect_right(addrs, a) - 1
    c[syms[i][1] if i >= 0 else '?'] += n
print(f'{tot} samples')
for name, n in c.most_common(top):
    print(f'{n * 100.0 / tot:6.2f}%  {name[:150]}')
