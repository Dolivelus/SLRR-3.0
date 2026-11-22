// Scene objects: small accessors and per-frame bookkeeping that the city
// frame calls thousands of times.
#include "calls.h"

namespace slrr {
void h_acos(x86::M& m);   // x86host.cpp: the CRT's _CIacos

namespace {
using namespace native;

// 0x53EFA0, 0x5433D0  Volume* Object::volume(int)  (thiscall, ret 4): this + 0xD8
void objectVolume(M& m) { m.eax = m.ecx + 0xd8; m.esp += 4 + 4; }

// 0x429390  bool Link::isLast()  (thiscall): whether the next node (+8) has no next (+4)
void linkIsLast(M& m) {
    m.edx = m.r32(m.r32(m.ecx + 8) + 4);
    m.ecx = m.edx == 0;
    m.eax = m.ecx;
    m.esp += 4;
}

// 0x54F0D0  void Points::get(int i, float* out)  (thiscall, ret 8): the
// vec3 at this + 16 i
void pointsGet(M& m) {
    const uint32_t a = m.ecx + (m.r32(m.esp + 4) << 4), out = m.r32(m.esp + 8);
    m.edx = m.r32(a); m.w32(out, m.edx);
    m.edx = m.r32(a + 4); m.w32(out + 4, m.edx);
    m.eax = m.r32(a + 8); m.w32(out + 8, m.eax);
    m.ecx = out;
    m.esp += 4 + 8;
}

// 0x436910  float safeAcos(float x)  (cdecl, result on the x87 stack):
// acos, with [0x5E73CC] above the limit [0x5F0D38] and [0x5F0D2C] below
// [0x5F0D30]. The machine's x87 keeps the status word left in ax exact.
void safeAcos(M& m) {
    const double x = m.rf(m.esp + 4);
    m.fpush(x); m.fcom(m.ST(0), m.rd(0x5f0d38)); m.fpop(); fnstsw(m);
    if (!(m.fsw & 0x4100)) { m.fpush((double)m.rf(0x5e73cc)); m.esp += 4; return; }
    m.fpush(x); m.fcom(m.ST(0), m.rd(0x5f0d30)); m.fpop(); fnstsw(m);
    if (m.fsw & 0x100) { m.fpush((double)m.rf(0x5f0d2c)); m.esp += 4; return; }
    m.fpush(x);
    m.esp -= 4; h_acos(m);
    m.esp += 4;
}

// 0x50D5D0  int Array::pushSlot()  (thiscall): makes room for one more
// pointer (data +0, count +4, capacity +8; growing by one through
// 0x54F580, realloc) and returns the index of the new slot.
void arrayPushSlot(M& m) {
    const uint32_t a = m.ecx, esp0 = m.esp, callerEsi = m.esi;
    m.w32(esp0 - 4, callerEsi); m.esp = esp0 - 4;
    m.esi = a;
    m.eax = m.r32(a + 8);
    if (m.r32(a + 4) == m.eax) {
        const uint32_t cap = m.eax + 1;
        m.w32(a + 8, cap);
        m.ecx = m.r32(a);
        ccall(m, 0x54f580, {m.ecx, cap * 4});
        m.w32(a, m.eax);
    }
    m.eax = m.r32(a + 4);
    m.edx = m.eax + 1;
    m.w32(a + 4, m.edx);
    m.esi = callerEsi; m.esp = esp0 + 4;
}

// 0x53EFF0 / 0x53F040  void Object::offerDetailA/B(float d)  (thiscall,
// ret 4): d scaled and offset by +0xBC/+0xB8; the highest offered in a
// frame is kept (+0x6C stamped at +0x78, or +0x70 at +0x7C).
void offerDetailAt(M& m, uint32_t val, uint32_t stamp) {
    const uint32_t o = m.ecx;
    m.fpush((double)m.rf(m.esp + 4));
    m.edx = m.r32(0x6200a4);
    m.ST(0) = m.ST(0) * (double)m.rf(o + 0xbc);
    m.eax = m.r32(o + stamp);
    m.ST(0) = m.ST(0) + (double)m.rf(o + 0xb8);
    if (m.eax < m.edx) {
        m.wf(o + val, m.ST(0)); m.fpop();
        m.eax = m.r32(0x6200a4); m.w32(o + stamp, m.eax);
    } else {
        m.fcom(m.ST(0), (double)m.rf(o + val)); fnstsw(m);
        if (!(m.fsw & 0x4100)) { m.wf(o + val, m.ST(0)); m.fpop(); m.edx = m.r32(0x6200a4); m.w32(o + stamp, m.edx); }
        else { m.fpop(); m.w32(o + stamp, m.edx); }
    }
    m.esp += 4 + 4;
}
void offerDetailA(M& m) { offerDetailAt(m, 0x6c, 0x78); }
void offerDetailB(M& m) { offerDetailAt(m, 0x70, 0x7c); }

// 0x4E7AD0  void restoreRenderStates(bool keepZ)  (cdecl): the global
// renderer's ([0x6495DC]) defaults for fog colour, alpha blending, the
// blend factors and ambient light; z writes back on unless asked.
void restoreRenderStates(M& m) {
    const uint32_t keep = m.r8(m.esp + 4);
    auto g = [&] { return m.r32(0x6495dc); };
    setRS(m, 0x22, m.r32(g() + 0x358));
    setRS(m, 0x1b, m.r32(g() + 0x1c));
    setRS(m, 0x13, m.r32(g() + 0x24));
    setRS(m, 0x14, m.r32(g() + 0x28));
    setRS(m, 0xab, m.r32(g() + 0x2c));
    m.eax = g(); m.ecx = m.r32(m.eax + 0x20);
    if (m.ecx) {
        m.eax = (m.eax & 0xffffff00u) | keep;
        if (!keep) setRS(m, 0xf, 1);
    }
    m.esp += 4;
}

// 0x4EABC0  int Renderer::beginPass(Material* mat, int pass)  (thiscall,
// ret 8): records the pass (+0x314), lets the material set itself up
// (virtual +0), and when it did, empties the render list and sets the
// pass's states (stencil for pass 3, the material's alpha reference, its
// alpha test flag).
void rendererBeginPass(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp, mat = m.r32(esp0 + 4), pass = m.r32(esp0 + 8);
    const uint32_t callerEbx = m.ebx, callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEbx); m.w32(esp0 - 8, callerEsi); m.w32(esp0 - 0xc, callerEdi);
    m.esp = esp0 - 0xc;
    m.esi = pass; m.edi = mat;
    m.w32(r + 0x314, pass);
    vcall(m, mat, 0, &M::eax, {pass});
    const uint32_t ok = m.eax;
    m.ebx = ok;
    if (ok) {
        m.ecx = m.r32(0x6495e8);
        m.w32(m.ecx + 0x27d8, 0);
        if (pass == 3) { setRS(m, 0x91, 1); setRS(m, 0x92, 2); }
        m.eax = m.r32(mat + 0xc);
        if (m.eax) { setRS(m, 0x18, m.eax); setRS(m, 0xf, 1); }
        if (m.r32(mat + 0x10) & 0x2000000u) setRS(m, 0x16, 1);
    }
    m.eax = ok;
    m.edi = callerEdi; m.esi = callerEsi; m.ebx = callerEbx;
    m.esp = esp0 + 4 + 8;
}

// 0x4C0260  void bindStageTexture(int stage, Texture* t)  (stdcall): wrap
// addressing in U and V unless the texture clamps, then texture 0 on the
// stage (the texture itself is bound elsewhere).
void bindStageTexture(M& m) {
    const uint32_t esp0 = m.esp, st = m.r32(esp0 + 4), t = m.r32(esp0 + 8);
    const uint32_t callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEsi); m.w32(esp0 - 8, callerEdi);
    m.esp = esp0 - 8;
    m.esi = st; m.edi = t;
    m.eax = m.r32(t + 4);
    if (m.eax) {
        if (!(m.r8(t + 8) & 1)) setSS(m, st, 1, 1);
        if (!(m.r8(t + 8) & 2)) setSS(m, st, 2, 1);
    }
    devCall(m, 0x104, {st, 0});
    m.edi = callerEdi; m.esi = callerEsi;
    m.esp = esp0 + 4 + 8;
}

