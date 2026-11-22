#!/usr/bin/env python3
"""Disassemble one engine function, with IDA names on referenced addresses, native rewrites marked, and IDA comments. usage: disida.py ADDR [MAXINSNS]"""
import sys,capstone,re
sys.path.insert(0,'/home/claude/slrr-vm/tools')
from pe import sections
d,b,s=sections('/home/claude/slrr-work/Slrr_GI.exe')
n,va,vs,raw,rs=s[0]
names={};notes={}
for l in open('/home/claude/slrr-vm/tools/ida/names.txt'): a,_,t=l.strip().partition(' '); names[int(a,16)]=t
for l in open('/home/claude/slrr-vm/tools/ida/comments.txt',encoding='latin1'): a,_,t=l.strip().partition(' '); notes[int(a,16)]=t
nat={}
for l in open('/home/claude/slrr-vm/tools/natives.txt'):
    if '=' in l and not l.startswith('#'):
        k,v=l.strip().split('=')
        try: nat[int(k,16)]=v
        except ValueError: pass
md=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_32); md.detail=True
a=int(sys.argv[1],16); lim=int(sys.argv[2]) if len(sys.argv)>2 else 600
o=raw+a-va
last=a
for i in md.disasm(d[o:o+lim*8],a):
    ex=''
    for m in re.findall(r'0x[0-9a-f]+',i.op_str):
        v=int(m,16)
        if v in nat: ex+=' <native %s>'%nat[v]
        elif v in names: ex+=' <%s>'%names[v]
    if i.address in notes: ex+='  '+notes[i.address]
    print('%x %s %s%s'%(i.address,i.mnemonic,i.op_str,ex))
    lim-=1
    if lim<=0: break
    if i.mnemonic=='ret' and i.address>=last: break
    if i.mnemonic.startswith('j') and i.operands and i.operands[0].type==capstone.x86.X86_OP_IMM: last=max(last,i.operands[0].imm)
