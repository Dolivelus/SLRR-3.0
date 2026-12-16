#!/usr/bin/env python3
"""Static translator: engine x86/x87 functions -> C++ on the x86rt machine.

  lift.py OUT.cpp --entry A,B,... [--hook A=name,...] [--stop A,B,...] [--vt A,B]

Every function reachable by direct calls from the entries is translated,
except the ones listed as hooks (calls go to a host-side C++ function
`h_name(M&)`) or stops (calls go to `x86::stub(m, addr)`, which reports them).
Control flow is found by recursive descent from each function's entry and may
leave .text (the patch section .code is followed). Indirect calls go through
M::icall, which dispatches on the address; --vt adds vtable-only functions to
the translated set.
"""
import sys, struct, re, argparse, os
import capstone
from capstone import x86 as X
sys.path.append(os.path.dirname(os.path.abspath(__file__)))
from pe import sections

EXE = os.environ.get('SLRR_EXE', '/home/claude/slrr-work/Slrr_GI.exe')
D, BASE, SECS = sections(EXE)

def rd(va, n):
    for name, sva, vsz, raw, rsz in SECS:
        if sva <= va < sva + max(vsz, rsz):
            o = raw + va - sva
            return D[o:o + n]
    return None

def in_code(va):
    for name, sva, vsz, raw, rsz in SECS:
        if name in ('.text', '.code') and sva <= va < sva + max(vsz, rsz): return True
    return False

MD = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32); MD.detail = True
CS = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
def rn(r): return CS.reg_name(r)

def dis1(a):
    b = rd(a, 16)
    return next(MD.disasm(b, a), None) if b else None

class Func:
    def __init__(s, entry):
        s.entry = entry; s.ins = {}; s.labels = set(); s.calls = set(); s.icalls = 0
        s.tails = set(); s.jtabs = {}; s.undecodable = set()

def jump_table(ins, f):
    """jmp dword ptr [reg*4 + table]: the table's targets."""
    op = ins.operands[0]
    if op.type != X.X86_OP_MEM or op.mem.scale != 4 or op.mem.base != 0: return None
    tab = op.mem.disp & 0xffffffff
    # bound from a preceding `cmp reg, N; ja`
    n = None
    out = []
    k = 0
    while True:
        b = rd(tab + 4 * k, 4)
        if not b: break
        t = struct.unpack('<I', b)[0]
        if not in_code(t): break
        if n is not None and k > n: break
        out.append(t); k += 1
        if k > 512: break
    return tab, out

def discover(entry, entries):
    f = Func(entry)
    work = [entry]; f.labels.add(entry)
    while work:
        a = work.pop()
        while a not in f.ins:
            i = dis1(a)
            if i is None:
                f.undecodable.add(a)   # traps at run time if ever reached
                break
            f.ins[a] = i
            m = i.mnemonic
            if m == 'call':
                if i.operands[0].type == X.X86_OP_IMM: f.calls.add(i.operands[0].imm & 0xffffffff)
                else: f.icalls += 1
            if m in ('ret', 'retn'): break
            if m == 'jmp':
                op = i.operands[0]
                if op.type == X.X86_OP_IMM:
                    t = op.imm & 0xffffffff
                    if t in entries and t != entry:
                        f.tails.add(t); break        # tail call
                    f.labels.add(t); a = t; continue
                if op.type == X.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0 and (op.mem.disp & 0xffffffff) in IMPORTS:
                    break   # import thunk: tail call into the Win32 layer
                jt = jump_table(i, f)
                if jt is None:
                    f.jtabs[a] = None   # unknown indirect jump: traps at run time
                    break
                f.jtabs[a] = jt
                for t in jt[1]:
                    f.labels.add(t); work.append(t)
                break
            if m.startswith('j') or m.startswith('loop'):
                t = i.operands[0].imm & 0xffffffff
                f.labels.add(t); work.append(t)
            a += i.size
    return f

# ---------------------------------------------------------------- operands
REG32 = ('eax', 'ebx', 'ecx', 'edx', 'esi', 'edi', 'ebp', 'esp')
R16 = {'ax': 'eax', 'bx': 'ebx', 'cx': 'ecx', 'dx': 'edx', 'si': 'esi', 'di': 'edi', 'bp': 'ebp', 'sp': 'esp'}
R8L = {'al': 'eax', 'bl': 'ebx', 'cl': 'ecx', 'dl': 'edx'}
R8H = {'ah': 'eax', 'bh': 'ebx', 'ch': 'ecx', 'dh': 'edx'}
SEGS = {'cs': 0x23, 'ds': 0x2b, 'es': 0x2b, 'ss': 0x2b, 'fs': 0x53, 'gs': 0x2b}

def addr(op):
    m = op.mem
    parts = []
    if m.segment == X.X86_REG_FS: parts.append('m.fsbase')
    for r_ in (m.base, m.index):
        if r_ and rn(r_) not in REG32: raise Exception('16-bit addressing')
    if m.base: parts.append('m.' + rn(m.base))
    if m.index:
        parts.append('m.%s*%du' % (rn(m.index), m.scale) if m.scale != 1 else 'm.' + rn(m.index))
    d = m.disp & 0xffffffff
    if d or not parts: parts.append('0x%xu' % d)
    return '(uint32_t)(' + ' + '.join(parts) + ')'

def rv(op, size=None):
    """C expression for an integer operand's value (uint32_t)."""
    if op.type == X.X86_OP_REG:
        r = rn(op.reg)
        if r in REG32: return 'm.' + r
        if r in R16: return '(m.%s & 0xffffu)' % R16[r]
        if r in R8L: return '(m.%s & 0xffu)' % R8L[r]
        if r in R8H: return '((m.%s >> 8) & 0xffu)' % R8H[r]
        if r in SEGS: return '0x%xu' % SEGS[r]
        raise Exception('reg ' + r)
    if op.type == X.X86_OP_IMM:
        sz = size or op.size
        v = op.imm & ((1 << (8 * sz)) - 1) if sz < 4 else op.imm & 0xffffffff
        return '0x%xu' % v
    sz = op.size
    a = addr(op)
    return {4: 'm.r32(%s)' % a, 2: 'm.r16(%s)' % a, 1: 'm.r8(%s)' % a}[sz]

