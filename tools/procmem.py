#!/usr/bin/env python3
"""Read the live original game's memory (it runs under Wine, so it is a Linux
process and /proc/PID/mem is its address space).

  procmem.py find VTABLE          objects whose first dword is VTABLE
  procmem.py dump ADDR LEN        hex+float dump
  procmem.py snap OUTDIR          every writable mapping below 4 GB, raw
"""
import os, re, struct, subprocess, sys

def pid():
    out = subprocess.run(['pgrep', '-x', 'Slrr_GI.exe'], capture_output=True, text=True).stdout.split()
    if not out: raise SystemExit('game not running')
    return int(out[0])

class Mem:
    def __init__(s, p=None):
        s.p = p or pid()
        s.f = open('/proc/%d/mem' % s.p, 'rb', buffering=0)
    def maps(s, writable=True):
        for l in open('/proc/%d/maps' % s.p):
            a, perm = l.split()[:2]
            lo, hi = (int(x, 16) for x in a.split('-'))
            if hi > 1 << 32: continue
            if writable and 'w' not in perm: continue
            if 'r' not in perm: continue
            yield lo, hi, perm, l.strip()
    def read(s, a, n):
        s.f.seek(a)
        try: return s.f.read(n)
        except OSError: return None
    def u32(s, a): return struct.unpack('<I', s.read(a, 4))[0]
    def f32(s, a): return struct.unpack('<f', s.read(a, 4))[0]
    def find(s, val, step=4):
        pat = struct.pack('<I', val); hits = []
        for lo, hi, perm, l in s.maps():
            if lo < 0x10000: continue
            b = s.read(lo, hi - lo)
            if not b: continue
            i = b.find(pat)
            while i >= 0:
                if i % step == 0: hits.append(lo + i)
                i = b.find(pat, i + 1)
        return hits

def dump(m, a, n):
    b = m.read(a, n)
    for o in range(0, len(b), 16):
        row = b[o:o + 16]
        ws = struct.unpack('<%dI' % (len(row) // 4), row[:len(row) // 4 * 4])
        fs = ['%11.5g' % struct.unpack('<f', struct.pack('<I', w))[0] for w in ws]
        print('%08x +%04x  %s  %s' % (a + o, o, ' '.join('%08x' % w for w in ws), ' '.join(fs)))

if __name__ == '__main__':
    m = Mem()
    if sys.argv[1] == 'find':
        for h in m.find(int(sys.argv[2], 16)): print('%08x' % h)
    elif sys.argv[1] == 'dump':
        dump(m, int(sys.argv[2], 16), int(sys.argv[3], 0))
    elif sys.argv[1] == 'snap':
        out = sys.argv[2]; os.makedirs(out, exist_ok=True)
        idx = open(os.path.join(out, 'index.txt'), 'w')
        for lo, hi, perm, l in m.maps():
            b = m.read(lo, hi - lo)
            if not b: continue
            open(os.path.join(out, '%08x.bin' % lo), 'wb').write(b)
            idx.write('%08x %08x %s\n' % (lo, hi, perm))
        idx.close()
