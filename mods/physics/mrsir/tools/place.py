#!/usr/bin/env python3
"""Write a source file whose statements sit on given line numbers.
Input: a spec file of 'LINE<TAB>text' (or text lines without a number, appended after the
previous one). Lines in between are left empty. Fails if a line is used twice or goes backwards."""
import sys
out = {}
last = 0
for raw in open(sys.argv[1]):
    raw = raw.rstrip('\n')
    if not raw.strip():
        continue
    if '\t' in raw and raw.split('\t', 1)[0].strip().isdigit():
        n, text = raw.split('\t', 1)
        n = int(n)
    else:
        n, text = last + 1, raw
    if n <= last:
        sys.exit('line %d after %d: %s' % (n, last, text))
    out[n] = text
    last = n
with open(sys.argv[2], 'w', newline='\r\n') as f:
    for i in range(1, last + 1):
        f.write(out.get(i, '') + '\n')
