#!/usr/bin/env python3
"""Read names and comments out of an IDA .i64 database without IDA.

The database's id0 section is IDA's B-tree v2 (8 KB pages): every record
is a netnode key and value. A named address is the key '.' + ea (8 bytes,
big endian) + 'N'; comments are 'S' with index 0 (regular) and 1
(repeatable). Writes ADDRESS NAME lines (and comments with -c).

usage: idb_names.py DB.i64 [-c]
"""
import struct, sys

path = sys.argv[1]
want_comments = '-c' in sys.argv
data = open(path, 'rb').read()
base = data.find(b'B-tree v2') - 19          # the id0 header ends with the magic
firstfree, pagesize, root, nrec, npages = struct.unpack_from('<IHIII', data, base)

def records():
    for pn in range(1, npages):
        p = base + pn * pagesize
        if p + pagesize > len(data): break
        page = data[p:p + pagesize]
        pre, n = struct.unpack_from('<IH', page, 0)
        key = b''
        for i in range(n):
            if pre:   # an index page: full keys
                child, ofs = struct.unpack_from('<IH', page, 6 + 6 * i)
                kl, = struct.unpack_from('<H', page, ofs)
                k = page[ofs + 2: ofs + 2 + kl]
                vl, = struct.unpack_from('<H', page, ofs + 2 + kl)
                v = page[ofs + 4 + kl: ofs + 4 + kl + vl]
                yield k, v
            else:     # a leaf: each key shares `indent` bytes with the one before
                indent, _, ofs = struct.unpack_from('<HHH', page, 6 + 6 * i)
                kl, = struct.unpack_from('<H', page, ofs)
                k = key[:indent] + page[ofs + 2: ofs + 2 + kl]
                key = k
                vl, = struct.unpack_from('<H', page, ofs + 2 + kl)
                v = page[ofs + 4 + kl: ofs + 4 + kl + vl]
                yield k, v

for k, v in records():
    if len(k) >= 10 and k[0] == 0x2e and k[9:10] == b'N':
        ea = int.from_bytes(k[1:9], 'big')
        print('%08x %s' % (ea, v.rstrip(b'\0').decode('latin-1')))
    elif want_comments and len(k) >= 11 and k[0] == 0x2e and k[9:10] == b'S':
        ea = int.from_bytes(k[1:9], 'big')
        idx = int.from_bytes(k[10:], 'big')
        if idx in (0, 1):
            print('%08x ;%s %s' % (ea, '' if idx == 0 else 'r', v.rstrip(b'\0').decode('latin-1').replace('\n', ' | ')))
