// The renderer's level of detail (engine renderer object, 0x50A000-0x51FFFF).
#include "../x86verify.h"

namespace slrr {

namespace {
using x86::M;

uint32_t bitsOf(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// 0x513CC0  void Renderer::updateDetail(Object* o, int off)  (thiscall, ret 8)
//
// Works out how much detail an object gets from its distance to the camera
// and gives it to the object's two detail setters (virtual +0x14 and +0x18),
// then stamps it with the frame number ([0x6200A4] at +0x78).
// - off: detail 0.
// - an object of kind 2 (+0x80): the renderer's base detail +0x3A4 plus the
//   maximum [0x5F08F0].
// - otherwise its radius (kind 1: the length of the extent at +0x90, kind 0:
//   +0x90 itself, else [0x5E73CC]) against the squared distance from the
//   camera (+0x248) to its centre (+0x84), scaled by the global [0x6188C4]
//   squared: sqrt(r^2 * s1^2 * s2^2 / d^2) (s1, s2 the renderer's +0x398,
//   +0x3A8), at most the maximum, plus the base. Nearer than [0x5F09D4]
//   gives the maximum.
// An object with +0x4C == 1 whose detail is exactly [0x5E73CC] has +0x6C
// cleared.
void rendererUpdateDetail(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp, o = m.r32(esp0 + 4), off = m.r32(esp0 + 8);
    const uint32_t callerEsi = m.esi, callerEdi = m.edi;
    // the stack as the original leaves it (all below the final esp)
    m.w32(esp0 - 0x10, callerEsi);
    m.w32(esp0 - 0x14, callerEdi);
    float detail;
    if (off) detail = 0.0f;
    else if (m.r32(o + 0x80) == 2) detail = (float)((double)m.rf(r + 0x3a4) + (double)m.rf(0x5f08f0));
    else {
        const uint32_t c0 = m.r32(o + 0x84), c1 = m.r32(o + 0x88), c2 = m.r32(o + 0x8c);
        m.w32(esp0 - 0xc, c0); m.w32(esp0 - 8, c1); m.w32(esp0 - 4, c2);
        float fc0, fc1, fc2;
        std::memcpy(&fc0, &c0, 4); std::memcpy(&fc1, &c1, 4); std::memcpy(&fc2, &c2, 4);
        const uint32_t kind = m.r32(o + 0x80);
        double rad;
        if (kind == 1) {
            const double x = m.rf(o + 0x90), y = m.rf(o + 0x94), z = m.rf(o + 0x98);
            rad = std::sqrt(x * x + y * y + z * z);
        } else if (kind == 0) rad = m.rf(o + 0x90);
        else rad = m.rf(0x5e73cc);
        const double a = (double)m.rf(r + 0x250) - (double)fc2;
        const double b = (double)m.rf(r + 0x24c) - (double)fc1;
        const double c = (double)m.rf(r + 0x248) - (double)fc0;
        const double k = m.rf(0x6188c4);
        const double q = (c * c + b * b + a * a) * (k * (double)m.rf(0x6188c4));
        const double maxD = m.rf(0x5f08f0);
        double v;
        if (!(q >= (double)m.rf(0x5f09d4))) v = maxD;   // nearer (or NaN): the maximum
        else {
            const double s1 = m.rf(r + 0x398), s2 = m.rf(r + 0x3a8);
            v = std::sqrt(rad * rad * s1 * s1 * s2 * s2 / q);
            if (v > maxD) v = maxD;
        }
        detail = (float)(v + (double)m.rf(r + 0x3a4));
    }
    m.w32(esp0 + 8, bitsOf(detail));
    const double unit = m.rf(0x5e73cc);
    if (m.r32(o + 0x4c) == 1 && !((double)detail < unit || (double)detail > unit)) m.w32(o + 0x6c, 0);   // equal, or unordered (fcomp's C3)
    // the two setters, as the original calls them
    m.esi = o; m.edi = bitsOf(detail);
    m.esp = esp0 - 0x14;
    const uint32_t vt = m.r32(o);
    m.edx = vt;
    m.push(m.edi); m.ecx = o; m.esp -= 4; m.icall(m.r32(vt + 0x14));
    const uint32_t vt2 = m.r32(o);
    m.eax = vt2;
    m.push(m.edi); m.ecx = o; m.esp -= 4; m.icall(m.r32(vt2 + 0x18));
    m.ecx = m.r32(0x6200a4);
    m.w32(o + 0x78, m.ecx);
    m.edi = callerEdi; m.esi = callerEsi;
    m.esp = esp0 + 4 + 8;
}

// 0x4EAA90  void RenderList::flush()  (thiscall)
//
// Draws the queued entries (pairs at +0x21D8: object, kind; count at
// +0x27D8) whose kind the global render flags ([[0x6495DC]+0x310]) allow,
// through 0x4EA350(object, kind, 0), then finishes with 0x4EA130. With
// nothing queued it only runs 0x4ED2C0 on the global renderer when its mode
// +0x314 is 1, its count +0x30C positive and flag 2 set.
bool kindAllowed(uint32_t kind, uint32_t fl) {
    switch (kind) {
    case 1: case 8: case 12: case 13: return fl & 3;
    case 2: case 7: case 11: case 14: case 15: return fl & 1;
    case 3: case 4: case 5: case 6: return fl & 2;   // (6 asks [g+0x300] too, and draws either way)
    case 9: return fl & 0x18;
    case 10: return fl & 4;
    default: return true;
    }
}
void call(M& m, uint32_t fn) { m.esp -= 4; m.icall(fn); }
void renderListFlush(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp;
    const uint32_t callerEbp = m.ebp, callerEbx = m.ebx, callerEdi = m.edi, callerEsi = m.esi;
    // push ebp; mov ebp, esp; push ecx (the loop counter's slot); push ebx; push edi
    m.w32(esp0 - 4, callerEbp); m.ebp = esp0 - 4;
    m.w32(esp0 - 8, r);
    m.w32(esp0 - 0xc, callerEbx); m.w32(esp0 - 0x10, callerEdi);
    m.esp = esp0 - 0x10;
    const uint32_t n = m.r32(r + 0x27d8), g = m.r32(0x6495dc), fl = m.r32(g + 0x310);
    m.edi = r; m.ebx = fl;
    if (!n) {
        m.eax = 0; m.ecx = g;
        if (m.r32(g + 0x314) == 1) {
            m.eax = m.r32(g + 0x30c);
            if ((int32_t)m.eax > 0 && (fl & 2)) call(m, 0x4ed2c0);
        }
    } else {
        m.w32(esp0 - 8, 0);
        m.eax = n;
        if ((int32_t)n > 0) {
            m.w32(esp0 - 0x14, callerEsi); m.esp = esp0 - 0x14;
            for (uint32_t i = 0;;) {
                const uint32_t e = r + 0x21dc + 8 * i;
                m.esi = e;
                const uint32_t kind = m.r32(e);
                if (kindAllowed(kind, fl)) {
                    m.push(0); m.push(kind); m.push(m.r32(e - 4));
                    m.ecx = r; call(m, 0x4ea350);
                    m.ecx = m.r32(0x6495dc);
                }
                ++i;
                m.w32(esp0 - 8, i);
                m.eax = i; m.edx = m.r32(r + 0x27d8);
                if ((int32_t)i >= (int32_t)m.edx) break;
            }
            m.esi = callerEsi; m.esp = esp0 - 0x10;
        }
        m.ecx = r; call(m, 0x4ea130);
    }
    m.edi = callerEdi; m.ebx = callerEbx; m.ebp = callerEbp;
    m.esp = esp0 + 4;
}

// 0x4ED260  void Renderer::setTarget(int a, int b)  (thiscall, ret 8):
// stores the pair at +0x300/+0x304 and sets flag 2 in +0x310.
void rendererSetTarget(M& m) {
    const uint32_t r = m.ecx, a = m.r32(m.esp + 4), b = m.r32(m.esp + 8);
    m.w32(r + 0x300, a);
    m.eax = m.r32(r + 0x310) | 2;
    m.edx = b;
    m.w32(r + 0x304, b);
    m.w32(r + 0x310, m.eax);
    m.esp += 4 + 8;
}

// 0x543610  void Object::offerDetail(float d)  (thiscall, ret 4)
//
// Detail d scaled and offset by the object's +0xBC/+0xB8, clamped to
// [[0x5E73CC], [0x5F08F0]]; the object keeps the highest it is offered in a
// frame (+0x6C, the frame stamp at +0x78). Written with the machine's x87
// so that the status word left in ax is the original's too.
void objectOfferDetail(M& m) {
    const uint32_t o = m.ecx;
    auto fnstsw = [&] { x86::M::setlo16(m.eax, m.fstsw()); };
    m.fpush((double)m.rf(m.esp + 4));
    m.ST(0) = m.ST(0) * (double)m.rf(o + 0xbc);
    m.ST(0) = m.ST(0) + (double)m.rf(o + 0xb8);
    m.fcom(m.ST(0), (double)m.rf(0x5e73cc)); fnstsw();
    if (m.fsw & 0x100) { m.fpop(); m.fpush((double)m.rf(0x5e73cc)); }
    else {
        m.fcom(m.ST(0), (double)m.rf(0x5f08f0)); fnstsw();
        if (!(m.fsw & 0x4100)) { m.fpop(); m.fpush((double)m.rf(0x5f08f0)); }
    }
    m.edx = m.r32(0x6200a4);
    if (m.r32(o + 0x78) < m.edx) {
        m.wf(o + 0x6c, m.ST(0)); m.fpop();
        m.eax = m.r32(0x6200a4); m.w32(o + 0x78, m.eax);
    } else {
        m.fcom(m.ST(0), (double)m.rf(o + 0x6c)); fnstsw();
        if (!(m.fsw & 0x4100)) { m.wf(o + 0x6c, m.ST(0)); m.fpop(); m.edx = m.r32(0x6200a4); m.w32(o + 0x78, m.edx); }
        else { m.fpop(); m.w32(o + 0x78, m.edx); }
    }
    m.esp += 4 + 4;
}
} // namespace

void h_rendererUpdateDetail(x86::M& m) { x86::nativeEntry(m, 0x513cc0, rendererUpdateDetail, "rendererUpdateDetail"); }

void h_renderListFlush(x86::M& m) { x86::nativeEntry(m, 0x4eaa90, renderListFlush, "renderListFlush"); }

void h_rendererSetTarget(x86::M& m) { x86::nativeEntry(m, 0x4ed260, rendererSetTarget, "rendererSetTarget"); }

void h_objectOfferDetail(x86::M& m) { x86::nativeEntry(m, 0x543610, objectOfferDetail, "objectOfferDetail"); }

} // namespace slrr
