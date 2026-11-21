#!/usr/bin/env python3
"""
TUFA parser built strictly from the verified FLZD/TUFA spec (wide = SLRR dialect).
Validates by requiring every chunk to chain exactly and CONS to parse to its end.
"""
import struct, sys, os, collections

CONS, FILD, MTHD, CLSS, TREE = b'CONS', b'FILD', b'MTHD', b'CLSS', b'TREE'
KNOWN = {CONS, FILD, MTHD, CLSS, TREE}
NOTREE = 0xFFFFFFFF


def u32(b, o):
    return struct.unpack_from('<I', b, o)[0]


def i32(b, o):
    return struct.unpack_from('<i', b, o)[0]


class Module:
    __slots__ = ('build', 'chunks', 'cons', 'ok', 'err', 'off')

    def __init__(self):
        self.chunks = {}
        self.cons = []
        self.ok = True
        self.err = None


def split_modules(data):
    """Yield modules; a module ends after its TREE chunk."""
    p = 0
    n = len(data)
    while p + 12 <= n and data[p:p + 4] == b'TUFA':
        m = Module()
        m.off = p
        m.build = u32(data, p + 8)
        q = p + 12
        while q + 8 <= n:
            tag = data[q:q + 4]
            if tag not in KNOWN:
                break
            sz = u32(data, q + 4)
            ds, de = q + 8, q + 8 + sz
            if de > n:
                m.ok, m.err = False, f'chunk {tag!r} overruns file'
                break
            m.chunks[tag] = (ds, de)
            q = de
            if tag == TREE:
                break
        yield m, q
        if q <= p:
            return
        p = q


def parse_cons(data, ds, de):
    """Wide dialect CONS. Returns (entries, consumed_end)."""
    count = u32(data, ds)
    p = ds + 4
    out = []
    for _ in range(count):
        if p + 4 > de:
            return out, p, 'ran past chunk'
        tag = u32(data, p)
        p += 4
        if tag == 0:                       # UTF-8 string
            ln = u32(data, p)
            p += 4
            s = data[p:p + ln]
            p += ln + 1                    # trailing NUL
            out.append(('str', s.decode('latin-1')))
        elif tag == 3:                     # RID
            out.append(('rid', (u32(data, p), u32(data, p + 4))))
            p += 8
        elif tag == 4:                     # class
            out.append(('class', u32(data, p)))
            p += 4
        elif tag == 5:                     # member ref
            out.append(('ref', (u32(data, p), u32(data, p + 4))))
            p += 8
        elif tag == 7:                     # name-and-type
            out.append(('nat', (u32(data, p), u32(data, p + 4))))
            p += 8
        else:
            return out, p, f'unknown CONS tag {tag}'
    return out, p, None


def parse_mthd(data, ds, de):
    """MTHD: u32 nStatic, static records, u32 nInstance, instance records.
    Record: flags, name, desc, tree, locals  (20 bytes).
    flags: 0x01 public, 0x08 static, 0x40 native.
    Returns (records, n_static, err); span must be consumed exactly.
    """
    p = ds
    out = []
    n_static = 0
    for static in (True, False):
        if p + 4 > de:
            return out, n_static, 'ran out before %s count' % (
                'static' if static else 'instance')
        n = u32(data, p)
        p += 4
        if static:
            n_static = n
        if n > 8192:
            return out, n_static, 'implausible count %d' % n
        if p + 20 * n > de:
            return out, n_static, 'records overrun chunk'
        for i in range(n):
            fl, nm, dsc, tr, lo = struct.unpack_from('<5I', data, p)
            p += 20
            out.append(dict(flags=fl, name=nm, desc=dsc, tree=tr,
                            locals=lo, nlocals=lo, static=static,
                            index=i, native=bool(fl & 0x40), w3=None))
    if p != de:
        return out, n_static, 'consumed %d of %d (delta %d)' % (
            p - ds, de - ds, de - p)
    return out, n_static, None


def parse_fild(data, ds, de):
    """FILD: u32 nStatic, static records, u32 nInstance, instance records.
    Record: flags, name, desc, initTree  (16 bytes); NOTREE = no initialiser.
    flags: 0x08 final, 0x20 static.
    Returns (records, err); span must be consumed exactly.
    """
    p = ds
    out = []
    for static in (True, False):
        if p + 4 > de:
            return out, 'ran out before %s count' % (
                'static' if static else 'instance')
        n = u32(data, p)
        p += 4
        if n > 4096:
            return out, 'implausible count %d' % n
        if p + 16 * n > de:
            return out, 'records overrun chunk'
        for i in range(n):
            fl, nm, dsc, tr = struct.unpack_from('<4I', data, p)
            p += 16
            out.append(dict(flags=fl, name=nm, desc=dsc,
                            init=(None if tr == NOTREE else tr),
                            static=static, index=i))
    if p != de:
        return out, 'consumed %d of %d (delta %d)' % (p - ds, de - ds, de - p)
    return out, None


