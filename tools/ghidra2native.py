#!/usr/bin/env python3
"""Turn Ghidra's decompilation of engine functions into native rewrites.

usage: ghidra2native.py DECOMP.c OUTDIR ADDR...       (hex addresses)

DECOMP.c is the output of tools/ghidra/DumpAll.java: per function a header
"//==== ADDRESS NAME CONVENTION purge=N", "//@glob NAME ADDRESS TYPE SIZE"
lines for the globals it uses, then its C. For each address asked for,
OUTDIR/gh_ADDR.cpp is written: the function's C compiled against
src/native/gh/gh.h (pointers into the engine's memory, stack variables at
the original's stack addresses, calls through the engine's calling
conventions), and an entry h_gh_ADDR for tools/natives.txt. A function
that cannot be converted gets no file; the reasons go to stdout.

Whether a converted function is right is not decided here: the build
rejects what does not compile and the side-by-side check (SLRR_VERIFY)
what does not behave exactly like the translation.
"""
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lift
from capstone import x86 as CX

BASE = {
    'void': 'void', 'bool': 'bool', 'char': 'char', 'code': 'code',
    'int': 'int32_t', 'uint': 'uint32_t', 'long': 'int32_t', 'ulong': 'uint32_t',
    'short': 'int16_t', 'ushort': 'uint16_t', 'byte': 'uint8_t', 'uchar': 'uint8_t',
    'undefined': 'uint8_t', 'undefined1': 'uint8_t', 'undefined2': 'uint16_t', 'undefined3': 'U4',
    'undefined4': 'U4', 'undefined8': 'U8', 'undefined6': 'U8', 'dword': 'U4', 'word': 'uint16_t', 'qword': 'U8',
    'longlong': 'int64_t', 'ulonglong': 'uint64_t', 'float': 'gfloat', 'double': 'double', 'float10': 'double',
    'wchar_t': 'uint16_t', 'size_t': 'uint32_t', 'BOOL': 'int32_t', 'DWORD': 'uint32_t', 'UINT': 'uint32_t',
    'LONG': 'int32_t', 'ULONG': 'uint32_t', 'WORD': 'uint16_t', 'BYTE': 'uint8_t', 'SIZE_T': 'uint32_t',
    'WCHAR': 'uint16_t', 'HRESULT': 'int32_t', 'LPARAM': 'int32_t', 'WPARAM': 'uint32_t', 'LRESULT': 'int32_t',
    'HANDLE': 'P<void>', 'HWND': 'P<void>', 'HINSTANCE': 'P<void>', 'HMODULE': 'P<void>', 'LPVOID': 'P<void>',
    'LPCVOID': 'P<void>', 'PVOID': 'P<void>', 'HDC': 'P<void>', 'LPCSTR': 'P<char>', 'LPSTR': 'P<char>',
    'LPCCH': 'P<char>', 'LPDWORD': 'P<uint32_t>', 'LPCWSTR': 'P<uint16_t>', 'LPWSTR': 'P<uint16_t>', 'FARPROC': 'P<code>',
    'string': 'char', 'unicode': 'uint16_t',
}
# Ghidra writes these as types inside expressions (casts) and declarations
TYPE_WORDS = sorted(BASE, key=len, reverse=True)


def ctype(t):
    """Ghidra type text -> C++ type text, or None."""
    t = t.strip().replace('const ', '').replace('unsigned int', 'uint')
    stars = 0
    while t.endswith('*'):
        stars += 1
        t = t[:-1].strip()
    t = t.replace('_*', '').strip()
    if t not in BASE:
        return None
    r = BASE[t]
    for _ in range(stars):
        r = 'P<%s>' % ('void' if r == 'void' else r)
    return r


def gtype(disp):
    """//@glob type display (spaces as _) -> C++ type, array flag."""
    d = disp.replace('_*', ' *')
    m = re.match(r'(.+?)\[(\d+)\]$', d)
    if m:
        el = ctype(m.group(1))
        return (el, True) if el else (None, False)
    return ctype(d), False


def split_args(s):
    out, depth, cur = [], 0, ''
    for ch in s:
        if ch in '([': depth += 1
        elif ch in ')]': depth -= 1
        if ch == ',' and depth == 0:
            out.append(cur.strip()); cur = ''
        else:
            cur += ch
    if cur.strip(): out.append(cur.strip())
    return out


def wrap_double_args(s, callees=None):
    """Dbl{...} around each argument of a call into engine code that starts with a (double)
    cast (callees: the engine functions' names; FUN_ and calls through pointers count too;
    the math helpers, ABS, fsin..., do not)."""
    out, i, n = [], 0, len(s)
    while True:
        j = s.find('(double)', i)
        if j < 0: out.append(s[i:]); break
        # the start of an argument: after '(' or ',' (spaces aside)
        k = j - 1
        while k >= 0 and s[k] in ' \t\n': k -= 1
        call = False
        if k >= 0 and s[k] in '(,':
            # find the paren that opens this argument list, and what precedes it
            depth, q = 0, k if s[k] == '(' else k
            if s[k] == ',':
                q = k - 1
                while q >= 0:
                    if s[q] == ')': depth += 1
                    elif s[q] == '(':
                        if depth == 0: break
                        depth -= 1
                    q -= 1
            if q >= 0 and s[q] == '(':
                r = q - 1
                while r >= 0 and s[r] in ' \t': r -= 1
                m = re.search(r'([A-Za-z_]\w*)$', s[:r + 1])
                if m and not m.group(1).startswith(('__', '_CI')) and (re.match(r'^FUN_[0-9a-f]{8}$', m.group(1)) or (callees is not None and m.group(1) in callees)):
                    call = True   # (the x87 helpers, __ftol, _CIpow..., take the value on the FPU stack)
                elif r >= 0 and s[r] == ')':
                    # a call through a pointer, vcall(...)(args) / pcall(...)(args), not a cast
                    d2, t = 0, r
                    while t >= 0:
                        if s[t] == ')': d2 += 1
                        elif s[t] == '(':
                            d2 -= 1
                            if d2 == 0: break
                        t -= 1
                    m2 = re.search(r'([A-Za-z_]\w*)\s*$', s[:t]) if t > 0 else None
                    call = bool(m2 and m2.group(1) in ('vcall', 'pcall', 'pcallThis'))
        if not call: out.append(s[i:j + 8]); i = j + 8; continue
        # the argument's end: the next ',' or ')' at this depth
        depth, e = 0, j + 8
        while e < n:
            c = s[e]
            if c in '([': depth += 1
            elif c in ')]':
                if depth == 0: break
                depth -= 1
            elif c == ',' and depth == 0: break
            e += 1
        out.append(s[i:j]); out.append('Dbl{' + s[j:e].rstrip() + '}'); out.append(s[e:] if False else '')
        i = e
    return ''.join(out)


def match_paren(s, i):
    """index of the bracket closing the one at s[i]"""
    depth = 0
    for j in range(i, len(s)):
        if s[j] == '(': depth += 1
        elif s[j] == ')':
            depth -= 1
            if depth == 0: return j
    return -1


class Func:
    pass


HDR_PURGE = {}      # function -> bytes it pops, from the decompilation's headers


