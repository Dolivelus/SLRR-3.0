#!/usr/bin/env python3
"""Dump a TUFA class file: header, chunks, CONS, FILD, MTHD, CLSS, TREE."""
import struct, sys
IMM = {0x01,0x02,0x03,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0D,0x0E,0x11,0x12,0x14,0x15,0x16,0x17,0x19,0x1A,0x1B,0x1C,0x25,0x26,0x27}
def u32(d,o): return struct.unpack_from('<I',d,o)[0]
def parse(d):
    mods=[]; p=0
    while p+12<=len(d) and d[p:p+4]==b'TUFA':
        m={'hdr':(u32(d,p+4),u32(d,p+8)),'chunks':[]}
        q=p+12
        while q+8<=len(d):
            tag=d[q:q+4].decode('latin1'); sz=u32(d,q+4); body=d[q+8:q+8+sz]
            if tag not in ('CONS','FILD','MTHD','CLSS','TREE'): break
            m['chunks'].append((tag,sz)); m[tag]=body; q+=8+sz
            if tag=='TREE': break
        cons=[]; b=m['CONS']; n=u32(b,0); o=4
        for i in range(n):
            t=u32(b,o); o+=4
            if t==0: L=u32(b,o); s=b[o+4:o+4+L].decode('latin1'); cons.append(('S',s)); o+=4+L+1
            elif t==4: cons.append(('C',u32(b,o))); o+=4
            elif t in (3,5,7): cons.append(({3:'R',5:'F',7:'N'}[t],u32(b,o),u32(b,o+4))); o+=8
            else: raise Exception('tag %d'%t)
        m['cons']=cons
        def recs(b,w):
            o=0; out=[]
            for ph in range(2):
                n=u32(b,o); o+=4
                for i in range(n): out.append((ph,)+struct.unpack_from('<%dI'%(w//4),b,o)); o+=w
            return out
        m['methods']=recs(m['MTHD'],20) if 'MTHD' in m else []
        m['fields']=recs(m['FILD'],16) if 'FILD' in m else []
        c=m['CLSS']; m['clss']=struct.unpack_from('<%dI'%(len(c)//4),c,0)
        trees=[]
        if 'TREE' in m:
            b=m['TREE']; nt=u32(b,0); o=4
            for t in range(nt):
                cnt=u32(b,o); o+=4; nodes=[]
                for i in range(cnt):
                    op=b[o]; slot=struct.unpack_from('<H',b,o+1)[0]
                    if op in IMM: nodes.append((op,slot,u32(b,o+3))); o+=7
                    else: nodes.append((op,slot,None)); o+=3
                trees.append(nodes)
        m['trees']=trees
        mods.append(m); p=q
    return mods
def cstr(cons,i):
    if i>=len(cons): return '?%d'%i
    c=cons[i]
    if c[0]=='S': return c[1]
    if c[0]=='C': return cstr(cons,c[1])
    if c[0] in 'FN': return '%s.%s'%(cstr(cons,c[1]),cstr(cons,c[2]))
    if c[0]=='R': return 'rid(%s,0x%x)'%(cstr(cons,c[1]),c[2])
NAMES={0x01:'load.local',0x02:'decl.local',0x03:'s03',0x04:'andand',0x05:'oror',0x06:'typeref',0x07:'op',0x08:'assign',0x09:'str',0x0A:'float',0x0B:'int',0x0C:'null',0x0D:'bool',0x0E:'rid',0x10:'finit',0x11:'member',0x12:'invoke.name',0x14:'jump',0x15:'jump.false',0x16:'jump.back',0x17:'case',0x18:'endcase',0x19:'classref',0x1A:'invoke',0x1B:'field.ref',0x1C:'field.name',0x20:'elem',0x21:'new',0x22:'this()',0x23:'super()',0x24:'call',0x25:'invoke.name2',0x26:'invoke.super',0x27:'argc',0x28:'return',0x29:'s29',0x2A:'s2A',0x2B:'s2B',0x2C:'dinit(',0x2D:')dinit'}
def fmtnode(m,n):
    op,slot,imm=n; s='%-12s'%NAMES.get(op,'op%02X'%op)
    if imm is not None:
        if op==0x0A: s+=' %g'%struct.unpack('<f',struct.pack('<I',imm))[0]
        elif op in (0x09,0x06,0x19,0x1A,0x1B,0x1C,0x12,0x25,0x26,0x0E): s+=' #%d %s'%(imm,cstr(m['cons'],imm))
        elif op in (0x14,0x15,0x16,0x17): s+=' %+d'%struct.unpack('<i',struct.pack('<I',imm))[0]
        else: s+=' %d'%imm
    if slot: s+='  [slot %d]'%slot
    return s
def dump(m, out=sys.stdout):
    cons=m['cons']
    print('header',m['hdr'],'chunks',m['chunks'],file=out)
    print('clss',m['clss'],'name',cstr(cons,m['clss'][2]),'super',cstr(cons,m['clss'][3]),file=out)
    for i,c in enumerate(cons): print('  cons %3d %s %s'%(i,c[0],c[1:] if c[0]!='S' else repr(c[1])),file=out)
    for f in m['fields']: print('  field %s flags %x %s %s init %s'%('static' if f[0]==0 else 'inst',f[1],cstr(cons,f[2]),cstr(cons,f[3]),f[4] if f[4]!=0xffffffff else '-'),file=out)
    for f in m['methods']: print('  method %s flags %x %s%s tree %s nlocals %d'%('static' if f[0]==0 else 'inst',f[1],cstr(cons,f[2]),cstr(cons,f[3]),f[4] if f[4]!=0xffffffff else '-',f[5]),file=out)
    for t,nodes in enumerate(m['trees']):
        print('  tree %d (%d nodes)'%(t,len(nodes)),file=out)
        for i,n in enumerate(nodes): print('    %4d %s'%(i,fmtnode(m,n)),file=out)
if __name__=='__main__':
    for path in sys.argv[1:]:
        for m in parse(open(path,'rb').read()): dump(m)
