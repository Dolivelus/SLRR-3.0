#!/usr/bin/env python3
"""Decompile a TUFA class file back to the game's Java.

    tufa_decompile.py File.class [...]      print the source
    tufa_decompile.py -o DIR File.class...  write DIR/<Name>.java

Local and parameter names are not stored in a class file: locals come out as
v1, v2..., parameters as p1, p2... Comments are lost for the same reason.
Anything it cannot reconstruct raises, or is marked /*UNSTRUCTURED*/.
"""
import os, re, struct, sys
sys.path.append(os.path.dirname(os.path.abspath(__file__)))
from tufa_dump import parse, cstr

ASSIGN = {35: '=', 36: '*=', 37: '/=', 38: '%=', 39: '+=', 40: '-=', 41: '<<=', 42: '>>=',
          43: '>>>=', 44: '&=', 45: '^=', 46: '|=', 50: '&=', 51: '^='}
# selector -> (text, precedence)
BINARY = {1: ('||', 3), 2: ('&&', 4), 3: ('|', 5), 4: ('^', 6), 5: ('&', 7), 7: ('==', 8), 6: ('!=', 8),
          11: ('<', 9), 10: ('>', 9), 9: ('<=', 9), 8: ('>=', 9), 14: ('<<', 10), 13: ('>>', 10),
          12: ('>>>', 10), 16: ('+', 11), 15: ('-', 11), 19: ('*', 12), 18: ('/', 12), 17: ('%', 12)}
UNARY = {22: '-', 21: '!', 20: '~'}
INCDEC = {23: ('', '++'), 24: ('', '--'), 25: ('++', ''), 26: ('--', '')}
PRIM = {'I': 'int', 'F': 'float', 'Z': 'boolean', 'B': 'byte', 'C': 'char', 'S': 'short',
        'J': 'long', 'D': 'double', 'V': 'void'}
ATOM = 20
STEP = re.compile(r'^(\+\+|--)?[\w.]+(\+\+|--| [-+*/]= .*)?$')


class Names:
    """Class names as written in source, with the imports they need."""
    def __init__(self, me):
        self.me, self.package = me, me.rsplit('.', 1)[0] if '.' in me else ''
        self.imports = {}

    def cls(self, full):
        simple = full.rsplit('.', 1)[-1]
        pkg = full[:-len(simple) - 1]
        if pkg and pkg not in (self.package, 'java.lang'):
            if self.imports.setdefault(simple, full) != full:
                return full
        return simple

    def type(self, desc):
        dims = len(desc) - len(desc.lstrip('['))
        d = desc[dims:]
        if d.startswith('L'):
            base = self.cls(d[1:].rstrip(';'))
        elif d in PRIM:
            base = PRIM[d]
        else:
            base = self.cls(d)
        return base + '[]' * dims


def split_descs(s):
    out, i = [], 0
    while i < len(s):
        j = i
        while s[j] == '[':
            j += 1
        if s[j] == 'L':
            j = s.index(';', j)
        out.append(s[i:j + 1])
        i = j + 1
    return out


class E:
    def __init__(self, text, prec=ATOM):
        self.text, self.prec = text, prec

    def at(self, need):
        return '(' + self.text + ')' if self.prec < need else self.text


def escape(s):
    out = []
    for c in s:
        if c in '\\"':
            out.append('\\' + c)
        elif c == '\n':
            out.append('\\n')
        elif c == '\t':
            out.append('\\t')
        elif c == '\r':
            out.append('\\r')
        else:
            out.append(c)
    return '"' + ''.join(out) + '"'


def f32(x):
    try:
        return struct.unpack('<f', struct.pack('<f', x))[0]
    except OverflowError:
        return float('inf')


def engine_float(text):
    """A decimal literal as the engine's compiler reads it (engineFloat in
    compiler.cpp): the fraction is summed digit by digit in single precision."""
    whole, _, frac = text.partition('.')
    v, m = f32(int(whole) & 0xFFFFFFFF), 1.0
    for d in frac:
        m = f32(m / 10.0)
        v = f32(v + f32(int(d) * m))
    return v


FLOATS = {}