def parse(path):
    txt = open(path, errors='replace').read()
    parts = re.split(r'^//==== ([0-9a-f]{8}) (\S+) (\S+) purge=(-?\d+)\n', txt, flags=re.M)
    funcs = {}
    for i in range(1, len(parts), 5):
        f = Func()
        f.addr, f.name, f.conv, f.purge, body = int(parts[i], 16), parts[i + 1], parts[i + 2], int(parts[i + 3]), parts[i + 4]
        if 0 <= f.purge < 0x1000: HDR_PURGE[f.addr] = 0 if f.conv == '__cdecl' else f.purge
        f.globs = {}
        lines = body.split('\n')
        k = 0
        while k < len(lines) and lines[k].startswith('//@glob'):
            _, n, a, ty, sz = lines[k].split()[:5]
            f.globs[n] = (int(a, 16), ty, int(sz))
            k += 1
        # signature: from the first line that is not blank or a comment up to the "{" line
        sig = []
        while k < len(lines) and (not lines[k].strip() or lines[k].strip().startswith('/*')):
            k += 1
        while k < len(lines) and lines[k].strip() != '{':
            sig.append(lines[k].strip()); k += 1
        f.sig = ' '.join(sig)
        f.body = '\n'.join(lines[k:])
        m = re.match(r'^(.+?)\s*\b(?:(__thiscall|__stdcall|__cdecl|__fastcall)\s+)?([A-Za-z_]\w*)\s*\((.*)\)\s*$', f.sig)
        f.ok = bool(m)
        if m:
            f.ret, f.cc, f.fname, ps = m.group(1).strip(), m.group(2) or '', m.group(3), m.group(4).strip()
            f.params = []
            f.varargs = False
            if ps and ps != 'void':
                for p in split_args(ps):
                    if p == '...': f.varargs = True; continue
                    pm = re.match(r'^(.*?)([A-Za-z_]\w*)$', p)
                    if not pm: f.ok = False; continue
                    f.params.append((pm.group(1).strip(), pm.group(2)))
        funcs[f.addr] = f
    return funcs


def wrapper(f):
    """An inline function with the callee's name that calls it the engine's way.
    Arguments are taken as given (Ghidra's call sites and the callee's own
    prototype do not always agree on their number); the result is eax as
    a CallR (whatever the caller makes of it), or the x87 top for a
    function returning a float."""
    if not f.ok: return None
    x87 = X87_HELPERS.get(f.addr)
    if x87:   # operands on the FPU stack, last one pushed first (ST0)
        n, fp = x87
        ps = ', '.join('double x%d' % i for i in range(n))
        pushes = ' '.join('mm().fpush(x%d);' % i for i in reversed(range(n)))
        if fp: return 'inline double %s(%s) {\n    %s\n    call(0x%xu);\n    return fpResult();\n}' % (f.fname, ps, pushes, f.addr)
        return 'inline CallR %s(%s) {\n    %s\n    return call(0x%xu);\n}' % (f.fname, ps, pushes, f.addr)
    rt = ctype(f.ret)
    # __thiscall: Ghidra's first parameter is ecx whatever it calls it (this, or param_1 where the
    # prototype says __thiscall and the code never names the object)
    this = f.cc == '__thiscall' and bool(f.params)
    fp = rt in ('double', 'gfloat')
    if this:
        rt_ = 'double' if fp else 'CallR'
        head = 'template <class S, class... A> inline %s %s(const S& self, const A&... a)' % (rt_, f.fname)
        call = 'callThis(0x%xu, self, a...)' % f.addr
        # with the call site's depth first (and, when Ghidra lost it, no object)
        site = ('template <class... A> inline %s %s(const Site& st, const A&... a) {\n'
                '    if constexpr (sizeof...(A) == 0) %s call(0x%xu, st);\n'
                '    else %s callThis(0x%xu, st, a...);\n%s}\n') % (
            rt_, f.fname, '' if fp else 'return', f.addr, '' if fp else 'return', f.addr, '    return fpResult();\n' if fp else '')
        body = '    %s;\n    return fpResult();' % call if fp else '    return %s;' % call
        return site + '%s {\n%s\n}' % (head, body)
    else:
        head = 'template <class... A> inline %s %s(const A&... a)' % ('double' if fp else 'CallR', f.fname)
        call = 'call(0x%xu, a...)' % f.addr
    body = '    %s;\n    return fpResult();' % call if fp else '    return %s;' % call
    return '%s {\n%s\n}' % (head, body)


# the C runtime's x87 helpers: number of FPU operands, whether the result is on the FPU
X87_HELPERS = {0x5d6750: (1, False), 0x5d7260: (1, True), 0x5d7330: (1, True), 0x5d7440: (2, True)}

VTCALL = '(**(code **)'


def rewrite_vcalls(s):
    """(**(code **)(*X + off))(args) -> vcall(X, off)(args): a method of X, called
    with X in ecx (a thiscall method's this; harmless for COM methods, whose
    this Ghidra lists among the pushed arguments)"""
    out, i = '', 0
    while True:
        j = s.find(VTCALL, i)
        if j < 0: return out + s[i:]
        site, nstack = '', None
        sm = re.search(r'/\*SITE(-?\d+)(?::T(\d+)|(:C)(\d+)?|:V(\d+))?\*/$', s[i:j])
        cdecl, cpushes, vpushes = False, None, None
        if sm:
            site = ', Site{%s}' % sm.group(1)
            nstack = int(sm.group(2)) if sm.group(2) else None
            cdecl = bool(sm.group(3))
            cpushes = int(sm.group(4)) if sm.group(4) else None   # (from the code: the pushes it must match)
            vpushes = int(sm.group(5)) if sm.group(5) else None   # ecx is the vtable the entry is read from
            out += s[i:i + sm.start()]
            i = j
        close = match_paren(s, j)
        k = close + 1
        while 0 <= close and k < len(s) and s[k] in ' \t\n': k += 1   # Ghidra may put the arguments on the next line
        if close < 0 or k >= len(s) or s[k] != '(':
            out += s[i:j + 1]; i = j + 1; continue
        inner = s[j + len(VTCALL):close].strip()      # what the vtable entry is read from
        off, base = '0', None
        if inner.startswith('(') and match_paren(inner, 0) == len(inner) - 1:
            e = inner[1:-1].strip()
            m = re.match(r'^(.*)\s\+\s(0x[0-9a-f]+|\d+)$', e)
            if m: e, off = m.group(1).strip(), m.group(2)
            if e.startswith('*'): base = e[1:].strip()
        elif inner.startswith('*'):
            base = inner[1:].strip()
        aclose = match_paren(s, k)
        args = split_args(s[k + 1:aclose])     # the stack arguments (a COM method's this among them)
        if base is None:
            # a function pointer that is not a vtable entry: only where the call site was seen at run
            # time, which says whether it is a method (ecx: Ghidra's first argument) or plain cdecl
            if site and nstack is not None and len(args) == nstack + 1:
                out += s[i:j] + 'pcallThis(%s, %s%s)(%s)' % (inner, args[0], site, ', '.join(args[1:]))
                i = aclose + 1; continue
            vm = re.match(r'^\((.+)\s\+\s(?:0x[0-9a-f]+|\d+)\)$', inner)
            if site and vpushes is not None and vpushes + 1 == len(args):
                # Ghidra took the call for a method and listed ecx (the vtable) first
                out += s[i:j] + 'pcallThis(%s, %s%s)(%s)' % (inner, args[0], site, ', '.join(args[1:]))
                i = aclose + 1; continue
            if site and vpushes is not None and vpushes == len(args) and vm and re.fullmatch(r'[A-Za-z_]\w*', vm.group(1).strip()):
                # a COM method: its this among the pushed arguments, ecx the vtable as the original left it
                out += s[i:j] + 'pcallThis(%s, %s%s)(%s)' % (inner, vm.group(1).strip(), site, ', '.join(args))
                i = aclose + 1; continue
            if site and cdecl and (cpushes is None or cpushes == len(args)):
                out += s[i:j] + 'pcall(%s%s)(%s)' % (inner, site, ', '.join(args))
                i = aclose + 1; continue
            if os.environ.get('G2N_DEBUG'):
                sys.stderr.write('PCALL site=%r nstack=%r cdecl=%r cpushes=%r nargs=%d %s\n' % (site, nstack, cdecl, cpushes, len(args), inner))
            out += s[i:j + 1]; i = j + 1; continue
        if nstack is not None and len(args) == nstack + 1: args = args[1:]   # Ghidra listed ecx first (set to X)
        out += s[i:j] + 'vcall(%s, %s%s)(%s)' % (base, off, site, ', '.join(args))
        i = aclose + 1


