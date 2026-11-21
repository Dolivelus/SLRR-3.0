#!/usr/bin/env python3
# A static translator for the x86/x87 subset the engine's dyno class uses.
# Reads objdump -M intel output and writes C++ that runs the same instructions
# on an emulated register file, x87 stack and flat 32-bit memory arena.
import re, struct, sys

EXE = '/home/claude/slrr-work/StreetLegal_Redline.exe'
d = open(EXE, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + opt + 40 * i
    vs, va, rs, ra = struct.unpack_from('<IIII', d, o + 8)
    secs.append((va, vs, ra, rs))
def rd(addr, n):
    rva = addr - base
    for va, vs, ra, rs in secs:
        if va <= rva < va + max(vs, rs):
            return d[ra + rva - va: ra + rva - va + n]
    raise Exception('unmapped %x' % addr)

FUNCS = {}          # start -> (end, name)
def lines_of(start, end):
    import subprocess
    out = subprocess.run(['objdump', '-d', '-M', 'intel,intel-mnemonic', '--no-show-raw-insn',
                          '--start-address=%#x' % start, '--stop-address=%#x' % end, EXE],
                         capture_output=True, text=True).stdout
    res = []
    for l in out.split('\n'):
        m = re.match(r'\s*([0-9a-f]+):\s+(.*)$', l)
        if not m: continue
        txt = m.group(2).strip()
        if not txt or txt.startswith('nop') or txt.startswith('(bad)') or txt.startswith('.byte'): continue
        if txt.startswith('xchg   ax,ax') or txt.startswith('lea    esi,[esi+0x0]') or txt.startswith('lea    edi,[edi+0x0]') or txt == 'int3':
            continue
        res.append((int(m.group(1), 16), txt))
    return res

REG32 = ['eax', 'ebx', 'ecx', 'edx', 'esi', 'edi', 'ebp', 'esp']

def memaddr(expr):
    # [base+index*scale+disp] -> C expression for the address
    e = expr.strip('[]')
    parts = re.findall(r'[+-]?[^+-]+', e)
    terms = []
    for p in parts:
        sign = '-' if p.startswith('-') else '+'
        p = p.lstrip('+-')
        if '*' in p:
            r, s = p.split('*'); terms.append(f'{sign}m.{r}*{s}')
        elif p in REG32:
            terms.append(f'{sign}m.{p}')
        else:
            terms.append(f'{sign}{int(p, 16) if p.startswith("0x") else int(p)}u')
    s = ''.join(terms)
    return '(uint32_t)(' + s.lstrip('+') + ')'

def const_load(addr, size):
    b = rd(addr, size)
    if size == 4:
        v = struct.unpack('<f', b)[0]; bits = struct.unpack('<I', b)[0]
        return f'cf(0x{bits:08x}u) /*{v!r}*/'
    if size == 8:
        bits = struct.unpack('<Q', b)[0]; v = struct.unpack('<d', b)[0]
        return f'cd(0x{bits:016x}ull) /*{v!r}*/'
    if size == 2:
        return str(struct.unpack('<H', b)[0])
    raise Exception('size')

def operand(op):
    op = op.strip()
    m = re.match(r'(DWORD|QWORD|WORD|BYTE|TBYTE) PTR (.*)', op)
    if m:
        size = {'DWORD': 4, 'QWORD': 8, 'WORD': 2, 'BYTE': 1, 'TBYTE': 10}[m.group(1)]
        inner = m.group(2)
        mm = re.match(r'ds:(0x[0-9a-f]+)', inner)
        if mm: return ('const', size, int(mm.group(1), 16))
        return ('mem', size, memaddr(inner))
    mm = re.match(r'ds:(0x[0-9a-f]+)', op)
    if mm: return ('const', 4, int(mm.group(1), 16))
    if op in REG32: return ('reg', 4, op)
    if op in ('ax', 'al', 'ah', 'cl', 'dl'): return ('reg8', 1, op)
    if op == 'st': return ('st', 0, 0)
    mm = re.match(r'st\((\d)\)', op)
    if mm: return ('st', 0, int(mm.group(1)))
    if re.match(r'^-?0x[0-9a-f]+$', op) or re.match(r'^-?\d+$', op):
        return ('imm', 4, int(op, 16) if 'x' in op else int(op))
    raise Exception('operand ' + op)

def rval(o):
    k = o[0]
    if k == 'reg': return f'm.{o[2]}'
    if k == 'imm': return f'0x{o[2] & 0xffffffff:x}u'
    if k == 'mem':
        return {4: f'm.r32({o[2]})', 2: f'm.r16({o[2]})', 1: f'm.r8({o[2]})'}[o[1]]
    if k == 'const':
        b = rd(o[2], o[1])
        return f'0x{int.from_bytes(b, "little"):x}u'
    if k == 'reg8':
        return {'ah': 'm.ah', 'al': '(m.eax&0xff)', 'cl': '(m.ecx&0xff)', 'dl': '(m.edx&0xff)', 'ax': '(m.eax&0xffff)'}[o[2]]
    raise Exception('rval ' + str(o))

def wval(o, v):
    k = o[0]
    if k == 'reg': return f'm.{o[2]} = {v};'
    if k == 'mem':
        return {4: f'm.w32({o[2]}, {v});', 2: f'm.w16({o[2]}, {v});', 1: f'm.w8({o[2]}, {v});'}[o[1]]
    raise Exception('wval ' + str(o))

def fsrc(o):
    k = o[0]
    if k == 'mem':
        return {4: f'(double)m.rf({o[2]})', 8: f'm.rd({o[2]})'}[o[1]]
    if k == 'const':
        return const_load(o[2], o[1])
    if k == 'st': return f'm.ST({o[2]})'
    raise Exception('fsrc ' + str(o))

CALLS = {}
def translate(start, end, name, known):
    L = lines_of(start, end)
    targets = set()
    for a, t in L:
        mm = re.match(r'j\w+\s+0x([0-9a-f]+)', t)
        if mm: targets.add(int(mm.group(1), 16))
    out = [f'static void {name}(M& m) {{']
    for a, t in L:
        if a in targets: out.append(f'L_{a:x}:;')
        parts = t.split(None, 1)
        mn = parts[0]
        ops = []
        if len(parts) > 1:
            # split on commas not inside brackets
            s = parts[1]; depth = 0; cur = ''
            for ch in s:
                if ch == '[': depth += 1
                if ch == ']': depth -= 1
                if ch == ',' and depth == 0: ops.append(cur); cur = ''
                else: cur += ch
            ops.append(cur)
            ops = [x.strip() for x in ops]
            # drop objdump's trailing comments
            ops = [re.sub(r'\s*<.*>$', '', x) for x in ops]
        O = [operand(x) for x in ops] if mn not in ('call',) and not mn.startswith('j') else []
        c = f'/* {a:x}: {t} */ '
        if mn == 'mov':
            if O[1][0] == 'reg8' or O[0][0] == 'reg8': raise Exception(t)
            c += wval(O[0], rval(O[1]))
        elif mn == 'lea':
            c += f'm.{O[0][2]} = {O[1][2]};'
        elif mn == 'push':
            c += f'm.push({rval(O[0])});'
        elif mn == 'pop':
            c += f'm.{O[0][2]} = m.pop();'
        elif mn in ('add', 'sub', 'and', 'or', 'xor'):
            opc = {'add': '+', 'sub': '-', 'and': '&', 'or': '|', 'xor': '^'}[mn]
            c += f'{{ uint32_t a_ = {rval(O[0])}, b_ = {rval(O[1])}, r_ = a_ {opc} b_; m.flags_{mn}(a_, b_, r_); {wval(O[0], "r_")} }}'
        elif mn in ('inc', 'dec'):
            opc = '+' if mn == 'inc' else '-'
            c += f'{{ uint32_t a_ = {rval(O[0])}, r_ = a_ {opc} 1u; m.flags_{"add" if mn=="inc" else "sub"}(a_, 1u, r_, true); {wval(O[0], "r_")} }}'
        elif mn == 'shl':
            c += f'{{ uint32_t r_ = {rval(O[0])} << {rval(O[1])}; m.flags_logic(r_); {wval(O[0], "r_")} }}'
        elif mn == 'cmp':
            c += f'{{ uint32_t a_ = {rval(O[0])}, b_ = {rval(O[1])}; m.flags_sub(a_, b_, a_ - b_); }}'
        elif mn == 'test':
            if O[0][0] == 'reg8':
                c += f'm.flags_logic((uint32_t)({rval(O[0])} & {rval(O[1])}) & 0xffu, 8);'
            else:
                c += f'm.flags_logic({rval(O[0])} & {rval(O[1])});'
        elif mn == 'cdq':
            c += 'm.edx = (m.eax & 0x80000000u) ? 0xffffffffu : 0u;'
        elif mn == 'idiv':
            c += f'{{ int64_t n_ = (int64_t)(((uint64_t)m.edx << 32) | m.eax); int32_t d_ = (int32_t){rval(O[0])}; m.eax = (uint32_t)(int32_t)(n_ / d_); m.edx = (uint32_t)(int32_t)(n_ % d_); }}'
        elif mn.startswith('j'):
            tgt = int(re.match(r'j\w+\s+0x([0-9a-f]+)', t).group(1), 16)
            if not (start <= tgt < end):
                raise Exception('jump out %x' % tgt)
            cond = {'jmp': 'true', 'je': 'm.zf', 'jne': '!m.zf', 'jg': '(!m.zf && m.sf == m.of)',
                    'jge': '(m.sf == m.of)', 'jl': '(m.sf != m.of)', 'jle': '(m.zf || m.sf != m.of)',
                    'jb': 'm.cf', 'jae': '!m.cf', 'ja': '(!m.cf && !m.zf)', 'jbe': '(m.cf || m.zf)',
                    'jp': 'm.pf', 'jnp': '!m.pf', 'js': 'm.sf', 'jns': '!m.sf'}[mn]
            c += f'if ({cond}) goto L_{tgt:x};'
        elif mn == 'call':
            tgt = int(re.match(r'call\s+0x([0-9a-f]+)', t).group(1), 16)
            if tgt == 0x5d6750: c += 'm.ftol();'
            elif tgt == 0x5d7440: c += 'm.cipow();'
            elif tgt == 0x54f560: c += 'm.eax = m.malloc_(m.r32(m.esp));'
            elif tgt == 0x54f5b0: c += '/* free */;'
            elif tgt in known: c += f'm.push(0xdeadbeefu); {known[tgt]}(m);'
            else: raise Exception('call %x' % tgt)
        elif mn == 'ret':
            n = O[0][2] if O else 0
            c += f'm.esp += {4 + n}u; return;'
        # ---- x87 ----
        elif mn == 'fld':
            if O[0][0] == 'st': c += f'm.fpush(m.ST({O[0][2]}));'
            else: c += f'm.fpush({fsrc(O[0])});'
        elif mn == 'fild':
            c += f'm.fpush((double)(int32_t)m.r32({O[0][2]}));'
        elif mn == 'fld1': c += 'm.fpush(1.0);'
        elif mn == 'fldz': c += 'm.fpush(0.0);'
        elif mn in ('fst', 'fstp'):
            if O[0][0] == 'st': c += f'm.ST({O[0][2]}) = m.ST(0);'
            elif O[0][1] == 4: c += f'm.wf({O[0][2]}, (float)m.ST(0));'
            else: c += f'm.wd({O[0][2]}, m.ST(0));'
            if mn == 'fstp': c += ' m.fpop();'
        elif mn in ('fadd', 'fsub', 'fmul', 'fdiv', 'fsubr', 'fdivr'):
            ex = {'fadd': 'A + B', 'fsub': 'A - B', 'fmul': 'A * B', 'fdiv': 'A / B', 'fsubr': 'B - A', 'fdivr': 'B / A'}[mn]
            if len(O) == 1:
                c += f'{{ double A = m.ST(0), B = {fsrc(O[0])}; m.ST(0) = {ex}; }}'
            else:
                # st(i), st(j): dest = dest op src (with intel syntax objdump quirks for fsub/fdiv)
                dst, src = O[0][2], O[1][2]
                c += f'{{ double A = m.ST({dst}), B = m.ST({src}); m.ST({dst}) = {ex}; }}'
        elif mn in ('faddp', 'fsubp', 'fmulp', 'fdivp', 'fsubrp', 'fdivrp'):
            # Intel mnemonics (objdump -M intel-mnemonic): dst = dst op src, the
            # r-forms reversed, then pop.
            base_ = mn[:-1]
            ex = {'fadd': 'A + B', 'fmul': 'A * B', 'fsub': 'A - B', 'fsubr': 'B - A',
                  'fdiv': 'A / B', 'fdivr': 'B / A'}[base_]
            dst = O[0][2] if O else 1
            c += f'{{ double A = m.ST({dst}), B = m.ST(0); m.ST({dst}) = {ex}; m.fpop(); }}'
        elif mn == 'fxch':
            i = O[0][2] if O else 1
            c += f'std::swap(m.ST(0), m.ST({i}));'
        elif mn == 'fchs': c += 'm.ST(0) = -m.ST(0);'
        elif mn == 'fabs': c += 'm.ST(0) = std::fabs(m.ST(0));'
        elif mn == 'fsqrt': c += 'm.ST(0) = std::sqrt(m.ST(0));'
        elif mn == 'fsin': c += 'm.ST(0) = std::sin(m.ST(0));'
        elif mn == 'fcos': c += 'm.ST(0) = std::cos(m.ST(0));'
        elif mn in ('fcom', 'fcomp'):
            src = fsrc(O[0]) if O else 'm.ST(1)'
            c += f'm.fcom(m.ST(0), {src});'
            if mn == 'fcomp': c += ' m.fpop();'
        elif mn == 'fcompp':
            c += 'm.fcom(m.ST(0), m.ST(1)); m.fpop(); m.fpop();'
        elif mn == 'fnstsw':
            c += 'm.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);'
        else:
            raise Exception('unhandled ' + t)
        # ah is read through m.ah after fnstsw; keep eax's byte in sync
        out.append('    ' + c)
    if not L[-1][1].startswith('ret'): raise Exception('%s does not end in ret: %s' % (name, L[-1][1]))
    out.append('}')
    return '\n'.join(out)

FN = [  # start, end (exclusive, past the last instruction's bytes), name
    (0x4b6670, 0x4b68b0, 'dy_init'),
    (0x4b68c0, 0x4b69a0, 'dy_resetCycle'),
    (0x4b69a0, 0x4b6a30, 'dy_geometry'),
    (0x4b6a30, 0x4b6a80, 'dy_setRpm'),
    (0x4b6a80, 0x4b6ad0, 'dy_gas'),
    (0x4b6ad0, 0x4b6bf0, 'dy_turbo'),
    (0x4b6bf0, 0x4b7000, 'dy_rpmSetup'),
    (0x4b7000, 0x4b7010, 'dy_7000'),
    (0x4b7010, 0x4b7020, 'dy_7010'),
    (0x4b7020, 0x4b7740, 'dy_step'),
    (0x4b7740, 0x4b77f0, 'dy_cycle'),
    (0x4b77f0, 0x4b7ae0, 'dy_tables'),
]
known = {s: n for s, e, n in FN}
code = []
for s, e, n in FN:
    code.append(translate(s, e, n, known))
hdr = '\n'.join(f'static void {n}(M& m);' for s, e, n in FN)
open(sys.argv[1], 'w').write(hdr + '\n\n' + '\n\n'.join(code) + '\n')
print('ok', sum(len(lines_of(s, e)) for s, e, n in FN), 'instructions')
