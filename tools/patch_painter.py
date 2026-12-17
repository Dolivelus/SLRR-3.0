# Painter.class (MWM 2.2.1): leaving the Copy part paint mode also hides the paint menu
# (changeMode hid only copyGroup; the paint buttons stayed over the mechanic's).
import sys
KIMM = {0x01,0x02,0x03,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0D,0x0E,0x11,0x12,0x14,0x15,0x16,0x17,0x19,0x1A,0x1B,0x1C,0x25,0x26,0x27}
src, dst = sys.argv[1], sys.argv[2]
d = bytearray(open(src,'rb').read())
r32 = lambda b,p: int.from_bytes(b[p:p+4],'little')
# first module's chunks
p = 12; chunks = {}
while True:
    tag = bytes(d[p:p+4]); sz = r32(d,p+4); chunks[tag] = (p, sz); p += 8 + sz
    if tag == b'TREE': break
tp, tsz = chunks[b'TREE']; tend = tp + 8 + tsz
# constant pool: find names
def parse_trees():
    q = tp + 8; nt = r32(d,q); q += 4; trees = []
    for t in range(nt):
        cnt = r32(d,q); q += 4; nodes = []
        for i in range(cnt):
            op = d[q]; slot = int.from_bytes(d[q+1:q+3],'little')
            if op in KIMM: imm = r32(d,q+3); q += 7
            else: imm = None; q += 3
            nodes.append([op,slot,imm])
        trees.append(nodes)
    assert q == tend, (q, tend)
    return trees
trees = parse_trees()
# the changeMode tree: the one with the copyGroup hide block. Find by shape: field.ref X, argc 1, call, member 2, field.ref osd, invoke hideGroup, assign 27
# Identify field refs: copyGroup / paintGroup const indices from the dump given on the command line
copyRef, paintRef, hideRef = int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
hit = None
for ti, nodes in enumerate(trees):
    for i in range(len(nodes) - 6):
        if nodes[i][0] in (0x01,0x02,0x03,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0D,0x0E,0x11,0x12,0x19,0x1A,0x1B,0x1C) and nodes[i][2] == copyRef and nodes[i+5][2] == hideRef:
            hit = (ti, i); break
    if hit: break
assert hit, 'block not found'
ti, i = hit
nodes = trees[ti]
block = [list(n) for n in nodes[i:i+7]]
print('block', [(hex(n[0]), n[1], n[2]) for n in block])
block[0][2] = paintRef
ins = i + 7; k = len(block)
for j, n in enumerate(nodes):
    if n[0] in (0x14,0x15,0x16,0x17) and n[2] is not None:
        off = n[2] - (1 << 32) if n[2] & 0x80000000 else n[2]
        tgt = j + off
        if j < ins <= tgt: off += k
        elif tgt < ins <= j: off -= k
        n[2] = off & 0xffffffff
trees[ti] = nodes[:ins] + block + nodes[ins:]
# serialize
out = bytearray(); out += len(trees).to_bytes(4,'little')
for nodes in trees:
    out += len(nodes).to_bytes(4,'little')
    for op, slot, imm in nodes:
        out += bytes([op]) + slot.to_bytes(2,'little')
        if op in KIMM: out += imm.to_bytes(4,'little')
newd = d[:tp+4] + len(out).to_bytes(4,'little') + out + d[tend:]
open(dst,'wb').write(newd)
print('tree', ti, 'inserted at', ins, 'size', len(d), '->', len(newd))