CAST_RE = re.compile(r'\(\s*((?:const\s+)?(?:' + '|'.join(TYPE_WORDS) + r')\s*\**)\s*\)')
TOKEN_RE = re.compile(r'\b(' + '|'.join(TYPE_WORDS) + r')\b')
DECL_RE = re.compile(r'^\s*([A-Za-z_][\w ]*?)\s*(\*+)?\s*([A-Za-z_]\w*)\s*(\[\s*(0x[0-9a-f]+|\d+)\s*\])?\s*;\s*$')


CALLEE_SAVED = {CX.X86_REG_EBX: 'ebx', CX.X86_REG_EBP: 'ebp', CX.X86_REG_ESI: 'esi', CX.X86_REG_EDI: 'edi'}


def prologue(addr):
    """The original's prologue: the stack depth it sets up, and the slots
    (offset below entry esp) where it saves registers still holding their
    entry values. The rewrite writes the same and runs at the same depth,
    so the stack it leaves behind (which later code may read uninitialised)
    and its callees' frames are the original's."""
    depth, saves, written, a = 0, [], set(), addr
    for _ in range(16):
        i = lift.dis1(a)
        if i is None: break
        m = i.mnemonic
        if m in ('call', 'ret', 'retn') or m.startswith('j'): break
        if m == 'push':
            op = i.operands[0]
            depth += 4
            if op.type == CX.X86_OP_REG and op.reg in CALLEE_SAVED and op.reg not in written:
                saves.append((depth, CALLEE_SAVED[op.reg]))
            elif op.type == CX.X86_OP_REG and op.reg == CX.X86_REG_ECX and op.reg not in written:
                saves.append((depth, 'ecx'))
            elif op.type != CX.X86_OP_REG:
                break                       # push imm/mem (SEH frames): not a plain prologue
        elif m == 'sub' and i.operands[0].type == CX.X86_OP_REG and i.operands[0].reg == CX.X86_REG_ESP:
            if i.operands[1].type != CX.X86_OP_IMM: break
            depth += i.operands[1].imm
        elif m == 'mov' and i.operands[0].type == CX.X86_OP_REG and i.operands[0].reg == CX.X86_REG_EBP and \
                i.operands[1].type == CX.X86_OP_REG and i.operands[1].reg == CX.X86_REG_ESP:
            written.add(CX.X86_REG_EBP)
        else:
            try: _, wr = i.regs_access()
            except Exception: wr = []
            if CX.X86_REG_ESP in wr: break
            for r in wr:
                written.add(r)
                if r == CX.X86_REG_CX or r == CX.X86_REG_CL: written.add(CX.X86_REG_ECX)
        a += i.size
    return depth, saves


_PURGE = None
_RETLIVE = None


def retlive():
    """functions whose callers read ecx/edx after the call (tools/ghidra/retlive.txt)"""
    global _RETLIVE
    if _RETLIVE is None:
        _RETLIVE = {}
        p = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'ghidra', 'retlive.txt')
        if os.path.exists(p):
            for l in open(p):
                a, r = l.split()
                _RETLIVE[int(a, 16)] = r
    return _RETLIVE
THIS_SITES = {}      # indirect call site -> recorded stack arguments (__thiscall: Ghidra may list ecx first)
CDECL_SITES = set()  # indirect call sites the translated game saw call __cdecl code


FN_UNKNOWN = set()   # functions whose purge Ghidra did not know (protos.txt -1)


def purges():
    """bytes each callee pops besides its return address: direct calls from
    tools/ghidra/protos.txt, calls through pointers (by call site) from
    tools/ghidra/callsites_sig.txt"""
    global _PURGE
    if _PURGE is None:
        d = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'ghidra')
        fn, site = {}, {}
        for l in open(os.path.join(d, 'protos.txt')):
            a, cv, b = l.split()
            fn[int(a, 16)] = max(int(b), 0) if cv != '__cdecl' else 0
            if int(b) < 0: FN_UNKNOWN.add(int(a, 16))
        for l in open(os.path.join(d, 'callsites_sig.txt')):
            a, cv, n, _ = l.split()
            site[int(a, 16)] = 4 * int(n) if cv != '__cdecl' else 0
            if cv == '__thiscall': THIS_SITES[int(a, 16)] = int(n)
            elif cv == '__cdecl': CDECL_SITES.add(int(a, 16))
        _PURGE = (fn, site)
    return _PURGE


def switch_targets(i, cmps):
    """jmp dword ptr [reg*4 + table]: its targets, bounded by the `cmp reg, n` before it on the path"""
    op = i.operands[0]
    if op.type != CX.X86_OP_MEM or op.mem.scale != 4 or op.mem.base != 0: return None
    r = lift.jump_table(i, None)
    if r is None: return None
    n = cmps.get(op.mem.index)
    return r[1][:n + 1] if n is not None else r[1]


_DEPTHS = {}


def call_argcs(s):
    """call address -> the number of arguments Ghidra gives the call marked there"""
    out = {}
    s = re.sub(r'\((/\*@[0-9a-f]+:(?:-?\d+|\?)\*/)(\*\*\(code \*\*\))', r'\1(\2', s)
    for mo in MARK_RE.finditer(s):
        rest = s[mo.end():mo.end() + 4000]
        skip = re.match(r'^(?:\s*(?:return\s+|[A-Za-z_][\w\.\[\]]*\s*=(?!=)\s*|\((?:[A-Za-z_]\w*\s*\**\s*)\)\s*))*', rest).end()
        rest = rest[skip:]
        if rest.startswith('(**(code **)'):
            close = match_paren(rest, 0)
            k = close + 1
            while 0 <= close and k < len(rest) and rest[k] in ' \t\n': k += 1
            if close < 0 or k >= len(rest) or rest[k] != '(': continue
        else:
            nm = re.match(r'[A-Za-z_]\w*\s*\(', rest)
            if not nm: continue
            k = nm.end() - 1
        aclose = match_paren(rest, k)
        if aclose < 0: continue
        inner = rest[k + 1:aclose].strip()
        out[int(mo.group(1), 16)] = len(split_args(inner)) if inner else 0
    return out


def call_depths(entry, argcs=None):
    """the stack depth (negative, below the entry stack pointer) at each call
    instruction of the function, arguments pushed; None where it cannot be
    followed. A call through a pointer that neither the run-time record nor a
    prototype covers is followed by inference: an `add esp, n` right after it is a
    caller-cleaned call (it pops nothing), otherwise the callee pops what was pushed
    since the previous call (stdcall, a COM or thiscall method); kept only when every
    path then agrees (the same depth where paths join, 0 at each ret)"""
    if entry in _DEPTHS: return _DEPTHS[entry]
    r = _call_depths(entry, argcs or {})
    if r is None: r = _call_depths(entry, None)
    _DEPTHS[entry] = r
    return r


