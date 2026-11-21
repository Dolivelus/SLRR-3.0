#!/usr/bin/env python3
"""Pointer-aware comparison of a replay's post-state (REPLAY_DUMP) with the
original's after-snapshot. Where our memory holds a pointer into our own heap
(0x2000xxxx) and the original holds a different heap pointer at the same
place, the two blocks they point at are compared too (recursively, once
each), so data the original put in a reused heap block is compared with the
block we allocated for it.
  ptrdiff.py OURS AFTER ADDR LEN [depth]"""
import struct, sys, math
class Snap:
    def __init__(s, d, fallback=None):
        s.d = d; s.r = []; s.fb = fallback
        for l in open(d + '/index.txt'):
            lo, hi = l.split()[:2]; s.r.append((int(lo, 16), int(hi, 16)))
        s.c = {}
    def read(s, a, n):
        for lo, hi in s.r:
            if lo <= a < hi:
                if lo not in s.c: s.c[lo] = open('%s/%08x.bin' % (s.d, lo), 'rb').read()
                return s.c[lo][a - lo:a - lo + n]
        return s.fb.read(a, n) if s.fb else None
orig = Snap(sys.argv[2]); ours = Snap(sys.argv[1], orig)
seen = set(); stats = [0, 0, 0]
def f(u): return struct.unpack('<f', struct.pack('<I', u))[0]
def cmp(a, b, n, depth, label):
    A = ours.read(a, n); B = orig.read(b, n)
    if not A or not B: return
    m = min(len(A), len(B)) // 4
    wa = struct.unpack('<%dI' % m, A[:4 * m]); wb = struct.unpack('<%dI' % m, B[:4 * m])
    bad = 0
    for k in range(m):
        x, y = wa[k], wb[k]
        stats[0] += 1
        if x == y: continue
        if 0x20000000 <= x < 0x21000000 and 0x01000000 <= y < 0x80000000:
            if depth > 0 and (x, y) not in seen:
                seen.add((x, y)); cmp(x, y, 256, depth - 1, '%s+%x->' % (label, 4 * k))
            continue
        fx, fy = f(x), f(y)
        if math.isfinite(fx) and math.isfinite(fy) and abs(fx - fy) <= 1e-4 * max(abs(fx), abs(fy), 1e-3): stats[1] += 1; continue
        stats[2] += 1; bad += 1
        if bad <= 6: print('  %s+%x: ours %08x (%g) original %08x (%g)' % (label, 4 * k, x, fx, y, fy))
a = int(sys.argv[3], 16); n = int(sys.argv[4], 0); depth = int(sys.argv[5]) if len(sys.argv) > 5 else 3
cmp(a, a, n, depth, '%x' % a)
print('compared %d dwords, %d within rounding, %d differ; %d pointer pairs followed' % (stats[0], stats[1], stats[2], len(seen)))
