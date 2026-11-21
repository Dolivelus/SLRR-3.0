#!/usr/bin/env python3
"""Find methods defined in the corpus that nothing ever calls.

The source-based sweeps (deadcode.py, srcsync.py) could only see the 133
classes that ship a .java - 7.9% of 1,692. Comments do not survive
compilation, so commented-out code is invisible in bytecode. But a method
that nothing references survives perfectly well, and that is the bytecode
shape of the same defect: UpdateCamber is exactly a method whose only callers
were removed.

Method: collect every (class, name) named by a CONS 'ref' anywhere in the
corpus, and every method defined by any class, then subtract.

Three things are NOT dead and are excluded:
  - engine entry points, called from native code and so never referenced by
    any script CONS entry (entrypoints.json, 248 signatures);
  - constructors;
  - anything overriding or overridden across the class hierarchy - a call to
    Base.foo reaches Derived.foo without naming it, so a method is live if
    ANY class in its inheritance chain has that name referenced.

The last one matters: without it every override in the corpus looks dead.
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tufa

CONS, FILD, MTHD, CLSS, TREE = b'CONS', b'FILD', b'MTHD', b'CLSS', b'TREE'


def scan(root, entrypoints):
    referenced = set()     # (class, name) named by a ref
    ref_names = set()      # bare names referenced anywhere
    defined = {}           # (class, name) -> path
    supers = {}            # class -> super
    nfiles = 0

    for dirpath, _, names in os.walk(root):
        for nm in names:
            if not nm.endswith('.class'):
                continue
            path = os.path.join(dirpath, nm)
            try:
                data = open(path, 'rb').read()
            except OSError:
                continue
            if data[:4] != b'TUFA':
                continue
            nfiles += 1
            for mod, _ in tufa.split_modules(data):
                if CONS not in mod.chunks or CLSS not in mod.chunks:
                    continue
                ents, _p, err = tufa.parse_cons(data, *mod.chunks[CONS])
                if err:
                    continue
                cl = tufa.parse_clss(data, *mod.chunks[CLSS])
                me = tufa.cstr(ents, cl['this'])
                if not me:
                    continue
                sup = tufa.cstr(ents, cl['super']) if cl.get('super') is not None else None
                if sup:
                    supers[me] = sup

                def s(i):
                    if 0 <= i < len(ents) and ents[i][0] == 'str':
                        return ents[i][1]
                    return None

                for tag, val in ents:
                    if tag != 'ref':
                        continue
                    ci, ni = val
                    if not (0 <= ci < len(ents) and 0 <= ni < len(ents)):
                        continue
                    if ents[ci][0] != 'class' or ents[ni][0] != 'nat':
                        continue
                    cn = s(ents[ci][1])
                    mn = s(ents[ni][1][0])
                    if cn and mn:
                        referenced.add((cn, mn))
                        ref_names.add(mn)

                if MTHD in mod.chunks:
                    recs, _ns, merr = tufa.parse_mthd(data, *mod.chunks[MTHD])
                    if not merr:
                        for r in recs:
                            mn = s(r['name'])
                            if mn and not mn.startswith('<'):
                                isnat = bool(r['flags'] & 0x40)
                                defined.setdefault((me, mn), (path, isnat))
                break
    return referenced, ref_names, defined, supers, nfiles


def main(root, eppath):
    eps = set()
    try:
        for e in json.load(open(eppath)):
            eps.add(e['name'])
    except Exception:
        pass

    referenced, ref_names, defined, supers, nfiles = scan(root, eps)

    # Inheritance makes a method live in BOTH directions, and an earlier
    # version only walked upward:
    #   a ref to Base.foo   dispatches to Derived.foo  (walk down)
    #   a ref to Derived.foo means Base.foo is the thing being inherited
    #                                                 (walk up)
    # Checking only ancestors reported Gadget.changeLabelText as dead when the
    # call site names a subclass - and that method is demonstrably called from
    # Chassis.java.
    subs = {}
    for c, sup in supers.items():
        subs.setdefault(sup, []).append(c)

    def related(cls):
        """cls, all its ancestors, and all its descendants."""
        out = set()
        c = cls
        while c and c not in out:
            out.add(c)
            c = supers.get(c)
        stack = [cls]
        while stack:
            c = stack.pop()
            for d in subs.get(c, ()):
                if d not in out:
                    out.add(d)
                    stack.append(d)
        return out

    def live_via_chain(cls, name):
        return any((c, name) in referenced for c in related(cls))

    dead = []
    for (cls, name), (path, isnat) in defined.items():
        if name in eps:
            continue
        if live_via_chain(cls, name):
            continue
        # A native that nothing calls is just an unused API. A method with a
        # BODY that nothing calls is switched-off logic - the UpdateCamber
        # shape - and that is what this is looking for.
        if isnat:
            continue
        dead.append((cls, name, path))

    print('scanned %d classes, %d methods defined, %d (class,name) refs'
          % (nfiles, len(defined), len(referenced)))
    print('engine entry points excluded: %d names' % len(eps))

    # A name implemented by several UNRELATED classes and referenced by none is
    # almost certainly an engine callback that entrypoints.json does not list -
    # `osdCommand`, `finalize`, `Check` all behave this way. Separating them by
    # that property beats guessing at a name list.
    bynameall = {}
    for cls, name, path in dead:
        bynameall.setdefault(name, set()).add(cls)
    callbacks = {n for n, cs in bynameall.items() if len(cs) >= 3}

    isolated = [(c, n, p) for (c, n, p) in dead if n not in callbacks]

    print('')
    print('=== probable engine callbacks (same name on >=3 classes, never'
          ' referenced): %d names ===' % len(callbacks))
    for n in sorted(callbacks):
        print('  %-26s on %d classes' % (n, len(bynameall[n])))

    print('')
    print('=== isolated: defined, never referenced, not a callback shape:'
          ' %d ===' % len(isolated))
    bycls = {}
    for cls, name, path in isolated:
        bycls.setdefault(cls, []).append((name, path))
    for cls in sorted(bycls, key=lambda c: -len(bycls[c])):
        names = sorted(n for n, _ in bycls[cls])
        print('  %-58s %s' % (cls, ', '.join(names)))
    print('')
    print('classes with isolated unreferenced methods: %d' % len(bycls))


if __name__ == '__main__':
    r = sys.argv[1] if len(sys.argv) > 1 else '/home/claude/slrr-work'
    e = sys.argv[2] if len(sys.argv) > 2 else '/home/claude/out/entrypoints.json'
    main(r, e)
