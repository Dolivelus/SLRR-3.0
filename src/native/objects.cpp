// Scene objects: small accessors and per-frame bookkeeping that the city
// frame calls thousands of times.
#include "calls.h"
#include <cmath>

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

// 0x4C0180  void Renderer::bindStage(int stage, TexSlot* slot)  (thiscall,
// ret 8): clamp addressing in U and V unless the slot wraps, and the slot's
// texture, or the renderer's default (+0x340; for a type 0x6000003 slot
// with none, the one at +0x39C).
void rendererBindStage(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp, st = m.r32(esp0 + 4), slot = m.r32(esp0 + 8);
    const uint32_t callerEbx = m.ebx, callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEbx); m.w32(esp0 - 8, callerEsi); m.w32(esp0 - 0xc, callerEdi);
    m.esp = esp0 - 0xc;
    m.edi = slot; m.ebx = r;
    const uint32_t t = m.r32(slot + 4);
    uint32_t tex;
    if (t) {
        m.esi = st;
        if (!(m.r8(slot + 8) & 1)) setSS(m, st, 1, 3);
        if (!(m.r8(slot + 8) & 2)) setSS(m, st, 2, 3);
        const uint32_t t2 = m.r32(slot + 4);
        tex = m.r8(t2 + 0xd) ? m.r32(t2 + 4) : m.r32(m.r32(r + 0x340) + 4);
    } else if (m.r32(slot) == 0x6000003u && m.r32(r + 0x39c)) tex = m.r32(m.r32(r + 0x39c) + 4);
    else tex = m.r32(m.r32(r + 0x340) + 4);
    devCall(m, 0x104, {st, tex});
    m.edi = callerEdi; m.esi = callerEsi; m.ebx = callerEbx;
    m.esp = esp0 + 4 + 8;
}

// 0x54EDA0  void Mat34::fromQuat(const float* q)  (thiscall, ret 4): the
// rotation part of a 3x4 row matrix from a quaternion (x y z w), with the
// original's float roundings: the doubled components and the squared and
// mixed terms are stored as floats, the w terms stay on the x87 stack.
void mat34FromQuat(M& m) {
    const uint32_t d = m.ecx, q = m.r32(m.esp + 4);
    auto f = [](double v) { return (double)(float)v; };
    const double x = m.rf(q), y = m.rf(q + 4), z = m.rf(q + 8), w = m.rf(q + 0xc), one = m.rf(0x5f08f0);
    const double x2 = x + x, y2 = f(y + y), z2 = f(z + z);
    const double xx = f(x2 * x), xy = f(y2 * x), xz = f(z2 * x), yy = f(y2 * y), yz = f(z2 * y), zz = f(z2 * z);
    const double wx = x2 * w, wy = y2 * w, wz = z2 * w;
    m.wf(d + 0x00, one - (zz + yy));
    m.wf(d + 0x04, xy - wz);
    m.wf(d + 0x08, wy + xz);
    m.wf(d + 0x10, wz + xy);
    m.wf(d + 0x14, one - (zz + xx));
    m.wf(d + 0x18, yz - wx);
    m.wf(d + 0x20, xz - wy);
    m.wf(d + 0x24, wx + yz);
    m.wf(d + 0x28, one - (yy + xx));
    m.eax = q;
    m.esp += 4 + 4;
}

// 0x4EAC90  void Renderer::endPass(Material* mat)  (thiscall, ret 4): the
// material's own clean-up (virtual +4 with -1), the renderer's (0x4ED370
// for pass 1, virtual +0xC0), and the pass's states put back.
void rendererEndPass(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp, mat = m.r32(esp0 + 4);
    const uint32_t callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEsi); m.w32(esp0 - 8, callerEdi);
    m.esp = esp0 - 8;
    m.edi = mat; m.esi = r;
    vcall(m, mat, 4, &M::eax, {0xffffffffu});
    if (m.r32(r + 0x314) == 1) call(m, 0x4ed370, r);
    vcall(m, r, 0xc0, &M::edx, {0, 0});
    if (m.r32(r + 0x314) == 3) { setRS(m, 0x91, 0); setRS(m, 0x92, 0); }
    m.eax = m.r32(mat + 0xc);
    if (m.eax) setRS(m, 0xf, 0);
    if (m.r32(mat + 0x10) & 0x2000000u) setRS(m, 0x16, m.r32(r + 0x18));
    m.w32(r + 0x314, 0xffffffffu);
    m.edi = callerEdi; m.esi = callerEsi;
    m.esp = esp0 + 4 + 4;
}