def fl(bits):
    """Digits that compile back to exactly these bits, the shortest found."""
    if bits in FLOATS:
        return FLOATS[bits]
    v = struct.unpack('<f', struct.pack('<I', bits))[0]
    sign, a = ('-' if bits >> 31 else ''), abs(v)
    best = None
    for places in range(1, 13):
        unit = 10.0 ** -places
        for step in sorted(range(-40, 41), key=abs):
            c = a + step * unit
            if c < 0 or not c < 4294967296.0:
                continue
            text = '%.*f' % (places, c)
            if struct.pack('<f', engine_float(text)) == struct.pack('<f', a):
                best = text
                break
        if best:
            break
    if best is None:                        # no spelling gives these bits
        best = '%.9g' % a
        if 'e' not in best and '.' not in best:
            best += '.0'
    FLOATS[bits] = sign + best
    return sign + best


def signed(v):
    return v - (1 << 32) if v & 0x80000000 else v


def unchain(e):
    """A receiver that was evaluated as a value, not read as a chain of names."""
    t = e.at(ATOM)
    return '(' + t + ')' if re.match(r'^[\w$.]+$', t) else t


class Stmt:
    def __init__(self, kind, start, end, **kw):
        self.kind, self.start, self.end = kind, start, end
        self.__dict__.update(kw)


