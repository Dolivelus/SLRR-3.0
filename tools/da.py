#!/usr/bin/env python3
"""Annotated disassembly: da.py VA LEN [exe]. Immediates/memory refs that point
at strings or floats in the image are annotated."""
import sys, struct, re, capstone
sys.path.append('/home/claude/slrr-vm/tools')
from pe import sections
exe = sys.argv[3] if len(sys.argv)>3 else __import__('os').environ.get('SLRR_EXE','/home/claude/slrr-work/Slrr_GI.exe')
d, base, secs = sections(exe)
def rd(va, n):
    for name, sva, vsz, raw, rsz in secs:
        if sva <= va < sva+max(vsz,rsz):
            o = raw+va-sva; return d[o:o+n]
    return None
def note(v):
    if v < base or v > base+0x400000: return ''
    b = rd(v, 64)
    if not b or len(b)<4: return ''
    s = b.split(b'\0')[0]
    if len(s)>=3 and all(32<=c<127 for c in s): return ' ; "%s"' % s.decode()
    f = struct.unpack('<f', b[:4])[0]; dd = struct.unpack('<d', b[:8])[0] if len(b)>=8 else 0
    out=''
    if 1e-6 < abs(f) < 1e7 or f == 0: out += ' ; f=%g' % f
    if 1e-9 < abs(dd) < 1e9: out += ' d=%g' % dd
    return out
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.skipdata=True
va = int(sys.argv[1],16); n = int(sys.argv[2],0)
for ins in md.disasm(rd(va,n), va):
    s = '%08x  %-7s %s' % (ins.address, ins.mnemonic, ins.op_str)
    for m in re.findall(r'0x[0-9a-f]{6,8}', ins.op_str):
        s += note(int(m,16))
    print(s)
