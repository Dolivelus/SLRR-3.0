#!/usr/bin/env python3
"""A small symbolic decompiler for the engine's MSVC x86/x87 code.

  sym87.py START END [names.txt]

Splits [START, END) into basic blocks and executes each one symbolically:
integer registers and the x87 stack hold expressions, stores to memory are
printed as assignments, compares and conditional jumps as `if (...) goto`.
The FPU depth at a block's entry is propagated from its predecessors.
Memory operands print as `esi.f1F8` (dword at esi+0x1F8); a names file maps
`0x1f8 stiffness` so they print as `esi.stiffness`.
"""
import sys, re, struct, capstone
from capstone import x86
sys.path.append(__import__('os').path.dirname(__import__('os').path.abspath(__file__)))
from pe import sections

EXE = __import__('os').environ.get('SLRR_EXE','/home/claude/slrr-work/Slrr_GI.exe')
d, BASE, SECS = sections(EXE)

def rd(va, n):
    for name, sva, vsz, raw, rsz in SECS:
        if sva <= va < sva + max(vsz, rsz):
            o = raw + va - sva
            return d[o:o + n]
    return None

def fconst(va, size=4):
    b = rd(va, size)
    if not b or len(b) < size: return None
    v = struct.unpack('<f' if size == 4 else '<d', b)[0]
    return v

NAMES = {}

def fmtf(v):
    if v is None: return '?'
    if v == int(v) and abs(v) < 1e7: return '%d.0' % int(v)
    return '%.9g' % v

def paren(e):
    if re.fullmatch(r'[\w.\[\]$#]+', e) or (e.startswith('(') and e.endswith(')') and balanced(e[1:-1])):
        return e
    return '(' + e + ')'

def balanced(s):
    n = 0
    for c in s:
        if c == '(': n += 1
        elif c == ')':
            n -= 1
            if n < 0: return False
    return n == 0

class Block:
    def __init__(s, start):
        s.start = start; s.ins = []; s.succ = []; s.depth = None

def main():
    global NAMES
    start = int(sys.argv[1], 16)
    if len(sys.argv) > 3:
        for l in open(sys.argv[3]):
            l = l.split('#')[0].split()
            if len(l) >= 2: NAMES[int(l[0], 16)] = l[1]
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); md.detail = True
    # recursive descent from start, following jumps anywhere (patch detours
    # into .code included), never calls
    insmap = {}
    work = [start]; leaders = {start}
    while work:
        a = work.pop()
        while a not in insmap:
            i = next(md.disasm(rd(a, 16), a), None)
            if i is None: break
            insmap[a] = i
            if i.group(capstone.CS_GRP_RET): break
            if i.group(capstone.CS_GRP_JUMP):
                if i.operands and i.operands[0].type == x86.X86_OP_IMM:
                    t = i.operands[0].imm
                    leaders.add(t)
                    if i.mnemonic == 'jmp':
                        a = t; continue
                    work.append(t)
                    leaders.add(a + i.size)
                else:
                    break   # jump table / indirect
            a += i.size
    blocks = {}
    for L in sorted(leaders):
        if L not in insmap: continue
        bl = Block(L); a = L
        while True:
            i = insmap[a]; bl.ins.append(i)
            nxt = a + i.size
            if i.group(capstone.CS_GRP_RET): break
            if i.group(capstone.CS_GRP_JUMP):
                if i.operands and i.operands[0].type == x86.X86_OP_IMM:
                    bl.succ.append(i.operands[0].imm)
                if i.mnemonic != 'jmp': bl.succ.append(nxt)
                break
            if nxt in leaders or nxt not in insmap:
                if nxt in insmap: bl.succ.append(nxt)
                break
            a = nxt
        blocks[L] = bl
    # merge jump chains: b -> s when s has b as its only predecessor
    changed = True
    while changed:
        changed = False
        preds = {}
        for a0, bl in blocks.items():
            for t in bl.succ: preds.setdefault(t, []).append(a0)
        for a0 in sorted(blocks):
            bl = blocks.get(a0)
            if bl is None or len(bl.succ) != 1: continue
            t = bl.succ[0]
            if t == start or t == a0 or t not in blocks or preds.get(t) != [a0]: continue
            sb = blocks.pop(t)
            if bl.ins[-1].mnemonic == 'jmp': bl.ins.pop()
            bl.ins.extend(sb.ins); bl.succ = sb.succ
            changed = True
            break
    order = sorted(blocks)
    # propagate fpu depth
    blocks[start].depth = (0, 0)
    work = [start]
    outs = {}
    while work:
        a = work.pop()
        b = blocks[a]
        dep = run_block(b, b.depth, quiet=True)[:2]
        for s in b.succ:
            if s in blocks and blocks[s].depth is None:
                blocks[s].depth = dep; work.append(s)
    preds = {a: [p for p in order if a in blocks[p].succ] for a in order}
    exits = {}
    for a in order:
        b = blocks[a]
        pp = preds[a]
        entry = None
        if pp and all(p in exits for p in pp):
            sts = [exits[p][2] for p in pp]
            if all(x == sts[0] for x in sts):
                entry = (list(sts[0]), dict(exits[pp[0]][3]) if len(pp) == 1 else {})
        print('\nL_%x:   ; fpu,esp %s  from %s' % (a, b.depth, ' '.join('%x' % p for p in pp)))
        if entry and entry[0]:
            print('    ; in: ' + ' | '.join('st%d=%s' % (len(entry[0]) - 1 - j, entry[0][j]) for j in range(len(entry[0]))))
        exits[a] = run_block(b, b.depth if b.depth is not None else (0, 0), quiet=False, entry=entry)

