#!/usr/bin/env python3
"""The original engine code under unicorn, driven by the same script as
tests/x86check: w/f/call/r/fpu lines on stdin, the same output format."""
import struct, sys, os
from unicorn import *
from unicorn.x86_const import *
sys.path.append(os.path.dirname(os.path.abspath(__file__)))
EXE = os.environ.get('SLRR_EXE', '/home/claude/slrr-work/Slrr_GI.exe')
d = open(EXE, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
imgsize = struct.unpack_from('<I', d, pe + 24 + 56)[0]
mu = Uc(UC_ARCH_X86, UC_MODE_32)
mu.mem_map(base, (imgsize + 0xfff) & ~0xfff)
mu.mem_write(base, d[:0x1000])
for i in range(nsec):
    o = pe + 24 + opt + 40 * i
    vs, va, rs, ra = struct.unpack_from('<IIII', d, o + 8)
    n = rs if (rs < vs or vs == 0) else vs
    mu.mem_write(base + va, d[ra:ra + n])
mu.mem_map(0x0f000000, 0x00f00000)
mu.mem_map(0x10000000, 0x04000000)
RET = 0x0fefff00
mu.mem_write(RET, b'\xf4')
heap = [0x12000000]
def hk(uc, addr, size, ud):
    esp = uc.reg_read(UC_X86_REG_ESP)
    ret = struct.unpack('<I', uc.mem_read(esp, 4))[0]
    if addr == 0x54f560:
        n = struct.unpack('<I', uc.mem_read(esp + 4, 4))[0]
        a = (heap[0] + 15) & ~15; heap[0] = a + max(n, 4)
        uc.mem_write(a, b'\0' * max(n, 4))
        uc.reg_write(UC_X86_REG_EAX, a)
    elif addr == 0x5d7408:
        s = hk.seed = (getattr(hk, 'seed', 1) * 214013 + 2531011) & 0xffffffff
        uc.reg_write(UC_X86_REG_EAX, (s >> 16) & 0x7fff)
    else:
        uc.reg_write(UC_X86_REG_EAX, 0)
    uc.reg_write(UC_X86_REG_ESP, esp + 4); uc.reg_write(UC_X86_REG_EIP, ret)
for a in (0x54f560, 0x54f5b0, 0x5d707d, 0x5d7408):
    mu.hook_add(UC_HOOK_CODE, hk, begin=a, end=a)
mu.reg_write(UC_X86_REG_FPCW, 0x27f)
esp0 = 0x0fe00000
mu.reg_write(UC_X86_REG_ESP, esp0)
for line in sys.stdin:
    t = line.split()
    if not t: continue
    if t[0] == 'w':
        mu.mem_write(int(t[1], 16), bytes.fromhex(t[2]))
    elif t[0] == 'f':
        a = int(t[1], 16)
        for v in t[2:]:
            mu.mem_write(a, struct.pack('<f', float(v))); a += 4
    elif t[0] == 'call':
        fn = int(t[1], 16); th = int(t[2], 16); args = [int(x, 16) for x in t[3:]]
        esp = mu.reg_read(UC_X86_REG_ESP)
        for a in reversed(args):
            esp -= 4; mu.mem_write(esp, struct.pack('<I', a))
        esp -= 4; mu.mem_write(esp, struct.pack('<I', RET))
        mu.reg_write(UC_X86_REG_ESP, esp); mu.reg_write(UC_X86_REG_ECX, th)
        mu.emu_start(fn, RET, count=500000000)
        print('eax %08x' % mu.reg_read(UC_X86_REG_EAX))
    elif t[0] == 'r':
        a = int(t[1], 16); n = int(t[2])
        print('r %08x %s' % (a, bytes(mu.mem_read(a, n)).hex()))
    elif t[0] == 'fpu':
        # read ST0 via fstp to memory: not available directly; use register API
        v = mu.reg_read(UC_X86_REG_FP0)
        print('fpu', v)
