#!/usr/bin/env python3
import sys, os
sys.path.append(os.path.dirname(os.path.abspath(__file__)))
from fext import extent
import funcs
entries=[int(x,16) for x in sys.argv[1].split(',')]
stopr=[(0x401000,0x426000),(0x5d6000,0x5e8000)]
stopx={int(x,16) for x in sys.argv[2].split(',') if x} if len(sys.argv)>2 else set()
seen={}; work=list(entries); bound={}
while work:
    f=work.pop()
    if f in seen: continue
    mx,calls=extent(f); seen[f]=(mx-f,calls)
    for c in calls:
        if any(a<=c<b for a,b in stopr) or c in stopx:
            bound.setdefault(c,set()).add(f)
        else: work.append(c)
tot=sum(v[0] for v in seen.values())
print('lifted', len(seen), 'functions', tot, 'bytes')
for c in sorted(bound):
    print('%x  from %d: %s' % (c, len(bound[c]), ' '.join('%x'%x for x in sorted(bound[c])[:6])))
