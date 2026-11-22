#!/usr/bin/env python3
"""Every engine function's calling convention, from its machine code.

usage: protos.py ENTRIES OUT

ENTRIES lists function addresses (hex, one per line). OUT gets one line per
function: "ADDRESS CONVENTION STACKBYTES", where the convention is
__thiscall when the function reads ecx before writing it on some path
(directly, or by calling a method or tail-jumping to one with the caller's
ecx), __stdcall when it pops its arguments (ret N), else __cdecl, and
STACKBYTES is what it pops (-1 for __cdecl: unknown).

Calling a function a method when it is not is harmless for the rewrites
(they pass the caller's ecx along, as the original does); missing one loses
its object. So unknown indirect calls count as using ecx.
"""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lift
from capstone import x86 as X

ECX = {X.X86_REG_ECX, X.X86_REG_CX}
ECX_PART = {X.X86_REG_CL, X.X86_REG_CH}


def analyse(entries):
    funcs = {}
    for e in entries:
        try: funcs[e] = lift.discover(e, entries)
        except Exception: pass
    purge = {}
    for e, f in funcs.items():
        p = None
        for a in sorted(f.ins):
            i = f.ins[a]
            if i.mnemonic in ('ret', 'retn'):
                p = i.operands[0].imm if i.operands else 0
                break
        purge[e] = p
    # functions that only tail-jump: they pop what their target pops
    for _ in range(4):
        for e, f in funcs.items():
            if purge[e] is None:
                for t in f.tails:
                    if purge.get(t) is not None: purge[e] = purge[t]; break
    this = {e: False for e in funcs}
    changed = True
    while changed:
        changed = False
        for e, f in funcs.items():
            if this[e]: continue
            if ecx_live_in(f, this, funcs):
                this[e] = True; changed = True
    return funcs, purge, this


def uses_defs(i, this):
    m = i.mnemonic
    try: rd, wr = i.regs_access()
    except Exception: rd, wr = [], []
    use = any(r in ECX or r in ECX_PART for r in rd)
    full_def = any(r in ECX for r in wr) and m not in ('xchg',)
    if m in ('xor', 'sub') and len(i.operands) == 2 and i.operands[0].type == X.X86_OP_REG and \
            i.operands[1].type == X.X86_OP_REG and i.operands[0].reg == i.operands[1].reg and i.operands[0].reg in ECX:
        use, full_def = False, True
    if m == 'call':
        op = i.operands[0]
        if op.type == X.X86_OP_IMM:
            use = use or this.get(op.imm & 0xffffffff, False)
        else:
            use = True                     # a method through a vtable, most likely
        full_def = True                    # the callee leaves ecx clobbered
    return use, full_def


def ecx_live_in(f, this, funcs):
    order = sorted(f.ins)
    succ = {}
    for a in order:
        i = f.ins[a]
        m, nxt = i.mnemonic, a + i.size
        if m in ('ret', 'retn'): succ[a] = []
        elif m == 'jmp':
            op = i.operands[0]
            if op.type == X.X86_OP_IMM:
                t = op.imm & 0xffffffff
                succ[a] = [t] if t in f.ins else []
            else:
                jt = f.jtabs.get(a)
                succ[a] = [t for t in jt[1] if t in f.ins] if jt else []
        elif m.startswith('j') or m.startswith('loop'):
            op = i.operands[0]
            succ[a] = ([op.imm & 0xffffffff] if op.type == X.X86_OP_IMM else []) + ([nxt] if nxt in f.ins else [])
        else:
            succ[a] = [nxt] if nxt in f.ins else []
    ud = {a: uses_defs(f.ins[a], this) for a in order}
    # a tail jump to a method passes ecx on
    for a in order:
        i = f.ins[a]
        if i.mnemonic == 'jmp' and i.operands[0].type == X.X86_OP_IMM:
            t = i.operands[0].imm & 0xffffffff
            if t not in f.ins and this.get(t, False): ud[a] = (True, False)
    live = {a: False for a in order}
    changed = True
    while changed:
        changed = False
        for a in reversed(order):
            use, d = ud[a]
            out = any(live.get(s, False) for s in succ[a])
            v = use or (out and not d)
            if v != live[a]: live[a] = v; changed = True
    return live.get(f.entry, False)


def main():
    entries = {int(l, 16) for l in open(sys.argv[1]) if l.strip()}
    funcs, purge, this = analyse(entries)
    with open(sys.argv[2], 'w') as o:
        for e in sorted(funcs):
            p = purge[e]
            cv = '__thiscall' if this[e] else ('__stdcall' if p else '__cdecl')
            o.write('%08x %s %d\n' % (e, cv, p if p is not None and (p or this[e]) else -1 if not p else p))
    n = sum(this.values())
    print('%d functions: %d methods, %d stdcall, %d cdecl' % (len(funcs), n, sum(1 for e in funcs if not this[e] and purge[e]),
                                                             sum(1 for e in funcs if not this[e] and not purge[e])))


if __name__ == '__main__':
    main()
