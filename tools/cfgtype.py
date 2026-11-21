#!/usr/bin/env python3
"""Decide int vs float for each config address by how the ENGINE accesses it.

config-block-map.md was built by decoding the whole config block as float, and
at least one entry was wrong as a result: cfg_mem_texture_max holds
0x3E800000, which is both 0.25f and 1048576000, and the engine treats it as the
integer. A plausible-looking float is not evidence.

For each address, find every 32-bit reference to it in executable sections and
classify the instruction that uses it:

  float   x87 or SSE load/store/arith on that memory operand
          (fld, fst, fstp, fadd/fsub/fmul/fdiv/fcom..., movss, adds/mulss...)
  int     an instruction whose SEMANTICS require an integer: cmp, test,
          and/or/xor, add/sub/imul/inc/dec on that memory operand.
  copy    a bare mov or push of those 4 bytes. This is NOT evidence of type:
          integer movs are the normal way to copy float data around, which is
          why gravity and the friction multipliers first came out as "int".
  addr    the value is only being taken as an address (lea), which says
          nothing about the contents.

A single unambiguous site is enough; sites in both classes are flagged, because
that means the address is aliased and the map needs a human.

LIMITATION, and it is why verdicts here are conservative rather than
authoritative: each reference is disassembled from a fixed window starting ten
bytes before the operand, which is not guaranteed to land on an instruction
boundary. x86 is variable-length, so a misaligned start can decode a different
instruction stream that still contains the address bytes. The practical effect
is that a genuinely integer site can be missed and reported as "copy-only" -
cfg_mem_texture_max does exactly that, even though disassembling 0x00538000
from a known boundary clearly shows `cmp eax,DWORD PTR ds:0x618d54` followed by
`jae`.

So treat "float" and "int" as findings and "copy-only" as "this method found
nothing", never as "the value is not an integer". Confirming one of those needs
linear disassembly from a known function start.
"""
import os
import re
import struct
import subprocess
import sys

FLOATOP = re.compile(r'\b(f(ld|st|stp|add|addp|sub|subr|subp|mul|mulp|div|divr|'
                     r'divp|com|comp|comip|ucom|ucomp|ild|istp)|movss|movsd|'
                     r'adds[sd]|subs[sd]|muls[sd]|divs[sd]|cvts[sd]|comis[sd]|'
                     r'ucomis[sd])\b')
# Semantics that only make sense on an integer.
INTOP = re.compile(r'\b(cmp|test|and|or|xor|add|sub|imul|idiv|inc|dec|'
                   r'movzx|movsx|shl|shr|sar|neg|not)\b')
# Moving 4 bytes says nothing about what they mean.
COPYOP = re.compile(r'\b(mov|push|pop)\b')


def sections(path):
    d = open(path, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    nsec = struct.unpack_from('<H', d, pe + 6)[0]
    optsz = struct.unpack_from('<H', d, pe + 20)[0]
    base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
    tbl = pe + 24 + optsz
    out = []
    for i in range(nsec):
        o = tbl + 40 * i
        nm = d[o:o + 8].rstrip(b'\0').decode('latin-1')
        vsz, va, rsz, raw = struct.unpack_from('<IIII', d, o + 8)
        out.append((nm, base + va, vsz, rsz, raw))
    return d, out


def classify(d, secs, target, scratch):
    """Return (verdict, examples)."""
    pat = struct.pack('<I', target)
    kinds = set()
    examples = []
    for m in re.finditer(re.escape(pat), d):
        off = m.start()
        sec = None
        va = None
        for nm, sva, vsz, rsz, raw in secs:
            if nm in ('.text', '.code') and raw <= off < raw + rsz:
                sec, va = nm, sva + (off - raw)
                break
        if va is None:
            continue
        # Disassemble a window that starts before the operand so the
        # instruction containing it decodes.
        start = max(0, off - 10)
        with open(scratch, 'wb') as f:
            f.write(d[start:off + 6])
        r = subprocess.run(
            ['objdump', '-D', '-b', 'binary', '-m', 'i386', '-M', 'intel',
             '--adjust-vma=0x%X' % (va - (off - start)), scratch],
            capture_output=True, text=True)
        # The address must appear as a MEMORY OPERAND, not as a bare
        # immediate. Without this, `cmp eax,0x60e028` and `add eax,0x6186e4`
        # - pointer arithmetic that merely mentions the address - were read as
        # integer *uses* of the contents, which wrongly flagged
        # cfg_engine_inertia_factor, NativeSpring_Var6 and Gravity.
        memref = re.compile(r'(?:ds:0x0*%x|\[0x0*%x\])' % (target, target),
                            re.I)
        for line in r.stdout.splitlines():
            if '\t' not in line:
                continue
            text = line.split('\t')[-1].strip()
            if not memref.search(text):
                continue
            if FLOATOP.search(text):
                kinds.add('float')
                examples.append(text)
            elif text.startswith('lea'):
                kinds.add('addr')
            elif INTOP.search(text):
                kinds.add('int')
                examples.append(text)
            elif COPYOP.search(text):
                kinds.add('copy')
            break
    if not kinds:
        return 'no-code-ref', examples
    real = kinds - {'addr', 'copy'}
    if not real:
        return 'copy-only', examples
    if len(real) > 1:
        return 'BOTH', examples
    return real.pop(), examples


def main(exe, mdpath):
    d, secs = sections(exe)
    scratch = os.environ.get('SCRATCH', '/tmp') + '/_cfgtype.bin'
    rows = []
    for line in open(mdpath, 'r', errors='replace'):
        m = re.match(r'\|\s*`(0x[0-9A-Fa-f]{8})`\s*\|(.*)\|\s*([A-Za-z_][\w]*)\s*\|',
                     line)
        if m:
            rows.append((int(m.group(1), 16), m.group(3)))
    print('checking %d config addresses from %s\n'
          % (len(rows), os.path.basename(mdpath)))
    print('%-12s %-10s %-30s %s' % ('address', 'verdict', 'name', 'example'))
    counts = {}
    for va, name in rows:
        verdict, ex = classify(d, secs, va, scratch)
        counts[verdict] = counts.get(verdict, 0) + 1
        print('0x%08X %-10s %-30s %s'
              % (va, verdict, name, ex[0] if ex else ''))
    print('')
    for k in sorted(counts):
        print('  %-14s %d' % (k, counts[k]))


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
