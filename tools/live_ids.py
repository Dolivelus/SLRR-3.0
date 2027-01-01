#!/usr/bin/env python3
"""Widens the lifted code's test for a live object's id (tools/live_ids.txt says where and why)."""
import glob, os, re
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
want = {a for l in open(os.path.join(root, 'tools/live_ids.txt')) if not l.startswith('#') for a in l.split()}
seen = set()
pat = re.compile(r'(\{ uint32_t a_ = )(\w+)(, b_ = (0xffffu|0xffff0000u), .*// ([0-9a-f]{6}) cmp )')
def sub(m):
    if m[5] not in want: return m[0]
    seen.add(m[5])
    return f"{m[1]}x86::{'livePack' if m[4] == '0xffffu' else 'liveId'}({m[2]}){m[3]}"
for f in sorted(glob.glob(os.path.join(root, 'src/gen/engine_[0-9]*.cpp'))):
    t = open(f, encoding='utf-8', errors='surrogateescape').read(); n = pat.sub(sub, t)
    done = {a for a in want if re.search(r'a_ = x86::live\w+\(\w+\).*// %s cmp' % a, n)}
    seen |= done
    if n != t: open(f, 'w', encoding='utf-8', errors='surrogateescape').write(n)
print(len(seen), 'of', len(want), 'places', sorted(want - seen))
