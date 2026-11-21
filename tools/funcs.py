#!/usr/bin/env python3
"""Function start table for the exe: direct call targets, native
registrations, vtable entries, and 16-aligned starts after padding.
  funcs.py build | funcs.py of ADDR"""
import sys, struct, pickle, bisect, os, capstone
sys.path.append(os.path.dirname(os.path.abspath(__file__)))
from pe import sections
EXE = os.environ.get('SLRR_EXE', '/home/claude/slrr-work/Slrr_GI.exe')
PK = '/tmp/claude-0/funcs_%s.pkl' % os.path.basename(EXE)
def build():
    d, b, s = sections(EXE)
    t = [x for x in s if x[0] == '.text'][0]; n, va, vs, raw, rs = t
    starts = set()
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.skipdata = True
    for i in md.disasm(d[raw:raw + rs], va):
        if i.mnemonic == 'call' and i.op_str.startswith('0x'):
            starts.add(int(i.op_str, 16))
        if i.mnemonic == 'push' and i.op_str.startswith('0x'):
            v = int(i.op_str, 16)
            if va <= v < va + vs: starts.add(v)
    r = [x for x in s if x[0] == '.rdata'][0]
    for o in range(0, r[4] - 3, 4):
        v = struct.unpack_from('<I', d, r[3] + o)[0]
        if va <= v < va + vs: starts.add(v)
    for a in range(va + 16, va + vs, 16):
        p = d[raw + a - va - 1]
        if p in (0x90, 0xcc) or d[raw + a - va - 1] == 0xc3:
            starts.add(a)
    pickle.dump(sorted(starts), open(PK, 'wb'))
    print(len(starts), 'starts')
def of(a):
    st = pickle.load(open(PK, 'rb'))
    i = bisect.bisect_right(st, a) - 1
    return st[i], st[i + 1] if i + 1 < len(st) else None
if __name__ == '__main__':
    if sys.argv[1] == 'build': build()
    else:
        for x in sys.argv[2:]:
            s, e = of(int(x, 16)); print('%x in %x..%x' % (int(x, 16), s, e))
