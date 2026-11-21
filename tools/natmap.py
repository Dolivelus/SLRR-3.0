#!/usr/bin/env python3
"""List the engine's native registrations: (class/desc strings, function address).
Scans every section for `call 0x416B00` and reads the immediate pushes before it."""
import struct, sys, capstone
sys.path.append("/home/claude/slrr-vm/tools")

from pe import sections
exe = sys.argv[1] if len(sys.argv)>1 else '/home/claude/slrr-work/StreetLegal_Redline.exe'
d, base, secs = sections(exe)
def rd(va, n):
    for name, sva, vsz, raw, rsz in secs:
        if sva <= va < sva+max(vsz,rsz):
            o = raw+va-sva; return d[o:o+n]
    return b''
def cstr(va):
    b = rd(va, 200); return b.split(b'\0')[0].decode('latin-1') if b else None
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.skipdata = True
for name, sva, vsz, raw, rsz in secs:
    code = d[raw:raw+rsz]
    if not code: continue
    hist = []
    for ins in md.disasm(code, sva):
        if ins.mnemonic == 'push': hist.append(ins.op_str)
        elif ins.mnemonic == 'call':
            if ins.op_str == '0x416b00':
                p = hist[-4:][::-1]
                vals = []
                for x in p:
                    try: vals.append(int(x,16))
                    except: vals.append(None)
                s = [cstr(v) if v and v > base else None for v in vals]
                print('%08x\t%s\t%s\t%s\t%s' % (ins.address, s[0], s[1], ('%08x'%vals[2]) if vals[2] else p[2] if len(p)>2 else '', p[3] if len(p)>3 else ''))
            hist = []
        elif ins.mnemonic in ('mov','lea','add','sub','xor'): pass
        else: pass