def _call_depths(entry, infer):
    """infer: None, or the argument counts Ghidra gives each call (call_argcs)"""
    fn, site = purges()
    out, seen = {}, {}
    work = [(entry, 0, None, 0, {})]
    inferred = False
    while work:
        a, d, ebp, npush, cmps = work.pop()
        cmps = dict(cmps)
        while True:
            if a in seen:
                if inferred and seen[a] != d: return None
                break
            seen[a] = d
            i = lift.dis1(a)
            if i is None: break
            m, ops = i.mnemonic, i.operands
            nxt = a + i.size
            if m in ('ret', 'retn'):
                if inferred and d != 0: return None
                break
            if m == 'cmp' and ops[0].type == CX.X86_OP_REG and ops[1].type == CX.X86_OP_IMM:
                cmps[ops[0].reg] = ops[1].imm
            if m == 'push':
                d -= 2 if i.op_str.startswith('word') else 4
                npush += 1
            elif m == 'pop': d += 4
            elif m in ('pushal', 'pushad'): d -= 32
            elif m in ('popal', 'popad'): d += 32
            elif m in ('pushfd', 'pushf'): d -= 4
            elif m in ('popfd', 'popf'): d += 4
            elif m in ('sub', 'add') and ops[0].type == CX.X86_OP_REG and ops[0].reg == CX.X86_REG_ESP:
                if ops[1].type != CX.X86_OP_IMM: break
                d += -ops[1].imm if m == 'sub' else ops[1].imm
            elif m == 'mov' and ops[0].type == CX.X86_OP_REG and ops[0].reg == CX.X86_REG_EBP and ops[1].type == CX.X86_OP_REG and ops[1].reg == CX.X86_REG_ESP:
                ebp = d
            elif m == 'mov' and ops[0].type == CX.X86_OP_REG and ops[0].reg == CX.X86_REG_ESP and ops[1].type == CX.X86_OP_REG and ops[1].reg == CX.X86_REG_EBP:
                if ebp is None: break
                d = ebp
            elif m == 'leave':
                if ebp is None: break
                d = ebp + 4
            elif m == 'call':
                out[a] = d
                t = ops[0].imm & 0xffffffff if ops[0].type == CX.X86_OP_IMM else None
                p = fn.get(t) if t is not None else site.get(a)
                if infer is not None and t in FN_UNKNOWN: p = None
                if p is None and t is not None and infer is not None:
                    p = HDR_PURGE.get(t)
                    if p is not None: inferred = True
                if p is None and infer is not None:
                    n2 = lift.dis1(nxt)
                    caller = (n2 is not None and n2.mnemonic == 'add' and n2.operands[0].type == CX.X86_OP_REG
                              and n2.operands[0].reg == CX.X86_REG_ESP and n2.operands[1].type == CX.X86_OP_IMM)
                    # the pushes since the previous call or branch (the arguments; Ghidra's
                    # count where it saw none: it may list none for a call it could not follow)
                    n = npush or infer.get(a, 0)
                    p = 0 if caller else 4 * n
                    inferred = True
                if p is None: break                 # unknown callee: stop following
                d += p
                npush = 0
            else:
                try: _, wr = i.regs_access()
                except Exception: wr = []
                if CX.X86_REG_ESP in wr: break
            if m == 'jmp':
                if ops[0].type == CX.X86_OP_IMM: a = ops[0].imm & 0xffffffff; continue
                for t in switch_targets(i, cmps) or ():
                    work.append((t, d, ebp, npush, cmps))
                break
            if m.startswith('j') or m.startswith('loop'):
                npush = 0
                if ops[0].type == CX.X86_OP_IMM: work.append((ops[0].imm & 0xffffffff, d, ebp, npush, cmps))
            a = nxt
    return out


_ECX_STATE = {}


def ecx_at_calls(entry):
    """For each call instruction of the function reached from entry: whether ecx was written
    since the last call ('set', with the number of pushes since then), not written since a call
    ('clobbered': nothing the callee may read), or not written since entry ('entry'). Paths that
    disagree give None. What a call through a pointer needs and the run-time record lacks: a
    method's call sets ecx right before it, a plain function's does not."""
    if entry in _ECX_STATE: return _ECX_STATE[entry]
    out, seen = {}, {}
    work = [(entry, 'entry', 0, {}, frozenset())]
    steps = 0
    while work:
        a, st, npush, cmps, written = work.pop()
        cmps = dict(cmps)
        while True:
            steps += 1
            if steps > 20000: _ECX_STATE[entry] = {}; return {}
            key = (st, npush)
            if a in seen:
                if seen[a] != key: seen[a] = None
                break
            seen[a] = key
            try: i = lift.dis1(a)
            except Exception: i = None
            if i is None: break
            m, ops = i.mnemonic, i.operands
            nxt = a + i.size
            if m in ('ret', 'retn'): break
            if m == 'call':
                s2 = st
                op = ops[0]
                if st == 'vtload' and not (op.type == CX.X86_OP_MEM and op.mem.base == CX.X86_REG_ECX and op.mem.index == 0):
                    s2 = 'set'
                prev = out.get(a, (s2, npush))
                out[a] = (s2, npush) if prev == (s2, npush) else None
                st, npush = 'clobbered', 0
                a = nxt; continue
            try: rd, wr = i.regs_access()
            except Exception: rd, wr = [], []
            if m == 'push':
                # a callee-saved register pushed before anything wrote it: the prologue saving it,
                # not an argument
                op = ops[0]
                if not (st == 'entry' and op.type == CX.X86_OP_REG and op.reg in CALLEE_SAVED and op.reg not in written):
                    npush += 1
            elif m == 'sub' and ops[0].type == CX.X86_OP_REG and ops[0].reg == CX.X86_REG_ESP:
                npush = 0
            written = written | set(wr)
            if CX.X86_REG_ECX in wr:
                # mov ecx, [reg]: a vtable read into ecx for the call [ecx + n] that follows (COM)
                o = ops
                st = ('vtload' if m == 'mov' and len(o) == 2 and o[0].type == CX.X86_OP_REG and o[0].reg == CX.X86_REG_ECX
                      and o[1].type == CX.X86_OP_MEM and o[1].mem.index == 0 and o[1].mem.disp == 0
                      and o[1].mem.base not in (0, CX.X86_REG_ESP, CX.X86_REG_EBP, CX.X86_REG_ECX) else 'set')
            if m == 'cmp' and ops[0].type == CX.X86_OP_REG and ops[1].type == CX.X86_OP_IMM:
                cmps[ops[0].reg] = ops[1].imm
            if m == 'jmp':
                if ops[0].type == CX.X86_OP_IMM: a = ops[0].imm & 0xffffffff; continue
                for t in switch_targets(i, cmps) or ():
                    work.append((t, st, npush, cmps, written))
                break
            if m.startswith('j') or m.startswith('loop'):
                if ops[0].type == CX.X86_OP_IMM: work.append((ops[0].imm & 0xffffffff, st, npush, cmps, written))
            a = nxt
    _ECX_STATE[entry] = out
    return out


_PUSHES = {}


def push_args(entry):
    """call address -> what the pushes since the previous call pushed, last first (the first
    argument first): ('imm', K) for a constant, None for anything else; None for the whole call
    where paths disagree. For calls Ghidra gave no arguments though the callee takes some
    (`push 0; jne x; call f` with the push before the branch)."""
    if entry in _PUSHES: return _PUSHES[entry]
    out, seen = {}, {}
    work = [(entry, ())]
    steps = 0
    while work:
        a, pushes = work.pop()
        cmps = {}
        while True:
            steps += 1
            if steps > 50000: _PUSHES[entry] = {}; return {}
            ss = seen.setdefault(a, set())
            if pushes in ss or len(ss) > 4: break
            ss.add(pushes)
            try: i = lift.dis1(a)
            except Exception: i = None
            if i is None: break
            m, ops = i.mnemonic, i.operands
            if m in ('ret', 'retn'): break
            if m == 'call':
                v = tuple(reversed(pushes))
                out[a] = v if out.get(a, v) == v else None
                pushes = ()
                a += i.size; continue
            if m == 'push':
                op = ops[0]
                pushes = pushes + ((('imm', op.imm & 0xffffffff) if op.type == CX.X86_OP_IMM else None),)
            elif m == 'pop':
                pushes = pushes[:-1]
            else:
                try: _, wr = i.regs_access()
                except Exception: wr = []
                if CX.X86_REG_ESP in wr: pushes = ()        # sub/add esp: not plain pushes
            if m == 'cmp' and ops[0].type == CX.X86_OP_REG and ops[1].type == CX.X86_OP_IMM: cmps[ops[0].reg] = ops[1].imm
            if m == 'jmp':
                if ops[0].type == CX.X86_OP_IMM: a = ops[0].imm & 0xffffffff; continue
                for t in switch_targets(i, cmps) or (): work.append((t, pushes))
                break
            if m.startswith('j') or m.startswith('loop'):
                if ops[0].type == CX.X86_OP_IMM: work.append((ops[0].imm & 0xffffffff, pushes))
            a += i.size
    _PUSHES[entry] = out
    return out