// 0x54FB50  void Quat::setProduct(const float* a, const float* b)
// (thiscall, ret 8): this = a * b in the eight-multiplication form, with
// the original's order of operations and float roundings.
void quatSetProduct(M& m) {
    const uint32_t d = m.ecx, a = m.r32(m.esp + 4), b = m.r32(m.esp + 8);
    auto F = [&](uint32_t p) { return (double)m.rf(p); };
    auto f = [](double v) { return (double)(float)v; };
    const double half = F(0x5f09d0);
    const double a0 = F(a), a4 = F(a + 4), a8 = F(a + 8), aC = F(a + 0xc);
    const double b0 = F(b), b4 = F(b + 4), b8 = F(b + 8), bC = F(b + 0xc);
    const double t1 = (a8 - a4) * (b4 - b8);
    const double t2 = (aC - a0) * (b8 + b4);
    const double c = f((bC - b0) * (a4 + a8));
    const double l4 = f((a0 + a8) * (b0 + b4));
    const double l0 = f((a0 - a8) * (b0 - b4));
    const double l18 = f((bC - b8) * (aC + a4));
    const double l14 = f((bC + b8) * (aC - a4));
    const double t4 = (bC + b0) * (aC + a0);
    const double s = (((l14 + l18) + l0) + l4) * half;
    m.wf(d, t4 - s);
    const double g = l4 - l0;
    m.wf(d + 4, (((g + l18) - l14) * half) + t2);
    m.wf(d + 8, (((f(g) - l18) + l14) * half) + c);
    m.wf(d + 0xc, (((l14 - (l0 + l4)) + l18) * half) + t1);
    m.eax = a; m.edx = b;
    m.esp += 4 + 8;
}

// 0x53F090  bool Object::show(float detail, float b, float c)  (thiscall,
// ret 0xC): hidden objects (+0x54 bit 0x400, or b and c both 0) are told
// so (virtual +0x2C(detail, 0)); otherwise, unless locked (bit 0x4000000),
// the part for this detail (virtual +0xC) is checked against its range
// (+0x74..+0x78) and, when in range, the detail is offered (virtual +0x14).
void objectShow(M& m) {
    const uint32_t o = m.ecx, esp0 = m.esp;
    const uint32_t a = m.r32(esp0 + 4);
    const double fa = m.rf(esp0 + 4), fb = m.rf(esp0 + 8), fc = m.rf(esp0 + 0xc), zero = m.rf(0x5e73cc);
    const uint32_t callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEsi); m.w32(esp0 - 8, callerEdi);
    m.esp = esp0 - 8;
    m.esi = o;
    const uint32_t fl = m.r32(o + 0x54);
    m.ecx = fl;
    auto finish = [&](uint32_t r) { m.eax = r; m.edi = callerEdi; m.esi = callerEsi; m.esp = esp0 + 4 + 0xc; };
    const bool bZero = !(fb < zero || fb > zero), cZero = !(fc < zero || fc > zero);   // (fcomp's C3: equal or NaN)
    if ((fl & 0x400) || (bZero && cZero)) {
        m.ecx = a;
        vcall(m, o, 0x2c, &M::eax, {a, 0});
        finish(0); return;
    }
    if (fl & 0x4000000u) { finish(0); return; }
    m.edi = a;
    vcall(m, o, 0xc, &M::eax, {a});
    const uint32_t part = m.eax;
    m.ecx = part;
    if (part && !(m.r32(part + 0xc) & 0x4000)) {
        if (!(m.rf(part + 0x74) > fa) && !((double)m.rf(part + 0x78) < fa || std::isnan(fa) || std::isnan((double)m.rf(part + 0x78)))) { finish(0); return; }
    }
    if (fa > zero) vcall(m, o, 0x14, &M::edx, {a});
    finish(1);
}

// 0x4986F0  void bodyUpdateBounds(Body* b)  (cdecl)
//
// The box around a body's motion over the step: centre halfway between its
// two states' positions (+0x64 + 0xD4 * state), half extents half the
// distance moved plus the shape's radius ([[[b+0x5C]+0x78]+0xC]), written
// to the object it drives (+0x54) as a box volume (+0x80 = 1). An object
// that streams (+0x54 bit 0x100) is then refreshed by the resource
// manager (0x537790).
void bodyUpdateBounds(M& m) {
    const uint32_t b = m.r32(m.esp + 4), o = m.r32(b + 0x54);
    if (o) {
        auto F = [&](uint32_t p) { return (double)m.rf(p); };
        const double half = F(0x5f09d0);
        const double r = F(m.r32(m.r32(b + 0x5c) + 0x78) + 0xc);
        const uint32_t cur = m.r32(b + 0x20c);
        const uint32_t sc = b + 0x64 + 0xd4 * cur, so = b + 0x64 + 0xd4 * (cur ^ 1);
        const float ex = (float)(std::fabs(F(sc) - F(so)) * half + r);
        const float cx = (float)((F(so) + F(sc)) * half);
        const float ey = (float)(std::fabs(F(sc + 4) - F(so + 4)) * half + r);
        const float cy = (float)((F(so + 4) + F(sc + 4)) * half);
        const float ez = (float)(std::fabs(F(sc + 8) - F(so + 8)) * half + r);
        const float cz = (float)((F(sc + 8) + F(so + 8)) * half);
        m.wf(o + 0x84, cx); m.wf(o + 0x88, cy);
        m.w32(o + 0x80, 1);
        m.wf(o + 0x8c, cz);
        m.wf(o + 0x90, ex); m.wf(o + 0x94, ey); m.wf(o + 0x98, ez);
        m.eax = o + 0x90;
    }
    const uint32_t t = m.r32(b + 0x54);
    m.ecx = m.r32(0x618d48);
    if (t) {
        m.eax = m.r32(t + 0x54);
        if (m.eax & 0x100) call(m, 0x537790, m.ecx, {t, 0x3dcccccdu, 0, 0x3f800000u});
    }
    m.edx = t;
    m.esp += 4;
}

