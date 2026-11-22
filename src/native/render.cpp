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
} // namespace

void h_rendererUpdateDetail(x86::M& m) { x86::nativeEntry(m, 0x513cc0, rendererUpdateDetail, "rendererUpdateDetail"); }

} // namespace slrr
