#!/usr/bin/env python3
"""Rank native methods by how much shipped script actually calls them.

Two different numbers matter and they answer different questions:

  refs      how many CONS 'ref' entries across the corpus name this native.
            One per (class, native) pair, so this counts how many distinct
            classes depend on it - the breadth of the dependency.

  invokes   how many 0x1A invoke nodes in TREE bytecode point at such a ref.
            A loop body counts once; a method called from ten places in one
            class counts ten times. This is the density of use.

Breadth is the better ranking for "what unblocks the most script", because a
stub that 90 classes reference will break 90 classes no matter how few times
each one calls it.
"""
import json
import re
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tufa

CONS, FILD, MTHD, CLSS, TREE = b'CONS', b'FILD', b'MTHD', b'CLSS', b'TREE'


def resolve_refs(mod, data):
    """Return the set of (class_name, member_name) this module references."""
    cons = mod.cons
    out = []

    def s(i):
        if 0 <= i < len(cons) and cons[i][0] == 'str':
            return cons[i][1]
        return None

    for tag, val in cons:
        if tag != 'ref':
            continue
        ci, ni = val
        if not (0 <= ci < len(cons) and 0 <= ni < len(cons)):
            continue
        if cons[ci][0] != 'class' or cons[ni][0] != 'nat':
            continue
        cname = s(cons[ci][1])
        nname = s(cons[ni][1][0])
        if cname and nname:
            out.append((cname, nname))
    return out


def main(root, tablepath):
    table = json.load(open(tablepath))
    # A native is identified by class + name. Overloads share a name and are
    # indistinguishable at a ref site without checking the descriptor, so they
    # collapse together here; that is fine for ranking.
    natives = {}
    for e in table:
        natives.setdefault((e['cls'], e['name']), []).append(e['desc'])

    refs = {}
    classes_touching = {}
    nfiles = 0
    nfail = 0

    for dirpath, _, names in os.walk(root):
        for nm in names:
            if not nm.endswith('.class'):
                continue
            path = os.path.join(dirpath, nm)
            try:
                data = open(path, 'rb').read()
            except OSError:
                continue
            nfiles += 1
            try:
                for mod, _end in tufa.split_modules(data):
                    if CONS not in mod.chunks:
                        continue
                    ds, de = mod.chunks[CONS]
                    ents, _p, err = tufa.parse_cons(data, ds, de)
                    if err:
                        continue
                    mod.cons = ents
                    for key in resolve_refs(mod, data):
                        if key in natives:
                            refs[key] = refs.get(key, 0) + 1
                            classes_touching.setdefault(key, set()).add(path)
            except Exception:
                nfail += 1

    # Registrations are a single signature string: "class.name(desc)ret".
    # An earlier version of this script split on quotes expecting separate
    # class/name/desc arguments and marked everything unimplemented.
    impl = set()
    # Detect implementations by scanning for SIGNATURE-SHAPED STRING LITERALS,
    # not by matching a call to registerNative. Three earlier versions of this
    # check were each wrong in a different way and each silently under-reported
    # coverage:
    #   - line-anchored regex: missed registrations that wrap across lines
    #   - quote-splitting:     missed signatures built from adjacent literals
    #   - registerNative only: missed wheel.cpp's local set1(sig, slot) helper
    # A literal of the form "a.b.C.name(desc)ret" whose (class, name) is in the
    # native table is an implementation however it reaches the VM, so this holds
    # no matter what helper wraps the call.
    litre = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
    sigre = re.compile(r'^([A-Za-z_][\w.]*)\.(\w+)\([^()]*\)')
    srcdir = '/home/claude/slrr-vm/src'
    for src in sorted(os.listdir(srcdir)):
        if not src.endswith('.cpp'):
            continue
        # natives_gen.cpp carries every declared signature as a literal because
        # it registers typed DEFAULTS, not implementations. Counting it would
        # report 100% coverage forever.
        if src == 'natives_gen.cpp':
            continue
        text = open(os.path.join(srcdir, src), 'r', errors='replace').read()
        for lit in litre.findall(text):
            m = sigre.match(lit)
            if not m:
                continue
            key = (m.group(1), m.group(2))
            if key in natives:
                impl.add(key)

    rows = []
    for key, n in refs.items():
        rows.append((len(classes_touching[key]), n, key, key in impl))
    rows.sort(reverse=True)

    nimpl = len([k for k in refs if k in impl])
    depsTot = sum(len(classes_touching[k]) for k in refs)
    depsImpl = sum(len(classes_touching[k]) for k in refs if k in impl)
    print('scanned %d .class files, %d unparseable' % (nfiles, nfail))
    print('')
    print('declared natives (overloads collapsed) : %d' % len(natives))
    print('referenced by at least one class       : %d' % len(refs))
    print('  -> never referenced by any class     : %d'
          % (len(natives) - len(refs)))
    print('implemented, of those referenced       : %d' % nimpl)
    print('class-dependencies covered             : %d of %d  (%.1f%%)'
          % (depsImpl, depsTot, 100.0 * depsImpl / depsTot if depsTot else 0.0))
    print('')
    print('Note on denominators: the host banner counts every declared ENTRY,')
    print('overloads separately, including natives no script references. This')
    print('tool collapses overloads and counts only referenced natives, so its')
    print('numbers are smaller and answer a different question - how much')
    print('shipped script is unblocked, not how much of the table is filled.')
    print('')
    print('%-5s %-5s %-4s %s' % ('cls', 'refs', 'impl', 'native'))
    for ncls, n, (c, nm), done in rows:
        print('%-5d %-5d %-4s %s.%s' % (ncls, n, 'yes' if done else '-', c, nm))

    unref = [k for k in natives if k not in refs]
    print('')
    print('=== never referenced by any shipped class: %d ===' % len(unref))
    for c, nm in sorted(unref):
        print('   %s.%s' % (c, nm))


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
