static void dy_init(M& m);
static void dy_resetCycle(M& m);
static void dy_geometry(M& m);
static void dy_setRpm(M& m);
static void dy_gas(M& m);
static void dy_turbo(M& m);
static void dy_rpmSetup(M& m);
static void dy_7000(M& m);
static void dy_7010(M& m);
static void dy_step(M& m);
static void dy_cycle(M& m);
static void dy_tables(M& m);

static void dy_init(M& m) {
    /* 4b6670: push   esi */ m.push(m.esi);
    /* 4b6671: mov    esi,ecx */ m.esi = m.ecx;
    /* 4b6673: mov    DWORD PTR [esi],0x3d59ce07 */ m.w32((uint32_t)(m.esi), 0x3d59ce07u);
    /* 4b6679: mov    DWORD PTR [esi+0x4],0x3d48b439 */ m.w32((uint32_t)(m.esi+4u), 0x3d48b439u);
    /* 4b6680: mov    DWORD PTR [esi+0xc],0x3e19999a */ m.w32((uint32_t)(m.esi+12u), 0x3e19999au);
    /* 4b6687: mov    DWORD PTR [esi+0x10],0x38d1b717 */ m.w32((uint32_t)(m.esi+16u), 0x38d1b717u);
    /* 4b668e: mov    DWORD PTR [esi+0x14],0x40800000 */ m.w32((uint32_t)(m.esi+20u), 0x40800000u);
    /* 4b6695: mov    DWORD PTR [esi+0x1c],0x3b449ba6 */ m.w32((uint32_t)(m.esi+28u), 0x3b449ba6u);
    /* 4b669c: mov    DWORD PTR [esi+0x20],0x3851b717 */ m.w32((uint32_t)(m.esi+32u), 0x3851b717u);
    /* 4b66a3: mov    DWORD PTR [esi+0x8],0x3f83b646 */ m.w32((uint32_t)(m.esi+8u), 0x3f83b646u);
    /* 4b66aa: mov    DWORD PTR [esi+0x18],0x3f800000 */ m.w32((uint32_t)(m.esi+24u), 0x3f800000u);
    /* 4b66b1: mov    DWORD PTR [esi+0x24],0x3fa57dbf */ m.w32((uint32_t)(m.esi+36u), 0x3fa57dbfu);
    /* 4b66b8: mov    DWORD PTR [esi+0x3c],0x49742400 */ m.w32((uint32_t)(m.esi+60u), 0x49742400u);
    /* 4b66bf: push   edi */ m.push(m.edi);
    /* 4b66c0: xor    edi,edi */ { uint32_t a_ = m.edi, b_ = m.edi, r_ = a_ ^ b_; m.flags_xor(a_, b_, r_); m.edi = r_; }
    /* 4b66c2: mov    DWORD PTR [esi+0x40],edi */ m.w32((uint32_t)(m.esi+64u), m.edi);
    /* 4b66c5: mov    DWORD PTR [esi+0x28],0x44320000 */ m.w32((uint32_t)(m.esi+40u), 0x44320000u);
    /* 4b66cc: mov    DWORD PTR [esi+0x2c],0x47c5e680 */ m.w32((uint32_t)(m.esi+44u), 0x47c5e680u);
    /* 4b66d3: mov    DWORD PTR [esi+0x30],0x47d9b0c0 */ m.w32((uint32_t)(m.esi+48u), 0x47d9b0c0u);
    /* 4b66da: mov    eax,0x43929333 */ m.eax = 0x43929333u;
    /* 4b66df: mov    DWORD PTR [esi+0x34],eax */ m.w32((uint32_t)(m.esi+52u), m.eax);
    /* 4b66e2: mov    DWORD PTR [esi+0x38],eax */ m.w32((uint32_t)(m.esi+56u), m.eax);
    /* 4b66e5: mov    eax,0x3ba3d70a */ m.eax = 0x3ba3d70au;
    /* 4b66ea: mov    DWORD PTR [esi+0x44],eax */ m.w32((uint32_t)(m.esi+68u), m.eax);
    /* 4b66ed: mov    DWORD PTR [esi+0x48],eax */ m.w32((uint32_t)(m.esi+72u), m.eax);
    /* 4b66f0: mov    eax,0x3f4ccccd */ m.eax = 0x3f4ccccdu;
    /* 4b66f5: mov    DWORD PTR [esi+0x4c],eax */ m.w32((uint32_t)(m.esi+76u), m.eax);
    /* 4b66f8: mov    DWORD PTR [esi+0x50],eax */ m.w32((uint32_t)(m.esi+80u), m.eax);
    /* 4b66fb: mov    DWORD PTR [esi+0x54],0x42be0000 */ m.w32((uint32_t)(m.esi+84u), 0x42be0000u);
    /* 4b6702: mov    eax,0x43b09333 */ m.eax = 0x43b09333u;
    /* 4b6707: mov    DWORD PTR [esi+0x110],eax */ m.w32((uint32_t)(m.esi+272u), m.eax);
    /* 4b670d: mov    DWORD PTR [esi+0x114],eax */ m.w32((uint32_t)(m.esi+276u), m.eax);
    /* 4b6713: mov    DWORD PTR [esi+0xf4],0x41600000 */ m.w32((uint32_t)(m.esi+244u), 0x41600000u);
    /* 4b671d: mov    edx,0x3ef5c28f */ m.edx = 0x3ef5c28fu;
    /* 4b6722: mov    DWORD PTR [esi+0x90],edx */ m.w32((uint32_t)(m.esi+144u), m.edx);
    /* 4b6728: mov    ecx,0x3a83126f */ m.ecx = 0x3a83126fu;
    /* 4b672d: mov    DWORD PTR [esi+0x94],ecx */ m.w32((uint32_t)(m.esi+148u), m.ecx);
    /* 4b6733: mov    DWORD PTR [esi+0x98],0x3e800000 */ m.w32((uint32_t)(m.esi+152u), 0x3e800000u);
    /* 4b673d: mov    eax,0x3f400000 */ m.eax = 0x3f400000u;
    /* 4b6742: mov    DWORD PTR [esi+0x9c],eax */ m.w32((uint32_t)(m.esi+156u), m.eax);
    /* 4b6748: mov    DWORD PTR [esi+0xa0],0x3f7d70a4 */ m.w32((uint32_t)(m.esi+160u), 0x3f7d70a4u);
    /* 4b6752: mov    DWORD PTR [esi+0xcc],edx */ m.w32((uint32_t)(m.esi+204u), m.edx);
    /* 4b6758: mov    DWORD PTR [esi+0xd0],0xbd4ccccd */ m.w32((uint32_t)(m.esi+208u), 0xbd4ccccdu);
    /* 4b6762: mov    DWORD PTR [esi+0xd4],0x44fa0000 */ m.w32((uint32_t)(m.esi+212u), 0x44fa0000u);
    /* 4b676c: mov    DWORD PTR [esi+0xd8],0x459c4000 */ m.w32((uint32_t)(m.esi+216u), 0x459c4000u);
    /* 4b6776: mov    DWORD PTR [esi+0xa4],ecx */ m.w32((uint32_t)(m.esi+164u), m.ecx);
    /* 4b677c: mov    DWORD PTR [esi+0xa8],0x3e7ef9db */ m.w32((uint32_t)(m.esi+168u), 0x3e7ef9dbu);
    /* 4b6786: mov    DWORD PTR [esi+0xac],edi */ m.w32((uint32_t)(m.esi+172u), m.edi);
    /* 4b678c: mov    DWORD PTR [esi+0xb0],edi */ m.w32((uint32_t)(m.esi+176u), m.edi);
    /* 4b6792: fld    DWORD PTR [esi+0xf4] */ m.fpush((double)m.rf((uint32_t)(m.esi+244u)));
    /* 4b6798: fadd   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A + B; }
    /* 4b679e: mov    DWORD PTR [esi+0xb4],edi */ m.w32((uint32_t)(m.esi+180u), m.edi);
    /* 4b67a4: fld    DWORD PTR [esi+0xf4] */ m.fpush((double)m.rf((uint32_t)(m.esi+244u)));
    /* 4b67aa: mov    DWORD PTR [esi+0xb8],eax */ m.w32((uint32_t)(m.esi+184u), m.eax);
    /* 4b67b0: mov    DWORD PTR [esi+0xbc],0x3e75c290 */ m.w32((uint32_t)(m.esi+188u), 0x3e75c290u);
    /* 4b67ba: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b67bc: mov    DWORD PTR [esi+0xc0],edi */ m.w32((uint32_t)(m.esi+192u), m.edi);
    /* 4b67c2: mov    DWORD PTR [esi+0xc4],edi */ m.w32((uint32_t)(m.esi+196u), m.edi);
    /* 4b67c8: mov    DWORD PTR [esi+0xc8],edi */ m.w32((uint32_t)(m.esi+200u), m.edi);
    /* 4b67ce: mov    DWORD PTR [esi+0x120],edi */ m.w32((uint32_t)(m.esi+288u), m.edi);
    /* 4b67d4: mov    DWORD PTR [esi+0x12c],edi */ m.w32((uint32_t)(m.esi+300u), m.edi);
    /* 4b67da: mov    DWORD PTR [esi+0x88],0x447a0000 */ m.w32((uint32_t)(m.esi+136u), 0x447a0000u);
    /* 4b67e4: mov    DWORD PTR [esi+0xdc],0x41a00000 */ m.w32((uint32_t)(m.esi+220u), 0x41a00000u);
    /* 4b67ee: mov    DWORD PTR [esi+0xe0],0x47a60400 */ m.w32((uint32_t)(m.esi+224u), 0x47a60400u);
    /* 4b67f8: mov    DWORD PTR [esi+0xe8],0x46ea6000 */ m.w32((uint32_t)(m.esi+232u), 0x46ea6000u);
    /* 4b6802: mov    DWORD PTR [esi+0xe4],edi */ m.w32((uint32_t)(m.esi+228u), m.edi);
    /* 4b6808: mov    DWORD PTR [esi+0xec],edi */ m.w32((uint32_t)(m.esi+236u), m.edi);
    /* 4b680e: mov    DWORD PTR [esi+0xf0],0x40400000 */ m.w32((uint32_t)(m.esi+240u), 0x40400000u);
    /* 4b6818: fstp   DWORD PTR [esi+0x14c] */ m.wf((uint32_t)(m.esi+332u), (float)m.ST(0)); m.fpop();
    /* 4b681e: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
    /* 4b6824: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b6826: fstp   DWORD PTR [esi+0x150] */ m.wf((uint32_t)(m.esi+336u), (float)m.ST(0)); m.fpop();
    /* 4b682c: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b682e: fld    DWORD PTR [esi+0x2c] */ m.fpush((double)m.rf((uint32_t)(m.esi+44u)));
    /* 4b6831: fmul   DWORD PTR ds:0x5f1510 */ { double A = m.ST(0), B = cf(0x37259408u) /*9.86923259915784e-06*/; m.ST(0) = A * B; }
    /* 4b6837: fmul   DWORD PTR [esi+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+36u)); m.ST(0) = A * B; }
    /* 4b683a: fstp   DWORD PTR [esi+0x7c] */ m.wf((uint32_t)(m.esi+124u), (float)m.ST(0)); m.fpop();
    /* 4b683d: fld    DWORD PTR [esi+0x30] */ m.fpush((double)m.rf((uint32_t)(m.esi+48u)));
    /* 4b6840: fmul   DWORD PTR ds:0x5f1510 */ { double A = m.ST(0), B = cf(0x37259408u) /*9.86923259915784e-06*/; m.ST(0) = A * B; }
    /* 4b6846: fmul   DWORD PTR [esi+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+36u)); m.ST(0) = A * B; }
    /* 4b6849: mov    ecx,esi */ m.ecx = m.esi;
    /* 4b684b: fstp   DWORD PTR [esi+0x80] */ m.wf((uint32_t)(m.esi+128u), (float)m.ST(0)); m.fpop();
    /* 4b6851: call   0x4b68c0 */ m.push(0xdeadbeefu); dy_resetCycle(m);
    /* 4b6856: fld    DWORD PTR [esi+0x124] */ m.fpush((double)m.rf((uint32_t)(m.esi+292u)));
    /* 4b685c: mov    DWORD PTR [esi+0x1b4],edi */ m.w32((uint32_t)(m.esi+436u), m.edi);
    /* 4b6862: fmul   DWORD PTR ds:0x5f150c */ { double A = m.ST(0), B = cf(0x3ba3d70au) /*0.004999999888241291*/; m.ST(0) = A * B; }
    /* 4b6868: mov    DWORD PTR [esi+0x1b8],edi */ m.w32((uint32_t)(m.esi+440u), m.edi);
    /* 4b686e: mov    DWORD PTR [esi+0x1a8],edi */ m.w32((uint32_t)(m.esi+424u), m.edi);
    /* 4b6874: mov    DWORD PTR [esi+0x1c8],edi */ m.w32((uint32_t)(m.esi+456u), m.edi);
    /* 4b687a: mov    DWORD PTR [esi+0x1cc],edi */ m.w32((uint32_t)(m.esi+460u), m.edi);
    /* 4b6880: fstp   DWORD PTR [esi+0x84] */ m.wf((uint32_t)(m.esi+132u), (float)m.ST(0)); m.fpop();
    /* 4b6886: mov    DWORD PTR [esi+0x1bc],edi */ m.w32((uint32_t)(m.esi+444u), m.edi);
    /* 4b688c: mov    eax,0x42c80000 */ m.eax = 0x42c80000u;
    /* 4b6891: mov    DWORD PTR [esi+0x168],edi */ m.w32((uint32_t)(m.esi+360u), m.edi);
    /* 4b6897: mov    DWORD PTR [esi+0x16c],edi */ m.w32((uint32_t)(m.esi+364u), m.edi);
    /* 4b689d: pop    edi */ m.edi = m.pop();
    /* 4b689e: mov    DWORD PTR [esi+0xfc],eax */ m.w32((uint32_t)(m.esi+252u), m.eax);
    /* 4b68a4: mov    DWORD PTR [esi+0xf8],eax */ m.w32((uint32_t)(m.esi+248u), m.eax);
    /* 4b68aa: pop    esi */ m.esi = m.pop();
    /* 4b68ab: ret */ m.esp += 4u; return;
}

