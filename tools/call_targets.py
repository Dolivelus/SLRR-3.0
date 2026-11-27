#!/usr/bin/env python3
"""Addresses the rewrites call that the lifted engine has no entry for.

usage: tools/call_targets.py [--add]   (run from the repository root, after a relift)

A rewrite calls other engine functions through the lifted table (src/gen/engine_table.cpp,
lookup()). A function reached in the original only by a tail jump (`jmp 0x48b8c0` at the end
of 0x47E260) has no entry of its own: the rewrite's call found nothing, the host stubbed it
("call to untranslated 0x0048b8c0 (stubbed)") and the call did nothing. That one was
GameType.removeAllTimers: timers outlived their objects and the quick race and the demo
crashed loading. --add appends the missing ones to tools/lift_engine_extra.txt (relift after).
"""
import glob, os, re, sys

table = open('src/gen/engine_table.cpp').read()
body = table[table.index('Fn lookup(uint32_t a)'):table.index('Fn translated(uint32_t a)')]
have = {int(x, 16) for x in re.findall(r'case 0x([0-9a-f]+)u', body)}
# the rewrites in use (tools/natives.txt): a gh_ file not listed there is not called
listed = {l.split('=', 1)[1].strip() for l in open('tools/natives.txt') if '=' in l and not l.startswith('#')}
want = {}
for f in [g for g in glob.glob('src/native/gh/*.cpp') if os.path.basename(g)[:-4] in listed] + glob.glob('src/native/*.cpp'):
    for a in re.findall(r'\bcall(?:This)?\(0x([0-9a-f]+)u', open(f).read()):
        want.setdefault(int(a, 16), set()).add(f)
missing = sorted(a for a in want if a not in have)
for a in missing:
    print('%08x  %s' % (a, ' '.join(sorted(want[a]))))
if '--add' in sys.argv and missing:
    with open('tools/lift_engine_extra.txt', 'a') as o:
        o.write(''.join(',%08x' % a for a in missing))
sys.exit(1 if missing else 0)
