"""tufa_roundtrip.py ORIGINAL.class REBUILT.class

Prints: identical-methods total-methods names-of-those-that-differ.
Decompile, recompile with slrr_vm --compile, then run this on both."""
import sys
import os
sys.path.append(os.path.dirname(os.path.abspath(__file__)))
from tufa_dump import parse, cstr
def methods(path):
    out = {}
    for m in parse(open(path, "rb").read()):
        c = m['cons']
        cls = cstr(c, m['clss'][2])
        for ph, flags, name, desc, tree, nl in m['methods']:
            if tree == 0xFFFFFFFF: continue
            seq = []
            nodes = m['trees'][tree]
            kept, at = [], 0
            for op, slot, imm in nodes:
                kept.append(at); at += op != 0x03
            kept.append(at)
            for i, (op, slot, imm) in enumerate(nodes):
                if op == 0x03: continue                       # scope releases
                if op in (0x09,0x06,0x19,0x1A,0x1B,0x1C,0x12,0x25,0x26): imm = cstr(c, imm)
                if op == 0x0E: imm = cstr(c, imm).lower()     # pack names are case-blind
                if op in (0x14,0x15,0x16,0x17):               # compare where a jump lands
                    imm = kept[i + (imm - (1 << 32) if imm >> 31 else imm)]
                seq.append((op, imm))
            out[cls + '.' + cstr(c, name) + cstr(c, desc)] = seq
    return out
a, b = methods(sys.argv[1]), methods(sys.argv[2])
same = [k for k in a if a.get(k) == b.get(k)]
diff = [k for k in a if k not in same]
print(len(same), len(a), ';'.join(diff))