def parse_clss(data, ds, de):
    if de - ds < 20:
        return None
    return dict(outer=i32(data, ds), flags=u32(data, ds + 4),
                this=u32(data, ds + 8), super=u32(data, ds + 12),
                n_if=u32(data, ds + 16))


def cstr(cons, idx):
    """Resolve a CONS index that should be a string, or a class -> its string."""
    if not (0 <= idx < len(cons)):
        return None
    k, v = cons[idx]
    if k == 'str':
        return v
    if k == 'class':
        return cstr(cons, v)
    return None


def walk(root):
    for dirpath, _, names in os.walk(root):
        for nm in names:
            if nm.endswith('.class'):
                yield os.path.join(dirpath, nm)


def main():
    root = sys.argv[1]
    files = sorted(walk(root))
    stats = collections.Counter()
    builds = collections.Counter()
    bad = []
    # method inventory
    natives = collections.Counter()      # (class, name, desc) -> count
    native_by_pkg = collections.Counter()
    bodied = 0
    total_methods = 0
    tree_bytes = 0
    n_trees = 0

    for fp in files:
        with open(fp, 'rb') as f:
            data = f.read()
        stats['files'] += 1
        if data[:4] == b'FLZD':
            stats['flzd'] += 1
            continue
        if data[:4] != b'TUFA':
            stats['not_tufa'] += 1
            continue
        end = 0
        for m, q in split_modules(data):
            stats['modules'] += 1
            end = q
            builds[hex(m.build)] += 1
            if not m.ok:
                stats['module_err'] += 1
                bad.append((fp, m.err))
                continue
            missing = KNOWN - set(m.chunks)
            if CONS not in m.chunks or CLSS not in m.chunks:
                stats['no_cons_or_clss'] += 1
                continue
            for t in missing:
                stats['omitted_' + t.decode()] += 1
            ds, de = m.chunks[CONS]
            cons, consumed, err = parse_cons(data, ds, de)
            if err:
                stats['cons_err'] += 1
                bad.append((fp, 'CONS ' + err))
                continue
            if consumed != de:
                stats['cons_short'] += 1
                bad.append((fp, f'CONS consumed {consumed} != end {de} (delta {de-consumed})'))
                continue
            stats['cons_exact'] += 1

            cl = parse_clss(data, *m.chunks[CLSS])
            cname = cstr(cons, cl['this']) if cl else None
            pkg = cname.rsplit('.', 1)[0] if cname and '.' in cname else '(root)'

            if TREE in m.chunks:
                tds, tde = m.chunks[TREE]
                nt = u32(data, tds)
                n_trees += nt
                tree_bytes += (tde - tds)

            if MTHD in m.chunks:
                recs, n_static, merr = parse_mthd(data, *m.chunks[MTHD])
                if merr:
                    stats['mthd_err'] += 1
                    bad.append((fp, merr))
                    continue
                stats['mthd_ok'] += 1
                for r in recs:
                    total_methods += 1
                    nm = cstr(cons, r['name'])
                    dsc = cstr(cons, r['desc'])
                    if r['tree'] == NOTREE:
                        natives[(cname, nm, dsc)] += 1
                        native_by_pkg[pkg] += 1
                    else:
                        bodied += 1
        if end and end != len(data):
            stats['trailing_bytes'] += 1

    print('=== parse validation ===')
    for k in sorted(stats):
        print(f'  {k:22s} {stats[k]}')
    print('  builds:', dict(builds))
    print()
    print('=== code location ===')
    print(f'  methods with a TREE body (script logic) : {bodied}')
    print(f'  methods with no body (native/abstract)  : {sum(natives.values())}')
    print(f'  distinct no-body signatures             : {len(natives)}')
    print(f'  total TREE count / bytes                : {n_trees} / {tree_bytes:,}')
    print()
    print('=== no-body (engine ABI candidates) by package, top 25 ===')
    for pkg, c in native_by_pkg.most_common(25):
        print(f'  {c:6d}  {pkg}')
    print()
    if bad:
        print(f'=== {len(bad)} problems, first 15 ===')
        for fp, e in bad[:15]:
            print(f'  {e}  <- {os.path.relpath(fp, root)}')


if __name__ == '__main__':
    main()
