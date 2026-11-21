#!/usr/bin/env python3
"""Function extents by recursive descent: fext.py ENTRY... -> start..end and
the direct calls each makes."""
import sys, capstone
sys.path.append('/home/claude/slrr-vm/tools')
from pe import sections
d,base,secs=sections(__import__('os').environ.get('SLRR_EXE','/home/claude/slrr-work/Slrr_GI.exe'))
def rd(va,n):
    for nm,sva,vsz,raw,rsz in secs:
        if sva<=va<sva+max(vsz,rsz): o=raw+va-sva; return d[o:o+n]
    return b''
md=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_32)
def extent(e):
    seen=set(); work=[e]; mx=e; calls=set()
    while work:
        a=work.pop()
        while a not in seen:
            seen.add(a)
            ins=next(md.disasm(rd(a,16),a),None)
            if ins is None: break
            mx=max(mx,a+ins.size)
            if ins.mnemonic=='call' and ins.op_str.startswith('0x'): calls.add(int(ins.op_str,16))
            if ins.mnemonic in('ret','retf'): break
            if ins.mnemonic=='jmp':
                if ins.op_str.startswith('0x'): a=int(ins.op_str,16); continue
                break
            if ins.mnemonic.startswith('j') and ins.op_str.startswith('0x'): work.append(int(ins.op_str,16))
            a+=ins.size
    return mx,calls
if __name__=='__main__':
    for x in sys.argv[1:]:
        e=int(x,16); mx,c=extent(e)
        print('%x..%x (%d bytes) calls: %s'%(e,mx,mx-e,' '.join('%x'%v for v in sorted(c))))