STACK_ARGS = {}   # function name -> the number of arguments it takes on the stack (set by convert)


MARK_RE = re.compile(r'/\*@([0-9a-f]+):(-?\d+|\?)\*/')


def place_sites(s, entry):
    """Ghidra's /*@ADDRESS:DEPTH*/ call marks -> a Site{depth} first argument
    for the call that follows (the depth Ghidra could not follow comes from
    call_depths); marks with no usable depth are dropped."""
    ours = None

    def depth(a, d):
        nonlocal ours
        if d not in ('?', '2147483647'): return int(d)
        if ours is None:
            ours = call_depths(entry, call_argcs(s))
            # the inferred depths must agree with every depth Ghidra knew
            if any(dd not in ('?', '2147483647') and int(aa, 16) in ours and ours[int(aa, 16)] != int(dd)
                   for aa, dd in MARK_RE.findall(s)):
                ours = _call_depths(entry, None) or {}
        return ours.get(int(a, 16))
    # an indirect call's mark comes after its first "(": put it before
    s = re.sub(r'\((/\*@[0-9a-f]+:(?:-?\d+|\?)\*/)(\*\*\(code \*\*\))', r'\1(\2', s)
    purges()
    out, i = '', 0
    for mo in MARK_RE.finditer(s):
        out += s[i:mo.start()]
        i = mo.end()
        d = depth(mo.group(1), mo.group(2))
        rest = s[i:]
        if d is None: continue
        # Ghidra may mark the statement: skip "x = ", "return " and casts to the call
        skip = re.match(r'^(?:\s*(?:return\s+|[A-Za-z_][\w\.\[\]]*\s*=(?!=)\s*|\((?:[A-Za-z_]\w*\s*\**\s*)\)\s*))*', rest).end()
        out += rest[:skip]
        i += skip
        rest = rest[skip:]
        if rest.startswith('(**(code **)'):
            ca = int(mo.group(1), 16)
            ns = THIS_SITES.get(ca)
            tag = ':T%d' % ns if ns is not None else (':C' if ca in CDECL_SITES else '')
            vt = re.match(r'\(\*\*\(code \*\*\)\s*\(?\s*\*', rest) is not None   # through a vtable: vcall, as before
            if not tag and not vt:
                # not seen at run time: from the code before the call (ecx written since the last
                # call: a method, its arguments the pushes since; not written: a plain function)
                es = ecx_at_calls(entry).get(ca)
                if es is not None:
                    if es[0] == 'set': tag = ':T%d' % es[1]
                    elif es[0] == 'vtload': tag = ':V%d' % es[1]
                    elif es[0] in ('clobbered', 'entry'): tag = ':C%d' % es[1]   # ecx as the rewrite leaves it too
            out += '/*SITE%d%s*/' % (d, tag)   # picked up by rewrite_vcalls
            continue
        nm = re.match(r'([A-Za-z_]\w*)\s*\(', rest)
        if nm and nm.group(1) not in ('__ftol', '_CIasin', '_CIacos', '_CIpow'):
            close = match_paren(rest, nm.end() - 1)
            inner = rest[nm.end():close].strip()
            need = STACK_ARGS.get(nm.group(1), 0)
            if not inner and need:
                # Ghidra lost every argument: the constants the code pushed for this call, when that is all it pushed
                pa = push_args(entry).get(int(mo.group(1), 16))
                if pa and len(pa) >= need and all(p is not None for p in pa[:need]):
                    lost = ', '.join('0x%x' % p[1] for p in pa[:need])
                    out += '%s(Site{%d}, %s' % (nm.group(1), d, lost)
                    i += nm.end()
                    continue
            out += '%s(Site{%d}%s' % (nm.group(1), d, ', ' if inner else '')
            i += nm.end()
    return out + s[i:]


def full_eax_returns(f, funcs):
    """does the instruction before every ret of f write all of eax?"""
    nxt = min([g.addr for g in funcs.values() if g.addr > f.addr] or [f.addr + 0x1000])
    a, prev, rets = f.addr, None, 0
    while a < nxt:
        try: i = lift.dis1(a)
        except Exception: return False
        if i.mnemonic.startswith('ret'):
            rets += 1
            if prev is None: return False
            dst = prev.op_str.split(',')[0].strip()
            if dst != 'eax' or prev.mnemonic in ('cmp', 'test', 'push'): return False
        prev = i
        a += i.size
    return rets > 0


def access_sizes(f, funcs, addr):
    """the sizes of the memory accesses this function's instructions make with addr as the
    displacement (an indexed global: its element size)"""
    nxt = min([g.addr for g in funcs.values() if g.addr > f.addr] or [f.addr + 0x1000])
    out, a = set(), f.addr
    while a < nxt:
        try: i = lift.dis1(a)
        except Exception: break
        if i is None: break
        for op in i.operands:
            if op.type == CX.X86_OP_MEM and (op.mem.disp & 0xffffffff) == addr:
                if i.mnemonic == 'lea': out.add(-1)            # its address taken: no size known
                else: out.add(op.size)
        a += i.size
    return out


def eax_at_rets(entry):
    """what eax holds at every ret of the function: 'call' when it is what the last call on that
    path returned (or the entry's eax where no call came before), no instruction after that call
    writing it; ('const', K) when every path ends with eax set to the same constant K; None
    otherwise. A rewrite that returns nothing leaves the first as the original does (its calls
    set eax the same way), and the second when it sets K."""
    seen = {}
    work = [(entry, 'call')]
    outs = set()
    steps = 0
    while work:
        a, st = work.pop()
        cmps = {}
        while True:
            steps += 1
            if steps > 50000: return None
            if st in seen.setdefault(a, set()): break      # walked from here in this state already
            seen[a].add(st)
            if len(seen[a]) > 4: return None
            try: i = lift.dis1(a)
            except Exception: return None
            if i is None: return None
            m, ops = i.mnemonic, i.operands
            if m in ('ret', 'retn'):
                if st == 'dirty': return None
                outs.add(st)
                if len(outs) > 1: return None
                break
            if m == 'call': st = 'call'; a += i.size; continue
            try: _, wr = i.regs_access()
            except Exception: return None
            if any(r in wr for r in (CX.X86_REG_EAX, CX.X86_REG_AX, CX.X86_REG_AL, CX.X86_REG_AH)):
                if m == 'xor' and len(ops) == 2 and all(o.type == CX.X86_OP_REG and o.reg == CX.X86_REG_EAX for o in ops): st = ('const', 0)
                elif m == 'mov' and ops[0].type == CX.X86_OP_REG and ops[0].reg == CX.X86_REG_EAX and ops[1].type == CX.X86_OP_IMM: st = ('const', ops[1].imm & 0xffffffff)
                else: st = 'dirty'
            if m == 'cmp' and ops[0].type == CX.X86_OP_REG and ops[1].type == CX.X86_OP_IMM: cmps[ops[0].reg] = ops[1].imm
            if m == 'jmp':
                if ops[0].type == CX.X86_OP_IMM: a = ops[0].imm & 0xffffffff; continue
                t = switch_targets(i, cmps)
                if t is None: return None
                for x in t: work.append((x, st))
                break
            if m.startswith('j') or m.startswith('loop'):
                if ops[0].type == CX.X86_OP_IMM: work.append((ops[0].imm & 0xffffffff, st))
            a += i.size
    return outs.pop() if len(outs) == 1 else None


