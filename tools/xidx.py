#!/usr/bin/env python3
"""Build an index of the exe: call targets (function starts), callers, and for
every memory operand displacement the instructions using it. Pickled to
/tmp/claude-0/xidx.pkl. Query: xidx.py q disp 0x1f8 | callers 0x441770 | func VA"""
import sys, pickle, capstone, bisect, os
sys.path.append('/home/claude/slrr-vm/tools')
from pe import sections
EXE=__import__('os').environ.get('SLRR_EXE','/home/claude/slrr-work/Slrr_GI.exe')
PK='/tmp/claude-0/xidx_'+os.path.basename(EXE)+'.pkl'
def build():
    d, base, secs = sections(EXE)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.skipdata=True; md.detail=True
    calls={}; disp={}; ins_list=[]
    for name, sva, vsz, raw, rsz in secs:
        if name not in ('.text',): continue
        for ins in md.disasm(d[raw:raw+rsz], sva):
            if ins.id == 0: continue
            ins_list.append(ins.address)
            if ins.mnemonic=='call' and ins.op_str.startswith('0x'):
                calls.setdefault(int(ins.op_str,16),[]).append(ins.address)
            try:
                for op in ins.operands:
                    if op.type==capstone.x86.X86_OP_MEM and op.mem.base!=0 and op.mem.base not in (capstone.x86.X86_REG_ESP, capstone.x86.X86_REG_EBP):
                        disp.setdefault(op.mem.disp,[]).append((ins.address, ins.mnemonic+' '+ins.op_str))
            except Exception: pass
    pickle.dump((calls,disp,sorted(calls.keys())),open(PK,'wb'))
def load(): return pickle.load(open(PK,'rb'))
def funcof(starts, va):
    i=bisect.bisect_right(starts,va)-1
    return starts[i] if i>=0 else None
if __name__=='__main__':
    if sys.argv[1]=='build': build(); sys.exit()
    calls,disp,starts=load()
    if sys.argv[1]=='disp':
        dv=int(sys.argv[2],16)
        for a,t in disp.get(dv,[]): print('%08x fn %08x  %s'%(a,funcof(starts,a),t))
    elif sys.argv[1]=='callers':
        for a in calls.get(int(sys.argv[2],16),[]): print('%08x in %08x'%(a,funcof(starts,a)))
    elif sys.argv[1]=='func':
        va=int(sys.argv[2],16); f=funcof(starts,va); i=bisect.bisect_right(starts,va)
        print('%08x..%08x'%(f,starts[i] if i<len(starts) else 0))