static void dy_resetCycle(M& m) {
    /* 4b68c0: fld    DWORD PTR [ecx+0xc] */ m.fpush((double)m.rf((uint32_t)(m.ecx+12u)));
    /* 4b68c3: mov    edx,DWORD PTR [ecx+0x154] */ m.edx = m.r32((uint32_t)(m.ecx+340u));
    /* 4b68c9: fld    QWORD PTR ds:0x5f0c18 */ m.fpush(cd(0x0000000000000000ull) /*0.0*/);
    /* 4b68cf: xor    eax,eax */ { uint32_t a_ = m.eax, b_ = m.eax, r_ = a_ ^ b_; m.flags_xor(a_, b_, r_); m.eax = r_; }
    /* 4b68d1: fsin */ m.ST(0) = std::sin(m.ST(0));
    /* 4b68d3: mov    DWORD PTR [ecx+0x148],edx */ m.w32((uint32_t)(m.ecx+328u), m.edx);
    /* 4b68d9: mov    edx,DWORD PTR [ecx+0x158] */ m.edx = m.r32((uint32_t)(m.ecx+344u));
    /* 4b68df: mov    DWORD PTR [ecx+0x140],edx */ m.w32((uint32_t)(m.ecx+320u), m.edx);
    /* 4b68e5: mov    edx,DWORD PTR [ecx+0x15c] */ m.edx = m.r32((uint32_t)(m.ecx+348u));
    /* 4b68eb: mov    DWORD PTR [ecx+0x120],eax */ m.w32((uint32_t)(m.ecx+288u), m.eax);
    /* 4b68f1: mov    DWORD PTR [ecx+0x12c],eax */ m.w32((uint32_t)(m.ecx+300u), m.eax);
    /* 4b68f7: mov    DWORD PTR [ecx+0x100],eax */ m.w32((uint32_t)(m.ecx+256u), m.eax);
    /* 4b68fd: mov    DWORD PTR [ecx+0x104],eax */ m.w32((uint32_t)(m.ecx+260u), m.eax);
    /* 4b6903: mov    DWORD PTR [ecx+0x108],eax */ m.w32((uint32_t)(m.ecx+264u), m.eax);
    /* 4b6909: mov    DWORD PTR [ecx+0x118],eax */ m.w32((uint32_t)(m.ecx+280u), m.eax);
    /* 4b690f: mov    DWORD PTR [ecx+0x11c],eax */ m.w32((uint32_t)(m.ecx+284u), m.eax);
    /* 4b6915: mov    DWORD PTR [ecx+0x178],eax */ m.w32((uint32_t)(m.ecx+376u), m.eax);
    /* 4b691b: mov    DWORD PTR [ecx+0x17c],eax */ m.w32((uint32_t)(m.ecx+380u), m.eax);
    /* 4b6921: mov    DWORD PTR [ecx+0x184],eax */ m.w32((uint32_t)(m.ecx+388u), m.eax);
    /* 4b6927: mov    DWORD PTR [ecx+0x190],eax */ m.w32((uint32_t)(m.ecx+400u), m.eax);
    /* 4b692d: mov    DWORD PTR [ecx+0x144],edx */ m.w32((uint32_t)(m.ecx+324u), m.edx);
    /* 4b6933: mov    DWORD PTR [ecx+0x168],eax */ m.w32((uint32_t)(m.ecx+360u), m.eax);
    /* 4b6939: mov    DWORD PTR [ecx+0x16c],eax */ m.w32((uint32_t)(m.ecx+364u), m.eax);
    /* 4b693f: fmul   DWORD PTR [ecx] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx)); m.ST(0) = A * B; }
    /* 4b6941: fld    st(1) */ m.fpush(m.ST(1));
    /* 4b6943: fmulp  st(2),st */ { double A = m.ST(2), B = m.ST(0); m.ST(2) = A * B; m.fpop(); }
    /* 4b6945: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b6947: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b6949: fsubp  st(2),st */ { double A = m.ST(2), B = m.ST(0); m.ST(2) = A - B; m.fpop(); }
    /* 4b694b: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b694d: fsqrt */ m.ST(0) = std::sqrt(m.ST(0));
    /* 4b694f: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b6951: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6953: fld    QWORD PTR ds:0x5f0c18 */ m.fpush(cd(0x0000000000000000ull) /*0.0*/);
    /* 4b6959: fcos */ m.ST(0) = std::cos(m.ST(0));
    /* 4b695b: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b695d: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b695f: fmul   DWORD PTR [ecx] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx)); m.ST(0) = A * B; }
    /* 4b6961: faddp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A + B; m.fpop(); }
    /* 4b6963: fst    DWORD PTR [ecx+0x130] */ m.wf((uint32_t)(m.ecx+304u), (float)m.ST(0));
    /* 4b6969: fsub   DWORD PTR [ecx+0xc] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+12u)); m.ST(0) = A - B; }
    /* 4b696c: fsub   DWORD PTR [ecx] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx)); m.ST(0) = A - B; }
    /* 4b696e: fmul   DWORD PTR [ecx+0x68] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+104u)); m.ST(0) = A * B; }
    /* 4b6971: fadd   DWORD PTR [ecx+0x10] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+16u)); m.ST(0) = A + B; }
    /* 4b6974: fst    DWORD PTR [ecx+0x134] */ m.wf((uint32_t)(m.ecx+308u), (float)m.ST(0));
    /* 4b697a: fld    DWORD PTR [ecx+0x160] */ m.fpush((double)m.rf((uint32_t)(m.ecx+352u)));
    /* 4b6980: fst    DWORD PTR [ecx+0x138] */ m.wf((uint32_t)(m.ecx+312u), (float)m.ST(0));
    /* 4b6986: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b6988: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b698a: fstp   DWORD PTR [ecx+0x13c] */ m.wf((uint32_t)(m.ecx+316u), (float)m.ST(0)); m.fpop();
    /* 4b6990: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6992: ret */ m.esp += 4u; return;
}

static void dy_geometry(M& m) {
    /* 4b69a0: fld    DWORD PTR [ecx+0x4] */ m.fpush((double)m.rf((uint32_t)(m.ecx+4u)));
    /* 4b69a3: mov    eax,DWORD PTR [ecx+0x3c] */ m.eax = m.r32((uint32_t)(m.ecx+60u));
    /* 4b69a6: fadd   st(0),st */ { double A = m.ST(0), B = m.ST(0); m.ST(0) = A + B; }
    /* 4b69a8: mov    edx,DWORD PTR [ecx+0x2c] */ m.edx = m.r32((uint32_t)(m.ecx+44u));
    /* 4b69ab: mov    DWORD PTR [ecx+0x154],eax */ m.w32((uint32_t)(m.ecx+340u), m.eax);
    /* 4b69b1: mov    eax,DWORD PTR [ecx+0x34] */ m.eax = m.r32((uint32_t)(m.ecx+52u));
    /* 4b69b4: fstp   DWORD PTR [ecx+0x5c] */ m.wf((uint32_t)(m.ecx+92u), (float)m.ST(0)); m.fpop();
    /* 4b69b7: mov    DWORD PTR [ecx+0x158],edx */ m.w32((uint32_t)(m.ecx+344u), m.edx);
    /* 4b69bd: fld    DWORD PTR [ecx] */ m.fpush((double)m.rf((uint32_t)(m.ecx)));
    /* 4b69bf: mov    edx,DWORD PTR [ecx+0x7c] */ m.edx = m.r32((uint32_t)(m.ecx+124u));
    /* 4b69c2: fadd   st(0),st */ { double A = m.ST(0), B = m.ST(0); m.ST(0) = A + B; }
    /* 4b69c4: mov    DWORD PTR [ecx+0x78],0x42340000 */ m.w32((uint32_t)(m.ecx+120u), 0x42340000u);
    /* 4b69cb: mov    DWORD PTR [ecx+0x15c],eax */ m.w32((uint32_t)(m.ecx+348u), m.eax);
    /* 4b69d1: mov    DWORD PTR [ecx+0x160],edx */ m.w32((uint32_t)(m.ecx+352u), m.edx);
    /* 4b69d7: fst    DWORD PTR [ecx+0x60] */ m.wf((uint32_t)(m.ecx+96u), (float)m.ST(0));
    /* 4b69da: fld    DWORD PTR [ecx+0x4] */ m.fpush((double)m.rf((uint32_t)(m.ecx+4u)));
    /* 4b69dd: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b69df: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b69e1: fmul   DWORD PTR ds:0x5f0d2c */ { double A = m.ST(0), B = cf(0x40490fdbu) /*3.1415927410125732*/; m.ST(0) = A * B; }
    /* 4b69e7: fst    DWORD PTR [ecx+0x68] */ m.wf((uint32_t)(m.ecx+104u), (float)m.ST(0));
    /* 4b69ea: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b69ec: fst    DWORD PTR [ecx+0x6c] */ m.wf((uint32_t)(m.ecx+108u), (float)m.ST(0));
    /* 4b69ef: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b69f1: fadd   DWORD PTR [ecx+0x10] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+16u)); m.ST(0) = A + B; }
    /* 4b69f4: fst    DWORD PTR [ecx+0x70] */ m.wf((uint32_t)(m.ecx+112u), (float)m.ST(0));
    /* 4b69f7: fdiv   DWORD PTR [ecx+0x10] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+16u)); m.ST(0) = A / B; }
    /* 4b69fa: fstp   DWORD PTR [ecx+0x74] */ m.wf((uint32_t)(m.ecx+116u), (float)m.ST(0)); m.fpop();
    /* 4b69fd: fld    DWORD PTR ds:0x5f1514 */ m.fpush(cf(0x42340000u) /*45.0*/);
    /* 4b6a03: fdiv   DWORD PTR [ecx] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx)); m.ST(0) = A / B; }
    /* 4b6a05: fmul   DWORD PTR ds:0x5f0c14 */ { double A = m.ST(0), B = cf(0x4118c9ebu) /*9.549296379089355*/; m.ST(0) = A * B; }
    /* 4b6a0b: fstp   DWORD PTR [ecx+0x8c] */ m.wf((uint32_t)(m.ecx+140u), (float)m.ST(0)); m.fpop();
    /* 4b6a11: fld    DWORD PTR [ecx+0x128] */ m.fpush((double)m.rf((uint32_t)(m.ecx+296u)));
    /* 4b6a17: fmul   DWORD PTR [ecx] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx)); m.ST(0) = A * B; }
    /* 4b6a19: fstp   DWORD PTR [ecx+0x170] */ m.wf((uint32_t)(m.ecx+368u), (float)m.ST(0)); m.fpop();
    /* 4b6a1f: fmul   DWORD PTR [ecx+0x14] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+20u)); m.ST(0) = A * B; }
    /* 4b6a22: fstp   DWORD PTR [ecx+0x64] */ m.wf((uint32_t)(m.ecx+100u), (float)m.ST(0)); m.fpop();
    /* 4b6a25: ret */ m.esp += 4u; return;
}

static void dy_setRpm(M& m) {
    /* 4b6a30: fld    DWORD PTR [ecx+0x88] */ m.fpush((double)m.rf((uint32_t)(m.ecx+136u)));
    /* 4b6a36: fmul   DWORD PTR ds:0x5f151c */ { double A = m.ST(0), B = cf(0x3c088889u) /*0.008333333767950535*/; m.ST(0) = A * B; }
    /* 4b6a3c: fdivr  DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = B / A; }
    /* 4b6a42: fst    DWORD PTR [ecx+0x124] */ m.wf((uint32_t)(m.ecx+292u), (float)m.ST(0));
    /* 4b6a48: fld    DWORD PTR [ecx+0x12c] */ m.fpush((double)m.rf((uint32_t)(m.ecx+300u)));
    /* 4b6a4e: fmul   DWORD PTR ds:0x5f1518 */ { double A = m.ST(0), B = cf(0x3da2f983u) /*0.07957746833562851*/; m.ST(0) = A * B; }
    /* 4b6a54: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b6a56: fstp   DWORD PTR [ecx+0x120] */ m.wf((uint32_t)(m.ecx+288u), (float)m.ST(0)); m.fpop();
    /* 4b6a5c: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6a5e: fld    DWORD PTR [ecx+0x88] */ m.fpush((double)m.rf((uint32_t)(m.ecx+136u)));
    /* 4b6a64: fmul   DWORD PTR ds:0x5f0ef0 */ { double A = m.ST(0), B = cf(0x3dd67750u) /*0.10471975803375244*/; m.ST(0) = A * B; }
    /* 4b6a6a: fst    DWORD PTR [ecx+0x128] */ m.wf((uint32_t)(m.ecx+296u), (float)m.ST(0));
    /* 4b6a70: fmul   DWORD PTR [ecx] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx)); m.ST(0) = A * B; }
    /* 4b6a72: fstp   DWORD PTR [ecx+0x170] */ m.wf((uint32_t)(m.ecx+368u), (float)m.ST(0)); m.fpop();
    /* 4b6a78: ret */ m.esp += 4u; return;
}

static void dy_gas(M& m) {
    /* 4b6a80: fld    DWORD PTR [ecx+0xf4] */ m.fpush((double)m.rf((uint32_t)(m.ecx+244u)));
    /* 4b6a86: fadd   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A + B; }
    /* 4b6a8c: fld    DWORD PTR [ecx+0xf4] */ m.fpush((double)m.rf((uint32_t)(m.ecx+244u)));
    /* 4b6a92: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b6a94: fstp   DWORD PTR [ecx+0x14c] */ m.wf((uint32_t)(m.ecx+332u), (float)m.ST(0)); m.fpop();
    /* 4b6a9a: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
    /* 4b6aa0: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b6aa2: fstp   DWORD PTR [ecx+0x150] */ m.wf((uint32_t)(m.ecx+336u), (float)m.ST(0)); m.fpop();
    /* 4b6aa8: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6aaa: fld    DWORD PTR [ecx+0x2c] */ m.fpush((double)m.rf((uint32_t)(m.ecx+44u)));
    /* 4b6aad: fmul   DWORD PTR ds:0x5f1510 */ { double A = m.ST(0), B = cf(0x37259408u) /*9.86923259915784e-06*/; m.ST(0) = A * B; }
    /* 4b6ab3: fmul   DWORD PTR [ecx+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+36u)); m.ST(0) = A * B; }
    /* 4b6ab6: fstp   DWORD PTR [ecx+0x7c] */ m.wf((uint32_t)(m.ecx+124u), (float)m.ST(0)); m.fpop();
    /* 4b6ab9: fld    DWORD PTR [ecx+0x30] */ m.fpush((double)m.rf((uint32_t)(m.ecx+48u)));
    /* 4b6abc: fmul   DWORD PTR ds:0x5f1510 */ { double A = m.ST(0), B = cf(0x37259408u) /*9.86923259915784e-06*/; m.ST(0) = A * B; }
    /* 4b6ac2: fmul   DWORD PTR [ecx+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+36u)); m.ST(0) = A * B; }
    /* 4b6ac5: fstp   DWORD PTR [ecx+0x80] */ m.wf((uint32_t)(m.ecx+128u), (float)m.ST(0)); m.fpop();
    /* 4b6acb: ret */ m.esp += 4u; return;
}

static void dy_turbo(M& m) {
    /* 4b6ad0: fld    DWORD PTR [ecx+0xdc] */ m.fpush((double)m.rf((uint32_t)(m.ecx+220u)));
    /* 4b6ad6: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6adc: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6ade: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6ae1: jne    0x4b6be7 */ if (!m.zf) goto L_4b6be7;
    /* 4b6ae7: fld    DWORD PTR [ecx+0xe8] */ m.fpush((double)m.rf((uint32_t)(m.ecx+232u)));
    /* 4b6aed: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6af3: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6af5: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6af8: jne    0x4b6be7 */ if (!m.zf) goto L_4b6be7;
    /* 4b6afe: fld    DWORD PTR [ecx+0xec] */ m.fpush((double)m.rf((uint32_t)(m.ecx+236u)));
    /* 4b6b04: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6b0a: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6b0c: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6b0f: jne    0x4b6be7 */ if (!m.zf) goto L_4b6be7;
    /* 4b6b15: fld    DWORD PTR [ecx+0xf0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+240u)));
    /* 4b6b1b: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6b21: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6b23: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6b26: jne    0x4b6be7 */ if (!m.zf) goto L_4b6be7;
    /* 4b6b2c: fld    DWORD PTR [esp+0x4] */ m.fpush((double)m.rf((uint32_t)(m.esp+4u)));
    /* 4b6b30: fmul   DWORD PTR [ecx+0xdc] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+220u)); m.ST(0) = A * B; }
    /* 4b6b36: fsub   DWORD PTR [ecx+0xe0] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+224u)); m.ST(0) = A - B; }
    /* 4b6b3c: fabs */ m.ST(0) = std::fabs(m.ST(0));
    /* 4b6b3e: fcom   DWORD PTR [ecx+0xe4] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.ecx+228u)));
    /* 4b6b44: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6b46: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b6b49: je     0x4b6b55 */ if (m.zf) goto L_4b6b55;
    /* 4b6b4b: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6b4d: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
    /* 4b6b53: jmp    0x4b6b86 */ if (true) goto L_4b6b86;
L_4b6b55:;
    /* 4b6b55: fsub   DWORD PTR [ecx+0xe4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+228u)); m.ST(0) = A - B; }
    /* 4b6b5b: fld    DWORD PTR [ecx+0xe8] */ m.fpush((double)m.rf((uint32_t)(m.ecx+232u)));
    /* 4b6b61: fsub   DWORD PTR [ecx+0xe4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+228u)); m.ST(0) = A - B; }
    /* 4b6b67: fdivp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A / B; m.fpop(); }
    /* 4b6b69: fsubr  DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = B - A; }
    /* 4b6b6f: fld    DWORD PTR ds:0x5e73cc */ m.fpush(cf(0x00000000u) /*0.0*/);
    /* 4b6b75: fcomp  st(1) */ m.fcom(m.ST(0), m.ST(1)); m.fpop();
    /* 4b6b77: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6b79: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6b7c: jne    0x4b6b86 */ if (!m.zf) goto L_4b6b86;
    /* 4b6b7e: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6b80: fld    DWORD PTR ds:0x5e73cc */ m.fpush(cf(0x00000000u) /*0.0*/);
L_4b6b86:;
    /* 4b6b86: fmul   DWORD PTR [ecx+0xec] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+236u)); m.ST(0) = A * B; }
    /* 4b6b8c: fld    DWORD PTR [ecx+0xf0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+240u)));
    /* 4b6b92: fld    st(1) */ m.fpush(m.ST(1));
    /* 4b6b94: fcompp */ m.fcom(m.ST(0), m.ST(1)); m.fpop(); m.fpop();
    /* 4b6b96: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6b98: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b6b9b: jne    0x4b6ba5 */ if (!m.zf) goto L_4b6ba5;
    /* 4b6b9d: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6b9f: fld    DWORD PTR [ecx+0xf0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+240u)));
L_4b6ba5:;
    /* 4b6ba5: fadd   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A + B; }
    /* 4b6bab: fsqrt */ m.ST(0) = std::sqrt(m.ST(0));
    /* 4b6bad: fld    DWORD PTR [ecx+0xec] */ m.fpush((double)m.rf((uint32_t)(m.ecx+236u)));
    /* 4b6bb3: fld    DWORD PTR [ecx+0xf0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+240u)));
    /* 4b6bb9: fcompp */ m.fcom(m.ST(0), m.ST(1)); m.fpop(); m.fpop();
    /* 4b6bbb: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6bbd: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6bc0: jne    0x4b6bca */ if (!m.zf) goto L_4b6bca;
    /* 4b6bc2: fld    DWORD PTR [ecx+0xec] */ m.fpush((double)m.rf((uint32_t)(m.ecx+236u)));
    /* 4b6bc8: jmp    0x4b6bd0 */ if (true) goto L_4b6bd0;
L_4b6bca:;
    /* 4b6bca: fld    DWORD PTR [ecx+0xf0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+240u)));
L_4b6bd0:;
    /* 4b6bd0: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b6bd2: fsub   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A - B; }
    /* 4b6bd8: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b6bda: fsqrt */ m.ST(0) = std::sqrt(m.ST(0));
    /* 4b6bdc: fsub   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A - B; }
    /* 4b6be2: fdivp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A / B; m.fpop(); }
    /* 4b6be4: ret    0x4 */ m.esp += 8u; return;
L_4b6be7:;
    /* 4b6be7: fld    DWORD PTR ds:0x5e73cc */ m.fpush(cf(0x00000000u) /*0.0*/);
    /* 4b6bed: ret    0x4 */ m.esp += 8u; return;
}