// 0x537790  ResourceManager::request(Object* o, a, b, c)  (thiscall, ret
// 0x10): asks the object (virtual +0x10(a, b, c)) whether it needs
// refreshing; if so, and it is not already queued (+0x54 bit 0x4000000),
// takes a node from the free list (+0xE0C), moves the node's link record
// (+0x18) to the object's list (+0x44/+0x48, owner +0xC, order +8 from
// the object's +0x50), stores b and c in it and appends it to the queue
// (tail +0xE00, head +0xDF8). Returns the object's answer, or 0.
void resourceRequest(M& m) {
    const uint32_t rm = m.ecx, esp0 = m.esp;
    const uint32_t o = m.r32(esp0 + 4), a = m.r32(esp0 + 8), b = m.r32(esp0 + 0xc), c = m.r32(esp0 + 0x10);
    const uint32_t callerEbx = m.ebx, callerEbp = m.ebp, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEbx); m.w32(esp0 - 8, callerEbp); m.w32(esp0 - 0xc, callerEdi);
    m.esp = esp0 - 0xc;
    m.edi = o; m.ebp = rm;
    m.edx = b;
    vcall(m, o, 0x10, &M::eax, {a, b, c});
    auto finish = [&] { m.edi = callerEdi; m.ebp = callerEbp; m.ebx = callerEbx; m.esp = esp0 + 4 + 0x10; };
    if (!m.eax || (m.r32(o + 0x54) & 0x4000000u)) { finish(); return; }
    const uint32_t fr = m.r32(rm + 0xe0c);
    m.ecx = fr;
    m.eax = m.r32(fr + 4);
    if (!m.eax || !fr) { finish(); return; }
    // off the free list
    const uint32_t nx = m.r32(fr + 8);
    if (nx && m.eax) { m.w32(m.eax + 8, nx); m.w32(nx + 4, m.eax); }
    const uint32_t L = fr + 0x18;
    m.w32(fr + 4, 0); m.w32(fr + 8, 0);
    const uint32_t owner = m.r32(L + 0xc);
    if (owner != o) {
        if (owner) {
            const uint32_t prev = m.r32(L);
            if (prev) m.w32(prev + 4, m.r32(L + 4));
            else m.w32(owner + 0x48, m.r32(L + 4));
            const uint32_t next = m.r32(L + 4);
            if (next) m.w32(next, m.r32(L));
            m.w32(L + 0xc, 0); m.w32(L + 8, 0); m.w32(L, 0); m.w32(L + 4, 0);
        }
        if (o) {
            const uint32_t first = m.r32(o + 0x48);
            if (first) m.w32(first, L);
            m.w32(L, 0);
            m.w32(L + 4, m.r32(o + 0x48));
            m.w32(o + 0x48, L);
            m.w32(L + 0xc, o);
            m.w32(L + 8, m.r32(o + 0x50));
        } else { m.w32(L + 0xc, 0); m.w32(L + 8, 0); m.w32(L, 0); m.w32(L + 4, 0); }
    }
    m.w32(fr + 0xc, b); m.w32(fr + 0x10, c);
    m.w32(o + 0x54, m.r32(o + 0x54) | 0x4000000u);
    m.eax = m.r32(rm + 0xe00);
    m.w32(m.eax + 4, fr);
    m.w32(fr + 4, rm + 0xdf8);
    m.w32(fr + 8, m.eax);
    m.w32(rm + 0xe00, fr);
    m.ebx = 0;
    finish();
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

void h_rendererBindStage(x86::M& m) { x86::nativeEntry(m, 0x4c0180, rendererBindStage, "rendererBindStage"); }
void h_mat34FromQuat(x86::M& m) { x86::nativeEntry(m, 0x54eda0, mat34FromQuat, "mat34FromQuat"); }
void h_rendererEndPass(x86::M& m) { x86::nativeEntry(m, 0x4eac90, rendererEndPass, "rendererEndPass"); }

void h_quatSetProduct(x86::M& m) { x86::nativeEntry(m, 0x54fb50, quatSetProduct, "quatSetProduct"); }

void h_objectShow(x86::M& m) { x86::nativeEntry(m, 0x53f090, objectShow, "objectShow"); }

void h_bodyUpdateBounds(x86::M& m) { x86::nativeEntry(m, 0x4986f0, bodyUpdateBounds, "bodyUpdateBounds"); }

void h_resourceRequest(x86::M& m) { x86::nativeEntry(m, 0x537790, resourceRequest, "resourceRequest"); }

} // namespace slrr