def wv(op, v):
    if op.type == X.X86_OP_REG:
        r = rn(op.reg)
        if r in REG32: return 'm.%s = %s;' % (r, v)
        if r in R16: return 'x86::M::setlo16(m.%s, %s);' % (R16[r], v)
        if r in R8L: return 'x86::M::setlo8(m.%s, %s);' % (R8L[r], v)
        if r in R8H: return 'x86::M::sethi8(m.%s, %s);' % (R8H[r], v)
        if r in SEGS: return '(void)(%s);' % v
        raise Exception('reg ' + r)
    a = addr(op)
    return {4: 'm.w32(%s, %s);' % (a, v), 2: 'm.w16(%s, %s);' % (a, v), 1: 'm.w8(%s, %s);' % (a, v)}[op.size]

def fsrc(op):
    if op.type == X.X86_OP_REG: return 'm.ST(%d)' % (op.reg - X.X86_REG_ST0)
    m = op.mem
    if m.base == 0 and m.index == 0:
        a = m.disp & 0xffffffff
        # constants in read-only data are inlined
        for name, sva, vsz, raw, rsz in SECS:
            if name == '.rdata' and sva <= a < sva + vsz:
                b = rd(a, op.size)
                if op.size == 4:
                    return '(double)x86f(0x%08xu)' % struct.unpack('<I', b)[0]
                if op.size == 8:
                    return 'x86d(0x%016xull)' % struct.unpack('<Q', b)[0]
    a = addr(op)
    return {4: '(double)m.rf(%s)' % a, 8: 'm.rd(%s)' % a, 10: '(double)m.r80(%s)' % a}[op.size]

def sti(op): return op.reg - X.X86_REG_ST0

COND = {'je': 'm.c_e()', 'jne': '!m.c_e()', 'jb': 'm.c_b()', 'jae': '!m.c_b()', 'jbe': 'm.c_be()', 'ja': '!m.c_be()',
        'jl': 'm.c_l()', 'jge': '!m.c_l()', 'jle': 'm.c_le()', 'jg': '!m.c_le()', 'js': 'm.c_s()', 'jns': '!m.c_s()',
        'jp': 'm.c_p()', 'jnp': '!m.c_p()', 'jo': 'm.c_o()', 'jno': '!m.c_o()'}

def fname(a): return 'f_%x' % a

# names and comments from the IDA database of the original executable (tools/ida/);
# they only annotate the output
def _ida(fn):
    d = {}
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'ida', fn)
    if os.path.exists(path) and not os.environ.get('LIFT_NO_IDA'):
        for line in open(path, encoding='utf-8', errors='replace'):
            a, _, t = line.rstrip('\n').partition(' ')
            t = ''.join(c if 32 <= ord(c) < 127 else '?' for c in t).lstrip('; ').rstrip(' \\')
            if t: d[int(a, 16)] = t
    return d
IDA_NAMES = _ida('names.txt')
IDA_NOTES = _ida('comments.txt')
IMPORTS = {}
_ip = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'imports_gi.txt')
if os.path.exists(_ip):
    for _l in open(_ip):
        _a, _d, _n = _l.split()
        IMPORTS[int(_a, 16)] = (_d, _n)
UNHANDLED = set()

TRACES = set()
# Instructions translated as nothing: fixes to the original's behaviour, listed with
# their reason in tools/lift_nops.txt (read here, like lift_patches.txt); --nop adds more.
NOPS = set()
_np = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lift_nops.txt')
if os.path.exists(_np):
    for _l in open(_np):
        _l = _l.split('#')[0].split()
        if _l: NOPS.add(int(_l[0], 16))

# Dead flags: x86 code sets the flags on nearly every arithmetic instruction
# and reads them rarely. An instruction's flags are dead when, before
# anything could read them, a later instruction in the same straight run
# sets all of them again. Only plain runs count: no label (a jump target)
# in between, no branch, call or return, and every instruction between is
# one known to leave the flags alone. inc/dec keep CF, so they read it.
# Calls and returns end the flags' life too: no compiled code reads flags
# across either.
FLAG_WRITERS = {'add', 'sub', 'cmp', 'and', 'or', 'xor', 'test', 'neg'}
FLAG_NEUTRAL = {'mov', 'movzx', 'movsx', 'lea', 'push', 'pop', 'nop', 'cdq', 'cwde', 'cbw', 'xchg', 'not',
                'fld', 'fild', 'fst', 'fstp', 'fist', 'fistp', 'fadd', 'faddp', 'fsub', 'fsubp', 'fsubr', 'fsubrp',
                'fmul', 'fmulp', 'fdiv', 'fdivp', 'fdivr', 'fdivrp', 'fiadd', 'fisub', 'fimul', 'fidiv', 'fxch',
                'fchs', 'fabs', 'fld1', 'fldz', 'fsqrt', 'fnstsw'}
SETF_RE = re.compile(r'm\.setf\([^;]*\);')
DEADSTAT = [0, 0]
def deadflags(f, order, falls):
    dead = set()
    if NO_DEADFLAGS: return dead
    for k, a in enumerate(order):
        i = f.ins[a]
        if i.mnemonic not in FLAG_WRITERS: continue
        DEADSTAT[1] += 1
        prev = a
        for b in order[k + 1:]:
            if b != prev + f.ins[prev].size or prev in falls or b in f.labels: break
            j = f.ins[b]
            if j.mnemonic in FLAG_WRITERS:
                # 'test'/'cmp' etc. read nothing; a writer that also reads (none here) would stop us
                if any(op.type == capstone.x86.X86_OP_MEM and op.mem.segment != 0 for op in j.operands): break
                dead.add(a); break
            if j.mnemonic in ('ret', 'retn', 'call'):
                # compiled code never reads flags across a call or a return
                dead.add(a); break
            if j.mnemonic not in FLAG_NEUTRAL: break
            prev = b
    return dead
NO_DEADFLAGS = bool(os.environ.get('LIFT_NO_DEADFLAGS'))

# Registers and flags in locals (see X86_LOCALS in x86rt.h): every m.eax in
# a function becomes the local eax, the flags a local x86::Flags F, and both
# are handed to the machine around what looks at it: calls (registers; the
# flags too for a tail jump, whose target may still read them), returns, and
# helpers that work on the machine (string instructions, pushf/popf, ...),
# All registers are taken back after a call: the CRT's __SEH_epilog restores
# the caller's ebx/esi/edi from the stack and returns to a function that
# returns at once, so callee-saved registers do change across that call.
# which run on the machine as before between a full hand-over and back.
NO_LOCALREGS = bool(os.environ.get('LIFT_NO_LOCALREGS'))
REG_RE = re.compile(r'\bm\.(eax|ecx|edx|ebx|esp|ebp|esi|edi)\b')
CALL_RE = re.compile(r'((?:f_[0-9a-f]+|h_\w+)\(m\);|x86stub\(m, 0x[0-9a-f]+u\);|x86::import\(m, 0x[0-9a-f]+u, "[^"]*"\);'
                     r'|m\.icall\(t_\);|m\.ijump\(t_\);|x86::traceHit\(m, 0x[0-9a-f]+u\);|x86::patchHit\(m, 0x[0-9a-f]+u\);)')
