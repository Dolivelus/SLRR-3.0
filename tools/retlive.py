#!/usr/bin/env python3
"""Which functions' callers read eax, ecx or edx after the call returns.

usage: retlive.py ENTRIES OUT

Compiled code normally treats ecx and edx as clobbered by a call, but MSVC's
whole-program optimisation (and hand-written patches) can rely on what a
callee leaves there. A rewrite of such a function has to leave the same
values, so the check compares them (x86verify, kNeedEcx/kNeedEdx). OUT gets
"ADDRESS ecx|edx|ecx,edx" for each function some direct call site of which
reads one of them before writing it. eax: a function Ghidra says returns
nothing but whose callers read eax (ghidra2native.py refuses it).
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lift
from capstone import x86 as X

FAM = {'eax': ({X.X86_REG_EAX, X.X86_REG_AX}, {X.X86_REG_AL, X.X86_REG_AH}),
       'ecx': ({X.X86_REG_ECX, X.X86_REG_CX}, {X.X86_REG_CL, X.X86_REG_CH}),
       'edx': ({X.X86_REG_EDX, X.X86_REG_DX}, {X.X86_REG_DL, X.X86_REG_DH})}


def ud(i, reg):
    full, part = FAM[reg]
    try: rd, wr = i.regs_access()
    except Exception: rd, wr = [], []
    use = any(r in full or r in part for r in rd)
    d = any(r in full for r in wr)
    if i.mnemonic in ('xor', 'sub') and len(i.operands) == 2 and all(o.type == X.X86_OP_REG for o in i.operands) and \
            i.operands[0].reg == i.operands[1].reg and i.operands[0].reg in full:
        use, d = False, True
    if i.mnemonic == 'call': use, d = False, True
    return use, d


def cfg(f):
    order = sorted(f.ins)
    succ, tails = {}, {}
    for a in order:
        i = f.ins[a]
        m, nxt = i.mnemonic, a + i.size
        if m in ('ret', 'retn'): succ[a] = []
        elif m == 'jmp':
            op = i.operands[0]
            if op.type == X.X86_OP_IMM:
                t = op.imm & 0xffffffff
                succ[a] = [t] if t in f.ins else []
                if t not in f.ins: tails[a] = t
            else:
                jt = f.jtabs.get(a)
                succ[a] = [t for t in jt[1] if t in f.ins] if jt else []
        elif m.startswith('j') or m.startswith('loop'):
            op = i.operands[0]
            succ[a] = ([op.imm & 0xffffffff] if op.type == X.X86_OP_IMM else []) + ([nxt] if nxt in f.ins else [])
        else:
            succ[a] = [nxt] if nxt in f.ins else []
    return order, succ, tails


def liveness(f, g, reg, at_ret):
    """live[a] for one register; at a ret (and a tail jump) it is live if the
    function's own callers read it (at_ret)"""
    order, succ, tails = g
    u = {a: ud(f.ins[a], reg) for a in order}
    live = {a: False for a in order}
    changed = True
    while changed:
        changed = False
        for a in reversed(order):
            use, d = u[a]
            i = f.ins[a]
            if i.mnemonic in ('ret', 'retn') or a in tails: v = at_ret
            else: v = use or (any(live.get(s, False) for s in succ[a]) and not d)
            if v != live[a]: live[a] = v; changed = True
    return live


def main():
    entries = {int(l, 16) for l in open(sys.argv[1]) if l.strip()}
    funcs, graphs = {}, {}
    for e in sorted(entries):
        try: funcs[e] = lift.discover(e, entries)
        except Exception: continue
        graphs[e] = cfg(funcs[e])
    # at_ret[F][reg]: some caller of F reads reg after F returns (through
    # returns and tail jumps too): iterate over the call graph
    at_ret = {e: {'eax': False, 'ecx': False, 'edx': False} for e in funcs}
    changed = True
    while changed:
        changed = False
        for e, f in funcs.items():
            order, succ, tails = graphs[e]
            for reg in ('eax', 'ecx', 'edx'):
                live = liveness(f, graphs[e], reg, at_ret[e][reg])
                for a in order:
                    i = f.ins[a]
                    t = None
                    if i.mnemonic == 'call' and i.operands[0].type == X.X86_OP_IMM:
                        t = i.operands[0].imm & 0xffffffff
                        v = live.get(a + i.size, False)
                    elif a in tails:
                        t, v = tails[a], at_ret[e][reg]
                    if t in at_ret and v and not at_ret[t][reg]:
                        at_ret[t][reg] = True; changed = True
    need = {e: [r for r in ('eax', 'ecx', 'edx') if at_ret[e][r]] for e in funcs}
    with open(sys.argv[2], 'w') as o:
        for t in sorted(need):
            if need[t]: o.write('%08x %s\n' % (t, ','.join(need[t])))
    print('%d functions have callers that read eax, ecx or edx after they return' % sum(1 for v in need.values() if v))


if __name__ == '__main__':
    main()