// 0x419860  void* Object::place(a, b, c, d)  (thiscall, ret 0x10): unless
// already placed (+0x4C == 1), virtual +0x14 with b; then 0x5447D0(a, c, d)
// and, if that succeeded, virtual +0xC(1.0).
void objectPlace(M& m) {
    const uint32_t o = m.ecx, esp0 = m.esp;
    const uint32_t a = m.r32(esp0 + 4), b = m.r32(esp0 + 8), c = m.r32(esp0 + 0xc), d = m.r32(esp0 + 0x10);
    const uint32_t callerEsi = m.esi;
    m.w32(esp0 - 4, callerEsi); m.esp = esp0 - 4;
    m.esi = o;
    if (m.r32(o + 0x4c) != 1) { m.ecx = b; vcall(m, o, 0x14, &M::eax, {b}); }
    m.edx = d; m.eax = c; m.ecx = a;
    call(m, 0x5447d0, o, {a, c, d});
    if (!(m.eax & 0x80000000u)) vcall(m, o, 0xc, &M::edx, {0x3f800000u});
    else m.eax = 0;
    m.esi = callerEsi;
    m.esp = esp0 + 4 + 0x10;
}

// 0x526610  int Holder::childValue()  (thiscall): the child at +0xAC is
// placed (as above, with 10.0 at the origin flag) and its +0x80 returned,
// or 0.
void holderChildValue(M& m) {
    const uint32_t h = m.ecx, esp0 = m.esp, callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEsi); m.w32(esp0 - 8, callerEdi);
    m.esp = esp0 - 8;
    const uint32_t c = m.r32(h + 0xac);
    m.esi = c; m.edi = 0;
    uint32_t r = 0;
    if (c) {
        if (m.r32(c + 0x4c) != 1) vcall(m, c, 0x14, &M::eax, {0x3f800000u});
        call(m, 0x5447d0, c, {0x80000000u, 0, 0x41200000u});
        if (!(m.eax & 0x80000000u)) vcall(m, c, 0xc, &M::edx, {0x3f800000u});
        else m.eax = 0;
        if (m.eax) r = m.r32(m.eax + 0x80);
    }
    m.eax = r;
    m.edi = callerEdi; m.esi = callerEsi;
    m.esp = esp0 + 4;
}
} // namespace

