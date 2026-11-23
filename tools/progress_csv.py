#!/usr/bin/env python3
"""Rebuild docs/progress-data/natives.csv and engine.csv for the progress page.

usage: progress_csv.py PROFILE VERIFY_LOG...

PROFILE is an SLRR_PROFILE sample file of a Valo City run taken before the
rewrites (a function's share of the frame is counted while translated);
the verify logs are SLRR_VERIFY runs, from which the calls checked and
differences per rewrite are taken.
"""
import bisect, collections, csv, glob, os, re, sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
counts = {}
for f in glob.glob(os.path.join(root, 'src/gen/engine_*.cpp')):
    if f.endswith('_natives.cpp'): continue   # f_<addr> wrappers of the rewrites
    cur = None
    for line in open(f):
        m = re.match(r'void [ft]_([0-9a-f]+)\(x86::M& m\) \{', line)   # t_: the translation of a rewritten one
        if m: cur = m.group(1); counts[cur] = 0; continue
        if cur and line.startswith('}'): cur = None; continue
        if cur and '  // ' in line and not line.startswith('L_'): counts[cur] += 1

ents = sorted(int(k, 16) for k in counts)
share = collections.Counter(); total = 0
for line in open(sys.argv[1]):
    t, pc, n = line.split()
    if t != '0': continue
    pc = int(pc, 16); n = int(n); total += n
    i = bisect.bisect_right(ents, pc) - 1
    if i >= 0: share[ents[i]] += n

calls = {}; diffs = {}
for log in sys.argv[2:]:          # a later log replaces what an earlier one said about a function
    for line in open(log, errors='replace'):
        m = re.match(r'\[verify\] (\w+): (\d+) calls, (\d+) differ', line)
        if m: calls[m.group(1)] = int(m.group(2)); diffs[m.group(1)] = int(m.group(3))

areas = {'vec': 'Math', 'body': 'Physics', 'node': 'Lists', 'multiNode': 'Lists', 'list': 'Lists', 'link': 'Lists',
         'array': 'Lists', 'container': 'Lists', 'ctor': 'Objects', 'object': 'Objects', 'offer': 'Objects',
         'holder': 'Objects', 'res': 'Objects', 'engine': 'Engine', 'scene': 'Renderer', 'gh_': 'Decompiled', 'mat34': 'Math', 'quat': 'Math', 'points': 'Math', 'safe': 'Math', 'volume': 'Renderer'}
def area(name):
    for k, v in areas.items():
        if name.startswith(k): return v
    return 'Renderer'

# why a rewrite's check is not a plain 0 (its own words on the page)
notes = {
    'bodyLocalToWorld': 'not called in the test run',
}
ida = {}
if os.path.exists(os.path.join(root, 'tools/ida/names.txt')):
    for line in open(os.path.join(root, 'tools/ida/names.txt')):
        a, _, n = line.strip().partition(' ')
        ida[int(a, 16)] = n
out = os.path.join(root, 'docs/progress-data')
with open(os.path.join(out, 'natives.csv'), 'w', newline='') as f:
    w = csv.writer(f)
    w.writerow(['address', 'name', 'ida_name', 'area', 'instructions', 'city_time_pct', 'calls_checked', 'differences', 'note'])
    for line in open(os.path.join(root, 'tools/natives.txt')):
        line = line.strip()
        if not line or line.startswith('#') or '=' not in line: continue
        if line.split('=')[1].startswith('pass'): continue   # pass-through entries, not rewrites
        a, name = line.split('=')
        a = a.lower().replace('0x', '')
        w.writerow(['0x' + a.upper(), name, ida.get(int(a, 16), ''), area(name), counts.get(a, 0),
                    round(100.0 * share.get(int(a, 16), 0) / total, 2) if total else 0,
                    calls.get(name, ''), diffs.get(name, ''), notes.get(name, '' if name in calls else 'not called in the test run')])
with open(os.path.join(out, 'engine.csv'), 'w', newline='') as f:
    w = csv.writer(f); w.writerow(['functions', 'instructions']); w.writerow([len(counts), sum(counts.values())])
print('natives.csv and engine.csv written')