static void dy_rpmSetup(M& m) {
    /* 4b6bf0: fld    DWORD PTR [ecx+0xf4] */ m.fpush((double)m.rf((uint32_t)(m.ecx+244u)));
    /* 4b6bf6: sub    esp,0x10 */ { uint32_t a_ = m.esp, b_ = 0x10u, r_ = a_ - b_; m.flags_sub(a_, b_, r_); m.esp = r_; }
    /* 4b6bf9: fadd   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A + B; }
    /* 4b6bff: fdivr  DWORD PTR [ecx+0xf4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+244u)); m.ST(0) = B / A; }
    /* 4b6c05: fstp   DWORD PTR [ecx+0x14c] */ m.wf((uint32_t)(m.ecx+332u), (float)m.ST(0)); m.fpop();
    /* 4b6c0b: fld    DWORD PTR [ecx+0xf4] */ m.fpush((double)m.rf((uint32_t)(m.ecx+244u)));
    /* 4b6c11: fadd   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A + B; }
    /* 4b6c17: fdivr  DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = B / A; }
    /* 4b6c1d: fstp   DWORD PTR [ecx+0x150] */ m.wf((uint32_t)(m.ecx+336u), (float)m.ST(0)); m.fpop();
    /* 4b6c23: fld    DWORD PTR [ecx+0x2c] */ m.fpush((double)m.rf((uint32_t)(m.ecx+44u)));
    /* 4b6c26: fmul   DWORD PTR ds:0x5f1510 */ { double A = m.ST(0), B = cf(0x37259408u) /*9.86923259915784e-06*/; m.ST(0) = A * B; }
    /* 4b6c2c: fmul   DWORD PTR [ecx+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+36u)); m.ST(0) = A * B; }
    /* 4b6c2f: fstp   DWORD PTR [ecx+0x7c] */ m.wf((uint32_t)(m.ecx+124u), (float)m.ST(0)); m.fpop();
    /* 4b6c32: fld    DWORD PTR [ecx+0x30] */ m.fpush((double)m.rf((uint32_t)(m.ecx+48u)));
    /* 4b6c35: fmul   DWORD PTR ds:0x5f1510 */ { double A = m.ST(0), B = cf(0x37259408u) /*9.86923259915784e-06*/; m.ST(0) = A * B; }
    /* 4b6c3b: fmul   DWORD PTR [ecx+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+36u)); m.ST(0) = A * B; }
    /* 4b6c3e: fstp   DWORD PTR [ecx+0x80] */ m.wf((uint32_t)(m.ecx+128u), (float)m.ST(0)); m.fpop();
    /* 4b6c44: fld    DWORD PTR [ecx+0xd8] */ m.fpush((double)m.rf((uint32_t)(m.ecx+216u)));
    /* 4b6c4a: fsub   DWORD PTR [ecx+0xd4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+212u)); m.ST(0) = A - B; }
    /* 4b6c50: fcom   DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/);
    /* 4b6c56: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6c58: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6c5b: jne    0x4b6ccd */ if (!m.zf) goto L_4b6ccd;
    /* 4b6c5d: fld    DWORD PTR [ecx+0x88] */ m.fpush((double)m.rf((uint32_t)(m.ecx+136u)));
    /* 4b6c63: fsub   DWORD PTR [ecx+0xd4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+212u)); m.ST(0) = A - B; }
    /* 4b6c69: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b6c6b: fstp   DWORD PTR [esp+0x0] */ m.wf((uint32_t)(m.esp+0u), (float)m.ST(0)); m.fpop();
    /* 4b6c6f: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6c71: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6c75: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6c7b: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6c7d: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b6c80: je     0x4b6c90 */ if (m.zf) goto L_4b6c90;
    /* 4b6c82: mov    eax,DWORD PTR [ecx+0xcc] */ m.eax = m.r32((uint32_t)(m.ecx+204u));
    /* 4b6c88: mov    DWORD PTR [ecx+0x90],eax */ m.w32((uint32_t)(m.ecx+144u), m.eax);
    /* 4b6c8e: jmp    0x4b6cdb */ if (true) goto L_4b6cdb;
L_4b6c90:;
    /* 4b6c90: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6c94: fcomp  DWORD PTR ds:0x5f08f0 */ m.fcom(m.ST(0), cf(0x3f800000u) /*1.0*/); m.fpop();
    /* 4b6c9a: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6c9c: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6c9f: jne    0x4b6cb5 */ if (!m.zf) goto L_4b6cb5;
    /* 4b6ca1: fld    DWORD PTR [ecx+0xd0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+208u)));
    /* 4b6ca7: fadd   DWORD PTR [ecx+0xcc] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+204u)); m.ST(0) = A + B; }
    /* 4b6cad: fstp   DWORD PTR [ecx+0x90] */ m.wf((uint32_t)(m.ecx+144u), (float)m.ST(0)); m.fpop();
    /* 4b6cb3: jmp    0x4b6cdb */ if (true) goto L_4b6cdb;
L_4b6cb5:;
    /* 4b6cb5: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6cb9: fmul   DWORD PTR [ecx+0xd0] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+208u)); m.ST(0) = A * B; }
    /* 4b6cbf: fadd   DWORD PTR [ecx+0xcc] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+204u)); m.ST(0) = A + B; }
    /* 4b6cc5: fstp   DWORD PTR [ecx+0x90] */ m.wf((uint32_t)(m.ecx+144u), (float)m.ST(0)); m.fpop();
    /* 4b6ccb: jmp    0x4b6cdb */ if (true) goto L_4b6cdb;
L_4b6ccd:;
    /* 4b6ccd: mov    edx,DWORD PTR [ecx+0xcc] */ m.edx = m.r32((uint32_t)(m.ecx+204u));
    /* 4b6cd3: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6cd5: mov    DWORD PTR [ecx+0x90],edx */ m.w32((uint32_t)(m.ecx+144u), m.edx);
L_4b6cdb:;
    /* 4b6cdb: fld    DWORD PTR [ecx+0xb4] */ m.fpush((double)m.rf((uint32_t)(m.ecx+180u)));
    /* 4b6ce1: fsub   DWORD PTR [ecx+0xb0] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+176u)); m.ST(0) = A - B; }
    /* 4b6ce7: fcom   DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/);
    /* 4b6ced: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6cef: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6cf2: jne    0x4b6d64 */ if (!m.zf) goto L_4b6d64;
    /* 4b6cf4: fld    DWORD PTR [ecx+0x88] */ m.fpush((double)m.rf((uint32_t)(m.ecx+136u)));
    /* 4b6cfa: fsub   DWORD PTR [ecx+0xb0] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+176u)); m.ST(0) = A - B; }
    /* 4b6d00: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b6d02: fstp   DWORD PTR [esp+0x0] */ m.wf((uint32_t)(m.esp+0u), (float)m.ST(0)); m.fpop();
    /* 4b6d06: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6d08: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6d0c: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6d12: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6d14: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b6d17: je     0x4b6d27 */ if (m.zf) goto L_4b6d27;
    /* 4b6d19: mov    eax,DWORD PTR [ecx+0xa4] */ m.eax = m.r32((uint32_t)(m.ecx+164u));
    /* 4b6d1f: mov    DWORD PTR [ecx+0x94],eax */ m.w32((uint32_t)(m.ecx+148u), m.eax);
    /* 4b6d25: jmp    0x4b6d72 */ if (true) goto L_4b6d72;
L_4b6d27:;
    /* 4b6d27: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6d2b: fcomp  DWORD PTR ds:0x5f08f0 */ m.fcom(m.ST(0), cf(0x3f800000u) /*1.0*/); m.fpop();
    /* 4b6d31: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6d33: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6d36: jne    0x4b6d4c */ if (!m.zf) goto L_4b6d4c;
    /* 4b6d38: fld    DWORD PTR [ecx+0xac] */ m.fpush((double)m.rf((uint32_t)(m.ecx+172u)));
    /* 4b6d3e: fadd   DWORD PTR [ecx+0xa4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+164u)); m.ST(0) = A + B; }
    /* 4b6d44: fstp   DWORD PTR [ecx+0x94] */ m.wf((uint32_t)(m.ecx+148u), (float)m.ST(0)); m.fpop();
    /* 4b6d4a: jmp    0x4b6d72 */ if (true) goto L_4b6d72;
L_4b6d4c:;
    /* 4b6d4c: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6d50: fmul   DWORD PTR [ecx+0xac] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+172u)); m.ST(0) = A * B; }
    /* 4b6d56: fadd   DWORD PTR [ecx+0xa4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+164u)); m.ST(0) = A + B; }
    /* 4b6d5c: fstp   DWORD PTR [ecx+0x94] */ m.wf((uint32_t)(m.ecx+148u), (float)m.ST(0)); m.fpop();
    /* 4b6d62: jmp    0x4b6d72 */ if (true) goto L_4b6d72;
L_4b6d64:;
    /* 4b6d64: mov    edx,DWORD PTR [ecx+0xa4] */ m.edx = m.r32((uint32_t)(m.ecx+164u));
    /* 4b6d6a: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6d6c: mov    DWORD PTR [ecx+0x94],edx */ m.w32((uint32_t)(m.ecx+148u), m.edx);
L_4b6d72:;
    /* 4b6d72: fld    DWORD PTR [ecx+0xa8] */ m.fpush((double)m.rf((uint32_t)(m.ecx+168u)));
    /* 4b6d78: fadd   DWORD PTR [ecx+0x94] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+148u)); m.ST(0) = A + B; }
    /* 4b6d7e: fstp   DWORD PTR [ecx+0x98] */ m.wf((uint32_t)(m.ecx+152u), (float)m.ST(0)); m.fpop();
    /* 4b6d84: fld    DWORD PTR [ecx+0xc8] */ m.fpush((double)m.rf((uint32_t)(m.ecx+200u)));
    /* 4b6d8a: fsub   DWORD PTR [ecx+0xc4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+196u)); m.ST(0) = A - B; }
    /* 4b6d90: fcom   DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/);
    /* 4b6d96: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6d98: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6d9b: jne    0x4b6e0d */ if (!m.zf) goto L_4b6e0d;
    /* 4b6d9d: fld    DWORD PTR [ecx+0x88] */ m.fpush((double)m.rf((uint32_t)(m.ecx+136u)));
    /* 4b6da3: fsub   DWORD PTR [ecx+0xc4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+196u)); m.ST(0) = A - B; }
    /* 4b6da9: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b6dab: fstp   DWORD PTR [esp+0x0] */ m.wf((uint32_t)(m.esp+0u), (float)m.ST(0)); m.fpop();
    /* 4b6daf: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6db1: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6db5: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6dbb: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6dbd: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b6dc0: je     0x4b6dd0 */ if (m.zf) goto L_4b6dd0;
    /* 4b6dc2: mov    eax,DWORD PTR [ecx+0xb8] */ m.eax = m.r32((uint32_t)(m.ecx+184u));
    /* 4b6dc8: mov    DWORD PTR [ecx+0x9c],eax */ m.w32((uint32_t)(m.ecx+156u), m.eax);
    /* 4b6dce: jmp    0x4b6e1b */ if (true) goto L_4b6e1b;
L_4b6dd0:;
    /* 4b6dd0: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6dd4: fcomp  DWORD PTR ds:0x5f08f0 */ m.fcom(m.ST(0), cf(0x3f800000u) /*1.0*/); m.fpop();
    /* 4b6dda: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6ddc: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6ddf: jne    0x4b6df5 */ if (!m.zf) goto L_4b6df5;
    /* 4b6de1: fld    DWORD PTR [ecx+0xc0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+192u)));
    /* 4b6de7: fadd   DWORD PTR [ecx+0xb8] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+184u)); m.ST(0) = A + B; }
    /* 4b6ded: fstp   DWORD PTR [ecx+0x9c] */ m.wf((uint32_t)(m.ecx+156u), (float)m.ST(0)); m.fpop();
    /* 4b6df3: jmp    0x4b6e1b */ if (true) goto L_4b6e1b;
L_4b6df5:;
    /* 4b6df5: fld    DWORD PTR [esp+0x0] */ m.fpush((double)m.rf((uint32_t)(m.esp+0u)));
    /* 4b6df9: fmul   DWORD PTR [ecx+0xc0] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+192u)); m.ST(0) = A * B; }
    /* 4b6dff: fadd   DWORD PTR [ecx+0xb8] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+184u)); m.ST(0) = A + B; }
    /* 4b6e05: fstp   DWORD PTR [ecx+0x9c] */ m.wf((uint32_t)(m.ecx+156u), (float)m.ST(0)); m.fpop();
    /* 4b6e0b: jmp    0x4b6e1b */ if (true) goto L_4b6e1b;
L_4b6e0d:;
    /* 4b6e0d: mov    edx,DWORD PTR [ecx+0xb8] */ m.edx = m.r32((uint32_t)(m.ecx+184u));
    /* 4b6e13: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6e15: mov    DWORD PTR [ecx+0x9c],edx */ m.w32((uint32_t)(m.ecx+156u), m.edx);
L_4b6e1b:;
    /* 4b6e1b: fld    DWORD PTR [ecx+0xbc] */ m.fpush((double)m.rf((uint32_t)(m.ecx+188u)));
    /* 4b6e21: mov    eax,DWORD PTR [ecx+0x2c] */ m.eax = m.r32((uint32_t)(m.ecx+44u));
    /* 4b6e24: fadd   DWORD PTR [ecx+0x9c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+156u)); m.ST(0) = A + B; }
    /* 4b6e2a: mov    edx,eax */ m.edx = m.eax;
    /* 4b6e2c: mov    DWORD PTR [esp+0x0],eax */ m.w32((uint32_t)(m.esp+0u), m.eax);
    /* 4b6e30: mov    eax,DWORD PTR [ecx+0x3c] */ m.eax = m.r32((uint32_t)(m.ecx+60u));
    /* 4b6e33: mov    DWORD PTR [ecx+0x158],edx */ m.w32((uint32_t)(m.ecx+344u), m.edx);
    /* 4b6e39: fstp   DWORD PTR [ecx+0xa0] */ m.wf((uint32_t)(m.ecx+160u), (float)m.ST(0)); m.fpop();
    /* 4b6e3f: fld    DWORD PTR [ecx+0xdc] */ m.fpush((double)m.rf((uint32_t)(m.ecx+220u)));
    /* 4b6e45: mov    edx,eax */ m.edx = m.eax;
    /* 4b6e47: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6e4d: mov    DWORD PTR [esp+0xc],eax */ m.w32((uint32_t)(m.esp+12u), m.eax);
    /* 4b6e51: mov    eax,DWORD PTR [ecx+0x34] */ m.eax = m.r32((uint32_t)(m.ecx+52u));
    /* 4b6e54: mov    DWORD PTR [ecx+0x154],edx */ m.w32((uint32_t)(m.ecx+340u), m.edx);
    /* 4b6e5a: mov    edx,eax */ m.edx = m.eax;
    /* 4b6e5c: mov    DWORD PTR [esp+0x4],eax */ m.w32((uint32_t)(m.esp+4u), m.eax);
    /* 4b6e60: mov    eax,DWORD PTR [ecx+0x7c] */ m.eax = m.r32((uint32_t)(m.ecx+124u));
    /* 4b6e63: mov    DWORD PTR [ecx+0x15c],edx */ m.w32((uint32_t)(m.ecx+348u), m.edx);
    /* 4b6e69: mov    edx,eax */ m.edx = m.eax;
    /* 4b6e6b: mov    DWORD PTR [esp+0x8],eax */ m.w32((uint32_t)(m.esp+8u), m.eax);
    /* 4b6e6f: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6e71: mov    DWORD PTR [ecx+0x160],edx */ m.w32((uint32_t)(m.ecx+352u), m.edx);
    /* 4b6e77: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6e7a: jne    0x4b6f42 */ if (!m.zf) goto L_4b6f42;
    /* 4b6e80: fld    DWORD PTR [ecx+0xe8] */ m.fpush((double)m.rf((uint32_t)(m.ecx+232u)));
    /* 4b6e86: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6e8c: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6e8e: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6e91: jne    0x4b6f42 */ if (!m.zf) goto L_4b6f42;
    /* 4b6e97: fld    DWORD PTR [ecx+0x88] */ m.fpush((double)m.rf((uint32_t)(m.ecx+136u)));
    /* 4b6e9d: fmul   DWORD PTR [ecx+0xdc] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+220u)); m.ST(0) = A * B; }
    /* 4b6ea3: fsub   DWORD PTR [ecx+0xe0] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+224u)); m.ST(0) = A - B; }
    /* 4b6ea9: fabs */ m.ST(0) = std::fabs(m.ST(0));
    /* 4b6eab: fcom   DWORD PTR [ecx+0xe4] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.ecx+228u)));
    /* 4b6eb1: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6eb3: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b6eb6: je     0x4b6ec2 */ if (m.zf) goto L_4b6ec2;
    /* 4b6eb8: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6eba: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
    /* 4b6ec0: jmp    0x4b6ef3 */ if (true) goto L_4b6ef3;
L_4b6ec2:;
    /* 4b6ec2: fsub   DWORD PTR [ecx+0xe4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+228u)); m.ST(0) = A - B; }
    /* 4b6ec8: fld    DWORD PTR [ecx+0xe8] */ m.fpush((double)m.rf((uint32_t)(m.ecx+232u)));
    /* 4b6ece: fsub   DWORD PTR [ecx+0xe4] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+228u)); m.ST(0) = A - B; }
    /* 4b6ed4: fdivp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A / B; m.fpop(); }
    /* 4b6ed6: fsubr  DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = B - A; }
    /* 4b6edc: fld    DWORD PTR ds:0x5e73cc */ m.fpush(cf(0x00000000u) /*0.0*/);
    /* 4b6ee2: fcomp  st(1) */ m.fcom(m.ST(0), m.ST(1)); m.fpop();
    /* 4b6ee4: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6ee6: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6ee9: jne    0x4b6ef3 */ if (!m.zf) goto L_4b6ef3;
    /* 4b6eeb: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6eed: fld    DWORD PTR ds:0x5e73cc */ m.fpush(cf(0x00000000u) /*0.0*/);
L_4b6ef3:;
    /* 4b6ef3: fmul   DWORD PTR [ecx+0xec] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+236u)); m.ST(0) = A * B; }
    /* 4b6ef9: fld    DWORD PTR [ecx+0xf0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+240u)));
    /* 4b6eff: fld    st(1) */ m.fpush(m.ST(1));
    /* 4b6f01: fcompp */ m.fcom(m.ST(0), m.ST(1)); m.fpop(); m.fpop();
    /* 4b6f03: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6f05: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b6f08: jne    0x4b6f12 */ if (!m.zf) goto L_4b6f12;
    /* 4b6f0a: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6f0c: fld    DWORD PTR [ecx+0xf0] */ m.fpush((double)m.rf((uint32_t)(m.ecx+240u)));
L_4b6f12:;
    /* 4b6f12: fadd   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A + B; }
    /* 4b6f18: fsqrt */ m.ST(0) = std::sqrt(m.ST(0));
    /* 4b6f1a: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b6f1c: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b6f1e: fmul   DWORD PTR [esp+0x0] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+0u)); m.ST(0) = A * B; }
    /* 4b6f22: fstp   DWORD PTR [ecx+0x158] */ m.wf((uint32_t)(m.ecx+344u), (float)m.ST(0)); m.fpop();
    /* 4b6f28: fld    DWORD PTR [esp+0x4] */ m.fpush((double)m.rf((uint32_t)(m.esp+4u)));
    /* 4b6f2c: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b6f2e: fstp   DWORD PTR [ecx+0x15c] */ m.wf((uint32_t)(m.ecx+348u), (float)m.ST(0)); m.fpop();
    /* 4b6f34: fld    DWORD PTR [esp+0x8] */ m.fpush((double)m.rf((uint32_t)(m.esp+8u)));
    /* 4b6f38: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b6f3a: fstp   DWORD PTR [ecx+0x160] */ m.wf((uint32_t)(m.ecx+352u), (float)m.ST(0)); m.fpop();
    /* 4b6f40: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
L_4b6f42:;
    /* 4b6f42: fld    DWORD PTR [ecx+0xf8] */ m.fpush((double)m.rf((uint32_t)(m.ecx+248u)));
    /* 4b6f48: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6f4e: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6f50: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6f53: jne    0x4b6f7e */ if (!m.zf) goto L_4b6f7e;
    /* 4b6f55: fld    DWORD PTR [ecx+0x198] */ m.fpush((double)m.rf((uint32_t)(m.ecx+408u)));
    /* 4b6f5b: fcomp  DWORD PTR [ecx+0xf8] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.ecx+248u))); m.fpop();
    /* 4b6f61: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6f63: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6f66: jne    0x4b6f7e */ if (!m.zf) goto L_4b6f7e;
    /* 4b6f68: fld    DWORD PTR [ecx+0x198] */ m.fpush((double)m.rf((uint32_t)(m.ecx+408u)));
    /* 4b6f6e: fdiv   DWORD PTR [ecx+0xf8] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+248u)); m.ST(0) = A / B; }
    /* 4b6f74: fdivr  DWORD PTR [esp+0xc] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+12u)); m.ST(0) = B / A; }
    /* 4b6f78: fstp   DWORD PTR [ecx+0x154] */ m.wf((uint32_t)(m.ecx+340u), (float)m.ST(0)); m.fpop();
L_4b6f7e:;
    /* 4b6f7e: fld    DWORD PTR [ecx+0xfc] */ m.fpush((double)m.rf((uint32_t)(m.ecx+252u)));
    /* 4b6f84: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b6f8a: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6f8c: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6f8f: jne    0x4b6fbc */ if (!m.zf) goto L_4b6fbc;
    /* 4b6f91: fld    DWORD PTR [ecx+0x19c] */ m.fpush((double)m.rf((uint32_t)(m.ecx+412u)));
    /* 4b6f97: fcomp  DWORD PTR [ecx+0xfc] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.ecx+252u))); m.fpop();
    /* 4b6f9d: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6f9f: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b6fa2: jne    0x4b6fbc */ if (!m.zf) goto L_4b6fbc;
    /* 4b6fa4: fld    DWORD PTR [ecx+0x19c] */ m.fpush((double)m.rf((uint32_t)(m.ecx+412u)));
    /* 4b6faa: fdiv   DWORD PTR [ecx+0xfc] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+252u)); m.ST(0) = A / B; }
    /* 4b6fb0: fdivr  DWORD PTR [ecx+0x158] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+344u)); m.ST(0) = B / A; }
    /* 4b6fb6: fstp   DWORD PTR [ecx+0x158] */ m.wf((uint32_t)(m.ecx+344u), (float)m.ST(0)); m.fpop();
L_4b6fbc:;
    /* 4b6fbc: fld    DWORD PTR [ecx+0x88] */ m.fpush((double)m.rf((uint32_t)(m.ecx+136u)));
    /* 4b6fc2: fmul   DWORD PTR [ecx+0x20] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+32u)); m.ST(0) = A * B; }
    /* 4b6fc5: fcom   DWORD PTR ds:0x5f08ec */ m.fcom(m.ST(0), cf(0x3f666666u) /*0.8999999761581421*/);
    /* 4b6fcb: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b6fcd: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b6fd0: jne    0x4b6fda */ if (!m.zf) goto L_4b6fda;
    /* 4b6fd2: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6fd4: fld    DWORD PTR ds:0x5f08ec */ m.fpush(cf(0x3f666666u) /*0.8999999761581421*/);
L_4b6fda:;
    /* 4b6fda: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
    /* 4b6fe0: fsub   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A - B; }
    /* 4b6fe2: fmul   DWORD PTR [ecx+0x1c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.ecx+28u)); m.ST(0) = A * B; }
    /* 4b6fe5: fstp   DWORD PTR [ecx+0x164] */ m.wf((uint32_t)(m.ecx+356u), (float)m.ST(0)); m.fpop();
    /* 4b6feb: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b6fed: add    esp,0x10 */ { uint32_t a_ = m.esp, b_ = 0x10u, r_ = a_ + b_; m.flags_add(a_, b_, r_); m.esp = r_; }
    /* 4b6ff0: ret */ m.esp += 4u; return;
}