void h_objectVolume(x86::M& m) { x86::nativeEntry(m, 0x53efa0, objectVolume, "objectVolume"); }
void h_objectVolume2(x86::M& m) { x86::nativeEntry(m, 0x5433d0, objectVolume, "objectVolume2"); }
void h_linkIsLast(x86::M& m) { x86::nativeEntry(m, 0x429390, linkIsLast, "linkIsLast"); }
void h_pointsGet(x86::M& m) { x86::nativeEntry(m, 0x54f0d0, pointsGet, "pointsGet"); }
void h_safeAcos(x86::M& m) { x86::nativeEntry(m, 0x436910, safeAcos, "safeAcos"); }
void h_arrayPushSlot(x86::M& m) { x86::nativeEntry(m, 0x50d5d0, arrayPushSlot, "arrayPushSlot"); }
void h_offerDetailA(x86::M& m) { x86::nativeEntry(m, 0x53eff0, offerDetailA, "offerDetailA"); }
void h_offerDetailB(x86::M& m) { x86::nativeEntry(m, 0x53f040, offerDetailB, "offerDetailB"); }
void h_restoreRenderStates(x86::M& m) { x86::nativeEntry(m, 0x4e7ad0, restoreRenderStates, "restoreRenderStates"); }
void h_rendererBeginPass(x86::M& m) { x86::nativeEntry(m, 0x4eabc0, rendererBeginPass, "rendererBeginPass"); }
void h_bindStageTexture(x86::M& m) { x86::nativeEntry(m, 0x4c0260, bindStageTexture, "bindStageTexture"); }
void h_objectPlace(x86::M& m) { x86::nativeEntry(m, 0x419860, objectPlace, "objectPlace"); }
void h_holderChildValue(x86::M& m) { x86::nativeEntry(m, 0x526610, holderChildValue, "holderChildValue"); }

} // namespace slrr