def eax_from_last_call(entry):
    return eax_at_rets(entry) == 'call'


_IMPORTS = None
def import_slots():
    """name -> its slot in the import table (tools/imports_gi.txt, as lift.py reads it)"""
    global _IMPORTS
    if _IMPORTS is None: _IMPORTS = {nm: slot for slot, (dll, nm) in lift.IMPORTS.items()}
    return _IMPORTS


def x87_consts(f, funcs):
    """the constants this function's x87 instructions read from memory at fixed addresses: the
    4-byte ones (floats) and the 8-byte ones (doubles), by value. Ghidra prints a float constant
    as its shortest decimal (1.1 for 1.1f = 1.10000002...), which C++ reads as the double 1.1."""
    import struct as _st
    nxt = min([g.addr for g in funcs.values() if g.addr > f.addr] or [f.addr + 0x1000])
    fl, db = set(), set()
    a = f.addr
    while a < nxt:
        try: i = lift.dis1(a)
        except Exception: break
        if i is None: break
        if i.mnemonic.startswith('f'):
            for op in i.operands:
                if op.type == CX.X86_OP_MEM and op.mem.base == 0 and op.mem.index == 0 and op.size in (4, 8):
                    try:
                        raw = lift.rd(op.mem.disp & 0xffffffff, op.size)
                        if op.size == 4: fl.add(_st.unpack('<f', raw)[0])
                        else: db.add(_st.unpack('<d', raw)[0])
                    except Exception: pass
        a += i.size
    return fl, db


def float_literals(stmts, f, funcs):
    """a decimal literal that is one of the function's float constants (and none of its doubles)
    becomes a float literal (1.1f): the value the x87 loads"""
    import struct as _st
    fl, db = x87_consts(f, funcs)
    if not fl: return stmts
    def fix(mo):
        t = mo.group(0)
        try: v = float(t)
        except ValueError: return t
        try: f32 = _st.unpack('<f', _st.pack('<f', v))[0]
        except (OverflowError, _st.error): return t   # beyond a float: not one
        if f32 in fl and f32 != v and v not in db: return t + 'f'   # a float literal: rounded to float, as loaded
        return t
    return re.sub(r'(?<![\w.])(?:\d+\.\d+(?:e[+-]?\d+)?|\d+e[+-]?\d+)(?![\w.])', fix, stmts)