static void dy_7000(M& m) {
    /* 4b7000: ret */ m.esp += 4u; return;
}

static void dy_7010(M& m) {
    /* 4b7010: ret */ m.esp += 4u; return;
}

static void dy_step(M& m) {
    /* 4b7020: mov    eax,DWORD PTR [esp+0x4] */ m.eax = m.r32((uint32_t)(m.esp+4u));
    /* 4b7024: sub    esp,0x10 */ { uint32_t a_ = m.esp, b_ = 0x10u, r_ = a_ - b_; m.flags_sub(a_, b_, r_); m.esp = r_; }
    /* 4b7027: push   esi */ m.push(m.esi);
    /* 4b7028: push   edi */ m.push(m.edi);
    /* 4b7029: xor    edi,edi */ { uint32_t a_ = m.edi, b_ = m.edi, r_ = a_ ^ b_; m.flags_xor(a_, b_, r_); m.edi = r_; }
    /* 4b702b: cmp    eax,edi */ { uint32_t a_ = m.eax, b_ = m.edi; m.flags_sub(a_, b_, a_ - b_); }
    /* 4b702d: mov    esi,ecx */ m.esi = m.ecx;
    /* 4b702f: jle    0x4b7733 */ if ((m.zf || m.sf != m.of)) goto L_4b7733;
    /* 4b7035: push   ebx */ m.push(m.ebx);
    /* 4b7036: push   ebp */ m.push(m.ebp);
    /* 4b7037: mov    ebp,eax */ m.ebp = m.eax;
    /* 4b7039: mov    ebx,0x3f800000 */ m.ebx = 0x3f800000u;
L_4b703e:;
    /* 4b703e: fld    DWORD PTR [esi+0x84] */ m.fpush((double)m.rf((uint32_t)(m.esi+132u)));
    /* 4b7044: mov    eax,DWORD PTR [esi+0x134] */ m.eax = m.r32((uint32_t)(m.esi+308u));
    /* 4b704a: fadd   DWORD PTR [esi+0x120] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+288u)); m.ST(0) = A + B; }
    /* 4b7050: mov    ecx,DWORD PTR [esi+0x140] */ m.ecx = m.r32((uint32_t)(m.esi+320u));
    /* 4b7056: mov    edx,DWORD PTR [esi+0x144] */ m.edx = m.r32((uint32_t)(m.esi+324u));
    /* 4b705c: mov    DWORD PTR [esp+0x14],eax */ m.w32((uint32_t)(m.esp+20u), m.eax);
    /* 4b7060: mov    eax,DWORD PTR [esi+0x108] */ m.eax = m.r32((uint32_t)(m.esi+264u));
    /* 4b7066: fst    DWORD PTR [esi+0x120] */ m.wf((uint32_t)(m.esi+288u), (float)m.ST(0));
    /* 4b706c: fcomp  DWORD PTR [esi+0x124] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+292u))); m.fpop();
    /* 4b7072: mov    DWORD PTR [esp+0x10],eax */ m.w32((uint32_t)(m.esp+16u), m.eax);
    /* 4b7076: mov    DWORD PTR [esp+0x18],ecx */ m.w32((uint32_t)(m.esp+24u), m.ecx);
    /* 4b707a: mov    DWORD PTR [esp+0x1c],edx */ m.w32((uint32_t)(m.esp+28u), m.edx);
    /* 4b707e: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7080: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b7083: jne    0x4b713c */ if (!m.zf) goto L_4b713c;
    /* 4b7089: mov    eax,DWORD PTR [esi+0x174] */ m.eax = m.r32((uint32_t)(m.esi+372u));
    /* 4b708f: inc    eax */ { uint32_t a_ = m.eax, r_ = a_ + 1u; m.flags_add(a_, 1u, r_, true); m.eax = r_; }
    /* 4b7090: mov    DWORD PTR [esi+0x174],eax */ m.w32((uint32_t)(m.esi+372u), m.eax);
    /* 4b7096: fld    DWORD PTR [esi+0x120] */ m.fpush((double)m.rf((uint32_t)(m.esi+288u)));
    /* 4b709c: fsub   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A - B; }
    /* 4b70a2: fstp   DWORD PTR [esi+0x120] */ m.wf((uint32_t)(m.esi+288u), (float)m.ST(0)); m.fpop();
    /* 4b70a8: mov    ecx,DWORD PTR [esi+0x178] */ m.ecx = m.r32((uint32_t)(m.esi+376u));
    /* 4b70ae: mov    DWORD PTR [esi+0x17c],ecx */ m.w32((uint32_t)(m.esi+380u), m.ecx);
    /* 4b70b4: mov    DWORD PTR [esi+0x178],edi */ m.w32((uint32_t)(m.esi+376u), m.edi);
    /* 4b70ba: fld    DWORD PTR [esi+0x70] */ m.fpush((double)m.rf((uint32_t)(m.esi+112u)));
    /* 4b70bd: fsub   DWORD PTR [esi+0x10] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+16u)); m.ST(0) = A - B; }
    /* 4b70c0: fdivr  DWORD PTR [esi+0x17c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+380u)); m.ST(0) = B / A; }
    /* 4b70c6: fst    DWORD PTR [esi+0x184] */ m.wf((uint32_t)(m.esi+388u), (float)m.ST(0));
    /* 4b70cc: fld    DWORD PTR [esi+0x70] */ m.fpush((double)m.rf((uint32_t)(m.esi+112u)));
    /* 4b70cf: fsub   DWORD PTR [esi+0x10] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+16u)); m.ST(0) = A - B; }
    /* 4b70d2: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b70d4: fmul   DWORD PTR [esi+0x14] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+20u)); m.ST(0) = A * B; }
    /* 4b70d7: fmul   DWORD PTR ds:0x5f1540 */ { double A = m.ST(0), B = cf(0x3e000000u) /*0.125*/; m.ST(0) = A * B; }
    /* 4b70dd: fstp   DWORD PTR [esi+0x188] */ m.wf((uint32_t)(m.esi+392u), (float)m.ST(0)); m.fpop();
    /* 4b70e3: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b70e5: fld    DWORD PTR [esi+0x70] */ m.fpush((double)m.rf((uint32_t)(m.esi+112u)));
    /* 4b70e8: fsub   DWORD PTR [esi+0x10] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+16u)); m.ST(0) = A - B; }
    /* 4b70eb: fld    DWORD PTR [esi+0x88] */ m.fpush((double)m.rf((uint32_t)(m.esi+136u)));
    /* 4b70f1: fmul   DWORD PTR ds:0x5f153c */ { double A = m.ST(0), B = cf(0x3c888889u) /*0.01666666753590107*/; m.ST(0) = A * B; }
    /* 4b70f7: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b70f9: fmul   DWORD PTR [esi+0x184] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+388u)); m.ST(0) = A * B; }
    /* 4b70ff: fmul   DWORD PTR [esi+0x14] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+20u)); m.ST(0) = A * B; }
    /* 4b7102: fstp   DWORD PTR [esi+0x190] */ m.wf((uint32_t)(m.esi+400u), (float)m.ST(0)); m.fpop();
    /* 4b7108: fld    DWORD PTR [esi+0x88] */ m.fpush((double)m.rf((uint32_t)(m.esi+136u)));
    /* 4b710e: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b7110: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b7112: fmul   DWORD PTR [esi+0x88] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+136u)); m.ST(0) = A * B; }
    /* 4b7118: fmul   DWORD PTR ds:0x5f1538 */ { double A = m.ST(0), B = cf(0x32abcc77u) /*1.999999987845058e-08*/; m.ST(0) = A * B; }
    /* 4b711e: fst    DWORD PTR [esi+0x180] */ m.wf((uint32_t)(m.esi+384u), (float)m.ST(0));
    /* 4b7124: fsubr  DWORD PTR [esi+0x190] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+400u)); m.ST(0) = B - A; }
    /* 4b712a: fst    DWORD PTR [esi+0x194] */ m.wf((uint32_t)(m.esi+404u), (float)m.ST(0));
    /* 4b7130: fmul   DWORD PTR ds:0x5f1534 */ { double A = m.ST(0), B = cf(0x3aafc47eu) /*0.0013409999664872885*/; m.ST(0) = A * B; }
    /* 4b7136: fstp   DWORD PTR [esi+0x18c] */ m.wf((uint32_t)(m.esi+396u), (float)m.ST(0)); m.fpop();
L_4b713c:;
    /* 4b713c: fld    DWORD PTR [esi+0x84] */ m.fpush((double)m.rf((uint32_t)(m.esi+132u)));
    /* 4b7142: fmul   DWORD PTR [esi+0x128] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+296u)); m.ST(0) = A * B; }
    /* 4b7148: fadd   DWORD PTR [esi+0x12c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+300u)); m.ST(0) = A + B; }
    /* 4b714e: fcom   DWORD PTR ds:0x5f1530 */ m.fcom(m.ST(0), cf(0x41490fdbu) /*12.566370964050293*/);
    /* 4b7154: fst    DWORD PTR [esi+0x12c] */ m.wf((uint32_t)(m.esi+300u), (float)m.ST(0));
    /* 4b715a: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b715c: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b715f: jne    0x4b716f */ if (!m.zf) goto L_4b716f;
    /* 4b7161: fsub   DWORD PTR ds:0x5f1530 */ { double A = m.ST(0), B = cf(0x41490fdbu) /*12.566370964050293*/; m.ST(0) = A - B; }
    /* 4b7167: fstp   DWORD PTR [esi+0x12c] */ m.wf((uint32_t)(m.esi+300u), (float)m.ST(0)); m.fpop();
    /* 4b716d: jmp    0x4b7171 */ if (true) goto L_4b7171;
L_4b716f:;
    /* 4b716f: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
L_4b7171:;
    /* 4b7171: fld    DWORD PTR [esi+0xc] */ m.fpush((double)m.rf((uint32_t)(m.esi+12u)));
    /* 4b7174: fld    DWORD PTR [esi+0x12c] */ m.fpush((double)m.rf((uint32_t)(m.esi+300u)));
    /* 4b717a: fsin */ m.ST(0) = std::sin(m.ST(0));
    /* 4b717c: fmul   DWORD PTR [esi] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi)); m.ST(0) = A * B; }
    /* 4b717e: fld    st(1) */ m.fpush(m.ST(1));
    /* 4b7180: fmulp  st(2),st */ { double A = m.ST(2), B = m.ST(0); m.ST(2) = A * B; m.fpop(); }
    /* 4b7182: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b7184: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b7186: fsubp  st(2),st */ { double A = m.ST(2), B = m.ST(0); m.ST(2) = A - B; m.fpop(); }
    /* 4b7188: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b718a: fsqrt */ m.ST(0) = std::sqrt(m.ST(0));
    /* 4b718c: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b718e: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b7190: fld    DWORD PTR [esi+0x12c] */ m.fpush((double)m.rf((uint32_t)(m.esi+300u)));
    /* 4b7196: fcos */ m.ST(0) = std::cos(m.ST(0));
    /* 4b7198: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b719a: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b719c: fmul   DWORD PTR [esi] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi)); m.ST(0) = A * B; }
    /* 4b719e: faddp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A + B; m.fpop(); }
    /* 4b71a0: fst    DWORD PTR [esi+0x130] */ m.wf((uint32_t)(m.esi+304u), (float)m.ST(0));
    /* 4b71a6: fld    DWORD PTR [esi+0xc] */ m.fpush((double)m.rf((uint32_t)(m.esi+12u)));
    /* 4b71a9: fadd   DWORD PTR [esi] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi)); m.ST(0) = A + B; }
    /* 4b71ab: fsubrp st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = B - A; m.fpop(); }
    /* 4b71ad: fmul   DWORD PTR [esi+0x68] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+104u)); m.ST(0) = A * B; }
    /* 4b71b0: fadd   DWORD PTR [esi+0x10] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+16u)); m.ST(0) = A + B; }
    /* 4b71b3: fst    DWORD PTR [esp+0x24] */ m.wf((uint32_t)(m.esp+36u), (float)m.ST(0));
    /* 4b71b7: fstp   DWORD PTR [esi+0x134] */ m.wf((uint32_t)(m.esi+308u), (float)m.ST(0)); m.fpop();
    /* 4b71bd: fld    DWORD PTR [esp+0x14] */ m.fpush((double)m.rf((uint32_t)(m.esp+20u)));
    /* 4b71c1: fdiv   DWORD PTR [esp+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+36u)); m.ST(0) = A / B; }
    /* 4b71c5: fld    QWORD PTR ds:0x5f1528 */ m.fpush(cd(0x3ff4ccccc0000000ull) /*1.2999999523162842*/);
    /* 4b71cb: call   0x5d7440 */ m.cipow();
    /* 4b71d0: fmul   DWORD PTR [esp+0x18] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+24u)); m.ST(0) = A * B; }
    /* 4b71d4: fstp   DWORD PTR [esi+0x140] */ m.wf((uint32_t)(m.esi+320u), (float)m.ST(0)); m.fpop();
    /* 4b71da: fld    DWORD PTR [esp+0x14] */ m.fpush((double)m.rf((uint32_t)(m.esp+20u)));
    /* 4b71de: fdiv   DWORD PTR [esi+0x134] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+308u)); m.ST(0) = A / B; }
    /* 4b71e4: fld    QWORD PTR ds:0x5f1520 */ m.fpush(cd(0x3fd3333340000000ull) /*0.30000001192092896*/);
    /* 4b71ea: call   0x5d7440 */ m.cipow();
    /* 4b71ef: fmul   DWORD PTR [esp+0x1c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+28u)); m.ST(0) = A * B; }
    /* 4b71f3: fstp   DWORD PTR [esi+0x144] */ m.wf((uint32_t)(m.esi+324u), (float)m.ST(0)); m.fpop();
    /* 4b71f9: fld    DWORD PTR [esi+0x94] */ m.fpush((double)m.rf((uint32_t)(m.esi+148u)));
    /* 4b71ff: fcomp  DWORD PTR [esi+0x98] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+152u))); m.fpop();
    /* 4b7205: fld    DWORD PTR [esi+0x94] */ m.fpush((double)m.rf((uint32_t)(m.esi+148u)));
    /* 4b720b: fmul   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A * B; }
    /* 4b7211: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7213: fcomp  DWORD PTR [esi+0x120] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+288u))); m.fpop();
    /* 4b7219: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b721c: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b721e: je     0x4b7249 */ if (m.zf) goto L_4b7249;
    /* 4b7220: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b7223: je     0x4b723e */ if (m.zf) goto L_4b723e;
    /* 4b7225: fld    DWORD PTR [esi+0x98] */ m.fpush((double)m.rf((uint32_t)(m.esi+152u)));
    /* 4b722b: fmul   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A * B; }
    /* 4b7231: fcomp  DWORD PTR [esi+0x120] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+288u))); m.fpop();
    /* 4b7237: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7239: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b723c: je     0x4b7272 */ if (m.zf) goto L_4b7272;
L_4b723e:;
    /* 4b723e: mov    eax,DWORD PTR [esi+0x44] */ m.eax = m.r32((uint32_t)(m.esi+68u));
    /* 4b7241: mov    DWORD PTR [esi+0x100],eax */ m.w32((uint32_t)(m.esi+256u), m.eax);
    /* 4b7247: jmp    0x4b727b */ if (true) goto L_4b727b;
L_4b7249:;
    /* 4b7249: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b724c: jne    0x4b7272 */ if (!m.zf) goto L_4b7272;
    /* 4b724e: fld    DWORD PTR [esi+0x98] */ m.fpush((double)m.rf((uint32_t)(m.esi+152u)));
    /* 4b7254: fmul   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A * B; }
    /* 4b725a: fcomp  DWORD PTR [esi+0x120] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+288u))); m.fpop();
    /* 4b7260: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7262: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b7265: je     0x4b7272 */ if (m.zf) goto L_4b7272;
    /* 4b7267: mov    ecx,DWORD PTR [esi+0x44] */ m.ecx = m.r32((uint32_t)(m.esi+68u));
    /* 4b726a: mov    DWORD PTR [esi+0x100],ecx */ m.w32((uint32_t)(m.esi+256u), m.ecx);
    /* 4b7270: jmp    0x4b727b */ if (true) goto L_4b727b;
L_4b7272:;
    /* 4b7272: mov    edx,DWORD PTR [esi+0x4c] */ m.edx = m.r32((uint32_t)(m.esi+76u));
    /* 4b7275: mov    DWORD PTR [esi+0x100],edx */ m.w32((uint32_t)(m.esi+256u), m.edx);
L_4b727b:;
    /* 4b727b: fld    DWORD PTR [esi+0x9c] */ m.fpush((double)m.rf((uint32_t)(m.esi+156u)));
    /* 4b7281: fcomp  DWORD PTR [esi+0xa0] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+160u))); m.fpop();
    /* 4b7287: fld    DWORD PTR [esi+0x9c] */ m.fpush((double)m.rf((uint32_t)(m.esi+156u)));
    /* 4b728d: fmul   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A * B; }
    /* 4b7293: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7295: fcomp  DWORD PTR [esi+0x120] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+288u))); m.fpop();
    /* 4b729b: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b729e: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b72a0: je     0x4b72cb */ if (m.zf) goto L_4b72cb;
    /* 4b72a2: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b72a5: je     0x4b72c0 */ if (m.zf) goto L_4b72c0;
    /* 4b72a7: fld    DWORD PTR [esi+0xa0] */ m.fpush((double)m.rf((uint32_t)(m.esi+160u)));
    /* 4b72ad: fmul   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A * B; }
    /* 4b72b3: fcomp  DWORD PTR [esi+0x120] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+288u))); m.fpop();
    /* 4b72b9: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b72bb: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b72be: je     0x4b72f4 */ if (m.zf) goto L_4b72f4;
L_4b72c0:;
    /* 4b72c0: mov    ecx,DWORD PTR [esi+0x48] */ m.ecx = m.r32((uint32_t)(m.esi+72u));
    /* 4b72c3: mov    DWORD PTR [esi+0x104],ecx */ m.w32((uint32_t)(m.esi+260u), m.ecx);
    /* 4b72c9: jmp    0x4b72fd */ if (true) goto L_4b72fd;
L_4b72cb:;
    /* 4b72cb: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b72ce: jne    0x4b72f4 */ if (!m.zf) goto L_4b72f4;
    /* 4b72d0: fld    DWORD PTR [esi+0xa0] */ m.fpush((double)m.rf((uint32_t)(m.esi+160u)));
    /* 4b72d6: fmul   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A * B; }
    /* 4b72dc: fcomp  DWORD PTR [esi+0x120] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+288u))); m.fpop();
    /* 4b72e2: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b72e4: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b72e7: je     0x4b72f4 */ if (m.zf) goto L_4b72f4;
    /* 4b72e9: mov    edx,DWORD PTR [esi+0x48] */ m.edx = m.r32((uint32_t)(m.esi+72u));
    /* 4b72ec: mov    DWORD PTR [esi+0x104],edx */ m.w32((uint32_t)(m.esi+260u), m.edx);
    /* 4b72f2: jmp    0x4b72fd */ if (true) goto L_4b72fd;
L_4b72f4:;
    /* 4b72f4: mov    eax,DWORD PTR [esi+0x50] */ m.eax = m.r32((uint32_t)(m.esi+80u));
    /* 4b72f7: mov    DWORD PTR [esi+0x104],eax */ m.w32((uint32_t)(m.esi+260u), m.eax);
L_4b72fd:;
    /* 4b72fd: fld    DWORD PTR [esi+0x90] */ m.fpush((double)m.rf((uint32_t)(m.esi+144u)));
    /* 4b7303: fmul   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A * B; }
    /* 4b7309: fstp   DWORD PTR [esp+0x24] */ m.wf((uint32_t)(m.esp+36u), (float)m.ST(0)); m.fpop();
    /* 4b730d: fld    DWORD PTR [esp+0x24] */ m.fpush((double)m.rf((uint32_t)(m.esp+36u)));
    /* 4b7311: mov    ecx,DWORD PTR [esp+0x24] */ m.ecx = m.r32((uint32_t)(m.esp+36u));
    /* 4b7315: fadd   DWORD PTR [esi+0x164] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+356u)); m.ST(0) = A + B; }
    /* 4b731b: mov    DWORD PTR [esi+0x10c],ecx */ m.w32((uint32_t)(m.esi+268u), m.ecx);
    /* 4b7321: fcom   DWORD PTR [esi+0x124] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+292u)));
    /* 4b7327: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7329: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b732c: jne    0x4b7334 */ if (!m.zf) goto L_4b7334;
    /* 4b732e: fsub   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A - B; }
L_4b7334:;
    /* 4b7334: fld    DWORD PTR [esp+0x24] */ m.fpush((double)m.rf((uint32_t)(m.esp+36u)));
    /* 4b7338: fcomp  st(1) */ m.fcom(m.ST(0), m.ST(1)); m.fpop();
    /* 4b733a: fld    DWORD PTR [esi+0x120] */ m.fpush((double)m.rf((uint32_t)(m.esi+288u)));
    /* 4b7340: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7342: fcomp  DWORD PTR [esp+0x24] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esp+36u))); m.fpop();
    /* 4b7346: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b7349: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b734b: je     0x4b7365 */ if (m.zf) goto L_4b7365;
    /* 4b734d: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b7350: jne    0x4b7361 */ if (!m.zf) goto L_4b7361;
    /* 4b7352: fcomp  DWORD PTR [esi+0x120] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+288u))); m.fpop();
    /* 4b7358: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b735a: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b735d: jne    0x4b7377 */ if (!m.zf) goto L_4b7377;
    /* 4b735f: jmp    0x4b739a */ if (true) goto L_4b739a;
L_4b7361:;
    /* 4b7361: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b7363: jmp    0x4b7377 */ if (true) goto L_4b7377;
L_4b7365:;
    /* 4b7365: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b7368: je     0x4b7398 */ if (m.zf) goto L_4b7398;
    /* 4b736a: fcomp  DWORD PTR [esi+0x120] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+288u))); m.fpop();
    /* 4b7370: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7372: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b7375: je     0x4b739a */ if (m.zf) goto L_4b739a;
L_4b7377:;
    /* 4b7377: fld    DWORD PTR [esp+0x10] */ m.fpush((double)m.rf((uint32_t)(m.esp+16u)));
    /* 4b737b: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b7381: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7383: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b7386: jne    0x4b7390 */ if (!m.zf) goto L_4b7390;
    /* 4b7388: mov    DWORD PTR [esi+0x108],ebx */ m.w32((uint32_t)(m.esi+264u), m.ebx);
    /* 4b738e: jmp    0x4b73b0 */ if (true) goto L_4b73b0;
L_4b7390:;
    /* 4b7390: mov    DWORD PTR [esi+0x108],edi */ m.w32((uint32_t)(m.esi+264u), m.edi);
    /* 4b7396: jmp    0x4b73b0 */ if (true) goto L_4b73b0;
L_4b7398:;
    /* 4b7398: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
L_4b739a:;
    /* 4b739a: fld    DWORD PTR [esi+0x120] */ m.fpush((double)m.rf((uint32_t)(m.esi+288u)));
    /* 4b73a0: fsub   DWORD PTR [esp+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+36u)); m.ST(0) = A - B; }
    /* 4b73a4: fdiv   DWORD PTR [esi+0x164] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+356u)); m.ST(0) = A / B; }
    /* 4b73aa: fstp   DWORD PTR [esi+0x108] */ m.wf((uint32_t)(m.esi+264u), (float)m.ST(0)); m.fpop();
L_4b73b0:;
    /* 4b73b0: fld    DWORD PTR [esi+0x108] */ m.fpush((double)m.rf((uint32_t)(m.esi+264u)));
    /* 4b73b6: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b73bc: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b73be: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b73c1: jne    0x4b7423 */ if (!m.zf) goto L_4b7423;
    /* 4b73c3: fld    DWORD PTR [esi+0x108] */ m.fpush((double)m.rf((uint32_t)(m.esi+264u)));
    /* 4b73c9: fsub   DWORD PTR [esp+0x10] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+16u)); m.ST(0) = A - B; }
    /* 4b73cd: fmul   DWORD PTR [esi+0x148] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+328u)); m.ST(0) = A * B; }
    /* 4b73d3: fmul   DWORD PTR [esi+0x13c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+316u)); m.ST(0) = A * B; }
    /* 4b73d9: fld    DWORD PTR [esi+0x28] */ m.fpush((double)m.rf((uint32_t)(m.esi+40u)));
    /* 4b73dc: fmul   DWORD PTR [esi+0x13c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+316u)); m.ST(0) = A * B; }
    /* 4b73e2: fdivp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A / B; m.fpop(); }
    /* 4b73e4: fadd   DWORD PTR [esi+0x144] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+324u)); m.ST(0) = A + B; }
    /* 4b73ea: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b73ec: fdiv   DWORD PTR [esi+0x144] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+324u)); m.ST(0) = A / B; }
    /* 4b73f2: fmul   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A * B; }
    /* 4b73f8: fstp   DWORD PTR [esi+0x140] */ m.wf((uint32_t)(m.esi+320u), (float)m.ST(0)); m.fpop();
    /* 4b73fe: fstp   DWORD PTR [esi+0x144] */ m.wf((uint32_t)(m.esi+324u), (float)m.ST(0)); m.fpop();
    /* 4b7404: fld    DWORD PTR [esi+0x108] */ m.fpush((double)m.rf((uint32_t)(m.esi+264u)));
    /* 4b740a: fcomp  DWORD PTR ds:0x5f08f0 */ m.fcom(m.ST(0), cf(0x3f800000u) /*1.0*/); m.fpop();
    /* 4b7410: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7412: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b7415: jne    0x4b7423 */ if (!m.zf) goto L_4b7423;
    /* 4b7417: mov    DWORD PTR [esi+0x108],edi */ m.w32((uint32_t)(m.esi+264u), m.edi);
    /* 4b741d: mov    DWORD PTR [esi+0x148],edi */ m.w32((uint32_t)(m.esi+328u), m.edi);
L_4b7423:;
    /* 4b7423: fld    DWORD PTR [esi+0x100] */ m.fpush((double)m.rf((uint32_t)(m.esi+256u)));
    /* 4b7429: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b742f: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7431: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b7434: jne    0x4b755c */ if (!m.zf) goto L_4b755c;
    /* 4b743a: fld    DWORD PTR [esi+0x158] */ m.fpush((double)m.rf((uint32_t)(m.esi+344u)));
    /* 4b7440: fsub   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A - B; }
    /* 4b7446: fld    DWORD PTR [esi+0x84] */ m.fpush((double)m.rf((uint32_t)(m.esi+132u)));
    /* 4b744c: fmul   DWORD PTR [esi+0x100] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+256u)); m.ST(0) = A * B; }
    /* 4b7452: fmul   DWORD PTR ds:0x5f0910 */ { double A = m.ST(0), B = cf(0x447a0000u) /*1000.0*/; m.ST(0) = A * B; }
    /* 4b7458: fcom   DWORD PTR ds:0x5f08f0 */ m.fcom(m.ST(0), cf(0x3f800000u) /*1.0*/);
    /* 4b745e: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7460: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b7463: jne    0x4b746d */ if (!m.zf) goto L_4b746d;
    /* 4b7465: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b7467: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
L_4b746d:;
    /* 4b746d: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b746f: fadd   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A + B; }
    /* 4b7475: fld    DWORD PTR [esi+0x134] */ m.fpush((double)m.rf((uint32_t)(m.esi+308u)));
    /* 4b747b: fmul   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A * B; }
    /* 4b7481: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b7483: fcom   DWORD PTR [esi+0x134] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+308u)));
    /* 4b7489: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b748b: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b748e: je     0x4b7536 */ if (m.zf) goto L_4b7536;
    /* 4b7494: fld    st(1) */ m.fpush(m.ST(1));
    /* 4b7496: fdiv   DWORD PTR [esi+0x158] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+344u)); m.ST(0) = A / B; }
    /* 4b749c: fmul   DWORD PTR [esi+0x160] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+352u)); m.ST(0) = A * B; }
    /* 4b74a2: fld    DWORD PTR [esi+0x134] */ m.fpush((double)m.rf((uint32_t)(m.esi+308u)));
    /* 4b74a8: fsub   st,st(2) */ { double A = m.ST(0), B = m.ST(2); m.ST(0) = A - B; }
    /* 4b74aa: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b74ac: fstp   DWORD PTR [esp+0x24] */ m.wf((uint32_t)(m.esp+36u), (float)m.ST(0)); m.fpop();
    /* 4b74b0: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b74b2: fld    DWORD PTR [esp+0x24] */ m.fpush((double)m.rf((uint32_t)(m.esp+36u)));
    /* 4b74b6: fadd   DWORD PTR [esi+0x13c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+316u)); m.ST(0) = A + B; }
    /* 4b74bc: fld    DWORD PTR [esp+0x24] */ m.fpush((double)m.rf((uint32_t)(m.esp+36u)));
    /* 4b74c0: fmul   DWORD PTR [esi+0x15c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+348u)); m.ST(0) = A * B; }
    /* 4b74c6: fld    DWORD PTR [esi+0x144] */ m.fpush((double)m.rf((uint32_t)(m.esi+324u)));
    /* 4b74cc: fmul   DWORD PTR [esi+0x13c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+316u)); m.ST(0) = A * B; }
    /* 4b74d2: faddp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A + B; m.fpop(); }
    /* 4b74d4: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b74d6: fstp   DWORD PTR [esi+0x144] */ m.wf((uint32_t)(m.esi+324u), (float)m.ST(0)); m.fpop();
    /* 4b74dc: fld    DWORD PTR [esp+0x24] */ m.fpush((double)m.rf((uint32_t)(m.esp+36u)));
    /* 4b74e0: fmul   DWORD PTR [esi+0x154] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+340u)); m.ST(0) = A * B; }
    /* 4b74e6: fld    DWORD PTR [esi+0x148] */ m.fpush((double)m.rf((uint32_t)(m.esi+328u)));
    /* 4b74ec: fmul   DWORD PTR [esi+0x13c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+316u)); m.ST(0) = A * B; }
    /* 4b74f2: faddp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A + B; m.fpop(); }
    /* 4b74f4: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b74f6: fstp   DWORD PTR [esi+0x148] */ m.wf((uint32_t)(m.esi+328u), (float)m.ST(0)); m.fpop();
    /* 4b74fc: fstp   DWORD PTR [esi+0x13c] */ m.wf((uint32_t)(m.esi+316u), (float)m.ST(0)); m.fpop();
    /* 4b7502: fstp   DWORD PTR [esi+0x140] */ m.wf((uint32_t)(m.esi+320u), (float)m.ST(0)); m.fpop();
    /* 4b7508: fld    DWORD PTR [esp+0x24] */ m.fpush((double)m.rf((uint32_t)(m.esp+36u)));
    /* 4b750c: fmul   DWORD PTR [esi+0x14c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+332u)); m.ST(0) = A * B; }
    /* 4b7512: fadd   DWORD PTR [esi+0x16c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+364u)); m.ST(0) = A + B; }
    /* 4b7518: fstp   DWORD PTR [esi+0x16c] */ m.wf((uint32_t)(m.esi+364u), (float)m.ST(0)); m.fpop();
    /* 4b751e: fld    DWORD PTR [esp+0x24] */ m.fpush((double)m.rf((uint32_t)(m.esp+36u)));
    /* 4b7522: fmul   DWORD PTR [esi+0x150] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+336u)); m.ST(0) = A * B; }
    /* 4b7528: fadd   DWORD PTR [esi+0x168] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+360u)); m.ST(0) = A + B; }
    /* 4b752e: fstp   DWORD PTR [esi+0x168] */ m.wf((uint32_t)(m.esi+360u), (float)m.ST(0)); m.fpop();
    /* 4b7534: jmp    0x4b755c */ if (true) goto L_4b755c;
L_4b7536:;
    /* 4b7536: fld    DWORD PTR [esi+0x13c] */ m.fpush((double)m.rf((uint32_t)(m.esi+316u)));
    /* 4b753c: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b753e: fsub   DWORD PTR [esi+0x134] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+308u)); m.ST(0) = A - B; }
    /* 4b7544: fdiv   DWORD PTR [esi+0x134] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+308u)); m.ST(0) = A / B; }
    /* 4b754a: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b754c: fsubr  st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = B - A; }
    /* 4b754e: fstp   DWORD PTR [esi+0x13c] */ m.wf((uint32_t)(m.esi+316u), (float)m.ST(0)); m.fpop();
    /* 4b7554: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b7556: fstp   DWORD PTR [esi+0x140] */ m.wf((uint32_t)(m.esi+320u), (float)m.ST(0)); m.fpop();
L_4b755c:;
    /* 4b755c: fld    DWORD PTR [esi+0x104] */ m.fpush((double)m.rf((uint32_t)(m.esi+260u)));
    /* 4b7562: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b7568: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b756a: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b756d: jne    0x4b7649 */ if (!m.zf) goto L_4b7649;
    /* 4b7573: fld    DWORD PTR [esi+0x30] */ m.fpush((double)m.rf((uint32_t)(m.esi+48u)));
    /* 4b7576: fsub   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A - B; }
    /* 4b757c: fld    DWORD PTR [esi+0x104] */ m.fpush((double)m.rf((uint32_t)(m.esi+260u)));
    /* 4b7582: fmul   DWORD PTR [esi+0x84] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+132u)); m.ST(0) = A * B; }
    /* 4b7588: fmul   DWORD PTR ds:0x5f0910 */ { double A = m.ST(0), B = cf(0x447a0000u) /*1000.0*/; m.ST(0) = A * B; }
    /* 4b758e: fcom   DWORD PTR ds:0x5f08f0 */ m.fcom(m.ST(0), cf(0x3f800000u) /*1.0*/);
    /* 4b7594: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7596: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b7599: jne    0x4b75a3 */ if (!m.zf) goto L_4b75a3;
    /* 4b759b: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b759d: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
L_4b75a3:;
    /* 4b75a3: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b75a5: fadd   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A + B; }
    /* 4b75ab: fld    DWORD PTR [esi+0x134] */ m.fpush((double)m.rf((uint32_t)(m.esi+308u)));
    /* 4b75b1: fmul   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A * B; }
    /* 4b75b7: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b75b9: fcom   DWORD PTR [esi+0x134] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+308u)));
    /* 4b75bf: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b75c1: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b75c4: je     0x4b7623 */ if (m.zf) goto L_4b7623;
    /* 4b75c6: fld    st(1) */ m.fpush(m.ST(1));
    /* 4b75c8: fdiv   DWORD PTR [esi+0x30] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+48u)); m.ST(0) = A / B; }
    /* 4b75cb: fmul   DWORD PTR [esi+0x80] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+128u)); m.ST(0) = A * B; }
    /* 4b75d1: fld    DWORD PTR [esi+0x134] */ m.fpush((double)m.rf((uint32_t)(m.esi+308u)));
    /* 4b75d7: fsub   st,st(2) */ { double A = m.ST(0), B = m.ST(2); m.ST(0) = A - B; }
    /* 4b75d9: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b75db: fstp   st(1) */ m.ST(1) = m.ST(0); m.fpop();
    /* 4b75dd: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b75df: fadd   DWORD PTR [esi+0x13c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+316u)); m.ST(0) = A + B; }
    /* 4b75e5: fld    st(1) */ m.fpush(m.ST(1));
    /* 4b75e7: fmul   DWORD PTR [esi+0x38] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+56u)); m.ST(0) = A * B; }
    /* 4b75ea: fld    DWORD PTR [esi+0x144] */ m.fpush((double)m.rf((uint32_t)(m.esi+324u)));
    /* 4b75f0: fmul   DWORD PTR [esi+0x13c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+316u)); m.ST(0) = A * B; }
    /* 4b75f6: faddp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A + B; m.fpop(); }
    /* 4b75f8: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b75fa: fstp   DWORD PTR [esi+0x144] */ m.wf((uint32_t)(m.esi+324u), (float)m.ST(0)); m.fpop();
    /* 4b7600: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b7602: fmul   DWORD PTR [esi+0x40] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+64u)); m.ST(0) = A * B; }
    /* 4b7605: fld    DWORD PTR [esi+0x148] */ m.fpush((double)m.rf((uint32_t)(m.esi+328u)));
    /* 4b760b: fmul   DWORD PTR [esi+0x13c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+316u)); m.ST(0) = A * B; }
    /* 4b7611: faddp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A + B; m.fpop(); }
    /* 4b7613: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b7615: fstp   DWORD PTR [esi+0x148] */ m.wf((uint32_t)(m.esi+328u), (float)m.ST(0)); m.fpop();
    /* 4b761b: fstp   DWORD PTR [esi+0x13c] */ m.wf((uint32_t)(m.esi+316u), (float)m.ST(0)); m.fpop();
    /* 4b7621: jmp    0x4b7643 */ if (true) goto L_4b7643;
L_4b7623:;
    /* 4b7623: fld    DWORD PTR [esi+0x13c] */ m.fpush((double)m.rf((uint32_t)(m.esi+316u)));
    /* 4b7629: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b762b: fsub   DWORD PTR [esi+0x134] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+308u)); m.ST(0) = A - B; }
    /* 4b7631: fdiv   DWORD PTR [esi+0x134] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+308u)); m.ST(0) = A / B; }
    /* 4b7637: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b7639: fsubr  st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = B - A; }
    /* 4b763b: fstp   DWORD PTR [esi+0x13c] */ m.wf((uint32_t)(m.esi+316u), (float)m.ST(0)); m.fpop();
    /* 4b7641: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
L_4b7643:;
    /* 4b7643: fstp   DWORD PTR [esi+0x140] */ m.wf((uint32_t)(m.esi+320u), (float)m.ST(0)); m.fpop();
L_4b7649:;
    /* 4b7649: fld    DWORD PTR [esi+0x84] */ m.fpush((double)m.rf((uint32_t)(m.esi+132u)));
    /* 4b764f: fdiv   DWORD PTR [esi+0x54] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+84u)); m.ST(0) = A / B; }
    /* 4b7652: fcom   DWORD PTR ds:0x5f08f0 */ m.fcom(m.ST(0), cf(0x3f800000u) /*1.0*/);
    /* 4b7658: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b765a: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b765d: jne    0x4b7667 */ if (!m.zf) goto L_4b7667;
    /* 4b765f: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b7661: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
L_4b7667:;
    /* 4b7667: fld    DWORD PTR [esi+0x144] */ m.fpush((double)m.rf((uint32_t)(m.esi+324u)));
    /* 4b766d: fsub   DWORD PTR [esi+0x110] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+272u)); m.ST(0) = A - B; }
    /* 4b7673: fcom   DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/);
    /* 4b7679: fst    DWORD PTR [esp+0x24] */ m.wf((uint32_t)(m.esp+36u), (float)m.ST(0));
    /* 4b767d: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b767f: test   ah,0x40 */ m.flags_logic((uint32_t)(m.ah & 0x40u) & 0xffu, 8);
    /* 4b7682: je     0x4b768e */ if (m.zf) goto L_4b768e;
    /* 4b7684: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b7686: fld    DWORD PTR ds:0x5e73cc */ m.fpush(cf(0x00000000u) /*0.0*/);
    /* 4b768c: jmp    0x4b76a9 */ if (true) goto L_4b76a9;
L_4b768e:;
    /* 4b768e: fcomp  DWORD PTR ds:0x5e73cc */ m.fcom(m.ST(0), cf(0x00000000u) /*0.0*/); m.fpop();
    /* 4b7694: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7696: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b7699: jne    0x4b76a3 */ if (!m.zf) goto L_4b76a3;
    /* 4b769b: fld    DWORD PTR ds:0x5f08f0 */ m.fpush(cf(0x3f800000u) /*1.0*/);
    /* 4b76a1: jmp    0x4b76a9 */ if (true) goto L_4b76a9;
L_4b76a3:;
    /* 4b76a3: fld    DWORD PTR ds:0x5f0c70 */ m.fpush(cf(0xbf800000u) /*-1.0*/);
L_4b76a9:;
    /* 4b76a9: fld    DWORD PTR [esp+0x24] */ m.fpush((double)m.rf((uint32_t)(m.esp+36u)));
    /* 4b76ad: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b76af: fmul   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A * B; }
    /* 4b76b1: fmul   st,st(2) */ { double A = m.ST(0), B = m.ST(2); m.ST(0) = A * B; }
    /* 4b76b3: fmulp  st(3),st */ { double A = m.ST(3), B = m.ST(0); m.ST(3) = A * B; m.fpop(); }
    /* 4b76b5: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b76b7: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b76b9: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b76bb: fdiv   DWORD PTR [esp+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+36u)); m.ST(0) = A / B; }
    /* 4b76bf: fcom   DWORD PTR ds:0x5f08f0 */ m.fcom(m.ST(0), cf(0x3f800000u) /*1.0*/);
    /* 4b76c5: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b76c7: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b76ca: jne    0x4b76d2 */ if (!m.zf) goto L_4b76d2;
    /* 4b76cc: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
    /* 4b76ce: fdiv   st,st(1) */ { double A = m.ST(0), B = m.ST(1); m.ST(0) = A / B; }
    /* 4b76d0: fxch   st(1) */ std::swap(m.ST(0), m.ST(1));
L_4b76d2:;
    /* 4b76d2: dec    ebp */ { uint32_t a_ = m.ebp, r_ = a_ - 1u; m.flags_sub(a_, 1u, r_, true); m.ebp = r_; }
    /* 4b76d3: fstp   st(0) */ m.ST(0) = m.ST(0); m.fpop();
    /* 4b76d5: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b76d7: fadd   DWORD PTR [esi+0x118] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+280u)); m.ST(0) = A + B; }
    /* 4b76dd: fstp   DWORD PTR [esi+0x118] */ m.wf((uint32_t)(m.esi+280u), (float)m.ST(0)); m.fpop();
    /* 4b76e3: fsubr  DWORD PTR [esi+0x144] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+324u)); m.ST(0) = B - A; }
    /* 4b76e9: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b76eb: fdiv   DWORD PTR [esi+0x144] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+324u)); m.ST(0) = A / B; }
    /* 4b76f1: fmul   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A * B; }
    /* 4b76f7: fstp   DWORD PTR [esi+0x140] */ m.wf((uint32_t)(m.esi+320u), (float)m.ST(0)); m.fpop();
    /* 4b76fd: fstp   DWORD PTR [esi+0x144] */ m.wf((uint32_t)(m.esi+324u), (float)m.ST(0)); m.fpop();
    /* 4b7703: fld    DWORD PTR [esp+0x18] */ m.fpush((double)m.rf((uint32_t)(m.esp+24u)));
    /* 4b7707: fadd   DWORD PTR [esi+0x140] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+320u)); m.ST(0) = A + B; }
    /* 4b770d: fmul   DWORD PTR ds:0x5f09d0 */ { double A = m.ST(0), B = cf(0x3f000000u) /*0.5*/; m.ST(0) = A * B; }
    /* 4b7713: fld    DWORD PTR [esi+0x134] */ m.fpush((double)m.rf((uint32_t)(m.esi+308u)));
    /* 4b7719: fsub   DWORD PTR [esp+0x14] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esp+20u)); m.ST(0) = A - B; }
    /* 4b771d: fmulp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A * B; m.fpop(); }
    /* 4b771f: fadd   DWORD PTR [esi+0x178] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+376u)); m.ST(0) = A + B; }
    /* 4b7725: fstp   DWORD PTR [esi+0x178] */ m.wf((uint32_t)(m.esi+376u), (float)m.ST(0)); m.fpop();
    /* 4b772b: jne    0x4b703e */ if (!m.zf) goto L_4b703e;
    /* 4b7731: pop    ebp */ m.ebp = m.pop();
    /* 4b7732: pop    ebx */ m.ebx = m.pop();
L_4b7733:;
    /* 4b7733: pop    edi */ m.edi = m.pop();
    /* 4b7734: pop    esi */ m.esi = m.pop();
    /* 4b7735: add    esp,0x10 */ { uint32_t a_ = m.esp, b_ = 0x10u, r_ = a_ + b_; m.flags_add(a_, b_, r_); m.esp = r_; }
    /* 4b7738: ret    0x4 */ m.esp += 8u; return;
}