class Method:
    """One tree: the stack program -> a list of flat statements."""
    def __init__(self, cons, nodes, names, local_names):
        self.cons, self.nodes, self.names = cons, nodes, names
        self.locals = dict(local_names)
        self.count = 0
        self.field_init = None
        self.stmts = self.run()

    def s(self, i):
        return cstr(self.cons, i)

    def run(self):
        n, st, out = self.nodes, [], []
        start, i = 0, 0
        chain = None            # [wanted, parts]
        argstack = []           # arguments of the call being assembled: (args, stack depth)
        last = None
        cases = []

        def emit(kind, **kw):
            out.append(Stmt(kind, start, i + 1, **kw))

        def link(text):
            if chain is None:
                st.append(E(text))
            else:
                chain[1].append(text)

        def close_chain():
            nonlocal chain
            if chain is not None and len(chain[1]) == chain[0]:
                st.append(E('.'.join(chain[1])))
                chain = None

        while i < len(n):
            op, slot, imm = n[i]
            if not st and chain is None and not argstack:
                start = i
            if op == 0x07:
                if imm == 28 or imm == 27:
                    pass
                elif imm == 30:
                    st.append(E('new'))
                elif imm in (31, 32, 33):
                    pass
                elif imm in BINARY:
                    b, a = st.pop(), st.pop()
                    t, p = BINARY[imm]
                    st.append(E('%s %s %s' % (a.at(p), t, b.at(p + 1)), p))
                elif imm in UNARY:
                    a = st.pop()
                    t = a.at(14)
                    if t.startswith(UNARY[imm]):
                        t = '(' + t + ')'
                    st.append(E(UNARY[imm] + t, 13))
                elif imm in INCDEC:
                    pre, post = INCDEC[imm]
                    st.append(E(pre + st.pop().at(14) + post, 13))
                elif imm in ASSIGN:
                    lhs, rhs = st.pop(), st.pop()
                    st.append(E('%s %s %s' % (lhs.text, ASSIGN[imm], rhs.text), 1))
                elif imm == 0:
                    b, a, c = st.pop(), st.pop(), st.pop()
                    st.append(E('%s ? %s : %s' % (c.at(3), a.at(2), b.at(2)), 2))
                else:
                    raise ValueError('operator %d at node %d' % (imm, i))
            elif op == 0x08:
                if imm == 27:
                    emit('expr', text=st.pop().text)
                elif imm == 34:
                    emit('expr', text=st.pop().text, ctorcall=True)
                elif imm in INCDEC:
                    pre, post = INCDEC[imm]
                    emit('expr', text=pre + st.pop().at(14) + post)
                elif imm in ASSIGN:
                    lhs, rhs = st.pop(), st.pop()
                    emit('expr', text='%s %s %s' % (lhs.text, ASSIGN[imm], rhs.text))
                else:
                    raise ValueError('statement operator %d at node %d' % (imm, i))
            elif op == 0x0B:
                v = signed(imm)
                st.append(E('0x%08X' % imm if v < 0 or v > 0xFFFFFF else str(v)))
            elif op == 0x0A:
                t = fl(imm)
                st.append(E(t, 13 if t.startswith('-') else ATOM))
            elif op == 0x0D:
                st.append(E('true' if imm else 'false'))
            elif op == 0x0C:
                st.append(E('null'))
            elif op == 0x09:
                st.append(E(escape(self.s(imm))))
            elif op == 0x0E:
                c = self.cons[imm]
                pack = self.s(c[1])                     # cars\x.rpk, written cars.x
                if pack.lower().endswith('.rpk'):
                    pack = pack[:-4]
                st.append(E('%s:0x%08Xr' % (pack.replace('\\', '.'), c[2])))
            elif op == 0x11:
                chain = [imm, []]
            elif op == 0x01:
                link(self.locals.get(imm, 'this' if imm == 0 else 'v?%d' % imm))
                close_chain()
            elif op == 0x19 and last == (0x07, 33):
                a = st.pop()
                st.append(E('(%s)%s' % (self.names.cls(self.s(imm)), a.at(14)), 13))
            elif op == 0x19:
                link(self.names.cls(self.s(imm)))
                close_chain()
            elif op == 0x1B:
                full = self.s(imm)
                parts = full.split('.')
                # "owner.name.desc": the descriptor of a class type has dots of its own
                k = next((j for j in range(1, len(parts)) if parts[j][:1] in '[L' and
                          (parts[j].startswith('[') or parts[j].startswith('Ljava') or parts[j].endswith(';'))), None)
                name = parts[k - 1] if k else parts[-2]
                link(name)
                close_chain()
            elif op == 0x1C:
                if chain is None:
                    st.append(E(unchain(st.pop()) + '.' + self.s(imm)))
                else:
                    link(self.s(imm))
                    close_chain()
            elif op == 0x06:
                d = self.s(imm)
                if last == (0x07, 31):
                    size = st.pop()
                    # the constant is the array's own type: int[] for new int[n]
                    base = self.names.type(d)
                    head, dims = base.rstrip('[]'), base.count('[]')
                    st.append(E('new %s[%s]%s' % (head, size.text, '[]' * (dims - 1))))
                elif last == (0x07, 32):
                    a = st.pop()
                    st.append(E('%s instanceof %s' % (a.at(10), self.names.type(d)), 9))
                elif last == (0x07, 33):
                    a = st.pop()
                    st.append(E('(%s)%s' % (self.names.type(d), a.at(14)), 13))
                else:
                    st.append(E(self.names.type(d)))     # the type after `new`
            elif op == 0x02:
                self.count += 1
                name = 'v%d' % self.count
                self.locals[imm] = name
                typ = self.names.type(self.s(n[i + 1][2]))
                i += 1
                if i + 1 < len(n) and n[i + 1][0] == 0x2C:
                    pending = (typ, name, imm)
                    i += 1
                    st.append(E('decl'))
                    st[-1].decl = pending
                else:
                    emit('decl', type=typ, name=name, slot=imm, init=None)
            elif op == 0x2D:
                value, marker = st.pop(), st.pop()
                typ, name, sl = marker.decl
                emit('decl', type=typ, name=name, slot=sl, init=value.text)
            elif op == 0x20:
                a, idx = st.pop(), st.pop()
                st.append(E('%s[%s]' % (a.at(ATOM), idx.text)))
            elif op == 0x27:
                args = st[len(st) - imm:] if imm else []
                del st[len(st) - imm:]
                argstack.append((args, len(st)))
            elif op == 0x24:
                pass
            elif op in (0x1A, 0x12, 0x25):
                args, depth = argstack.pop()
                if op == 0x1A:
                    head = self.s(imm).split('.(', 1)[0]
                    name = head.rsplit('.', 1)[-1]
                else:
                    name = self.s(imm)
                argtext = ', '.join(a.text for a in args)
                recv = ''
                if chain is not None:
                    recv = '.'.join(chain[1])
                    chain = None
                elif len(st) > depth:
                    recv = unchain(st.pop())
                st.append(E('%s%s(%s)' % (recv + '.' if recv else '', name, argtext)))
            elif op in (0x22, 0x23):
                args, _ = argstack.pop()
                st.append(E('%s(%s)' % ('super' if op == 0x23 else 'this', ', '.join(a.text for a in args))))
            elif op == 0x26:
                args, _ = argstack.pop()
                st.append(E('super.%s(%s)' % (self.s(imm), ', '.join(a.text for a in args))))
            elif op == 0x21:
                args, _ = argstack.pop()
                typ, marker = st.pop(), st.pop()
                assert marker.text == 'new'
                st.append(E('new %s(%s)' % (typ.text, ', '.join(a.text for a in args)), 14))
            elif op in (0x04, 0x05):
                i += 1                              # the short-circuit jump
                assert n[i][0] == 0x14
            elif op == 0x15:
                emit('if', cond=st.pop(), target=i + signed(imm))
            elif op == 0x14:
                emit('jump', target=i + signed(imm))
            elif op == 0x16:
                emit('dowhile', cond=st.pop(), target=i + signed(imm))
            elif op == 0x28:
                emit('return', text=st.pop().text)
            elif op in (0x29, 0x2A):
                j = i + 1
                while j < len(n) and n[j][0] == 0x03:
                    j += 1
                if j < len(n) and n[j][0] == 0x2B and any(x[0] != 0x03 for x in n[j + 1:]):
                    emit('return', text=None)
            elif op == 0x17:
                v = st.pop()
                cases.append((v.text, i + signed(imm)))
            elif op == 0x18:
                subject = st.pop()
                assert n[i + 1][0] == 0x14
                i += 1
                emit('switch', subject=subject.text, cases=cases, default=i + signed(n[i][2]))
                cases = []
            elif op == 0x10:
                self.field_init = st.pop().text
            elif op in (0x03, 0x2B):
                pass
            else:
                raise ValueError('node 0x%02X at %d' % (op, i))
            last = (op, imm)
            i += 1
        if st:
            raise ValueError('%d values left on the stack' % len(st))
        return out