def convert(f, funcs, natives_names):
    """C++ source for f, or (None, reason)."""
    if not f.ok: return None, 'signature'
    if f.purge == 2147483647: return None, 'purge unknown (a tail jump Ghidra could not follow)'
    rt = ctype(f.ret)
    if rt is None: return None, 'return type ' + f.ret
    body = f.body
    for bad in ('int3', 'halt_baddata', 'in_ST0', 'in_ST1', 'unaff_retaddr', 'in_GS', 'CONCAT62', 'CONCAT71', 'ExceptionList', 'in_DF', 'in_CF', 'in_ZF'):
        if bad in body: return None, bad
    # a callee that takes a register its decompilation reads before it writes (unaff_EBX: compiled
    # with a register convention, e.g. libjpeg's smoothing_ok expecting the cinfo in ebx): the
    # original caller sets that register, this C does not (gh_5c34f0 crashed every progressive JPEG)
    byname = getattr(convert, '_byname', None)
    if byname is None:
        byname = convert._byname = {g.name: g for g in funcs.values()}
    for callee in set(re.findall(r'\b([A-Za-z_]\w*)\s*\(', body)):
        g = byname.get(callee)
        if g is None or g is f: continue
        rm = re.search(r'\bunaff_(EAX|EBX|ECX|EDX|ESI|EDI|EBP)\b', g.body)
        if rm: return None, 'calls %s, which takes %s from its caller' % (callee, rm.group(1))
    lines = body.split('\n')
    # the declarations: from "{" to the first blank line
    assert lines[0].strip() == '{'
    k = 1
    decls = []
    while k < len(lines) and lines[k].strip() and DECL_RE.match(lines[k]) and not lines[k].strip().startswith('return'):
        decls.append(lines[k]); k += 1
    stmts = '\n'.join(lines[k:])
    # string labels carry the text (dots, backslashes, %...): name them by address
    stmts = re.sub(r'\b([su])_[^\s,;()\[\]{}]*?_([0-9a-f]{8})\b', lambda mo: '%s_%s' % (mo.group(1), mo.group(2)), stmts)
    stmts = float_literals(stmts, f, funcs)
    # "Load size is inaccurate": *(float *)this = param_1 * *this; a bare *X of an untyped pointer
    # (void *) on the right of a store through *(T *)X reads a T, not the 4 bytes C++ would take
    voids = {n for t, n in f.params if re.sub(r'\s', '', t) in ('void*', 'undefined*')}
    voids |= {m.group(3) for m in map(DECL_RE.match, decls) if m and re.sub(r'\s', '', m.group(1)) in ('void', 'undefined') and m.group(2) == '*'}
    def _rhs(mo):
        t, x, rhs = mo.group(1), mo.group(2), mo.group(3)
        if x not in voids: return mo.group(0)
        return '*(%s)%s =%s' % (t, x, re.sub(r'(?<![\w)\]])\*%s\b(?!\s*[\[(.])' % re.escape(x), '*(%s)%s' % (t, x), rhs))
    stmts = re.sub(r'\*\(([\w ]+\*)\)(\w+) =([^;\n]*)', _rhs, stmts)
    pre = []          # C++ declarations
    subst = {}        # names replaced in the statements
    frame = 0          # deepest stack variable
    # parameters on the stack, this in ecx
    this = f.cc == '__thiscall' and bool(f.params)   # the first parameter is ecx (named this or not)
    off = 4
    for idx, (t, n) in enumerate(f.params):
        ct = ctype(t)
        if ct is None: return None, 'param type ' + t
        if idx == 0 and this:
            pre.append('    %s %s = reg<%s>(e.ecx);' % (ct, 'this_' if n == 'this' else n, ct)); continue
        pre.append('    Ref<%s> %s{esp0 + 0x%xu};' % (ct, n, off))
        off += 8 if ct in ('double', 'U8', 'int64_t', 'uint64_t') else 4
    for d in decls:
        m = DECL_RE.match(d)
        if not m: return None, 'declaration ' + d.strip()
        t, stars, n, arr = m.group(1), m.group(2) or '', m.group(3), m.group(5)
        if n == 'this': n = 'this_'                  # a local Ghidra calls this (an object it passes on)
        ct = ctype(t + ' ' + stars)
        if ct is None: return None, 'local type ' + t + stars
        sm = re.match(r'^(?:local_|[a-z]*Stack_)([0-9a-f]+)$', n)
        if sm:
            o = int(sm.group(1), 16)
            frame = max(frame, o)
            if arr: pre.append('    P<%s> %s(esp0 - 0x%xu);' % (ct, n, o))
            else: pre.append('    Ref<%s> %s{esp0 - 0x%xu};' % (ct, n, o))
            continue
        if arr: return None, 'register array ' + n
        im = re.match(r'^in_stack_([0-9a-f]+)$', n)
        if im:
            pre.append('    Ref<%s> %s{esp0 + 0x%xu};' % (ct, n, int(im.group(1), 16))); continue
        rm = re.match(r'^(unaff|in)_(E[A-Z]{2}|FS_OFFSET)$', n)
        if rm:
            r = rm.group(2).lower()
            r = 'fs' if r == 'fs_offset' else r[1:] if r.startswith('e') and len(r) == 3 else r
            pre.append('    %s %s = reg<%s>(e.%s);' % (ct, n, ct, 'e' + r if r != 'fs' else 'fs')); continue
        if n == 'in_FPUControlWord':                 # the x87 control word as the function found it
            pre.append('    %s %s = (%s)mm().fcw;' % (ct, n, ct)); continue
        xm = re.match(r'^extraout_(E[A-Z]{2})(_\d+)?$', n)
        if xm:
            subst[n] = 'reg<%s>(mm().%s)' % (ct, xm.group(1).lower()); continue
        if n.startswith(('unaff_', 'in_', 'extraout_')): return None, 'register ' + n
        pre.append('    %s %s{};' % (ct, n))
    # globals as places in memory
    globs = {}
    for n, v in f.globs.items():
        sm = re.match(r'^([su])_.*_([0-9a-f]{8})$', n)
        globs['%s_%s' % sm.groups() if sm else n] = v
    for n, (a, ty, sz) in sorted(globs.items()):
        gt, isarr = gtype(ty)
        if gt is None: return None, 'global type %s %s' % (n, ty)
        if gt == 'void': gt = 'uint8_t'
        decl = 'P<%s>' % gt if isarr else 'Ref<%s>' % gt
        init = '(0x%xu)' % a if isarr else '{0x%xu}' % a
        pre.append('    %s %s%s;' % (decl, n, init))
        if re.search(r'\b_%s\b' % n, stmts):          # Ghidra's _DAT_: the same place read as another type
            pre.append('    %s _%s%s;' % (decl, n, init))
    # labels Ghidra did not list as globals: strings, data, code
    known = set(globs) | {'_' + n for n in globs}
    RAM = {'u': 'U4', 'i': 'int32_t', 'p': 'P<U4>', 'f': 'gfloat', 'c': 'char', 'b': 'uint8_t', 'd': 'double', 'pu': 'P<U4>', 'pi': 'P<int32_t>', 's': 'int16_t', 'us': 'uint16_t', 'uc': 'uint8_t'}
    for mo in sorted(set(re.findall(r'\bstack0x([0-9a-f]{8})\b', stmts))):   # a stack slot by its offset from entry esp
        pre.append('    Ref<U4> stack0x%s{esp0 + 0x%su};' % (mo, mo))
    for mo in sorted(set(re.findall(r'\b([a-z]{1,2})Ram([0-9a-f]{8})\b', stmts))):
        t = RAM.get(mo[0])
        if t is None: return None, 'absolute variable %sRam%s' % mo
        pre.append('    Ref<%s> %sRam%s{0x%su};' % (t, mo[0], mo[1], mo[1]))
    # a string's label with punctuation in it (s_%f,%f,%f_0060d6b8, s_Gametype_destructor_(ID_%08X):_s_0060cf40):
    # one name for its address
    # (not one the step above already named by address: s_0060e6e0,s_getTorque_0060e6d4 is two labels)
    stmts = re.sub(r'\b([su])_(?![0-9a-f]{8}(?![0-9A-Za-z_]))(\S*?)_(00[0-9a-f]{6})(?![0-9A-Za-z_])',
                   lambda mo: mo.group(0) if re.fullmatch(r'\w*', mo.group(2)) else '%s_str_%s' % (mo.group(1), mo.group(3)), stmts)
    for mo in sorted(set(re.findall(r'\b((?:s|u)_(?:\w*?_)?([0-9a-f]{8})|_?DAT_([0-9a-f]{8})|PTR_\w*?_([0-9a-f]{8})|LAB_([0-9a-f]{8}))\b', stmts))):
        n = mo[0]
        if n in known: continue
        known.add(n)
        a = int(next(x for x in mo[1:] if x), 16)
        if n.startswith(('s_', 'u_')): pre.append('    P<%s> %s(0x%xu);' % ('char' if n[0] == 's' else 'uint16_t', n, a))
        elif n.startswith('PTR_'): pre.append('    Ref<P<uint8_t>> %s{0x%xu};' % (n, a))
        elif n.startswith('LAB_'): pre.append('    Ref<code> %s{0x%xu};' % (n, a))
        else:
            # Ghidra did not say what is there: as a value a guess of 4 bytes, but indexed from its
            # address ((&DAT_x)[i*0x10c]) the element size decides every address: not guessed
            if re.search(r'\(\s*&_?%s\s*\)\s*\[' % re.escape(n.lstrip('_')), stmts):
                # the element size from the function's own accesses at that address: one size, or refused
                sz = access_sizes(f, funcs, a)
                et = {1: 'uint8_t', 2: 'uint16_t', 4: 'U4', 8: 'U8'}.get(next(iter(sz))) if len(sz) == 1 else None
                if et is None: return None, 'global %s of unknown type, indexed' % n
                # a place of that type: (&DAT_x)[i] indexes from its address
                pre.append('    Ref<%s> %s{0x%xu};' % (et, n.lstrip('_'), a))
                if n.startswith('_'): known.add(n.lstrip('_'))
                else: known.add('_' + n)
                if n.startswith('_') or re.search(r'\b_%s\b' % n, stmts):
                    pre.append('    Ref<%s> _%s{0x%xu};' % (et, n.lstrip('_'), a))
                continue
            pre.append('    Ref<U4> %s{0x%xu};' % (n, a))
    # the statements
    if not STACK_ARGS:
        for g in funcs.values():
            if g.ok and not g.varargs: STACK_ARGS[g.fname] = len(g.params) - (1 if g.conv == '__thiscall' and g.params else 0)
    s = place_sites(stmts, f.addr)
    s = re.sub(r'/\*SITE-?\d+(?::T\d+|:C\d*|:V\d+)?\*/(?!\(\*\*\(code)', '', s)
    s = rewrite_vcalls(s)
    # a call through a pointer rewrite_vcalls did not turn into vcall() would go out as a plain
    # cdecl call, the object pushed and ecx left as it was: wrong for every method
    if re.search(r'\(\*\*\(code\s*\*\*\)', s):
        if os.environ.get('G2N_DEBUG'):
            for ln in s.split('\n'):
                if re.search(r'\(\*\*\(code\s*\*\*\)', ln): sys.stderr.write('LEFT %x %s\n' % (f.addr, ln.strip()))
        return None, 'call through a pointer left untranslated'
    for n, r in subst.items():
        s = re.sub(r'\b%s\b' % n, r, s)
    s = s.replace('::caseD_', '__caseD_').replace('::switchD', '__switchD')
    s = re.sub(r'\bswitch\s*\(', 'switch ((uint32_t)', s)
    s = re.sub(r'\bFUN_([0-9a-f]{8})\b(?!\s*\()', lambda mo: 'P<code>(0x%su)' % mo.group(1), s)   # a function's address as a value
    # a named function as a value (a callback: Engine_arrayCtor(..., ResHandle_ctor_zero)): its address
    all_names = {getattr(g, 'fname', g.name): g.addr for g in funcs.values()}
    s = re.sub(r'(?<![\w.>])([A-Za-z_]\w*)\b(?!\s*\()', lambda mo: 'P<code>(0x%xu)' % all_names[mo.group(1)]
               if mo.group(1) in all_names and mo.group(1) != f.fname else mo.group(0), s)
    # Ghidra's -NAN / NAN as a constant (NAN(x) is its test)
    s = re.sub(r'(-?)\bNAN\b(?!\s*\()', lambda mo: '(%sstd::numeric_limits<double>::quiet_NaN())' % mo.group(1), s)
    # a switch on a float: Ghidra wrote the case labels as floats; the switch is on its bits
    def fcase(mo):
        import struct
        return 'case 0x%xu:' % struct.unpack('<I', struct.pack('<f', float(mo.group(1))))[0]
    s = re.sub(r'\bcase\s+(-?(?:\d+\.\d*(?:e[-+]?\d+)?|\d+e[-+]?\d+))\s*:', fcase, s)
    s = re.sub(r'\bthis\b', 'this_', s)

    def cast(mo):
        ct = ctype(mo.group(1))
        return '(%s)' % ct if ct else mo.group(0)
    s = CAST_RE.sub(cast, s)
    s = TOKEN_RE.sub(lambda mo: BASE[mo.group(1)] if not BASE[mo.group(1)].startswith('P<') else mo.group(0), s)
    # calls to other functions: their wrappers
    used = set()
    for mo in re.finditer(r'\b([A-Za-z_]\w*)\s*\(', s):
        used.add(mo.group(1))
    by_name = {g.fname: g for g in funcs.values() if g.ok}
    wraps = []
    for n in sorted(used):
        g = by_name.get(n)
        if g is None and n in import_slots():   # a Win32 import: through its slot, as the translation calls it
            wraps.append('template <class... A> inline CallR %s(const A&... a) {\n    return callImport(0x%xu, "%s", a...);\n}' % (n, import_slots()[n], n))
            continue
        if g is None:
            fm = re.match(r'^FUN_([0-9a-f]{8})$', n)
            if fm:   # not decompiled on its own: called as Ghidra's call site has it
                wraps.append('template <class... A> inline CallR %s(const A&... a) {\n    return call(0x%su, a...);\n}' % (n, fm.group(1)))
            continue
        w = wrapper(g)
        if w is None: return None, 'callee ' + n
        wraps.append(w)
    # an argument Ghidra casts to (double) in a call: the original pushes 8 bytes (fstp qword):
    # a float through `...` promoted to double (0x4291E0 calls Engine_CallNamedMethod(obj,
    # "control", 0, 3, (double)t, 0x4f): passed as 4 bytes the arguments after it shifted, and
    # painting the car crashed in the allocator). A plain double argument stays a float (x87).
    s = wrap_double_args(s, set(by_name) | set(import_slots()))
    # a call given fewer arguments than the callee takes: Ghidra lost them (0x42D6A0's
    # `GameRef_queueActiveCollision();` for `push edi; call 0x498810`): the callee would read
    # whatever was on the stack. The quick race and the demo crashed on it.
    for mo in re.finditer(r'\b([A-Za-z_]\w*)\s*\(', s):
        g = by_name.get(mo.group(1))
        if g is None or g.varargs or not g.params: continue
        end = match_paren(s, mo.end() - 1)
        if end < 0: continue
        inner = re.sub(r'^\s*Site\{[^}]*\}\s*,?', '', s[mo.end():end])
        need = len(g.params) - (1 if g.conv == '__thiscall' else 0)   # a this passed on in ecx Ghidra leaves out
        if len(split_args(inner) if inner.strip() else []) < need:
            return None, 'call to %s with fewer arguments than it takes' % g.fname
    flags = 'x86::kStack | x86::kNoEax' if rt == 'void' else 'x86::kStack'
    regs = retlive().get(f.addr, '')
    # Ghidra says it returns nothing, but a caller reads eax after the call (DynArray_PushGrow
    # returns the new element's index): the rewrite would leave eax wrong, and unchecked
    eax_k = None
    if rt == 'void' and 'eax' in regs:
        er = eax_at_rets(f.addr)
        if er is None: return None, 'returns nothing, but callers read eax'
        if er != 'call': eax_k = er[1]     # every path leaves the same constant
        flags = 'x86::kStack'      # eax is the last call's (or the constant), as the original's: the check compares it
    if 'ecx' in regs: flags += ' | x86::kEcx'
    if 'edx' in regs: flags += ' | x86::kEdx'
    if rt == 'void' and eax_k is not None: setres = '    body(esp0, e);\n    m.eax = 0x%xu;' % eax_k
    elif rt == 'void': setres = '    body(esp0, e);'
    elif rt in ('double', 'gfloat'): setres = '    m.fpush((double)body(esp0, e));'
    elif rt in ('U8', 'int64_t', 'uint64_t'): setres = '    const uint64_t r = (uint64_t)body(esp0, e);\n    m.eax = (uint32_t)r; m.edx = (uint32_t)(r >> 32);'
    elif rt in ('bool', 'char', 'uint8_t', 'int16_t', 'uint16_t') and full_eax_returns(f, funcs):
        # Ghidra says a byte or a short, but every return of the original sets all of eax (xor eax,eax;
        # mov eax,1): callers read all of it
        setres = '    m.eax = %s;' % {'bool': '(body(esp0, e) ? 1u : 0u)', 'char': '(uint32_t)(uint8_t)body(esp0, e)', 'uint8_t': '(uint32_t)(uint8_t)body(esp0, e)',
                                      'int16_t': '(uint32_t)(uint16_t)body(esp0, e)', 'uint16_t': '(uint32_t)(uint16_t)body(esp0, e)'}[rt]
    elif rt == 'bool': setres = '    m.eax = (m.eax & ~0xffu) | (body(esp0, e) ? 1u : 0u);'
    elif rt in ('char', 'uint8_t'): setres = '    m.eax = (m.eax & ~0xffu) | (uint8_t)body(esp0, e);'
    elif rt in ('int16_t', 'uint16_t'): setres = '    m.eax = (m.eax & ~0xffffu) | (uint16_t)body(esp0, e);'
    else: setres = '    m.eax = bits(body(esp0, e));'
    purge = f.purge if f.purge > 0 else 0
    name = 'gh_%x' % f.addr
    pdepth, saves = prologue(f.addr)
    frame = pdepth if pdepth >= frame else max(frame + 0x10, 0x20)   # the original's depth unless Ghidra's variables go deeper
    saved = '\n'.join('        store<uint32_t>(esp0 - 0x%xu, e.%s);' % (o, r) for o, r in saves)
    src = '''// Generated by tools/ghidra2native.py from Ghidra's decompilation of
// 0x%(addr)X %(gname)s - do not edit; regenerate.
#include "gh.h"

namespace slrr {
namespace gh {
namespace {
%(wraps)s

%(rt)s body(uint32_t esp0, const Entry& e) {
    (void)esp0; (void)e;
%(pre)s
%(stmts)s
} // namespace
} // namespace gh

void h_%(name)s(x86::M& m) {
    x86::nativeEntryF(m, 0x%(addr)xu, [](x86::M& m) {
        using namespace gh;
        const uint32_t esp0 = m.esp;
        Frame frame(m, esp0);
        const Entry e{m.eax, m.ecx, m.edx, m.ebx, m.esi, m.edi, m.ebp, m.fsbase};
%(saved)s
        m.esp = esp0 - 0x%(frame)xu;
%(setres)s
        m.esp = esp0 + 4 + %(purge)du;
    }, "%(name)s", %(flags)s);
}
} // namespace slrr
''' % dict(addr=f.addr, gname=f.name, wraps='\n'.join(wraps), rt=rt, pre='\n'.join(pre), stmts=s.rstrip()[:-1].rstrip() + '\n}',
           name=name, frame=frame, saved=saved, setres='\n'.join('    ' + l for l in setres.split('\n')), purge=purge, flags=flags)
    return src, name


def main():
    funcs = parse(sys.argv[1])
    outdir = sys.argv[2]
    os.makedirs(outdir, exist_ok=True)
    made = []
    for a in sys.argv[3:]:
        f = funcs.get(int(a, 16))
        if f is None:
            print('%s: not decompiled' % a); continue
        src, why = convert(f, funcs, None)
        if src is None:
            print('%x %s: %s' % (f.addr, f.name, why)); continue
        open(os.path.join(outdir, '%s.cpp' % why), 'w').write(src)
        made.append('%x=%s' % (f.addr, why))
    print('converted %d' % len(made))
    for m in made: print('MADE', m)


if __name__ == '__main__':
    main()
