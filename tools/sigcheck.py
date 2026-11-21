#!/usr/bin/env python3
"""Check host native registrations against what the corpus actually declares.

There are TWO authorities and conflating them produces wrong conclusions:

  what the CLASSES declare   a method in a .class MTHD record with the native
                             flag (0x40). This is the real signature contract.
  what the ENGINE registers  the registrar call sites in Slrr_GI.exe
                             (slrr-natives-v2.json).

They differ. A method can be declared native by its class and never registered
by the engine - calling it aborts. An earlier version of this script used only
the registrar table and therefore reported PhysicsRef.getVel/getAngVel/setStatic
as "invented" when the class declares all three.

Categories reported:

  INVENTED      not declared by any class. A genuine mistake in the host.
  UNREGISTERED  declared by a class but never registered by the engine, so the
                real engine aborts on a call. A host implementation here
                SUCCEEDS where the engine fails - a divergence, though a
                different one from inventing a signature.
  SHADOWED      the host implements an overload of a declared name that is not
                among the declared descriptors.
"""
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tufa

# Deliberate SLRR 3.0 additions, reached via a mod class that declares them.
ADDITIONS = {
    'java.game.parts.WheelRef.loadTyre(Ljava.lang.String;)I',
    'java.game.parts.WheelRef.setCamber(F)V',
    'java.game.parts.WheelRef.setPacA(IF)V',
    'java.game.parts.WheelRef.setPacB(IF)V',
    'java.game.parts.WheelRef.setPacC(IF)V',
    'java.game.parts.bodypart.Chassis.loadTyreSet(Ljava.lang.String;)I',
}

LIT = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
SIG = re.compile(r'^([A-Za-z_][\w.]*)\.(\w+)(\([^()]*\).*)$')


def declared_by_classes(root):
    """Every native method any .class declares, as full signatures."""
    out = set()
    by_name = {}
    for dirpath, _, names in os.walk(root):
        for nm in names:
            if not nm.endswith('.class'):
                continue
            try:
                d = open(os.path.join(dirpath, nm), 'rb').read()
            except OSError:
                continue
            if d[:4] != b'TUFA':
                continue
            for mod, _ in tufa.split_modules(d):
                if tufa.CONS not in mod.chunks or tufa.CLSS not in mod.chunks:
                    continue
                ents, _p, err = tufa.parse_cons(d, *mod.chunks[tufa.CONS])
                if err or tufa.MTHD not in mod.chunks:
                    break
                cl = tufa.parse_clss(d, *mod.chunks[tufa.CLSS])
                cname = tufa.cstr(ents, cl['this'])
                recs, _ns, merr = tufa.parse_mthd(d, *mod.chunks[tufa.MTHD])
                if merr or not cname:
                    break
                for r in recs:
                    if not (r['flags'] & 0x40):      # native only
                        continue
                    n = ents[r['name']][1] if ents[r['name']][0] == 'str' else None
                    ds = ents[r['desc']][1] if ents[r['desc']][0] == 'str' else None
                    if n and ds:
                        full = cname + '.' + n + ds
                        out.add(full)
                        by_name.setdefault((cname, n), set()).add(full)
                break
    return out, by_name


def main(root, table, srcdir):
    declared, by_name = declared_by_classes(root)
    registered_engine = set()
    try:
        for e in json.load(open(table)):
            registered_engine.add(e['cls'] + '.' + e['name'] + e['desc'])
    except Exception:
        pass

    host = {}
    for f in sorted(os.listdir(srcdir)):
        if not f.endswith('.cpp') or f == 'natives_gen.cpp':
            continue
        text = open(os.path.join(srcdir, f), errors='replace').read()
        for lit in LIT.findall(text):
            if SIG.match(lit):
                host.setdefault(lit, f)

    invented, unregistered, shadowed = [], [], []
    for k, f in sorted(host.items()):
        if k in ADDITIONS:
            continue
        if k not in declared:
            m = SIG.match(k)
            key = (m.group(1), m.group(2)) if m else None
            if key and key in by_name:
                shadowed.append((k, f, sorted(by_name[key])))
            else:
                invented.append((k, f))
        elif k not in registered_engine:
            unregistered.append((k, f))

    print('classes declare %d native signatures; engine registers %d'
          % (len(declared), len(registered_engine)))
    print('')
    print('=== INVENTED - no class declares this (%d) ===' % len(invented))
    for k, f in invented:
        print('  %-66s  %s' % (k, f))
    print('')
    print('=== SHADOWED - wrong overload of a declared name (%d) ===' % len(shadowed))
    for k, f, real in shadowed:
        print('  host    %s  (%s)' % (k, f))
        for r in real:
            print('  corpus  %s' % r)
    print('')
    print('=== UNREGISTERED - declared by a class, never registered by the'
          ' engine (%d) ===' % len(unregistered))
    print('    the real engine aborts on these; a host implementation succeeds')
    print('    where the engine fails.')
    for k, f in unregistered:
        print('  %-66s  %s' % (k, f))
    return 1 if (invented or shadowed) else 0


if __name__ == '__main__':
    r = sys.argv[1] if len(sys.argv) > 1 else '/home/claude/slrr-work'
    t = sys.argv[2] if len(sys.argv) > 2 else '/home/claude/out/slrr-natives-v2.json'
    d = sys.argv[3] if len(sys.argv) > 3 else '/home/claude/slrr-vm/src'
    sys.exit(main(r, t, d))