class Structure:
    """Flat statements with jumps -> nested blocks."""
    def __init__(self, m):
        self.m, self.s = m, m.stmts
        self.bad = 0

    def index(self, node):
        """The first statement at or after a node."""
        for k, st in enumerate(self.s):
            if st.start >= node:
                return k
        return len(self.s)

    def released_after(self, node):
        out, n = set(), self.m.nodes
        while node < len(n) and n[node][0] == 0x03:
            out.add(n[node][2])
            node += 1
        return out

    def block(self, lo, hi, brk, cont, ind, used=frozenset()):
        out, k = [], lo
        pad = '    ' * ind
        while k < hi:
            st = self.s[k]
            back = None
            for j in range(hi - 1, k - 1, -1):
                q = self.s[j]
                if q.kind in ('jump', 'dowhile') and q.target <= q.end - 1 and self.index(q.target) == k \
                        and j not in used and q.target != cont_node(cont, self):
                    back = j
                    break
            if back is not None:
                k = self.loop(k, back, ind, out, used | {back}, brk, cont)
                continue
            if st.kind == 'expr':
                out.append(pad + st.text + ';')
            elif st.kind == 'decl':
                out.append(pad + '%s %s%s;' % (st.type, st.name, '' if st.init is None else ' = ' + st.init))
            elif st.kind == 'return':
                out.append(pad + ('return;' if st.text is None else 'return %s;' % st.text))
            elif st.kind == 'jump':
                t = self.index(st.target)
                if t == brk:
                    out.append(pad + 'break;')
                elif t == cont:
                    out.append(pad + 'continue;')
                elif not (t == hi and k == hi - 1):
                    self.bad += 1
                    out.append(pad + '/*UNSTRUCTURED jump to %d*/' % st.target)
            elif st.kind == 'if':
                t = self.index(st.target)
                if t > hi:
                    self.bad += 1
                    out.append(pad + '/*UNSTRUCTURED if*/')
                    t = hi
                els = None
                then_hi = t
                if t - 1 > k and self.s[t - 1].kind == 'jump':
                    e = self.index(self.s[t - 1].target)
                    if e not in (brk, cont) and t <= e <= hi:
                        els, then_hi = e, t - 1
                    elif e == hi and e not in (brk, cont):
                        els, then_hi = e, t - 1
                out.append(pad + 'if (%s) {' % st.cond.text)
                out += self.block(k + 1, then_hi, brk, cont, ind + 1, used)
                if els is not None:
                    body = self.block(t, els, brk, cont, ind + 1, used)
                    if body and body[0].startswith('    ' * (ind + 1) + 'if (') and self.single_if(body, ind + 1):
                        first = body[0][len(pad) + 4:]
                        out.append(pad + '} else ' + first)
                        out += [ln[4:] for ln in body[1:]]
                        k = els
                        continue
                    out.append(pad + '} else {')
                    out += body
                    out.append(pad + '}')
                    k = els
                    continue
                out.append(pad + '}')
                k = t
                continue
            elif st.kind == 'switch':
                k = self.switch(k, hi, ind, out, used, cont)
                continue
            else:
                self.bad += 1
                out.append(pad + '/*UNSTRUCTURED %s*/' % st.kind)
            k += 1
        return out

    @staticmethod
    def single_if(body, ind):
        """Is this block one if statement and nothing after it?"""
        pad = '    ' * ind
        tops = [ln for ln in body[1:] if ln.startswith(pad) and not ln.startswith(pad + ' ')]
        return all(t.startswith(pad + '}') for t in tops)

    def loop(self, k, back, ind, out, used, outer_brk, outer_cont):
        pad = '    ' * ind
        head, tail = self.s[k], self.s[back]
        end = back + 1
        if tail.kind == 'dowhile':
            out.append(pad + 'do {')
            out += self.block(k, back, end, back, ind + 1, used)
            out.append(pad + '} while (%s);' % tail.cond.text)
            return end
        cond, first = None, k
        if head.kind == 'if' and self.index(head.target) == end:
            cond, first = head.cond.text, k + 1
        # a `continue` that goes to neither end of the body aims at a for's update
        update_at = None
        for j in range(first, back):
            q = self.s[j]
            if q.kind == 'jump' and q.target > q.end - 1:
                t = self.index(q.target)
                # a jump just before an `if` target skips its else: not a continue
                else_skip = any(x.kind == 'if' and self.index(x.target) == j + 1 for x in self.s[first:j])
                if first < t < back and not else_skip and all(x.kind == 'expr' for x in self.s[t:back]):
                    update_at = t
        # a for's own variables are released right after its back jump
        gone = self.released_after(tail.end)
        inits = []
        j = k - 1
        while j >= 0 and self.s[j].kind == 'decl' and self.s[j].slot in gone and out \
                and (not inits or self.s[j].type == inits[0].type):
            inits.insert(0, self.s[j])
            out.pop()
            j -= 1
        if inits or update_at is not None:
            if update_at is None:
                update_at = back
                q = self.s[back - 1]
                # the last statement is the update only if it steps something and
                # nothing in the body jumps over it (then it is inside an if)
                if back - 1 >= first and q.kind == 'expr' and STEP.match(q.text) and \
                        not any(x.kind in ('if', 'jump') and back - 1 < self.index(x.target) <= back
                                for x in self.s[first:back - 1]):
                    update_at = back - 1
            init = ', '.join(('' if i else d.type + ' ') + d.name + ('' if d.init is None else ' = ' + d.init)
                             for i, d in enumerate(inits))
            upd = ', '.join(x.text for x in self.s[update_at:back])
            out.append(pad + 'for (%s; %s; %s) {' % (init, cond or '', upd))
            out += self.block(first, update_at, end, update_at, ind + 1, used)
        else:
            out.append(pad + 'while (%s) {' % (cond or 'true'))
            out += self.block(first, back, end, k, ind + 1, used)
        out.append(pad + '}')
        return end

    def switch(self, k, hi, ind, out, used, cont):
        pad = '    ' * ind
        st = self.s[k]
        labels = {}
        for text, node in st.cases:
            labels.setdefault(self.index(node), []).append(text)
        dflt = self.index(st.default)
        last = max(list(labels) + [k + 1])
        breaks = [self.index(q.target) for q in self.s[k + 1:hi]
                  if q.kind == 'jump' and q.target > q.end - 1 and self.index(q.target) != cont]
        breaks = [b for b in breaks if last < b <= hi]
        end = max(breaks) if breaks else max(dflt, last)
        if dflt < end:
            labels.setdefault(dflt, []).append(None)
        if not breaks and not (dflt < end):
            end = max(dflt, last)
        marks = sorted(labels)
        out.append(pad + 'switch (%s) {' % st.subject)
        for a, b in zip(marks, marks[1:] + [end]):
            for text in labels[a]:
                out.append(pad + '    ' + ('default:' if text is None else 'case %s:' % text))
            out += self.block(a, b, end, cont, ind + 2, used)
        out.append(pad + '}')
        return end