static void dy_cycle(M& m) {
    /* 4b7740: push   esi */ m.push(m.esi);
    /* 4b7741: mov    esi,ecx */ m.esi = m.ecx;
    /* 4b7743: push   edi */ m.push(m.edi);
    /* 4b7744: xor    edi,edi */ { uint32_t a_ = m.edi, b_ = m.edi, r_ = a_ ^ b_; m.flags_xor(a_, b_, r_); m.edi = r_; }
    /* 4b7746: mov    DWORD PTR [esi+0x168],edi */ m.w32((uint32_t)(m.esi+360u), m.edi);
    /* 4b774c: mov    DWORD PTR [esi+0x16c],edi */ m.w32((uint32_t)(m.esi+364u), m.edi);
    /* 4b7752: mov    DWORD PTR [esi+0x118],edi */ m.w32((uint32_t)(m.esi+280u), m.edi);
    /* 4b7758: mov    DWORD PTR [esi+0x11c],edi */ m.w32((uint32_t)(m.esi+284u), m.edi);
    /* 4b775e: mov    DWORD PTR [esi+0x174],edi */ m.w32((uint32_t)(m.esi+372u), m.edi);
L_4b7764:;
    /* 4b7764: push   0x1 */ m.push(0x1u);
    /* 4b7766: mov    ecx,esi */ m.ecx = m.esi;
    /* 4b7768: call   0x4b7020 */ m.push(0xdeadbeefu); dy_step(m);
    /* 4b776d: cmp    DWORD PTR [esi+0x174],edi */ { uint32_t a_ = m.r32((uint32_t)(m.esi+372u)), b_ = m.edi; m.flags_sub(a_, b_, a_ - b_); }
    /* 4b7773: je     0x4b7764 */ if (m.zf) goto L_4b7764;
    /* 4b7775: fld    DWORD PTR [esi+0x168] */ m.fpush((double)m.rf((uint32_t)(m.esi+360u)));
    /* 4b777b: pop    edi */ m.edi = m.pop();
    /* 4b777c: fdiv   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A / B; }
    /* 4b7782: fmul   DWORD PTR [esi+0x14] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+20u)); m.ST(0) = A * B; }
    /* 4b7785: fst    DWORD PTR [esi+0x198] */ m.wf((uint32_t)(m.esi+408u), (float)m.ST(0));
    /* 4b778b: fld    DWORD PTR [esi+0x16c] */ m.fpush((double)m.rf((uint32_t)(m.esi+364u)));
    /* 4b7791: fdiv   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A / B; }
    /* 4b7797: fmul   DWORD PTR [esi+0x14] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+20u)); m.ST(0) = A * B; }
    /* 4b779a: fstp   DWORD PTR [esi+0x19c] */ m.wf((uint32_t)(m.esi+412u), (float)m.ST(0)); m.fpop();
    /* 4b77a0: fld    DWORD PTR [esi+0x16c] */ m.fpush((double)m.rf((uint32_t)(m.esi+364u)));
    /* 4b77a6: fadd   DWORD PTR [esi+0x168] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+360u)); m.ST(0) = A + B; }
    /* 4b77ac: fld    DWORD PTR [esi+0x6c] */ m.fpush((double)m.rf((uint32_t)(m.esi+108u)));
    /* 4b77af: fmul   DWORD PTR [esi+0x24] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+36u)); m.ST(0) = A * B; }
    /* 4b77b2: fdivp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A / B; m.fpop(); }
    /* 4b77b4: fstp   DWORD PTR [esi+0x1a4] */ m.wf((uint32_t)(m.esi+420u), (float)m.ST(0)); m.fpop();
    /* 4b77ba: fmul   DWORD PTR ds:0x5f1278 */ { double A = m.ST(0), B = cf(0x45610000u) /*3600.0*/; m.ST(0) = A * B; }
    /* 4b77c0: fdiv   DWORD PTR [esi+0x18c] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+396u)); m.ST(0) = A / B; }
    /* 4b77c6: fmul   DWORD PTR ds:0x5f1544 */ { double A = m.ST(0), B = cf(0x400ccccdu) /*2.200000047683716*/; m.ST(0) = A * B; }
    /* 4b77cc: fstp   DWORD PTR [esi+0x1a0] */ m.wf((uint32_t)(m.esi+416u), (float)m.ST(0)); m.fpop();
    /* 4b77d2: fld    DWORD PTR [esi+0x118] */ m.fpush((double)m.rf((uint32_t)(m.esi+280u)));
    /* 4b77d8: fdiv   DWORD PTR [esi+0x124] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+292u)); m.ST(0) = A / B; }
    /* 4b77de: fstp   DWORD PTR [esi+0x118] */ m.wf((uint32_t)(m.esi+280u), (float)m.ST(0)); m.fpop();
    /* 4b77e4: pop    esi */ m.esi = m.pop();
    /* 4b77e5: ret    0x4 */ m.esp += 8u; return;
}

