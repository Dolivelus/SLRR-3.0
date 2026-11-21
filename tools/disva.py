#!/usr/bin/env python3
"""Disassemble a VA range out of the PE, via objdump."""
import struct, subprocess, sys, os

def sections(path):
    d = open(path,'rb').read()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    nsec = struct.unpack_from('<H', d, pe+6)[0]
    optsz = struct.unpack_from('<H', d, pe+20)[0]
    imgbase = struct.unpack_from('<I', d, pe+24+28)[0]
    tbl = pe+24+optsz
    out=[]
    for i in range(nsec):
        o = tbl+40*i
        name = d[o:o+8].rstrip(b'\0').decode('latin-1')
        vsz, va, rsz, raw = struct.unpack_from('<IIII', d, o+8)
        out.append((name, imgbase+va, vsz, raw, rsz))
    return d, imgbase, out

def main(path, va, n):
    d, base, secs = sections(path)
    for name, sva, vsz, raw, rsz in secs:
        if sva <= va < sva+max(vsz,rsz):
            off = raw + (va - sva)
            blob = d[off:off+n]
            tmp = '/tmp/claude-0/-home-claude/1a03f98a-b8fd-5166-98d9-3264198ec008/scratchpad/_dis.bin'
            open(tmp,'wb').write(blob)
            subprocess.run(['objdump','-D','-b','binary','-m','i386',
                            '-M','intel','--adjust-vma=0x%X'%va, tmp])
            return
    print('va not in any section', file=sys.stderr)

if __name__=='__main__':
    main(sys.argv[1], int(sys.argv[2],16), int(sys.argv[3]))