def cont_node(cont, s):
    return s.s[cont].start if cont is not None and cont < len(s.s) else -1


def modifiers(flags):
    return ''.join(w + ' ' for bit, w in ((1, 'public'), (4, 'private'), (2, 'protected'), (8, 'static'),
                                           (0x20, 'final'), (0x10, 'synchronized'), (0x40, 'native'),
                                           (0x80, 'abstract')) if flags & bit)


def decompile(mod, names):
    """-> (simple class name, the class's source, problems)"""
    cons = mod['cons']
    s = lambda i: cstr(cons, i)
    me, sup = s(mod['clss'][2]), s(mod['clss'][3])
    simple = me.rsplit('.', 1)[-1]
    problems, body = [], []
    head = '%sclass %s' % (modifiers(mod['clss'][1]), simple)
    if sup != 'java.lang.Object' and not sup.startswith('?'):
        head += ' extends ' + names.cls(sup)

    for ph, flags, name, desc, init in mod['fields']:
        line = '    %s%s%s %s' % ('static ' if ph == 0 and not flags & 8 else '', modifiers(flags),
                                  names.type(s(desc)), s(name))
        if init != 0xFFFFFFFF:
            try:
                m = Method(cons, mod['trees'][init], names, {})
                line += ' = ' + m.field_init
            except Exception as ex:
                problems.append('field %s: %s' % (s(name), ex))
                line += ' /*FAILED*/'
        body.append(line + ';')

    for ph, flags, name, desc, tree, nlocals in mod['methods']:
        mname, d = s(name), s(desc)
        params = split_descs(d[1:d.index(')')])
        static = ph == 0
        local_names, slot, plist = ({} if static else {0: 'this'}), (0 if static else 1), []
        for k, p in enumerate(params, 1):
            # the engine numbers parameters from the last one
            local_names[slot + len(params) - k] = 'p%d' % k
            plist.append('%s p%d' % (names.type(p), k))
        if mname == '<init>':
            sig = '%s%s(%s)' % (modifiers(flags), simple, ', '.join(plist))
        else:
            sig = '%s%s %s(%s)' % (modifiers(flags), names.type(d[d.index(')') + 1:]), mname, ', '.join(plist))
        body.append('')
        if flags & (0x40 | 0x80) or tree == 0xFFFFFFFF:
            body.append('    %s;' % sig)
            continue
        try:
            m = Method(cons, mod['trees'][tree], names, local_names)
            stmts = m.stmts
            if mname == '<init>' and stmts and getattr(stmts[0], 'ctorcall', False) and stmts[0].text == 'super()':
                stmts = m.stmts = stmts[1:]        # the compiler puts it back
            st = Structure(m)
            lines = st.block(0, len(stmts), None, None, 2)
            if st.bad:
                problems.append('%s: %d jumps not structured' % (mname, st.bad))
            body.append('    %s\n    {' % sig)
            body += lines
            body.append('    }')
        except Exception as ex:
            problems.append('%s: %s: %s' % (mname, type(ex).__name__, ex))
            body.append('    %s\n    {\n        /*FAILED: %s*/\n    }' % (sig, ex))

    return simple, '\n'.join([head, '{'] + body + ['}', '']), problems


