#!/usr/bin/env python3
"""Map an SLRR_HOSTPROF sample file (offset count) to host functions.

usage: hostprof.py PROFILE BINARY [N] [--base HEX] [--incl] [--under NAME]

  --base HEX    add HEX to every offset (Windows: the file holds RVAs and nm
                prints addresses at the image base, 0x140000000)
  --incl        time including callees, from the "S" stack lines a run with
                SLRR_HOSTPROF_STACKS=1 writes: each function counted once a
                sample it is anywhere on the stack
  --under NAME  with --incl: the callees directly below functions whose name
                contains NAME, by their share of the whole
"""
import bisect, subprocess, sys, collections
args = [a for a in sys.argv[1:]]
def opt(name, has_val=True):
    if name not in args: return None
    i = args.index(name)
    v = args[i + 1] if has_val else True
    del args[i:i + (2 if has_val else 1)]
    return v
base = int(opt('--base') or '0', 16)
incl = opt('--incl', False)
under = opt('--under')
prof, binary = args[0], args[1]
top = int(args[2]) if len(args) > 2 else 40
syms = []
for line in subprocess.run(['nm', '-C', '--defined-only', binary], capture_output=True, text=True).stdout.splitlines():
    p = line.split(' ', 2)
    if len(p) == 3 and p[1] in 'tTwW': syms.append((int(p[0], 16), p[2]))
syms.sort()
addrs = [a for a, _ in syms]
cache = {}
def name(off):
    if off in cache: return cache[off]
    i = bisect.bisect_right(addrs, off + base) - 1
    r = syms[i][1] if i >= 0 else '?'
    for pre in ('slrr::', 'x86::'):
        r = r.replace(pre, '')
    r = r.replace('(M&)', '').replace('(slrr::x86::M&)', '')
    cache[off] = r
    return r
c = collections.Counter(); tot = 0
stacks = []
for line in open(prof):
    if line.startswith('S '):
        _, n, fr = line.split(' ', 2)
        stacks.append((int(n), [int(x, 16) for x in fr.strip().split(',') if x]))
        continue
    a, n = line.rsplit(' ', 1); n = int(n); tot += n
    if '!' in a: c[a] += n; continue
    c[name(int(a, 16))] += n
if not incl:
    print(f'{tot} samples')
    for nm, n in c.most_common(top):
        print(f'{n * 100.0 / tot:6.2f}%  {nm[:150]}')
    sys.exit(0)
stot = sum(n for n, _ in stacks)
inc = collections.Counter()
kids = collections.Counter()
for n, fr in stacks:
    names = [name(o) for o in fr]
    for nm in set(names): inc[nm] += n
    if under:
        seen = set()
        for i in range(1, len(names)):   # names[i] is the caller of names[i-1]
            if under in names[i] and names[i - 1] not in seen and under not in names[i - 1]:
                seen.add(names[i - 1]); kids[names[i - 1]] += n
print(f'{stot} samples with stacks; including callees:')
for nm, n in (kids if under else inc).most_common(top):
    print(f'{n * 100.0 / stot:6.2f}%  {nm[:150]}')
