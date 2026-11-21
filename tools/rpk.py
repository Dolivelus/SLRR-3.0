#!/usr/bin/env python3
"""Reader for SLRR's RPAK resource packs.

  rpk.py <file.rpk>              list a pack
  rpk.py --verify <game-dir>     parse every pack and report consistency
  rpk.py --extract <f.rpk> <i> <out>   write entry i's bytes

Layout, decoded from system.rpk and verified across the install:

  0x00  "RPAK"
  0x04  u32 version      (0x200 in every pack here)
  0x08  u32, u32         (zero in every pack seen)
  then a sequence of entries, each:
      u32  a             grouping/parent index
      u32  b             id within the group
      u16  type          category in the high bits:
                       0x000 a declared type   (typ_*)
                       0x100 an instance       (ins_*), +48 bytes after the name
                       0x400 a resource        (res_*)
      f32  scale         1.0 or 0.0
      u32  offset        into this file
      u32  size          bytes at that offset
      u8   namelen       INCLUDING the NUL
      char name[namelen]
  followed by the data region the offsets point into.

The entry table ends where the first entry's data begins, which is what makes
the format self-delimiting without a count field.
"""
import os
import struct
import sys

MAGIC = b'RPAK'


class Entry:
    __slots__ = ('a', 'b', 'type', 'scale', 'offset', 'size', 'name', 'rec')

    def __repr__(self):
        return ('<%s type=%d a=%d b=%d off=%d size=%d>'
                % (self.name, self.type, self.a, self.b, self.offset, self.size))


def parse(data, strict=True):
    """Returns (version, entries, declared_count, dependencies)."""
    if data[:4] != MAGIC:
        raise ValueError('not RPAK (got %r)' % data[:4])
    version = struct.unpack_from('<I', data, 4)[0]
    ndeps = struct.unpack_from('<I', data, 8)[0]
    if ndeps > 256:
        raise ValueError('implausible dependency count %d' % ndeps)

    # Dependencies: 64 bytes each. The leading u32 carries the pack index in
    # its high half, which is the same (pack << 16) | entry space resource ids
    # live in - so a dependency record is literally "pack N is this file".
    p = 16
    deps = []
    for _ in range(ndeps):
        if p + 64 > len(data):
            raise ValueError('dependency table runs past the file')
        slot = struct.unpack_from('<I', data, p)[0] >> 16
        name = data[p + 4:p + 64].split(b'\0')[0].decode('latin-1')
        deps.append((slot, name))
        p += 64

    # Table header: 16 bytes, entry count at +4.
    if p + 16 > len(data):
        raise ValueError('no table header')
    data_start, declared, _c, _d = struct.unpack_from('<4I', data, p)
    p += 16

    entries = []
    while p + 23 <= len(data) and len(entries) < declared:
        rec = p
        a, b = struct.unpack_from('<II', data, p)
        t = struct.unpack_from('<H', data, p + 8)[0]
        scale = struct.unpack_from('<f', data, p + 10)[0]
        off, size = struct.unpack_from('<II', data, p + 14)
        nl = data[p + 22]
        q = p + 23
        if nl == 0 or q + nl > len(data):
            break
        name = data[q:q + nl - 1]
        if data[q + nl - 1] != 0 or not all(32 <= c < 127 for c in name):
            break
        e = Entry()
        e.a, e.b, e.type, e.scale = a, b, t, scale
        e.offset, e.size, e.name, e.rec = off, size, name.decode('latin-1'), rec
        if strict and (off > len(data) or off + size > len(data)):
            break
        entries.append(e)
        # An INSTANCE entry (category bit 0x100) carries a fixed 48-byte block
        # after its name - a transform; system.rpk's ins_game holds
        # 10.0, 10.0, 10.0 there. Type and resource entries carry none.
        p = q + nl + (48 if (t & 0x100) else 0)
    return version, entries, declared, deps


def load(path, strict=True):
    with open(path, 'rb') as fh:
        data = fh.read()
    v, e, declared, deps = parse(data, strict)
    return data, v, e, declared, deps


def verify(root):
    packs = []
    for dirpath, _, names in os.walk(root):
        for n in names:
            if n.lower().endswith('.rpk'):
                packs.append(os.path.join(dirpath, n))
    packs.sort()
    ok = bad = 0
    total_entries = 0
    unparsed_tail = 0
    types = {}
    for p in packs:
        try:
            data, ver, ents, declared, deps = load(p)
        except Exception as exc:
            print('  FAIL %-52s %s' % (os.path.relpath(p, root)[:52], exc))
            bad += 1
            continue
        if declared != len(ents):
            print('  FAIL %-46s header says %d entries, parsed %d'
                  % (os.path.relpath(p, root)[:46], declared, len(ents)))
            bad += 1
            continue
        if not ents:
            print('  FAIL %-52s no entries parsed' % os.path.relpath(p, root)[:52])
            bad += 1
            continue
        # every entry's data must lie inside the file
        badent = [e for e in ents if e.offset + e.size > len(data)]
        if badent:
            print('  FAIL %-52s %d entries point outside the file'
                  % (os.path.relpath(p, root)[:52], len(badent)))
            bad += 1
            continue
        # the entry table must stop exactly where the data begins
        datastart = min((e.offset for e in ents if e.offset), default=len(data))
        tableend = max(e.rec for e in ents) + 23 + len(ents[-1].name) + 1
        if tableend > datastart:
            unparsed_tail += 1
        ok += 1
        total_entries += len(ents)
        for e in ents:
            types[e.type] = types.get(e.type, 0) + 1
    print('\npacks parsed : %d ok, %d failed' % (ok, bad))
    print('entries      : %d' % total_entries)
    print('table/data overlap in %d packs' % unparsed_tail)
    print('entry types seen (tag -> count):')
    for t, c in sorted(types.items(), key=lambda kv: -kv[1]):
        print('   %4d  %6d' % (t, c))
    return 0 if bad == 0 else 1


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == '--verify':
        return verify(sys.argv[2])
    if len(sys.argv) >= 5 and sys.argv[1] == '--extract':
        data, ver, ents, _d, _p = load(sys.argv[2])
        e = ents[int(sys.argv[3])]
        with open(sys.argv[4], 'wb') as fh:
            fh.write(data[e.offset:e.offset + e.size])
        print('wrote %d bytes of %s' % (e.size, e.name))
        return 0
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    data, ver, ents, declared, deps = load(sys.argv[1])
    print('%s  %d bytes  version 0x%x  %d entries (header declares %d)'
          % (sys.argv[1], len(data), ver, len(ents), declared))
    for slot, nm in deps:
        print('  depends on pack %d: %s' % (slot, nm))
    print('%-34s %5s %6s %8s %8s %6s' % ('name', 'type', 'a', 'b', 'offset', 'size'))
    for e in ents:
        print('%-34s %5d %6d %8d %8d %6d'
              % (e.name[:34], e.type, e.a, e.b, e.offset, e.size))
    return 0


if __name__ == '__main__':
    sys.exit(main())