def source(mods):
    """One class file (which may hold several classes) -> (name, source, problems)"""
    first = cstr(mods[0]['cons'], mods[0]['clss'][2])
    names = Names(first)
    parts = [decompile(mod, names) for mod in mods]
    out = ['package %s;\n' % names.package] if names.package else []
    out += ['import %s;' % v for v in sorted(names.imports.values())]
    out += [''] + [p[1] for p in parts]
    return parts[0][0], '\n'.join(out), [x for p in parts for x in p[2]]


def main(argv):
    outdir = None
    if argv[:1] == ['-o']:
        outdir, argv = argv[1], argv[2:]
        os.makedirs(outdir, exist_ok=True)
    total = bad = 0
    for path in argv:
        total += 1
        try:
            name, src, problems = source(parse(open(path, 'rb').read()))
        except Exception as ex:
            bad += 1
            print('%s: %s: %s' % (path, type(ex).__name__, ex), file=sys.stderr)
            continue
        if problems:
            bad += 1
            for p in problems:
                print('%s: %s' % (path, p), file=sys.stderr)
        if outdir:
            if not all(c.isalnum() or c in '_$' for c in name):
                print('%s: odd class name, skipped' % path, file=sys.stderr)
                continue
            open(os.path.join(outdir, name + '.java'), 'w', encoding='latin1').write(src)
        else:
            print(src)
    if outdir:
        print('%d files, %d with problems' % (total, bad), file=sys.stderr)


if __name__ == '__main__':
    main(sys.argv[1:])
