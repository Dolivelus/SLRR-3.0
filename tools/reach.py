#!/usr/bin/env python3
"""Functions reachable by direct calls from entries; instruction counts; and
indirect call sites. reach.py ENTRY... [--stop A,B,...]"""
import sys, capstone
sys.path.append('/home/claude/slrr-vm/tools')
from fext import extent, rd, md
import capstone
stop=set()
args=[a for a in sys.argv[1:] if not a.startswith('--')]
for a in sys.argv[1:]:
    if a.startswith('--stop='): stop={int(x,16) for x in a[7:].split(',') if x}
seen={}; work=[int(a,16) for a in args]
def count(e):
    s=set(); w=[e]; n=0; ind=0
    while w:
        a=w.pop()
        while a not in s:
            s.add(a); i=next(md.disasm(rd(a,16),a),None)
            if i is None: break
            n+=1
            if i.mnemonic=='call' and not i.op_str.startswith('0x'): ind+=1
            if i.mnemonic in('ret',): break
            if i.mnemonic=='jmp':
                if i.op_str.startswith('0x'): a=int(i.op_str,16); continue
                ind+=100; break
            if i.mnemonic.startswith('j') and i.op_str.startswith('0x'): w.append(int(i.op_str,16))
            a+=i.size
    return n,ind
while work:
    f=work.pop()
    if f in seen or f in stop: continue
    mx,calls=extent(f); n,ind=count(f)
    seen[f]=(n,ind,sorted(calls))
    for c in calls: work.append(c)
tot=0
for f in sorted(seen):
    n,ind,c=seen[f]; tot+=n
    print('%x %5d ins  ind=%d  calls %s'%(f,n,ind,' '.join('%x'%x for x in c)))
print('total',len(seen),'functions',tot,'instructions')