def regname(r):
    return CS.reg_name(r)

CS = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)

TMPN = [0]
import os
TRACE = os.environ.get('SYM_TRACE')
def run_block(b, depth, quiet, entry=None):
    out = []
    depth, espo = depth
    ESP = [espo]
    R = {}            # reg -> expr (only when changed in block)
    st = ['st%d' % k for k in range(depth)]   # st[-1] is top
    changed = set()
    if entry:
        if len(entry[0]) == depth[0] if isinstance(depth, tuple) else len(entry[0]) == depth: pass
        st = list(entry[0]); R = dict(entry[1])
    under = [0]
    flags = [None]    # ('fcmp', a, b) | ('icmp', a, b) | ('test', a, b)
    fsw = [None]
    ahtest = [None]
    pushes = []
    tmpn = TMPN

    def reg(r):
        n = regname(r)
        sub = {'ax': 'eax', 'al': 'eax', 'ah': 'eax', 'cx': 'ecx', 'cl': 'ecx', 'dx': 'edx', 'dl': 'edx', 'bl': 'ebx', 'bx': 'ebx'}
        full = sub.get(n, n)
        e = R.get(full, full)
        if n in ('al', 'cl', 'dl', 'bl'): return '(%s & 0xff)' % e if e != full else n
        return e

    def setreg(r, e):
        n = regname(r)
        if len(e) > 70 and not quiet:
            tmpn[0] += 1
            t = 't%d' % tmpn[0]
            emit('%s = %s;' % (t, e)); e = t
        full = {'ax': 'eax', 'al': 'eax', 'cx': 'ecx', 'cl': 'ecx', 'dx': 'edx', 'dl': 'edx', 'bl': 'ebx'}.get(n, n)
        R[full] = e; changed.add(full)

    def memexpr(op, size=4):
        m = op.mem
        if m.base == 0 and m.index == 0:
            return 'G_%x' % (m.disp & 0xffffffff)
        bn = regname(m.base) if m.base else None
        if bn in ('esp',):
            o = ESP[0] + m.disp
            return ('arg%d' % ((o - 4) // 4)) if o >= 4 else ('ret_addr' if o == 0 else 'v%x' % -o)
        if bn == 'ebp':
            return ('loc_%x' % (-m.disp)) if m.disp < 0 else 'arg_%x' % m.disp
        base = reg(m.base) if m.base else None
        disp = m.disp
        nm = NAMES.get(disp & 0xffffffff, 'f%X' % (disp & 0xffffffff) if disp >= 0 else 'fm%X' % -disp)
        if m.index:
            idx = reg(m.index)
            if m.scale != 1: idx = '%s*%d' % (paren(idx), m.scale)
            return '%s[%s].%s' % (paren(base) if base else '', idx, nm)
        return '%s.%s' % (paren(base), nm)

    def fval(op, size):
        if op.type == x86.X86_OP_MEM:
            m = op.mem
            if m.base == 0 and m.index == 0:
                v = fconst(m.disp & 0xffffffff, size)
                return fmtf(v)
            e = memexpr(op)
            return e if size == 4 else ('(double)' + e)
        return None

    def opv(op):
        if op.type == x86.X86_OP_REG: return reg(op.reg)
        if op.type == x86.X86_OP_IMM:
            v = op.imm & 0xffffffff
            return hex(v) if v > 9 else str(v)
        return memexpr(op)

    def emit(s):
        if not quiet: out.append('    ' + simp(s))

    def top():
        if not st:
            under[0] += 1
            return 'stIN%d' % under[0]
        return st[-1]

    def pop():
        if not st:
            under[0] += 1
            return 'stIN%d' % under[0]
        return st.pop()

    def stk(i):
        # st(i)
        while len(st) <= i:
            under[0] += 1
            st.insert(0, 'stIN%d' % under[0])
        return st[-1 - i]

    def setstk(i, e):
        stk(i)
        st[-1 - i] = e

    lastcall = [None]
    for i in b.ins:
        mn = i.mnemonic; ops = i.operands
        txt = '%s %s' % (mn, i.op_str)
        try:
            if mn in ('fld', 'fild'):
                if ops[0].type == x86.X86_OP_REG:
                    k = ops[0].reg - x86.X86_REG_ST0
                    e = stk(k)
                    if len(e) > 24 and not quiet:
                        tmpn[0] += 1
                        t = 'f%d' % tmpn[0]
                        emit('%s = %s;' % (t, simp(e)))
                        setstk(k, t); e = t
                    st.append(e)
                else:
                    size = ops[0].size
                    if mn == 'fild': st.append('(float)' + memexpr(ops[0]))
                    else: st.append(fval(ops[0], size))
            elif mn == 'fld1': st.append('1.0')
            elif mn == 'fldz': st.append('0.0')
            elif mn == 'fldpi': st.append('PI')
            elif mn == 'fldl2e': st.append('LOG2E')
            elif mn == 'fldln2': st.append('LN2')
            elif mn in ('fst', 'fstp', 'fistp', 'fist'):
                v = top()
                if ops[0].type == x86.X86_OP_REG:
                    k = ops[0].reg - x86.X86_REG_ST0
                    if mn == 'fstp':
                        if k == 0: pop()
                        else:
                            setstk(k, v); pop()
                    else: setstk(k, v)
                else:
                    tgt = memexpr(ops[0])
                    if mn.startswith('fist'): v = '(int)' + paren(v)
                    emit('%s = %s;' % (tgt, v))
                    if mn in ('fstp', 'fistp'): pop()
            elif mn in ('fadd', 'fsub', 'fmul', 'fdiv', 'fsubr', 'fdivr', 'faddp', 'fsubp', 'fmulp', 'fdivp', 'fsubrp', 'fdivrp', 'fiadd', 'fimul', 'fisub', 'fidiv'):
                base = mn.rstrip('p') if mn not in ('fsubrp', 'fdivrp') else mn[:-1]
                popit = mn.endswith('p') and mn not in ('fsub', 'fdiv')
                if mn in ('fsubrp',): base = 'fsubr'
                if mn in ('fdivrp',): base = 'fdivr'
                opc = {'fadd': '+', 'fsub': '-', 'fmul': '*', 'fdiv': '/', 'fsubr': '-r', 'fdivr': '/r', 'fiadd': '+', 'fimul': '*', 'fisub': '-', 'fidiv': '/'}[base]
                def comb(a, bb):
                    if opc.endswith('r'): a, bb = bb, a
                    o = opc[0]
                    return '%s %s %s' % (paren(a) if o in '*/' else a, o, paren(bb) if o in '-*/' else bb)
                if len(ops) == 1 and ops[0].type == x86.X86_OP_MEM:
                    src = fval(ops[0], ops[0].size) if not mn.startswith('fi') else '(float)' + memexpr(ops[0])
                    st[-1:] = [comb(top(), src)] if st else [comb(top(), src)]
                elif len(ops) == 2:
                    a = ops[0].reg - x86.X86_REG_ST0; bb = ops[1].reg - x86.X86_REG_ST0
                    res = comb(stk(a), stk(bb))
                    setstk(a, res)
                    if popit: pop()
                elif len(ops) == 1:
                    a = ops[0].reg - x86.X86_REG_ST0
                    if popit:
                        res = comb(stk(a), stk(0)); setstk(a, res); pop()
                    else:
                        res = comb(stk(0), stk(a)); setstk(0, res)
                else:
                    res = comb(stk(1), stk(0)); setstk(1, res); pop()
            elif mn == 'fchs': st[-1] = '-' + paren(top())
            elif mn == 'fabs': st[-1] = 'fabs(%s)' % top()
            elif mn == 'fsqrt': st[-1] = 'sqrt(%s)' % top()
            elif mn == 'fsin': st[-1] = 'sin(%s)' % top()
            elif mn == 'fcos': st[-1] = 'cos(%s)' % top()
            elif mn == 'fsincos':
                v = top(); st[-1] = 'sin(%s)' % v; st.append('cos(%s)' % v)
            elif mn == 'fpatan':
                x = stk(0); y = stk(1); pop(); st[-1] = 'atan2(%s, %s)' % (y, x)
            elif mn == 'fptan':
                st[-1] = 'tan(%s)' % top(); st.append('1.0')
            elif mn == 'frndint': st[-1] = 'rint(%s)' % top()
            elif mn == 'fscale': st[-1] = 'ldexp(%s, %s)' % (stk(0), stk(1))
            elif mn == 'f2xm1': st[-1] = '(exp2(%s) - 1)' % top()
            elif mn == 'fyl2x':
                x = stk(0); y = stk(1); pop(); st[-1] = '%s * log2(%s)' % (paren(y), x)
            elif mn == 'fxch':
                k = ops[-1].reg - x86.X86_REG_ST0 if ops else 1
                a = stk(0); bb = stk(k); setstk(0, bb); setstk(k, a)
            elif mn in ('fcom', 'fcomp', 'fcompp', 'fucom', 'fucomp', 'fucompp', 'ficom', 'ficomp'):
                a = top()
                if ops and ops[0].type == x86.X86_OP_MEM:
                    bb = fval(ops[0], ops[0].size) if not mn.startswith('fi') else memexpr(ops[0])
                elif ops:
                    bb = stk(ops[0].reg - x86.X86_REG_ST0)
                else:
                    bb = stk(1)
                fsw[0] = (a, bb)
                if mn.endswith('pp'): pop(); pop()
                elif mn.endswith('p'): pop()
            elif mn == 'ftst':
                fsw[0] = (top(), '0.0')
            elif mn == 'fnstsw':
                pass
            elif mn == 'test' and ops[0].type == x86.X86_OP_REG and regname(ops[0].reg) == 'ah' and fsw[0]:
                mask = ops[1].imm
                a, bb = fsw[0]
                cond = {0x01: '%s < %s', 0x40: '%s == %s', 0x41: '%s <= %s', 0x05: '%s < %s', 0x45: '%s <= %s', 0x44: '%s == %s', 0x04: 'unordered(%s,%s)'}.get(mask, 'fswtest(%s,%s,' + hex(mask) + ')')
                flags[0] = ('ahmask', cond % (a, bb))
            elif mn == 'sahf' and fsw[0]:
                flags[0] = ('sahf', fsw[0])
            elif mn in ('fstsw',): pass
            elif mn == 'and' and ops[0].type == x86.X86_OP_REG and regname(ops[0].reg) == 'ah' and fsw[0]:
                mask = ops[1].imm
                a, bb = fsw[0]
                flags[0] = ('ahand', mask, a, bb)
            elif mn == 'cmp' and ops[0].type == x86.X86_OP_REG and regname(ops[0].reg) == 'ah' and flags[0] and flags[0][0] == 'ahand':
                _, mask, a, bb = flags[0]
                val = ops[1].imm
                flags[0] = ('ahcmp', mask, val, a, bb)
            elif mn.startswith('j') and mn != 'jmp':
                tgt = ops[0].imm
                c = cond_of(mn, flags[0])
                emit('if (%s) goto L_%x;' % (c, tgt))
            elif mn == 'jmp':
                if ops[0].type == x86.X86_OP_IMM: emit('goto L_%x;' % ops[0].imm)
                else: emit('goto *%s;' % opv(ops[0]))
            elif mn in ('cmp', 'test'):
                flags[0] = ('i' + mn, opv(ops[0]), opv(ops[1]))
            elif mn == 'mov' or mn == 'movsx' or mn == 'movzx':
                src = opv(ops[1])
                if ops[0].type == x86.X86_OP_REG: setreg(ops[0].reg, src)
                else: emit('%s = %s;' % (memexpr(ops[0]), src))
            elif mn == 'lea':
                m = ops[1].mem
                parts = []
                if m.base: parts.append(reg(m.base))
                if m.index: parts.append('%s*%d' % (reg(m.index), m.scale) if m.scale != 1 else reg(m.index))
                if m.disp: parts.append(hex(m.disp) if m.disp > 0 else '-' + hex(-m.disp))
                if m.base and regname(m.base) == 'ebp' and not m.index:
                    setreg(ops[0].reg, '&loc_%x' % -m.disp if m.disp < 0 else '&arg_%x' % m.disp)
                elif m.base and regname(m.base) == 'esp' and not m.index:
                    o = ESP[0] + m.disp
                    setreg(ops[0].reg, ('&arg%d' % ((o - 4) // 4)) if o >= 4 else '&v%x' % -o)
                else:
                    setreg(ops[0].reg, ' + '.join(parts).replace('+ -', '- ') if parts else '0')
            elif mn in ('add', 'sub', 'imul', 'and', 'or', 'xor', 'shl', 'shr', 'sar') and len(ops) == 2:
                o = {'add': '+', 'sub': '-', 'imul': '*', 'and': '&', 'or': '|', 'xor': '^', 'shl': '<<', 'shr': '>>', 'sar': '>>'}[mn]
                if mn == 'xor' and ops[0].type == x86.X86_OP_REG and ops[1].type == x86.X86_OP_REG and ops[0].reg == ops[1].reg:
                    setreg(ops[0].reg, '0')
                elif ops[0].type == x86.X86_OP_REG:
                    if regname(ops[0].reg) == 'esp':
                        if ops[1].type == x86.X86_OP_IMM: ESP[0] += ops[1].imm if mn == 'add' else -ops[1].imm if mn == 'sub' else 0
                    else: setreg(ops[0].reg, '%s %s %s' % (paren(reg(ops[0].reg)), o, paren(opv(ops[1]))))
                else:
                    t = memexpr(ops[0]); emit('%s %s= %s;' % (t, o, opv(ops[1])))
                flags[0] = ('arith', opv(ops[0]))
            elif mn in ('inc', 'dec', 'neg', 'not'):
                o = {'inc': '%s + 1', 'dec': '%s - 1', 'neg': '-%s', 'not': '~%s'}[mn]
                if ops[0].type == x86.X86_OP_REG: setreg(ops[0].reg, o % paren(reg(ops[0].reg)))
                else: emit('%s = %s;' % (memexpr(ops[0]), o % memexpr(ops[0])))
                flags[0] = ('arith', opv(ops[0]))
            elif mn == 'push':
                pushes.append(opv(ops[0])); ESP[0] -= 4
            elif mn == 'pop':
                if pushes: pushes.pop()
                ESP[0] += 4
                if regname(ops[0].reg) in ('esi','edi','ebx','ebp'): R.pop(regname(ops[0].reg), None)
                else: setreg(ops[0].reg, 'popped')
            elif mn == 'call':
                tgt = i.op_str
                args = ', '.join(reversed(pushes))
                th = R.get('ecx', 'ecx')
                emit('call %s(this=%s; %s)   ; st depth %d' % (tgt, th, args, len(st)))
                pushes.clear()
                R['eax'] = 'ret_%s' % tgt.replace(' ', '')
                lastcall[0] = tgt
            elif mn in ('ret',):
                emit('return eax=%s st=%s;' % (reg(x86.X86_REG_EAX), st[-1] if st else '-'))
            elif mn in ('nop', 'int3'): pass
            elif mn == 'fstp' or mn == 'ffree' or mn == 'fincstp' or mn == 'fdecstp': pass
            elif mn == 'cdq': R['edx'] = 'sign(%s)' % reg(x86.X86_REG_EAX)
            elif mn in ('fnstcw', 'fldcw', 'fwait', 'wait'): pass
            elif mn.startswith('set'):
                setreg(ops[0].reg, 'cond(%s,%s)' % (mn, flags[0]))
            elif mn in ('rep stosd', 'rep movsd', 'movsd', 'stosd'):
                emit('/* %s */' % txt)
            else:
                emit('/* ?? %s */' % txt)
        except Exception as ex:
            emit('/* !! %s : %s */' % (txt, ex))
        if TRACE and not quiet: out.append('      #%x %-28s %s' % (i.address, txt, ' | '.join(st[::-1])))
    # register state at exit
    for k, v in R.items():
        if v != k and k not in ('esp',) and k in changed: emit('%s := %s' % (k, v))
    if st and not quiet:
        emit('[fpu out] ' + ' | '.join('st%d=%s' % (len(st) - 1 - j, st[j]) for j in range(len(st))))
    if not quiet: print('\n'.join(out))
    return (len(st), ESP[0], list(st), dict(R))

EXPPAT = re.compile(r'ldexp\(\(exp2\(rint\((.+?) \* LOG2E\) - \(\1 \* LOG2E\)\) - 1\) \+ 1\.0, \1 \* LOG2E\)')
def simp(s):
    for _ in range(4):
        s2 = EXPPAT.sub(lambda m: 'exp(%s)' % m.group(1), s)
        s2 = s2.replace(' * 1.0)', ')').replace('atan2(', 'atan2(')
        s2 = re.sub(r'atan2\(([^,()]+(?:\([^()]*\))*[^,()]*), 1\.0\)', r'atan(\1)', s2)
        if s2 == s: break
        s = s2
    return s

def cond_of(mn, f):
    if f is None: return mn + '?'
    if f[0] == 'ahmask':
        c = f[1]
        if mn in ('je', 'jz'): return '!(%s)' % c
        if mn in ('jne', 'jnz'): return c
        if mn == 'jp': return '!(%s)' % c   # MSVC 'test ah,x; jp' = none set
        if mn == 'jnp': return c
        return mn + ' ' + c
    if f[0] == 'ahcmp':
        _, mask, val, a, bb = f
        # and ah,0x41; cmp ah,1  -> C0 set, C3 clear: a < b
        d = {(0x41, 0x01): '%s < %s', (0x41, 0x40): '%s == %s', (0x41, 0x00): '%s > %s', (0x05, 0x00): '%s >= %s', (0x45, 0x40): '%s == %s', (0x45, 0x01): '%s < %s', (0x45, 0x00): '%s > %s'}
        c = d.get((mask, val), 'fsw(%s,%s)&' + hex(mask) + '==' + hex(val)) % (a, bb)
        if mn in ('je', 'jz'): return c
        if mn in ('jne', 'jnz'): return '!(%s)' % c
        return mn + ' ' + c
    if f[0] == 'sahf':
        a, bb = f[1]
        return {'jb': '%s < %s', 'jae': '%s >= %s', 'je': '%s == %s', 'jne': '%s != %s', 'jbe': '%s <= %s', 'ja': '%s > %s'}.get(mn, mn + ' %s ? %s') % (a, bb)
    if f[0] in ('icmp', 'itest'):
        a, bb = f[1], f[2]
        if f[0] == 'itest':
            e = a if a == bb else '%s & %s' % (paren(a), paren(bb))
            return {'je': '!(%s)', 'jz': '!(%s)', 'jne': '%s', 'jnz': '%s', 'js': '(%s) < 0', 'jns': '(%s) >= 0', 'jle': '(%s) <= 0', 'jg': '(%s) > 0'}.get(mn, mn + ' %s') % e
        ops = {'je': '==', 'jz': '==', 'jne': '!=', 'jnz': '!=', 'jl': '<', 'jge': '>=', 'jle': '<=', 'jg': '>', 'jb': '<u', 'jae': '>=u', 'jbe': '<=u', 'ja': '>u'}
        return '%s %s %s' % (a, ops.get(mn, mn), bb)
    if f[0] == 'arith':
        return {'je': '(%s) == 0', 'jne': '(%s) != 0', 'jz': '(%s) == 0', 'jnz': '(%s) != 0', 'jl': '(%s) < 0', 'jge': '(%s) >= 0', 'jle': '(%s) <= 0', 'jg': '(%s) > 0', 'js': '(%s) < 0', 'jns': '(%s) >= 0'}.get(mn, mn + ' %s') % f[1]
    return '%s %s' % (mn, f)

if __name__ == '__main__':
    main()