static void dy_tables(M& m) {
    /* 4b77f0: sub    esp,0x8 */ { uint32_t a_ = m.esp, b_ = 0x8u, r_ = a_ - b_; m.flags_sub(a_, b_, r_); m.esp = r_; }
    /* 4b77f3: push   ebx */ m.push(m.ebx);
    /* 4b77f4: push   ebp */ m.push(m.ebp);
    /* 4b77f5: xor    ebp,ebp */ { uint32_t a_ = m.ebp, b_ = m.ebp, r_ = a_ ^ b_; m.flags_xor(a_, b_, r_); m.ebp = r_; }
    /* 4b77f7: push   esi */ m.push(m.esi);
    /* 4b77f8: mov    esi,ecx */ m.esi = m.ecx;
    /* 4b77fa: fld    DWORD PTR [esi+0x8c] */ m.fpush((double)m.rf((uint32_t)(m.esi+140u)));
    /* 4b7800: push   edi */ m.push(m.edi);
    /* 4b7801: mov    edi,DWORD PTR [esp+0x1c] */ m.edi = m.r32((uint32_t)(m.esp+28u));
    /* 4b7805: mov    DWORD PTR [esi+0x1b4],ebp */ m.w32((uint32_t)(m.esi+436u), m.ebp);
    /* 4b780b: mov    DWORD PTR [esi+0x1b8],ebp */ m.w32((uint32_t)(m.esi+440u), m.ebp);
    /* 4b7811: mov    DWORD PTR [esi+0x1a8],ebp */ m.w32((uint32_t)(m.esi+424u), m.ebp);
    /* 4b7817: mov    DWORD PTR [esi+0x1ac],ebp */ m.w32((uint32_t)(m.esi+428u), m.ebp);
    /* 4b781d: mov    DWORD PTR [esi+0x1b0],ebp */ m.w32((uint32_t)(m.esi+432u), m.ebp);
    /* 4b7823: mov    DWORD PTR [esi+0x1c8],ebp */ m.w32((uint32_t)(m.esi+456u), m.ebp);
    /* 4b7829: mov    DWORD PTR [esi+0x1cc],ebp */ m.w32((uint32_t)(m.esi+460u), m.ebp);
    /* 4b782f: mov    DWORD PTR [esi+0x1bc],ebp */ m.w32((uint32_t)(m.esi+444u), m.ebp);
    /* 4b7835: mov    DWORD PTR [esi+0x1c0],ebp */ m.w32((uint32_t)(m.esi+448u), m.ebp);
    /* 4b783b: mov    DWORD PTR [esi+0x1c4],ebp */ m.w32((uint32_t)(m.esi+452u), m.ebp);
    /* 4b7841: mov    DWORD PTR [esi+0x1d0],edi */ m.w32((uint32_t)(m.esi+464u), m.edi);
    /* 4b7847: call   0x5d6750 */ m.ftol();
    /* 4b784c: cdq */ m.edx = (m.eax & 0x80000000u) ? 0xffffffffu : 0u;
    /* 4b784d: idiv   edi */ { int64_t n_ = (int64_t)(((uint64_t)m.edx << 32) | m.eax); int32_t d_ = (int32_t)m.edi; m.eax = (uint32_t)(int32_t)(n_ / d_); m.edx = (uint32_t)(int32_t)(n_ % d_); }
    /* 4b784f: mov    DWORD PTR [esi+0x1d4],eax */ m.w32((uint32_t)(m.esi+468u), m.eax);
    /* 4b7855: mov    eax,DWORD PTR [esi+0x1d8] */ m.eax = m.r32((uint32_t)(m.esi+472u));
    /* 4b785b: mov    eax,DWORD PTR [esi+eax*4+0x1dc] */ m.eax = m.r32((uint32_t)(m.esi+m.eax*4+476u));
    /* 4b7862: cmp    eax,ebp */ { uint32_t a_ = m.eax, b_ = m.ebp; m.flags_sub(a_, b_, a_ - b_); }
    /* 4b7864: je     0x4b786f */ if (m.zf) goto L_4b786f;
    /* 4b7866: push   eax */ m.push(m.eax);
    /* 4b7867: call   0x54f5b0 */ /* free */;
    /* 4b786c: add    esp,0x4 */ { uint32_t a_ = m.esp, b_ = 0x4u, r_ = a_ + b_; m.flags_add(a_, b_, r_); m.esp = r_; }
L_4b786f:;
    /* 4b786f: mov    ecx,DWORD PTR [esi+0x1d8] */ m.ecx = m.r32((uint32_t)(m.esi+472u));
    /* 4b7875: mov    eax,DWORD PTR [esi+ecx*4+0x1e4] */ m.eax = m.r32((uint32_t)(m.esi+m.ecx*4+484u));
    /* 4b787c: cmp    eax,ebp */ { uint32_t a_ = m.eax, b_ = m.ebp; m.flags_sub(a_, b_, a_ - b_); }
    /* 4b787e: je     0x4b7889 */ if (m.zf) goto L_4b7889;
    /* 4b7880: push   eax */ m.push(m.eax);
    /* 4b7881: call   0x54f5b0 */ /* free */;
    /* 4b7886: add    esp,0x4 */ { uint32_t a_ = m.esp, b_ = 0x4u, r_ = a_ + b_; m.flags_add(a_, b_, r_); m.esp = r_; }
L_4b7889:;
    /* 4b7889: mov    eax,DWORD PTR [esi+0x1d4] */ m.eax = m.r32((uint32_t)(m.esi+468u));
    /* 4b788f: shl    eax,0x2 */ { uint32_t r_ = m.eax << 0x2u; m.flags_logic(r_); m.eax = r_; }
    /* 4b7892: push   eax */ m.push(m.eax);
    /* 4b7893: call   0x54f560 */ m.eax = m.malloc_(m.r32(m.esp));
    /* 4b7898: mov    edx,DWORD PTR [esi+0x1d8] */ m.edx = m.r32((uint32_t)(m.esi+472u));
    /* 4b789e: mov    DWORD PTR [esi+edx*4+0x1dc],eax */ m.w32((uint32_t)(m.esi+m.edx*4+476u), m.eax);
    /* 4b78a5: mov    eax,DWORD PTR [esi+0x1d4] */ m.eax = m.r32((uint32_t)(m.esi+468u));
    /* 4b78ab: shl    eax,0x2 */ { uint32_t r_ = m.eax << 0x2u; m.flags_logic(r_); m.eax = r_; }
    /* 4b78ae: push   eax */ m.push(m.eax);
    /* 4b78af: call   0x54f560 */ m.eax = m.malloc_(m.r32(m.esp));
    /* 4b78b4: mov    ecx,DWORD PTR [esi+0x1d8] */ m.ecx = m.r32((uint32_t)(m.esi+472u));
    /* 4b78ba: mov    DWORD PTR [esi+ecx*4+0x1e4],eax */ m.w32((uint32_t)(m.esi+m.ecx*4+484u), m.eax);
    /* 4b78c1: mov    edx,DWORD PTR [esi+0x1d8] */ m.edx = m.r32((uint32_t)(m.esi+472u));
    /* 4b78c7: mov    eax,DWORD PTR [esi+edx*4+0x1dc] */ m.eax = m.r32((uint32_t)(m.esi+m.edx*4+476u));
    /* 4b78ce: mov    DWORD PTR [eax],ebp */ m.w32((uint32_t)(m.eax), m.ebp);
    /* 4b78d0: mov    ecx,DWORD PTR [esi+0x1d8] */ m.ecx = m.r32((uint32_t)(m.esi+472u));
    /* 4b78d6: mov    edx,DWORD PTR [esi+ecx*4+0x1e4] */ m.edx = m.r32((uint32_t)(m.esi+m.ecx*4+484u));
    /* 4b78dd: mov    DWORD PTR [edx],ebp */ m.w32((uint32_t)(m.edx), m.ebp);
    /* 4b78df: mov    eax,DWORD PTR [esi+0x1d4] */ m.eax = m.r32((uint32_t)(m.esi+468u));
    /* 4b78e5: mov    ebx,0x1 */ m.ebx = 0x1u;
    /* 4b78ea: add    esp,0x8 */ { uint32_t a_ = m.esp, b_ = 0x8u, r_ = a_ + b_; m.flags_add(a_, b_, r_); m.esp = r_; }
    /* 4b78ed: cmp    eax,ebx */ { uint32_t a_ = m.eax, b_ = m.ebx; m.flags_sub(a_, b_, a_ - b_); }
    /* 4b78ef: jle    0x4b7aae */ if ((m.zf || m.sf != m.of)) goto L_4b7aae;
    /* 4b78f5: mov    DWORD PTR [esp+0x14],edi */ m.w32((uint32_t)(m.esp+20u), m.edi);
L_4b78f9:;
    /* 4b78f9: fild   DWORD PTR [esp+0x14] */ m.fpush((double)(int32_t)m.r32((uint32_t)(m.esp+20u)));
    /* 4b78fd: mov    ecx,esi */ m.ecx = m.esi;
    /* 4b78ff: mov    DWORD PTR [esi+0x12c],ebp */ m.w32((uint32_t)(m.esi+300u), m.ebp);
    /* 4b7905: mov    DWORD PTR [esi+0x120],ebp */ m.w32((uint32_t)(m.esi+288u), m.ebp);
    /* 4b790b: fst    DWORD PTR [esi+0x88] */ m.wf((uint32_t)(m.esi+136u), (float)m.ST(0));
    /* 4b7911: fld    st(0) */ m.fpush(m.ST(0));
    /* 4b7913: fmul   DWORD PTR ds:0x5f151c */ { double A = m.ST(0), B = cf(0x3c088889u) /*0.008333333767950535*/; m.ST(0) = A * B; }
    /* 4b7919: fdivr  DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = B / A; }
    /* 4b791f: fstp   DWORD PTR [esi+0x124] */ m.wf((uint32_t)(m.esi+292u), (float)m.ST(0)); m.fpop();
    /* 4b7925: fmul   DWORD PTR ds:0x5f0ef0 */ { double A = m.ST(0), B = cf(0x3dd67750u) /*0.10471975803375244*/; m.ST(0) = A * B; }
    /* 4b792b: fst    DWORD PTR [esi+0x128] */ m.wf((uint32_t)(m.esi+296u), (float)m.ST(0));
    /* 4b7931: fmul   DWORD PTR [esi] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi)); m.ST(0) = A * B; }
    /* 4b7933: fstp   DWORD PTR [esi+0x170] */ m.wf((uint32_t)(m.esi+368u), (float)m.ST(0)); m.fpop();
    /* 4b7939: call   0x4b6bf0 */ m.push(0xdeadbeefu); dy_rpmSetup(m);
    /* 4b793e: fld    DWORD PTR [esi+0x124] */ m.fpush((double)m.rf((uint32_t)(m.esi+292u)));
    /* 4b7944: mov    ecx,esi */ m.ecx = m.esi;
    /* 4b7946: fmul   DWORD PTR ds:0x5f1548 */ { double A = m.ST(0), B = cf(0x3b8dda52u) /*0.0043290043249726295*/; m.ST(0) = A * B; }
    /* 4b794c: fstp   DWORD PTR [esi+0x84] */ m.wf((uint32_t)(m.esi+132u), (float)m.ST(0)); m.fpop();
    /* 4b7952: call   0x4b68c0 */ m.push(0xdeadbeefu); dy_resetCycle(m);
    /* 4b7957: push   ebp */ m.push(m.ebp);
    /* 4b7958: mov    ecx,esi */ m.ecx = m.esi;
    /* 4b795a: call   0x4b7740 */ m.push(0xdeadbeefu); dy_cycle(m);
    /* 4b795f: mov    eax,DWORD PTR [esi+0x184] */ m.eax = m.r32((uint32_t)(m.esi+388u));
    /* 4b7965: mov    DWORD PTR [esp+0x10],eax */ m.w32((uint32_t)(m.esp+16u), m.eax);
    /* 4b7969: mov    edi,0xa */ m.edi = 0xau;
L_4b796e:;
    /* 4b796e: push   ebp */ m.push(m.ebp);
    /* 4b796f: mov    ecx,esi */ m.ecx = m.esi;
    /* 4b7971: call   0x4b7740 */ m.push(0xdeadbeefu); dy_cycle(m);
    /* 4b7976: fld    DWORD PTR [esp+0x10] */ m.fpush((double)m.rf((uint32_t)(m.esp+16u)));
    /* 4b797a: fdiv   DWORD PTR [esi+0x184] */ { double A = m.ST(0), B = (double)m.rf((uint32_t)(m.esi+388u)); m.ST(0) = A / B; }
    /* 4b7980: fsub   DWORD PTR ds:0x5f08f0 */ { double A = m.ST(0), B = cf(0x3f800000u) /*1.0*/; m.ST(0) = A - B; }
    /* 4b7986: fabs */ m.ST(0) = std::fabs(m.ST(0));
    /* 4b7988: fcomp  DWORD PTR ds:0x5f0c98 */ m.fcom(m.ST(0), cf(0x3d4ccccdu) /*0.05000000074505806*/); m.fpop();
    /* 4b798e: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7990: test   ah,0x1 */ m.flags_logic((uint32_t)(m.ah & 0x1u) & 0xffu, 8);
    /* 4b7993: jne    0x4b79b6 */ if (!m.zf) goto L_4b79b6;
    /* 4b7995: fld    DWORD PTR [esp+0x10] */ m.fpush((double)m.rf((uint32_t)(m.esp+16u)));
    /* 4b7999: dec    edi */ { uint32_t a_ = m.edi, r_ = a_ - 1u; m.flags_sub(a_, 1u, r_, true); m.edi = r_; }
    /* 4b799a: cmp    edi,ebp */ { uint32_t a_ = m.edi, b_ = m.ebp; m.flags_sub(a_, b_, a_ - b_); }
    /* 4b799c: fmul   DWORD PTR ds:0x5f0d50 */ { double A = m.ST(0), B = cf(0x3ecccccdu) /*0.4000000059604645*/; m.ST(0) = A * B; }
    /* 4b79a2: fld    DWORD PTR [esi+0x184] */ m.fpush((double)m.rf((uint32_t)(m.esi+388u)));
    /* 4b79a8: fmul   DWORD PTR ds:0x5f0f00 */ { double A = m.ST(0), B = cf(0x3f19999au) /*0.6000000238418579*/; m.ST(0) = A * B; }
    /* 4b79ae: faddp  st(1),st */ { double A = m.ST(1), B = m.ST(0); m.ST(1) = A + B; m.fpop(); }
    /* 4b79b0: fstp   DWORD PTR [esp+0x10] */ m.wf((uint32_t)(m.esp+16u), (float)m.ST(0)); m.fpop();
    /* 4b79b4: jg     0x4b796e */ if ((!m.zf && m.sf == m.of)) goto L_4b796e;
L_4b79b6:;
    /* 4b79b6: fld    DWORD PTR [esi+0x190] */ m.fpush((double)m.rf((uint32_t)(m.esi+400u)));
    /* 4b79bc: fcomp  DWORD PTR [esi+0x1b4] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+436u))); m.fpop();
    /* 4b79c2: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b79c4: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b79c7: jne    0x4b79e1 */ if (!m.zf) goto L_4b79e1;
    /* 4b79c9: mov    ecx,DWORD PTR [esi+0x190] */ m.ecx = m.r32((uint32_t)(m.esi+400u));
    /* 4b79cf: mov    edx,DWORD PTR [esi+0x88] */ m.edx = m.r32((uint32_t)(m.esi+136u));
    /* 4b79d5: mov    DWORD PTR [esi+0x1b4],ecx */ m.w32((uint32_t)(m.esi+436u), m.ecx);
    /* 4b79db: mov    DWORD PTR [esi+0x1c8],edx */ m.w32((uint32_t)(m.esi+456u), m.edx);
L_4b79e1:;
    /* 4b79e1: fld    DWORD PTR [esi+0x194] */ m.fpush((double)m.rf((uint32_t)(m.esi+404u)));
    /* 4b79e7: fcomp  DWORD PTR [esi+0x1b8] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+440u))); m.fpop();
    /* 4b79ed: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b79ef: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b79f2: jne    0x4b7a26 */ if (!m.zf) goto L_4b7a26;
    /* 4b79f4: fld    DWORD PTR [esi+0x194] */ m.fpush((double)m.rf((uint32_t)(m.esi+404u)));
    /* 4b79fa: mov    ecx,DWORD PTR [esi+0x88] */ m.ecx = m.r32((uint32_t)(m.esi+136u));
    /* 4b7a00: fmul   DWORD PTR ds:0x5f1534 */ { double A = m.ST(0), B = cf(0x3aafc47eu) /*0.0013409999664872885*/; m.ST(0) = A * B; }
    /* 4b7a06: mov    eax,DWORD PTR [esi+0x194] */ m.eax = m.r32((uint32_t)(m.esi+404u));
    /* 4b7a0c: mov    edx,ecx */ m.edx = m.ecx;
    /* 4b7a0e: mov    DWORD PTR [esi+0x1b8],eax */ m.w32((uint32_t)(m.esi+440u), m.eax);
    /* 4b7a14: fstp   DWORD PTR [esi+0x1b0] */ m.wf((uint32_t)(m.esi+432u), (float)m.ST(0)); m.fpop();
    /* 4b7a1a: mov    DWORD PTR [esi+0x1cc],ecx */ m.w32((uint32_t)(m.esi+460u), m.ecx);
    /* 4b7a20: mov    DWORD PTR [esi+0x1c4],edx */ m.w32((uint32_t)(m.esi+452u), m.edx);
L_4b7a26:;
    /* 4b7a26: fld    DWORD PTR [esi+0x184] */ m.fpush((double)m.rf((uint32_t)(m.esi+388u)));
    /* 4b7a2c: fcomp  DWORD PTR [esi+0x1a8] */ m.fcom(m.ST(0), (double)m.rf((uint32_t)(m.esi+424u))); m.fpop();
    /* 4b7a32: fnstsw ax */ m.ah = m.fsw; m.eax = (m.eax & 0xffff00ffu) | ((uint32_t)m.fsw << 8);
    /* 4b7a34: test   ah,0x41 */ m.flags_logic((uint32_t)(m.ah & 0x41u) & 0xffu, 8);
    /* 4b7a37: jne    0x4b7a65 */ if (!m.zf) goto L_4b7a65;
    /* 4b7a39: mov    eax,DWORD PTR [esi+0x184] */ m.eax = m.r32((uint32_t)(m.esi+388u));
    /* 4b7a3f: mov    ecx,DWORD PTR [esi+0x88] */ m.ecx = m.r32((uint32_t)(m.esi+136u));
    /* 4b7a45: mov    DWORD PTR [esi+0x1a8],eax */ m.w32((uint32_t)(m.esi+424u), m.eax);
    /* 4b7a4b: mov    eax,DWORD PTR [esi+0x188] */ m.eax = m.r32((uint32_t)(m.esi+392u));
    /* 4b7a51: mov    edx,ecx */ m.edx = m.ecx;
    /* 4b7a53: mov    DWORD PTR [esi+0x1bc],ecx */ m.w32((uint32_t)(m.esi+444u), m.ecx);
    /* 4b7a59: mov    DWORD PTR [esi+0x1c0],edx */ m.w32((uint32_t)(m.esi+448u), m.edx);
    /* 4b7a5f: mov    DWORD PTR [esi+0x1ac],eax */ m.w32((uint32_t)(m.esi+428u), m.eax);
L_4b7a65:;
    /* 4b7a65: mov    ecx,DWORD PTR [esi+0x1d8] */ m.ecx = m.r32((uint32_t)(m.esi+472u));
    /* 4b7a6b: mov    edx,DWORD PTR [esi+ecx*4+0x1dc] */ m.edx = m.r32((uint32_t)(m.esi+m.ecx*4+476u));
    /* 4b7a72: mov    eax,DWORD PTR [esi+0x188] */ m.eax = m.r32((uint32_t)(m.esi+392u));
    /* 4b7a78: mov    DWORD PTR [edx+ebx*4],eax */ m.w32((uint32_t)(m.edx+m.ebx*4), m.eax);
    /* 4b7a7b: mov    ecx,DWORD PTR [esi+0x1d8] */ m.ecx = m.r32((uint32_t)(m.esi+472u));
    /* 4b7a81: mov    edx,DWORD PTR [esi+ecx*4+0x1e4] */ m.edx = m.r32((uint32_t)(m.esi+m.ecx*4+484u));
    /* 4b7a88: mov    eax,DWORD PTR [esi+0x194] */ m.eax = m.r32((uint32_t)(m.esi+404u));
    /* 4b7a8e: mov    ecx,DWORD PTR [esp+0x1c] */ m.ecx = m.r32((uint32_t)(m.esp+28u));
    /* 4b7a92: mov    DWORD PTR [edx+ebx*4],eax */ m.w32((uint32_t)(m.edx+m.ebx*4), m.eax);
    /* 4b7a95: mov    edx,DWORD PTR [esp+0x14] */ m.edx = m.r32((uint32_t)(m.esp+20u));
    /* 4b7a99: mov    eax,DWORD PTR [esi+0x1d4] */ m.eax = m.r32((uint32_t)(m.esi+468u));
    /* 4b7a9f: inc    ebx */ { uint32_t a_ = m.ebx, r_ = a_ + 1u; m.flags_add(a_, 1u, r_, true); m.ebx = r_; }
    /* 4b7aa0: add    edx,ecx */ { uint32_t a_ = m.edx, b_ = m.ecx, r_ = a_ + b_; m.flags_add(a_, b_, r_); m.edx = r_; }
    /* 4b7aa2: cmp    ebx,eax */ { uint32_t a_ = m.ebx, b_ = m.eax; m.flags_sub(a_, b_, a_ - b_); }
    /* 4b7aa4: mov    DWORD PTR [esp+0x14],edx */ m.w32((uint32_t)(m.esp+20u), m.edx);
    /* 4b7aa8: jl     0x4b78f9 */ if ((m.sf != m.of)) goto L_4b78f9;
L_4b7aae:;
    /* 4b7aae: mov    edx,DWORD PTR [esi+0x1ac] */ m.edx = m.r32((uint32_t)(m.esi+428u));
    /* 4b7ab4: mov    eax,DWORD PTR [esi+0x1b4] */ m.eax = m.r32((uint32_t)(m.esi+436u));
    /* 4b7aba: mov    ecx,DWORD PTR [esi+0x1b8] */ m.ecx = m.r32((uint32_t)(m.esi+440u));
    /* 4b7ac0: pop    edi */ m.edi = m.pop();
    /* 4b7ac1: mov    DWORD PTR [esi+0x188],edx */ m.w32((uint32_t)(m.esi+392u), m.edx);
    /* 4b7ac7: mov    DWORD PTR [esi+0x190],eax */ m.w32((uint32_t)(m.esi+400u), m.eax);
    /* 4b7acd: mov    DWORD PTR [esi+0x194],ecx */ m.w32((uint32_t)(m.esi+404u), m.ecx);
    /* 4b7ad3: pop    esi */ m.esi = m.pop();
    /* 4b7ad4: pop    ebp */ m.ebp = m.pop();
    /* 4b7ad5: pop    ebx */ m.ebx = m.pop();
    /* 4b7ad6: add    esp,0x8 */ { uint32_t a_ = m.esp, b_ = 0x8u, r_ = a_ + b_; m.flags_add(a_, b_, r_); m.esp = r_; }
    /* 4b7ad9: ret    0x4 */ m.esp += 8u; return;
}
