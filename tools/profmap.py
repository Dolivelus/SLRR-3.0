#!/usr/bin/env python3
"""Map an SLRR_PROFILE sample file (thread, block, count) to engine functions.

usage: profmap.py PROFILE [src/gen/engine_table.cpp] [N]
"""
import bisect, re, sys, collections
prof = sys.argv[1]
table = sys.argv[2] if len(sys.argv) > 2 else 'src/gen/engine_table.cpp'
top = int(sys.argv[3]) if len(sys.argv) > 3 else 25
ents = sorted(int(m, 16) for m in re.findall(r'case 0x([0-9a-f]+)u: return f_', open(table).read()))
per = collections.defaultdict(collections.Counter)
tot = collections.Counter()
for line in open(prof):
    t, pc, n = line.split(); t = int(t); pc = int(pc, 16); n = int(n)
    i = bisect.bisect_right(ents, pc) - 1
    fn = ents[i] if i >= 0 and pc else 0
    per[t][fn] += n; tot[t] += n
for t in sorted(per):
    print(f'thread {t}: {tot[t]} samples')
    for fn, n in per[t].most_common(top):
        print(f'  {n*100.0/tot[t]:5.1f}%  {fn:08x}')
