#!/usr/bin/env python3
"""Filter a x86replay full diff down to what looks like physics data: finite
floats of moderate size whose difference is more than 1e-3 absolute, outside
the stacks, and not a freed heap block (original reads 0 or 1)."""
import struct, math, sys
L = [l.split() for l in open(sys.argv[1]) if l.strip().startswith('big')]
out = []
for t in L:
    a = int(t[1].rstrip(':'), 16); x = int(t[3], 16); y = int(t[5], 16)
    if a < 0x2000000 or 0x17c0000 <= a < 0x17d0000 or a >= 0xd0000000: continue
    fx = struct.unpack('<f', struct.pack('<I', x))[0]; fy = struct.unpack('<f', struct.pack('<I', y))[0]
    if not (math.isfinite(fx) and math.isfinite(fy)): continue
    if max(abs(fx), abs(fy)) > 1e5 or max(abs(fx), abs(fy)) < 1e-3: continue
    if abs(fx - fy) < 1e-3 or y in (0, 1): continue
    out.append('%08x %08x %08x  %12.6g %12.6g' % (a, x, y, fx, fy))
print(len(out)); print('\n'.join(out[:int(sys.argv[2]) if len(sys.argv) > 2 else 60]))