# Instructions the host runs code in front of (x86::patchHit, src/steering.cpp), with the
# machine's registers as they are there: tools/lift_patches.txt, one address and why per line.
PATCHES = set()
_pp = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lift_patches.txt')
if os.path.exists(_pp):
    for _l in open(_pp):
        _l = _l.split('#')[0].split()
        if _l: PATCHES.add(int(_l[0], 16))
HELPER_RE = re.compile(r'\bm\.(rep\w*|movs\w*|stos\w*|lods\w*|scas\w*|cmps\w*|sahf|lahf|eflags|seteflags|fcomi)\(')
LEFT_RE = re.compile(r'\bm\.(eax|ecx|edx|ebx|esp|ebp|esi|edi|setf|setfc|c_\w+|cf|zf|sf|of|pf|fop|rawf|fa|fb|fr|fsz|cfk|push|pop)\b')
def localize(code, mnem):
    if HELPER_RE.search(code):
        if 'goto' in code or 'return' in code: raise Exception('helper line with control flow: ' + code)
        return 'X86_SOF; %s X86_SIF;' % code
    c = REG_RE.sub(r'\1', code)
    c = c.replace('m.push(', 'x86::pushL(m, MEM, esp, ').replace('m.pop()', 'x86::popL(MEM, esp)')
    for a_, b_ in (('m.r32(', 'x86::rd32(MEM, '), ('m.r16(', 'x86::rd16(MEM, '), ('m.r8(', 'x86::rd8(MEM, '), ('m.rf(', 'x86::rdf(MEM, '),
                   ('m.rd(', 'x86::rdd(MEM, '), ('m.w32(', 'x86::wr32(m, MEM, '), ('m.w16(', 'x86::wr16(m, MEM, '), ('m.w8(', 'x86::wr8(m, MEM, '),
                   ('m.wf(', 'x86::wrf(m, MEM, '), ('m.wd(', 'x86::wrd(m, MEM, '), ('m.p(', '(MEM + ')):
        c = c.replace(a_, b_)
    c = c.replace('m.setf(', 'F.setf(').replace('m.setfc(', 'F.setfc(').replace('m.cf()', 'F.cf()')
    c = re.sub(r'\bm\.(c_\w+)\(', r'F.\1(', c)
    c = c.replace('m.fop', 'F.fop').replace('m.rawf', 'F.rawf')
    tail = mnem.startswith('j')
    c = CALL_RE.sub(lambda mo: ('X86_SOF; %s X86_SIF;' if tail else 'X86_SO; %s X86_SI;') % mo.group(1), c)
    c = c.replace('return;', '{ X86_SO; return; }')
    if LEFT_RE.search(c): raise Exception('machine state left in: ' + c)
    return c

def translate(f, known, hooks, stops):
    order = sorted(f.ins)
    # fall-through into a non-adjacent address becomes an explicit goto
    falls = {}
    for k, a in enumerate(order):
        i = f.ins[a]
        nxt = a + i.size
        ends = i.mnemonic in ('ret', 'retn', 'jmp')
        if not ends and (k + 1 >= len(order) or order[k + 1] != nxt):
            falls[a] = nxt
            if nxt in f.ins: f.labels.add(nxt)
    dead = deadflags(f, order, falls)
    loc = not NO_LOCALREGS and not any(f.ins[a].mnemonic == 'call' and f.ins[a].operands[0].type == X.X86_OP_IMM
                                       and hooks.get(f.ins[a].operands[0].imm & 0xffffffff) == 'setjmp3' for a in order)
    PC = 'X86_PCL' if loc else 'X86_PC'
    # a function with a native rewrite keeps its translation as t_<addr>; f_<addr> (engine_natives.cpp) goes to the rewrite
    defname = ('t_%x' % f.entry) if f.entry in NATIVES else fname(f.entry)
    out = ['void %s(x86::M& m) {%s' % (defname, '  // IDA: ' + IDA_NAMES[f.entry] if f.entry in IDA_NAMES else '')] + (['    X86_LOCALS;'] if loc else []) + ['    %s(0x%xu);' % (PC, f.entry)]
    if order and order[0] != f.entry:
        # code below the entry (a chunk the compiler placed earlier): start at the entry
        f.labels.add(f.entry)
        out.append('    goto L_%x;' % f.entry)
    for a in order:
        i = f.ins[a]
        if a in f.labels: out.append('L_%x: %s(0x%xu);' % (a, PC, a))
        if a in TRACES: out.append('    ' + (localize('x86::traceHit(m, 0x%xu);' % a, 'nop') if loc else 'x86::traceHit(m, 0x%xu);' % a))
        if a in PATCHES: out.append('    ' + (localize('x86::patchHit(m, 0x%xu);' % a, 'nop') if loc else 'x86::patchHit(m, 0x%xu);' % a))
        try:
            code = gen(i, f, known, hooks, stops)
        except Exception as ex:
            UNHANDLED.add('%s(%s)' % (i.mnemonic, ex))
            code = 'm.bad("untranslatable", 0x%xu);' % a
        if a in dead:
            code = SETF_RE.sub('', code); DEADSTAT[0] += 1
        if loc:
            try: code = localize(code, i.mnemonic)
            except Exception as ex:
                UNHANDLED.add('localize(%s)' % ex); code = 'm.bad("untranslatable", 0x%xu);' % a
        out.append('    ' + code + '  // %x %s %s' % (a, i.mnemonic, i.op_str) + ('  ; ' + IDA_NOTES[a] if a in IDA_NOTES else ''))
        if a in falls:
            nxt = falls[a]
            out.append('    goto L_%x;' % nxt if nxt in f.ins else '    m.bad("falls off", 0x%xu);' % a)
    for a in sorted(f.labels):
        if a not in f.ins:
            out.append('L_%x: m.bad("undecodable", 0x%xu);' % (a, a))
    out.append('}')
    return '\n'.join(out)

