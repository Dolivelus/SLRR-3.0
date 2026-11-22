// The engine's small vector library (0x4367xx-0x4369xx): float[3] vectors
// and 3x4 row matrices, used by physics, cameras and the renderer.
#include "../x86verify.h"

namespace slrr {

namespace {
using x86::M;

uint32_t bitsOf(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// 0x4367A0  void Vec3::setScaled(const float* v, float s)  (thiscall, ret 8)
void vecSetScaled(M& m) {
    const uint32_t dst = m.ecx, v = m.r32(m.esp + 4);
    const double s = m.rf(m.esp + 8);
    m.wf(dst, s * (double)m.rf(v));
    m.wf(dst + 4, s * (double)m.rf(v + 4));
    m.wf(dst + 8, s * (double)m.rf(v + 8));
    m.eax = v;
    m.esp += 4 + 8;
}

// 0x436880  void Vec3::setTransformed(const float* m3x4, const float* v)
// (thiscall, ret 8): this = rotation part of the matrix times v.
void vecSetTransformed(M& m) {
    const uint32_t dst = m.ecx, mt = m.r32(m.esp + 4), v = m.r32(m.esp + 8);
    const double v0 = m.rf(v), v1 = m.rf(v + 4), v2 = m.rf(v + 8);
    const float x = (float)((double)m.rf(mt + 0x08) * v2 + (double)m.rf(mt + 0x04) * v1 + (double)m.rf(mt + 0x00) * v0);
    const float y = (float)((double)m.rf(mt + 0x18) * v2 + (double)m.rf(mt + 0x10) * v0 + (double)m.rf(mt + 0x14) * v1);
    const float z = (float)((double)m.rf(mt + 0x28) * v2 + (double)m.rf(mt + 0x20) * v0 + (double)m.rf(mt + 0x24) * v1);
    m.wf(dst, x); m.wf(dst + 4, y); m.wf(dst + 8, z);
    m.eax = bitsOf(z); m.edx = bitsOf(y);
    m.esp += 4 + 8;
}

// 0x436950  float Vec3::dotXY(const float* v)  (thiscall, ret 4; result on the x87 stack)
void vecDotXY(M& m) {
    const uint32_t a = m.ecx, v = m.r32(m.esp + 4);
    m.fpush((double)m.rf(v + 4) * (double)m.rf(a + 4) + (double)m.rf(v) * (double)m.rf(a));
    m.eax = v;
    m.esp += 4 + 4;
}

// 0x4369B0  float Vec3::length()  (thiscall; result on the x87 stack)
void vecLength(M& m) {
    const uint32_t a = m.ecx;
    const double x = m.rf(a), y = m.rf(a + 4), z = m.rf(a + 8);
    m.fpush(std::sqrt(x * x + y * y + z * z));
    m.esp += 4;
}
} // namespace

void h_vecSetScaled(x86::M& m) { x86::nativeEntry(m, 0x4367a0, vecSetScaled, "vecSetScaled"); }
void h_vecSetTransformed(x86::M& m) { x86::nativeEntry(m, 0x436880, vecSetTransformed, "vecSetTransformed"); }
void h_vecDotXY(x86::M& m) { x86::nativeEntry(m, 0x436950, vecDotXY, "vecDotXY"); }
void h_vecLength(x86::M& m) { x86::nativeEntry(m, 0x4369b0, vecLength, "vecLength"); }

} // namespace slrr
