#!/usr/bin/env python3
"""Disassemble D3D9 vertex shader bytecode (vs_1_x/2_x) as the engine creates it."""
import struct, sys
OPS = {0:('nop',0,0),1:('mov',1,1),2:('add',1,2),3:('sub',1,2),4:('mad',1,3),5:('mul',1,2),6:('rcp',1,1),7:('rsq',1,1),
       8:('dp3',1,2),9:('dp4',1,2),10:('min',1,2),11:('max',1,2),12:('slt',1,2),13:('sge',1,2),14:('exp',1,1),15:('log',1,1),
       16:('lit',1,1),17:('dst',1,2),18:('lrp',1,3),19:('frc',1,1),20:('m4x4',1,2),21:('m4x3',1,2),22:('m3x4',1,2),23:('m3x3',1,2),
       24:('m3x2',1,2),31:('dcl',1,0),46:('mova',1,1),78:('expp',1,1),79:('logp',1,1),81:('def',1,4)}
RT = {0:'r',1:'v',2:'c',3:'a',4:'o',5:'oD',6:'oT',7:'i',8:'o'}
RAST = {0:'oPos',1:'oFog',2:'oPts'}
USAGE = ['position','blendweight','blendindices','normal','psize','texcoord','tangent','binormal','tessfactor','positiont','color','fog','depth','sample']
def reg(t):
    rt = ((t >> 28) & 7) | ((t >> 8) & 0x18); n = t & 0x7ff
    if rt == 4: return RAST.get(n, 'o?%d' % n)
    return '%s%d' % (RT.get(rt, 'R%d?' % rt), n)
def dst(t):
    m = (t >> 16) & 0xf
    return reg(t) + ('' if m == 0xf else '.' + ''.join('xyzw'[i] for i in range(4) if m >> i & 1))
def src(t, rel=None):
    sw = (t >> 16) & 0xff; mod = (t >> 24) & 0xf
    s = ''.join('xyzw'[(sw >> (2 * i)) & 3] for i in range(4))
    r = reg(t) + (('[a0.x+%s]' % '') if (t >> 13) & 1 else '')
    out = r + ('' if s == 'xyzw' else '.' + s)
    return ('-' if mod == 1 else '') + out
def dis(data):
    w = struct.unpack('<%dI' % (len(data) // 4), data)
    print('version %08x' % w[0]); i = 1
    while i < len(w) and w[i] != 0xffff:
        t = w[i]; op = t & 0xffff
        if op == 0xfffe: i += 1 + ((t >> 16) & 0x7fff); continue
        name, nd, ns = OPS.get(op, ('op%d' % op, 1, 2))
        if op == 31:
            u = w[i + 1]; print('  dcl_%s%d %s' % (USAGE[u & 31] if (u & 31) < len(USAGE) else u & 31, (u >> 16) & 15, dst(w[i + 2]))); i += 3; continue
        if op == 81:
            print('  def %s, %s' % (dst(w[i + 1]), ', '.join('%g' % struct.unpack('<f', struct.pack('<I', x))[0] for x in w[i + 2:i + 6]))); i += 6; continue
        args = []; j = i + 1
        if nd: args.append(dst(w[j])); j += 1
        for k in range(ns):
            s = w[j]; j += 1
            if (s >> 13) & 1 and (w[0] & 0xff00) >= 0x0200: j += 1   # relative address token (2.0+)
            args.append(src(s))
        print('  %s %s' % (name, ', '.join(args))); i = j
for f in sys.argv[1:]:
    print('==', f); dis(open(f, 'rb').read())
