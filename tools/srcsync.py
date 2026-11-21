#!/usr/bin/env python3
"""Check whether each shipped .class matches the .java sitting next to it.

This matters for a rebuild. The project intends to compile from the shipped
sources, which assumes those sources are what produced the shipped classes. If
a .java has methods the .class does not, someone edited the source without
recompiling; if the .class has methods the .java does not, the source is older
than the binary. Either way, rebuilding that file changes behaviour.

Compares METHOD NAME SETS only. A name present in both could still differ in
body, so a clean result here is necessary but not sufficient.

A .java may also declare SEVERAL classes (Bumper.java declares both Bumper and
a SetAgain thread), while the .class beside it holds only one. Methods of the
extra classes therefore look like source-only additions, and are reported as
such rather than guessed away.
"""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tufa

MTHD = b'MTHD'
CONS = b'CONS'

# Two mistakes this pattern made before, both of which produced confident
# nonsense:
#   - `return partOnSlot(x);` matched, because "return " looked like a return
#     TYPE. Control keywords must be excluded explicitly.
#   - a complete one-line method - `public void SetSFX_ignition(int i) { f = i; }`
#     - did not match, because the pattern required the line to end after the
#     parameter list. That made Chassis.java look like it was missing six audio
#     methods it in fact declares on lines 1380-1385.
KEYWORD = {'return', 'if', 'while', 'for', 'switch', 'new', 'catch', 'else',
           'do', 'throw', 'case', 'break', 'continue', 'import', 'package'}
DEFN = re.compile(
    r'^\s*(?:public\s+|private\s+|protected\s+|static\s+|final\s+|native\s+|'
    r'synchronized\s+)*'
    r'([A-Za-z_][\w.\[\]]*)\s+([A-Za-z_]\w*)\s*\([^;{]*\)\s*(?:[;{].*)?$')


def java_methods(path):
    out = set()
    for raw in open(path, 'r', errors='replace'):
        code = raw.split('//', 1)[0]
        if not code.strip() or code.lstrip().startswith('*'):
            continue
        m = DEFN.match(code)
        if m and m.group(1) not in KEYWORD and m.group(2) not in KEYWORD:
            out.add(m.group(2))
    return out


def class_methods(path):
    data = open(path, 'rb').read()
    out = set()
    for mod, _ in tufa.split_modules(data):
        if CONS not in mod.chunks or MTHD not in mod.chunks:
            continue
        cs, ce = mod.chunks[CONS]
        ents, _p, err = tufa.parse_cons(data, cs, ce)
        if err:
            continue
        ms, me = mod.chunks[MTHD]
        recs, _nstatic, merr = tufa.parse_mthd(data, ms, me)
        if merr:
            continue
        for r in recs:
            i = r['name']
            if 0 <= i < len(ents) and ents[i][0] == 'str':
                out.add(ents[i][1])
    return out


def main(root):
    pairs = []
    for dirpath, _, names in os.walk(root):
        for nm in names:
            if not nm.endswith('.java'):
                continue
            stem = nm[:-5]
            # Sources live in src/ or Src/ beside the classes.
            parent = os.path.dirname(dirpath)
            for cand in (os.path.join(dirpath, stem + '.class'),
                         os.path.join(parent, stem + '.class')):
                if os.path.exists(cand):
                    pairs.append((os.path.join(dirpath, nm), cand))
                    break

    print('found %d .java files with a .class beside them\n' % len(pairs))
    mismatched = []
    for jp, cp in pairs:
        try:
            jm = java_methods(jp)
            cm = class_methods(cp)
        except Exception as e:
            print('  ! %s: %s' % (jp.replace(root + '/', ''), e))
            continue
        # A constructor is named after its class in source and <init> in the
        # class file, so it looks like a difference on both sides. Dropping it
        # from only one side made 131 of 133 files look out of sync.
        stem = os.path.basename(jp)[:-5]
        only_j = {x for x in (jm - cm) if x != stem}
        only_c = {x for x in (cm - jm) if not x.startswith('<')}
        if only_j or only_c:
            mismatched.append((jp, cp, only_j, only_c))

    print('=== out of sync: %d of %d ===' % (len(mismatched), len(pairs)))
    for jp, _cp, oj, oc in sorted(mismatched):
        print('')
        print('  %s' % jp.replace(root + '/', ''))
        if oj:
            print('      in .java only (source newer): %s'
                  % ', '.join(sorted(oj)[:8]))
        if oc:
            print('      in .class only (source older): %s'
                  % ', '.join(sorted(oc)[:8]))


if __name__ == '__main__':
    main(sys.argv[1].rstrip('/'))
