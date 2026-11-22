// Rigid bodies (engine class at 0x4A6xxx-0x4A9xxx, docs/engine-physics-lift.md).
//
// A body keeps two states of 0xD4 bytes at +0x64, the current one indexed by
// +0x20C. In a state: +0 position, +0xC velocity, +0x40 the rotation as three
// rows of four floats (+0x40, +0x50, +0x60).
#include "../x86verify.h"

namespace slrr {

namespace {
using x86::M;

uint32_t bodyState(const M& m, uint32_t body) { return body + 0x64 + 0xD4 * m.r32(body + 0x20C); }

// 0x4A7190  void Body::localToWorld(const float* local, float* world)
// (thiscall, ret 8): rotates a body-space vector into the world. A null
// `local` gives the zero vector.
void bodyLocalToWorld(M& m) {
    const uint32_t body = m.ecx, src = m.r32(m.esp + 4), dst = m.r32(m.esp + 8);
    const uint32_t st = bodyState(m, body);
    if (!src) {
        m.w32(dst, 0); m.w32(dst + 4, 0); m.w32(dst + 8, 0);
        m.edx = 0; m.ecx = 0;
    } else {
        const double s0 = m.rf(src), s1 = m.rf(src + 4), s2 = m.rf(src + 8);
        const float x = (float)((double)m.rf(st + 0x44) * s1 + (double)m.rf(st + 0x48) * s2 + s0 * (double)m.rf(st + 0x40));
        const float y = (float)((double)m.rf(st + 0x50) * s0 + (double)m.rf(st + 0x54) * s1 + (double)m.rf(st + 0x58) * s2);
        const float z = (float)((double)m.rf(st + 0x60) * s0 + (double)m.rf(st + 0x64) * s1 + (double)m.rf(st + 0x68) * s2);
        m.wf(dst, x); m.wf(dst + 4, y); m.wf(dst + 8, z);
        uint32_t u; std::memcpy(&u, &y, 4); m.edx = u;
        std::memcpy(&u, &z, 4); m.ecx = u;
    }
    m.eax = dst;
    m.esp += 4 + 8;
}
} // namespace

void h_bodyLocalToWorld(x86::M& m) { x86::nativeEntry(m, 0x4a7190, bodyLocalToWorld, "bodyLocalToWorld"); }

} // namespace slrr