# address -> name: f_<addr> goes to the native rewrite h_<name>; the translation is kept as t_<addr> for
# verification. Call sites always call f_<addr>, so adding a rewrite changes only the part holding its
# translation, engine_natives.cpp and the table, not every caller.
NATIVES = {}
def callexpr(t, known, hooks, stops):
    if t in hooks and hooks[t] == 'setjmp3':
        # returns twice: the host setjmp has to live in the caller's frame
        return 'm.esp -= 4; if (setjmp(x86::jmpSlot(m.r32(m.esp + 4))->b) == 0) h_setjmp3(m);'
    if t in hooks: return 'm.esp -= 4; h_%s(m);' % hooks[t]
    if t in known and t not in stops: return 'm.esp -= 4; %s(m);' % fname(t)
    return 'm.esp -= 4; x86stub(m, 0x%xu);' % t

def gen(i, f, known, hooks, stops):
    m = i.mnemonic; ops = i.operands; a = i.address
    if m.startswith('lock '): m = m[5:]
    o = ops
    def setf(kind, A, B, R, sz=32):
        return 'm.setf(x86::%s, %s, %s, %s, %d);' % (kind, A, B, R, sz)
    sz = o[0].size * 8 if o else 32
    if a in NOPS: return ';  // --nop (tools/lift_nops.txt)'
    if m == 'nop' or m == 'fwait' or m == 'wait' or m == 'fnclex' or m == 'cld' and False: return ';'
    if m == 'cld': return 'm.df = false;'
    if m == 'std': return 'm.df = true;'
    if m == 'mov':
        return wv(o[0], rv(o[1], o[0].size))
    if m == 'movzx':
        return wv(o[0], rv(o[1]))
    if m == 'movsx':
        s = o[1].size
        v = rv(o[1])
        return wv(o[0], '(uint32_t)(int32_t)(%s)(%s)' % ({1: 'int8_t', 2: 'int16_t'}[s], v))
    if m == 'lea':
        return wv(o[0], addr(o[1]))
    if m == 'push':
        return 'm.push(%s);' % rv(o[0], 4)
    if m == 'pop':
        return '{ uint32_t v_ = m.pop(); %s }' % wv(o[0], 'v_')
    if m == 'xchg':
        return '{ uint32_t a_ = %s, b_ = %s; %s %s }' % (rv(o[0]), rv(o[1]), wv(o[0], 'b_'), wv(o[1], 'a_'))
    if m in ('add', 'sub', 'cmp'):
        A = rv(o[0]); B = rv(o[1], o[0].size)
        op = '+' if m == 'add' else '-'
        msk = '' if sz == 32 else ' & 0x%xu' % ((1 << sz) - 1)
        r = '{ uint32_t a_ = %s, b_ = %s, r_ = (a_ %s b_)%s; %s' % (A, B, op, msk, setf('F_ADD' if m == 'add' else 'F_SUB', 'a_', 'b_', 'r_', sz))
        if m != 'cmp': r += ' ' + wv(o[0], 'r_')
        return r + ' }'
    if m in ('adc', 'sbb'):
        A = rv(o[0]); B = rv(o[1], o[0].size)
        msk = (1 << sz) - 1
        if m == 'adc':
            return '{ uint32_t a_ = %s, b_ = %s, c_ = m.cf(); uint64_t w_ = (uint64_t)a_ + b_ + c_; uint32_t r_ = (uint32_t)w_ & 0x%xu; m.setfc(x86::F_ADC, a_, b_, r_, (w_ >> %d) & 1, %d); %s }' % (A, B, msk, sz, sz, wv(o[0], 'r_'))
        return '{ uint32_t a_ = %s, b_ = %s, c_ = m.cf(); uint32_t r_ = (a_ - b_ - c_) & 0x%xu; m.setfc(x86::F_SBB, a_, b_, r_, (uint64_t)a_ < (uint64_t)b_ + c_, %d); %s }' % (A, B, msk, sz, wv(o[0], 'r_'))
    if m in ('and', 'or', 'xor', 'test'):
        A = rv(o[0]); B = rv(o[1], o[0].size)
        op = {'and': '&', 'or': '|', 'xor': '^', 'test': '&'}[m]
        if m == 'xor' and o[0].type == X.X86_OP_REG and o[1].type == X.X86_OP_REG and o[0].reg == o[1].reg:
            return '%s %s' % (wv(o[0], '0u'), setf('F_LOGIC', '0u', '0u', '0u', sz))
        r = '{ uint32_t r_ = %s %s %s; %s' % (A, op, B, setf('F_LOGIC', 'r_', '0u', 'r_', sz))
        if m != 'test': r += ' ' + wv(o[0], 'r_')
        return r + ' }'
    if m in ('inc', 'dec'):
        A = rv(o[0]); op = '+' if m == 'inc' else '-'
        msk = '' if sz == 32 else ' & 0x%xu' % ((1 << sz) - 1)
        return '{ uint32_t a_ = %s, r_ = (a_ %s 1u)%s; %s %s }' % (A, op, msk, setf('F_INC' if m == 'inc' else 'F_DEC', 'a_', '1u', 'r_', sz), wv(o[0], 'r_'))
    if m == 'neg':
        msk = '' if sz == 32 else ' & 0x%xu' % ((1 << sz) - 1)
        return '{ uint32_t a_ = %s, r_ = (0u - a_)%s; %s %s }' % (rv(o[0]), msk, setf('F_NEG', 'a_', '0u', 'r_', sz), wv(o[0], 'r_'))
    if m == 'not':
        msk = '' if sz == 32 else ' & 0x%xu' % ((1 << sz) - 1)
        return wv(o[0], '(~%s)%s' % (rv(o[0]), msk))
    if m in ('shl', 'sal', 'shr', 'sar'):
        A = rv(o[0])
        cnt = rv(o[1]) if len(o) > 1 else '1u'
        msk = (1 << sz) - 1
        if m in ('shl', 'sal'): r = '(a_ << n_) & 0x%xu' % msk; k = 'F_SHL'
        elif m == 'shr': r = '(a_ & 0x%xu) >> n_' % msk; k = 'F_SHR'
        else:
            r = '(uint32_t)(((int32_t)(a_ << %d)) >> (%d + n_)) & 0x%xu' % (32 - sz, 32 - sz, msk); k = 'F_SAR'
        return '{ uint32_t a_ = %s, n_ = (%s) & 31u; if (n_) { uint32_t r_ = %s; %s %s } }' % (A, cnt, r, setf(k, 'a_', 'n_', 'r_', sz), wv(o[0], 'r_'))
    if m in ('rol', 'ror'):
        A = rv(o[0]); cnt = rv(o[1]) if len(o) > 1 else '1u'
        msk = (1 << sz) - 1
        if m == 'rol': r = '((a_ << n_) | (a_ >> (%d - n_))) & 0x%xu' % (sz, msk)
        else: r = '((a_ >> n_) | (a_ << (%d - n_))) & 0x%xu' % (sz, msk)
        return '{ uint32_t a_ = %s & 0x%xu, n_ = ((%s) & 31u) %% %du; if (n_) { uint32_t r_ = %s; %s } }' % (A, msk, cnt, sz, r, wv(o[0], 'r_'))
    if m in ('shld', 'shrd'):
        A = rv(o[0]); B = rv(o[1]); cnt = rv(o[2])
        if m == 'shld': r = '(a_ << n_) | (b_ >> (32 - n_))'
        else: r = '(a_ >> n_) | (b_ << (32 - n_))'
        return '{ uint32_t a_ = %s, b_ = %s, n_ = (%s) & 31u; if (n_) { uint32_t r_ = %s; %s %s } }' % (A, B, cnt, r, setf('F_LOGIC', 'r_', '0u', 'r_'), wv(o[0], 'r_'))
    if m == 'imul':
        if len(o) == 1 and o[0].size == 1:
            return '{ int32_t r_ = (int32_t)(int8_t)m.eax * (int8_t)%s; x86::M::setlo16(m.eax, (uint32_t)r_ & 0xffffu); m.setf(x86::F_MUL, 0, r_ != (int8_t)r_, (uint32_t)r_); }' % rv(o[0])
        if len(o) == 1:
            if o[0].size != 4: raise Exception('imul16')
            return '{ int64_t r_ = (int64_t)(int32_t)m.eax * (int32_t)%s; m.eax = (uint32_t)r_; m.edx = (uint32_t)(r_ >> 32); m.setf(x86::F_MUL, 0, r_ != (int32_t)r_, (uint32_t)r_); }' % rv(o[0])
        if len(o) == 2: A, B = rv(o[0]), rv(o[1], 4)
        else: A, B = rv(o[1]), rv(o[2], 4)
        return '{ int64_t r_ = (int64_t)(int32_t)%s * (int32_t)%s; %s m.setf(x86::F_MUL, 0, r_ != (int32_t)r_, (uint32_t)r_); }' % (A, B, wv(o[0], '(uint32_t)r_'))
    if m == 'mul':
        if o[0].size != 4: raise Exception('mul8')
        return '{ uint64_t r_ = (uint64_t)m.eax * %s; m.eax = (uint32_t)r_; m.edx = (uint32_t)(r_ >> 32); m.setf(x86::F_MUL, 0, m.edx != 0, m.eax); }' % rv(o[0])
    if m == 'idiv':
        return '{ int64_t n_ = (int64_t)(((uint64_t)m.edx << 32) | m.eax); int32_t d_ = (int32_t)%s; if (!d_) m.bad("idiv0", 0x%xu); m.eax = (uint32_t)(int32_t)(n_ / d_); m.edx = (uint32_t)(int32_t)(n_ %% d_); }' % (rv(o[0]), a)
    if m == 'div':
        return '{ uint64_t n_ = ((uint64_t)m.edx << 32) | m.eax; uint32_t d_ = %s; if (!d_) m.bad("div0", 0x%xu); m.eax = (uint32_t)(n_ / d_); m.edx = (uint32_t)(n_ %% d_); }' % (rv(o[0]), a)
    if m == 'cdq': return 'm.edx = (m.eax & 0x80000000u) ? 0xffffffffu : 0u;'
    if m == 'cwde': return 'm.eax = (uint32_t)(int32_t)(int16_t)m.eax;'
    if m == 'cbw': return 'x86::M::setlo16(m.eax, (uint32_t)(int16_t)(int8_t)m.eax);'
    if m == 'cwd': return 'x86::M::setlo16(m.edx, (m.eax & 0x8000u) ? 0xffffu : 0u);'
    if m.startswith('set'):
        cc = 'j' + m[3:]
        cc = {'jz': 'je', 'jnz': 'jne', 'jc': 'jb', 'jnc': 'jae', 'jnae': 'jb', 'jnb': 'jae', 'jna': 'jbe', 'jnbe': 'ja', 'jnge': 'jl', 'jnl': 'jge', 'jng': 'jle', 'jnle': 'jg', 'jpe': 'jp', 'jpo': 'jnp'}.get(cc, cc)
        return wv(o[0], '(%s) ? 1u : 0u' % COND[cc])
    if m == 'sahf': return 'm.sahf();'
    if m == 'pushfd': return 'm.push(m.eflags());'
    if m == 'popfd': return 'm.seteflags(m.pop());'
    if m == 'pushal': return '{ uint32_t s_ = m.esp; m.push(m.eax); m.push(m.ecx); m.push(m.edx); m.push(m.ebx); m.push(s_); m.push(m.ebp); m.push(m.esi); m.push(m.edi); }'
    if m == 'popal': return 'm.edi = m.pop(); m.esi = m.pop(); m.ebp = m.pop(); m.pop(); m.ebx = m.pop(); m.edx = m.pop(); m.ecx = m.pop(); m.eax = m.pop();'
    if m == 'lahf': return 'm.lahf();'
    if m == 'jmp':
        op = o[0]
        if op.type == X.X86_OP_IMM:
            t = op.imm & 0xffffffff
            if t in f.tails:
                return '%s(m); return;' % fname(t) if (t in known and t not in stops) else 'x86stub(m, 0x%xu); return;' % t
            return 'goto L_%x;' % t
        if op.type == X.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0 and (op.mem.disp & 0xffffffff) in IMPORTS:
            slot = op.mem.disp & 0xffffffff
            return 'x86::import(m, 0x%xu, "%s"); return;' % (slot, IMPORTS[slot][1])
        if f.jtabs.get(a) is None:
            if op.type == X.X86_OP_REG or op.type == X.X86_OP_MEM:
                return '{ uint32_t t_ = %s; m.site = 0x%xu; m.ijump(t_); return; }' % (rv(op, 4), a)
        tab, tg = f.jtabs[a]
        idx = op.mem.index
        cases = ' '.join('case %d: goto L_%x;' % (k, t) for k, t in enumerate(tg))
        # an index outside the table as decoded (the CRT's memcpy indexes
        # backwards from its table): read the entry and go to it if it is
        # one of this function's table targets
        alltg = sorted({t for v in f.jtabs.values() if v for t in v[1]})
        back = ' '.join('case 0x%xu: goto L_%x;' % (t, t) for t in alltg)
        return ('switch (m.%s) { %s default: { const uint32_t t_ = m.r32((uint32_t)(0x%xu + m.%s * %du)); '
                'switch (t_) { %s default: m.bad("jump table", 0x%xu); } } }') % (rn(idx), cases, op.mem.disp & 0xffffffff, rn(idx), op.mem.scale, back, a)
    if m in COND or m in ('jz', 'jnz', 'jc', 'jnc'):
        mm = {'jz': 'je', 'jnz': 'jne', 'jc': 'jb', 'jnc': 'jae'}.get(m, m)
        return 'if (%s) goto L_%x;' % (COND[mm], o[0].imm & 0xffffffff)
    if m == 'jecxz': return 'if (!m.ecx) goto L_%x;' % (o[0].imm & 0xffffffff)
    if m == 'loop': return 'if (--m.ecx) goto L_%x;' % (o[0].imm & 0xffffffff)
    if m == 'loope': return 'if (--m.ecx && m.c_e()) goto L_%x;' % (o[0].imm & 0xffffffff)
    if m == 'loopne': return 'if (--m.ecx && !m.c_e()) goto L_%x;' % (o[0].imm & 0xffffffff)
    if m in ('bt', 'bts', 'btr', 'btc'):
        A = rv(o[0]); B = rv(o[1])
        r = '{ uint32_t a_ = %s, n_ = (%s) & %du; m.fop = x86::F_RAW; m.rawf = (uint8_t)((a_ >> n_) & 1u);' % (A, B, sz - 1)
        if m == 'bts': r += ' ' + wv(o[0], 'a_ | (1u << n_)')
        if m == 'btr': r += ' ' + wv(o[0], 'a_ & ~(1u << n_)')
        if m == 'btc': r += ' ' + wv(o[0], 'a_ ^ (1u << n_)')
        return r + ' }'
    if m == 'cpuid': return 'm.eax = 0; m.ebx = 0; m.ecx = 0; m.edx = 0;'
    if m == 'xlatb': return 'x86::M::setlo8(m.eax, m.r8(m.ebx + (m.eax & 0xffu)));'
    if m in ('rcr', 'rcl'):
        A = rv(o[0]); cnt = rv(o[1]) if len(o) > 1 else '1u'
        mask = (1 << sz) - 1
        if m == 'rcr':
            body = 'for (uint32_t i_ = 0; i_ < n_; ++i_) { uint32_t nc_ = a_ & 1u; a_ = (a_ >> 1) | (c_ << %d); c_ = nc_; }' % (sz - 1)
        else:
            body = 'for (uint32_t i_ = 0; i_ < n_; ++i_) { uint32_t nc_ = (a_ >> %d) & 1u; a_ = ((a_ << 1) | c_) & 0x%xu; c_ = nc_; }' % (sz - 1, mask)
        return '{ uint32_t a_ = %s & 0x%xu, n_ = (%s) & 31u, c_ = m.cf() ? 1u : 0u; if (n_) { %s %s m.fop = x86::F_RAW; m.rawf = (uint8_t)c_; } }' % (A, mask, cnt, body, wv(o[0], 'a_'))
    if m == 'call':
        op = o[0]
        if op.type == X.X86_OP_IMM: return callexpr(op.imm & 0xffffffff, known, hooks, stops)
        if op.type == X.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0 and (op.mem.disp & 0xffffffff) in IMPORTS:
            slot = op.mem.disp & 0xffffffff
            return 'm.esp -= 4; x86::import(m, 0x%xu, "%s");' % (slot, IMPORTS[slot][1])
        return '{ uint32_t t_ = %s; m.esp -= 4; m.site = 0x%xu; m.icall(t_); }' % (rv(op, 4), a)
    if m in ('ret', 'retn'):
        n = o[0].imm if o else 0
        return 'm.esp += %du; return;' % (4 + n)
    if m == 'leave': return 'm.esp = m.ebp; m.ebp = m.pop();'
    # string ops (capstone puts the rep prefix in the mnemonic)
    smap = {'rep movsd': 'm.rep_movsd();', 'rep movsb': 'm.rep_movsb();', 'rep stosd': 'm.rep_stosd();', 'rep stosb': 'm.rep_stosb();',
            'movsd': 'm.movsd();', 'movsb': 'm.movsb();', 'stosd': 'm.stosd();', 'stosb': 'm.stosb();',
            'repne scasb': 'm.repne_scasb();', 'scasd': 'm.scasd();', 'repe cmpsw': 'm.repe_cmpsw();', 'emms': ';', 'cmpsb': 'm.cmpsb();', 'cmpsd': 'm.cmpsd1();', 'scasb': 'm.scasb();', 'lodsb': 'm.lodsb();', 'lodsd': 'm.lodsd();', 'repe scasb': 'm.repe_scasb();', 'rep stosw': 'm.rep_stosw();', 'stosw': 'm.stosw();', 'rep movsw': 'm.rep_movsw();', 'movsw': 'm.movsw();', 'repe cmpsb': 'm.repe_cmpsb();', 'repe cmpsd': 'm.repe_cmpsd();'}
    if m in smap: return smap[m]
    # ---------------- x87
    if m == 'fld':
        if o[0].type == X.X86_OP_REG: return '{ double v_ = m.ST(%d); m.fpush(v_); }' % sti(o[0])
        return 'm.fpush(%s);' % fsrc(o[0])
    if m == 'fild':
        s = o[0].size; A = addr(o[0])
        return {2: 'm.fpush((double)(int16_t)m.r16(%s));', 4: 'm.fpush((double)(int32_t)m.r32(%s));', 8: '{ int64_t v_; std::memcpy(&v_, m.p(%s), 8); m.fpush((double)v_); }'}[s] % A
    if m == 'fld1': return 'm.fpush(1.0);'
    if m == 'fldz': return 'm.fpush(0.0);'
    if m == 'fldpi': return 'm.fpush(3.14159265358979323846);'
    if m == 'fldl2e': return 'm.fpush(1.44269504088896340736);'
    if m == 'fldln2': return 'm.fpush(0.69314718055994530942);'
    if m == 'fldlg2': return 'm.fpush(0.30102999566398119521);'
    if m == 'fldl2t': return 'm.fpush(3.32192809488736234787);'
    if m in ('fst', 'fstp'):
        pop = ' m.fpop();' if m == 'fstp' else ''
        if o[0].type == X.X86_OP_REG: return 'm.ST(%d) = m.ST(0);%s' % (sti(o[0]), pop)
        s = o[0].size; A = addr(o[0])
        return {4: 'm.wf(%s, m.ST(0));', 8: 'm.wd(%s, m.ST(0));', 10: 'm.w80(%s, m.ST(0));'}[s] % A + pop
    if m in ('fist', 'fistp'):
        pop = ' m.fpop();' if m == 'fistp' else ''
        s = o[0].size; A = addr(o[0])
        return {2: 'm.w16(%s, (uint16_t)m.fist16(m.ST(0)));', 4: 'm.w32(%s, (uint32_t)m.fist32(m.ST(0)));', 8: '{ int64_t v_ = m.fist64(m.ST(0)); std::memcpy(m.p(%s), &v_, 8); }'}[s] % A + pop
    ar = {'fadd': 'A + B', 'fsub': 'A - B', 'fmul': 'A * B', 'fdiv': 'A / B', 'fsubr': 'B - A', 'fdivr': 'B / A'}
    if m in ar:
        ex = ar[m]
        if len(o) == 1 and o[0].type == X.X86_OP_MEM:
            return '{ double A = m.ST(0), B = %s; m.ST(0) = %s; }' % (fsrc(o[0]), ex)
        if len(o) == 1:   # op st(0), st(i)
            return '{ double A = m.ST(0), B = m.ST(%d); m.ST(0) = %s; }' % (sti(o[0]), ex)
        dst, src = sti(o[0]), sti(o[1])
        return '{ double A = m.ST(%d), B = m.ST(%d); m.ST(%d) = %s; }' % (dst, src, dst, ex)
    if m in ('faddp', 'fsubp', 'fmulp', 'fdivp', 'fsubrp', 'fdivrp'):
        ex = ar[m[:-1]]
        dst = sti(o[0]) if o else 1
        return '{ double A = m.ST(%d), B = m.ST(0); m.ST(%d) = %s; m.fpop(); }' % (dst, dst, ex)
    ari = {'fiadd': 'A + B', 'fisub': 'A - B', 'fimul': 'A * B', 'fidiv': 'A / B', 'fisubr': 'B - A', 'fidivr': 'B / A'}
    if m in ari:
        s = o[0].size; A = addr(o[0])
        src = {2: '(double)(int16_t)m.r16(%s)', 4: '(double)(int32_t)m.r32(%s)'}[s] % A
        return '{ double A = m.ST(0), B = %s; m.ST(0) = %s; }' % (src, ari[m])
    if m == 'fxch':
        k = sti(o[-1]) if o else 1
        return '{ double t_ = m.ST(0); m.ST(0) = m.ST(%d); m.ST(%d) = t_; }' % (k, k)
    if m == 'fchs': return 'm.ST(0) = -m.ST(0);'
    if m == 'fabs': return 'm.ST(0) = std::fabs(m.ST(0));'
    if m == 'fsqrt': return 'm.ST(0) = std::sqrt(m.ST(0));'
    if m == 'fsin': return 'm.ST(0) = std::sin(m.ST(0));'
    if m == 'fcos': return 'm.ST(0) = std::cos(m.ST(0));'
    if m == 'fsincos': return '{ double v_ = m.ST(0); m.ST(0) = std::sin(v_); m.fpush(std::cos(v_)); }'
    if m == 'fptan': return 'm.ST(0) = std::tan(m.ST(0)); m.fpush(1.0);'
    if m == 'fpatan': return '{ double x_ = m.ST(0), y_ = m.ST(1); m.fpop(); m.ST(0) = std::atan2(y_, x_); }'
    if m == 'frndint': return 'm.ST(0) = m.rnd(m.ST(0));'
    if m == 'fscale': return 'm.ST(0) = std::ldexp(m.ST(0), (int)std::trunc(m.ST(1)));'
    if m == 'f2xm1': return 'm.ST(0) = std::exp2(m.ST(0)) - 1.0;'
    if m == 'fyl2x': return '{ double x_ = m.ST(0), y_ = m.ST(1); m.fpop(); m.ST(0) = y_ * std::log2(x_); }'
    if m == 'fyl2xp1': return '{ double x_ = m.ST(0), y_ = m.ST(1); m.fpop(); m.ST(0) = y_ * std::log2(x_ + 1.0); }'
    if m == 'fprem' or m == 'fprem1': return 'm.fprem();'
    if m == 'fxam': return 'm.fxam();'
    if m in ('fcom', 'fcomp', 'fucom', 'fucomp'):
        src = fsrc(o[0]) if o else 'm.ST(1)'
        r = 'm.fcom(m.ST(0), %s);' % src
        if m.endswith('p'): r += ' m.fpop();'
        return r
    if m in ('fcompp', 'fucompp'): return 'm.fcom(m.ST(0), m.ST(1)); m.fpop(); m.fpop();'
    if m in ('ficom', 'ficomp'):
        s = o[0].size; A = addr(o[0])
        src = {2: '(double)(int16_t)m.r16(%s)', 4: '(double)(int32_t)m.r32(%s)'}[s] % A
        return 'm.fcom(m.ST(0), %s);%s' % (src, ' m.fpop();' if m == 'ficomp' else '')
    if m in ('fcomi', 'fcomip', 'fucomi', 'fucomip'):
        return 'm.fcomi(m.ST(0), m.ST(%d));%s' % (sti(o[-1]), ' m.fpop();' if m.endswith('p') else '')
    if m == 'ftst': return 'm.fcom(m.ST(0), 0.0);'
    if m in ('fnstsw', 'fstsw'):
        if o[0].type == X.X86_OP_REG: return 'x86::M::setlo16(m.eax, m.fstsw());'
        return 'm.w16(%s, m.fstsw());' % addr(o[0])
    if m in ('fnstcw', 'fstcw'): return 'm.w16(%s, m.fcw);' % addr(o[0])
    if m == 'fldcw': return 'm.fcw = m.r16(%s);' % addr(o[0])
    if m == 'ffree': return ';'
    if m == 'fincstp': return 'm.top = (m.top + 1) & 7;'
    if m == 'fdecstp': return 'm.top = (m.top - 1) & 7;'
    if m == 'fninit': return 'm.top = 0; m.fsw = 0; m.fcw = 0x37f;'
    if m == 'int3': return 'm.bad("int3", 0x%xu);' % a
    UNHANDLED.add(m)
    return 'm.bad("unhandled %s", 0x%xu);' % (m, a)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--entry', default='')
    ap.add_argument('--hook', default='')
    ap.add_argument('--native', default='', help='A=name,...: native rewrites (calls go to h_name, f_A is still translated)')
    ap.add_argument('--stop', default='')
    ap.add_argument('--trace', default='', help='instruction addresses that count their executions (x86::traceHit)')
    ap.add_argument('--nop', default='', help='instruction addresses translated as nothing (fixes, see tools/lift_nops.txt)')
    ap.add_argument('--vt', default='')
    ap.add_argument('--stoprange', default='')
    ap.add_argument('--split', type=int, default=1)
    ap.add_argument('--rt', default='../x86rt.h')
    ap.add_argument('--host', default='../x86host.h')
    a = ap.parse_args()
    entries = [int(x, 16) for x in a.entry.split(',') if x]
    hooks = {}
    for h in a.hook.split(','):
        if h:
            k, v = h.split('=')
            hooks[int(k, 16)] = v
    stops = {int(x, 16) for x in a.stop.split(',') if x}
    for h in a.native.split(','):
        if h:
            k, v = h.split('=')
            NATIVES[int(k, 16)] = v
    TRACES.update(int(x, 16) for x in a.trace.split(',') if x)
    NOPS.update(int(x, 16) for x in a.nop.split(',') if x)
    ranges = []
    for r in a.stoprange.split(','):
        if r:
            lo, hi = r.split('-'); ranges.append((int(lo, 16), int(hi, 16)))
    def stopped(e): return e in stops or any(lo <= e < hi for lo, hi in ranges)
    vts = [int(x, 16) for x in a.vt.split(',') if x]
    # pass 1: reachable set
    todo = entries + vts
    found = set()
    while todo:
        e = todo.pop()
        if e in found or e in hooks or stopped(e):
            if stopped(e) and e not in hooks: stops.add(e)
            continue
        found.add(e)
        f = discover(e, set())
        for c in f.calls: todo.append(c)
    # pass 2: translate with tail calls resolved against the found set
    known = found
    funcs = {}
    for e in sorted(found):
        funcs[e] = discover(e, known)
    head = ['// Generated by tools/lift.py from %s - do not edit.' % os.path.basename(EXE),
            '#include "%s"' % a.rt, '#include "%s"' % a.host, '#include <cmath>', '#include <cstring>',
            '#pragma GCC diagnostic ignored "-Wunused-variable"', '#pragma GCC diagnostic ignored "-Wunused-but-set-variable"',
            'namespace slrr {', 'using namespace x86;']
    hdecls = ['void h_%s(x86::M& m);' % v for _, v in sorted(NATIVES.items())]
    decls = ['void %s(x86::M& m);' % fname(e) for e in sorted(funcs)] + ['void t_%x(x86::M& m);' % e for e in sorted(NATIVES) if e in funcs]
    order = sorted(funcs)
    nins = sum(len(funcs[e].ins) for e in order)
    # split into parts of similar instruction counts so they compile in parallel
    parts = [[] for _ in range(a.split)]
    for e in order: parts[(e * 2654435761 >> 8) % a.split].append(e)   # stable: adding a function touches one part
    base = a.out[:-4] if a.out.endswith('.cpp') else a.out
    outs = []
    for k, part in enumerate(parts):
        code = [translate(funcs[e], known, hooks, stops) for e in sorted(part)]
        used = sorted(set(int(x, 16) for x in re.findall(r'\bf_([0-9a-f]+)\(', '\n'.join(code))))
        body = head + ['void %s(x86::M& m);' % fname(u) for u in used] + code + ['} // namespace slrr']
        fn = a.out if a.split == 1 else '%s_%d.cpp' % (base, k)
        outs.append((fn, body))
    tab = ['namespace x86 {', 'Fn lookup(uint32_t a) {', '    switch (a) {']
    for e in order: tab.append('    case 0x%xu: return %s;' % (e, 'h_' + NATIVES[e] if e in NATIVES else fname(e)))
    for k2, v in sorted(hooks.items()): tab.append('    case 0x%xu: return h_%s;' % (k2, v))
    tab += ['    default: return nullptr;', '    }', '}']
    # the translation of a function that has a native rewrite (x86verify)
    tab += ['Fn translated(uint32_t a) {', '    switch (a) {']
    for e in sorted(NATIVES): 
        if e in funcs: tab.append('    case 0x%xu: return t_%x;' % (e, e))
    tab += ['    default: return lookup(a);', '    }', '}']
    # an import called through a register holds the IAT's raw (unbound) value
    tab += ['const char* importByValue(uint32_t v, uint32_t& slot) {', '    switch (v) {']
    seenv = set()
    for slot, (dll, nm) in sorted(IMPORTS.items()):
        b = rd(slot, 4)
        if not b: continue
        v = struct.unpack('<I', b)[0]
        if v in seenv: continue
        seenv.add(v)
        tab.append('    case 0x%xu: slot = 0x%xu; return "%s";' % (v, slot, nm))
    tab += ['    default: return nullptr;', '    }', '}', '} // namespace x86', '} // namespace slrr']
    if a.split == 1:
        outs[0] = (outs[0][0], outs[0][1][:-1] + hdecls +
                   ['void %s(x86::M& m) { h_%s(m); }' % (fname(e), v) for e, v in sorted(NATIVES.items()) if e in funcs] + tab)
    else:
        outs.append(('%s_table.cpp' % base, head + hdecls + decls + tab))
        outs.append(('%s_natives.cpp' % base, head + hdecls +
                     ['void %s(x86::M& m) { h_%s(m); }' % (fname(e), v) for e, v in sorted(NATIVES.items()) if e in funcs] +
                     ['} // namespace slrr']))
    for fn, body in outs:
        new_text = '\n'.join(body) + '\n'
        try: old_text = open(fn).read()
        except OSError: old_text = None
        if old_text != new_text: open(fn, 'w').write(new_text)   # untouched parts keep their objects
    called_stops = set()
    for f in funcs.values():
        for c in f.calls:
            if c in stops or (c not in known and c not in hooks): called_stops.add(c)
    if UNHANDLED: print('unhandled mnemonics (trap at run time):', ' '.join(sorted(UNHANDLED)))
    print("dead flags: %d of %d flag-setting instructions skip setting them" % (DEADSTAT[0], DEADSTAT[1]))
    print('lifted %d functions, %d instructions; stubs called: %s' % (len(funcs), nins, ' '.join('%x' % x for x in sorted(called_stops))))

if __name__ == '__main__':
    main()
