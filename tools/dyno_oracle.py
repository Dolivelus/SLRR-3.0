#!/usr/bin/env python3
# Run the exe's own dyno class under unicorn: the reference the lifted code
# is checked against.
import struct, sys
from unicorn import *
from unicorn.x86_const import *

EXE = '/home/claude/slrr-work/StreetLegal_Redline.exe'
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
    mu.mem_write(base + va, d[ra:ra + min(rs, max(vs, rs))])
OBJ = 0x10000000; STK = 0x20000000; HEAP = 0x30000000; RET = 0x0ffff000
mu.mem_map(OBJ, 0x10000); mu.mem_map(STK - 0x100000, 0x100000); mu.mem_map(HEAP, 0x1000000); mu.mem_map(RET, 0x1000)
mu.mem_write(RET, b'\xf4')   # hlt
heap = [HEAP]
def hook(uc, addr, size, ud):
    if addr == 0x54f560:      # malloc(n)
        esp = uc.reg_read(UC_X86_REG_ESP)
        n = struct.unpack('<I', uc.mem_read(esp + 4, 4))[0]
        a = (heap[0] + 15) & ~15; heap[0] = a + max(n, 4)
        uc.reg_write(UC_X86_REG_EAX, a)
        ret = struct.unpack('<I', uc.mem_read(esp, 4))[0]
        uc.reg_write(UC_X86_REG_ESP, esp + 4); uc.reg_write(UC_X86_REG_EIP, ret)
    elif addr == 0x54f5b0:    # free
        esp = uc.reg_read(UC_X86_REG_ESP)
        ret = struct.unpack('<I', uc.mem_read(esp, 4))[0]
        uc.reg_write(UC_X86_REG_ESP, esp + 4); uc.reg_write(UC_X86_REG_EIP, ret)
mu.hook_add(UC_HOOK_CODE, hook, begin=0x54f560, end=0x54f5b1)
mu.reg_write(UC_X86_REG_FPCW, 0x27f)   # MSVC's 53-bit precision

def call(fn, args=()):
    esp = STK - 0x1000
    for a in reversed(args):
        esp -= 4; mu.mem_write(esp, struct.pack('<I', a & 0xffffffff))
    esp -= 4; mu.mem_write(esp, struct.pack('<I', RET))
    mu.reg_write(UC_X86_REG_ESP, esp); mu.reg_write(UC_X86_REG_ECX, OBJ)
    mu.emu_start(fn, RET, count=200000000)
def setf(off, v): mu.mem_write(OBJ + off, struct.pack('<f', v))
def getf(off): return struct.unpack('<f', mu.mem_read(OBJ + off, 4))[0]
def setu(off, v): mu.mem_write(OBJ + off, struct.pack('<I', v))
def getu(off): return struct.unpack('<I', mu.mem_read(OBJ + off, 4))[0]

def run(fields, steps):
    call(0x4b6600); call(0x4b6670)
    f = fields
    setf(0x14, f['cylinders']); setf(0x4, f['bore'] * 0.5); setf(0x0, f['stroke'] * 0.5)
    setf(0x10, f['Vmin']); setf(0x44, f['in_min']); setf(0x4c, f['in_max']); setf(0x48, f['out_min']); setf(0x50, f['out_max'])
    setf(0x94, f['time_in_open']); setf(0x98, f['time_in_close']); setf(0x9c, f['time_out_open']); setf(0xa0, f['time_out_close'])
    setf(0xa4, getf(0x94)); setf(0xb8, getf(0x9c))
    setf(0xa8, getf(0x98) - getf(0x94)); setf(0xbc, getf(0xa0) - getf(0x9c))
    setf(0x1c, f['time_burn']); setf(0x58, f['RPM_limit'])
    setf(0xcc, f['time_spark_min']); setf(0xd0, f['time_spark_inc']); setf(0xd4, f['time_spark_RPM0']); setf(0xd8, f['time_spark_RPM1'])
    setf(0xdc, f['rpm_turbo_mul']); setf(0xe0, f['rpm_turbo_opt']); setf(0xe8, f['rpm_turbo_range']); setu(0xe4, 0)
    setf(0xec, f['P_turbo_max']); setf(0xf0, getf(0xec))
    setf(0x3c, f['mixture_H']); setf(0xf4, f['mixture_ratio']); setf(0xfc, f['max_air']); setf(0xf8, f['max_fuel'])
    setu(0x34, 0x43929333)
    call(0x4b6a80); call(0x4b69a0)
    if f['maxRPM'] > 0: setf(0x8c, f['maxRPM'])
    step = struct.unpack('<f', struct.pack('<f', getf(0x8c) / steps))[0]
    if not step > 1: step = 1.0
    setu(0x1d8, 0)
    call(0x4b77f0, [int(step)])
    n = getu(0x1d4); pt = getu(0x1dc); ph = getu(0x1e4)
    tq = [struct.unpack('<f', mu.mem_read(pt + 4 * i, 4))[0] for i in range(n)]
    hp = [struct.unpack('<f', mu.mem_read(ph + 4 * i, 4))[0] for i in range(n)]
    return step, tq, hp, [getf(o) for o in (0x64, 0x74, 0x1ac, 0x1c0, 0x1b0, 0x1c4)]

if __name__ == '__main__':
    F = dict(cylinders=4, bore=0.08, stroke=0.08, Vmin=0.00005, in_min=0.005, in_max=0.8, out_min=0.005, out_max=0.8,
             time_in_open=0.001, time_in_close=0.25, time_out_open=0.75, time_out_close=0.99, time_burn=0.003, RPM_limit=7000,
             time_spark_min=0.48, time_spark_inc=-0.05, time_spark_RPM0=2000, time_spark_RPM1=5000,
             rpm_turbo_mul=20, rpm_turbo_opt=85000, rpm_turbo_range=30000, P_turbo_max=0,
             mixture_H=1e6, mixture_ratio=14, max_air=100, max_fuel=100, maxRPM=7000)
    step, tq, hp, s = run(F, 16)
    print('step', step, 'n', len(tq), 'summary', s)
    for i, (a, b) in enumerate(zip(tq, hp)): print(i, a, b)
