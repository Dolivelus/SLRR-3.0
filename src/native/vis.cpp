// The renderer's visibility pass: an angular occlusion sweep over the city's
// blocks (0x5121B0 and the functions it calls on the occlusion buffer at
// [0x65C428]). Hand-written from the translation, register for register where
// a caller can see it.
#include "calls.h"
#include <cstring>

namespace slrr {
namespace {
using namespace native;

// 0x509110  bool Light::touches(const Volume* v)  (thiscall, ret 4)
// Whether a light reaches an object's bounding volume: v is {kind, centre x,
// y, z, extent} (kind 1: the extent is a vector and its length the radius,
// kind 0: the radius itself, else 0); the light is off when +0x38 or +0x3C is
// set. By its kind +0x48: 1 and 4 (a point light at +0x7C) reach it when the
// squared distance is within (radius + range +0xD4)^2; 2 and 5 (a spot) when
// that holds and the centre is not behind the light by more than the radius
// (the light's direction +0x88); 3 always; others never. Called for every
// light and every object drawn (0x50A5D0), so a city at night calls it
// hundreds of thousands of times a frame. The x87 sequence's precision is
// kept: the point light's y and z differences are stored as floats first.
void lightTouches(M& m) {
    const uint32_t L = m.ecx, esp0 = m.esp, v = m.r32(esp0 + 4);
    m.w32(esp0 - 0x24, m.esi);
    const uint32_t cx = m.r32(v + 4), cy = m.r32(v + 8), cz = m.r32(v + 0xc);
    m.w32(esp0 - 0x18, cx); m.w32(esp0 - 0x14, cy); m.w32(esp0 - 0x10, cz);
    const uint32_t kind = m.r32(v);
    m.edx = cy;
    if (kind == 1) {
        m.esp = esp0 - 0x24;
        m.ecx = v + 0x10; m.esp -= 4; m.icall(0x4369b0);
        const float r = (float)m.ST(0); m.fpop();
        uint32_t b; std::memcpy(&b, &r, 4); m.w32(esp0 + 4, b);
    } else if (kind == 0) { m.ecx = m.r32(v + 0x10); m.w32(esp0 + 4, m.ecx); }
    else { m.ecx = v; m.w32(esp0 + 4, 0); }
    auto ret = [&](uint32_t eax) { m.eax = eax; m.esp = esp0 + 8; };
    if (m.r32(L + 0x38) || m.r32(L + 0x3c)) { ret(0); return; }
    const uint32_t t = m.r32(L + 0x48) - 1;
    m.eax = t;
    const double r = m.rf(esp0 + 4);
    auto f = [&](uint32_t b) { float x; std::memcpy(&x, &b, 4); return (double)x; };
    if (t == 0 || t == 3) {          // a point light
        const float dz = (float)(f(cz) - (double)m.rf(L + 0x84));
        const float dy = (float)(f(cy) - (double)m.rf(L + 0x80));
        uint32_t b; std::memcpy(&b, &dz, 4); m.w32(esp0 - 0x1c, b); std::memcpy(&b, &dy, 4); m.w32(esp0 - 0x20, b);
        const double dx = f(cx) - (double)m.rf(L + 0x7c);
        const double R = r + (double)m.rf(L + 0xd4);
        const double d2 = dx * dx + (double)dy * (double)dy + (double)dz * (double)dz;
        const double R2 = R * R;
        m.fcom(R2, d2);
        ret((m.fsw & 0x100) ? 0 : 1);
        return;
    }
    if (t == 1 || t == 4) {          // a spot
        m.edx = m.r32(L + 0x80);
        m.w32(esp0 - 8, m.edx); m.w32(esp0 - 4, m.r32(L + 0x84));
        const double dx = f(cx) - (double)m.rf(L + 0x7c);
        const double dy = f(cy) - (double)m.rf(L + 0x80);
        const double dz = f(cz) - (double)m.rf(L + 0x84);
        const double R = r + (double)m.rf(L + 0xd4);
        const double s2 = (dx * dx + dz * dz) + dy * dy;
        m.fcom(R * R, s2);
        if (m.fsw & 0x100) { ret(0); return; }
        const double along = (dz * (double)m.rf(L + 0x90) + dy * (double)m.rf(L + 0x8c)) + dx * (double)m.rf(L + 0x88);
        m.fcom(-r, along);
        ret((m.fsw & 0x4100) ? 1 : 0);
        return;
    }
    ret(t == 2 ? 1 : 0);
}

// 0x518BF0  OcclusionBuffer::popVisible(out[3])  (thiscall, ret 4)
// The buffer keeps a binary min-heap of events (array at +0x14, count at +0x18,
// key: the float at +0x1C of each event). Pops events until one is visible and
// copies its three dwords at +0x10 to out; returns al = 1, or al = 0 when the
// heap runs out. An event with byte +0 set is an occluder span ([+8], [+0xC])
// of kind +4 in 0..2, which goes into the buffer (0x5189C0). Otherwise kinds
// 0..2 test the span against the sorted edge list (+0x30, count +0xB70): two
// binary searches; the span is covered when both ends fall in the same even
// gap. Kind 3 counts as covered. The flag byte +0xB74 picks whether covered
// or uncovered events are returned.
// The original compares with fld / fcomp / fnstsw; those leave the x87 stack
// as it was (the check compares its depth and top), so plain float compares
// stand in for them (a compare with a NaN sets C0 and C3: "not greater").
void occPopVisible(M& m) {
    const uint32_t self = m.ecx, esp0 = m.esp, out = m.r32(esp0 + 4);
    const uint32_t callerEbx = m.ebx, callerEbp = m.ebp, callerEsi = m.esi, callerEdi = m.edi;
    // sub esp, 8; push ebx, ebp, esi, edi
    m.w32(esp0 - 0xc, callerEbx); m.w32(esp0 - 0x10, callerEbp); m.w32(esp0 - 0x14, callerEsi); m.w32(esp0 - 0x18, callerEdi);
    auto key = [&](uint32_t e) { return m.rf(e + 0x1c); };
    auto leave = [&](uint32_t eax) {
        m.ebx = callerEbx; m.ebp = callerEbp; m.esi = callerEsi; m.edi = callerEdi;
        m.eax = eax; m.esp = esp0 + 8;
    };
    if (!m.r32(self + 0x18)) { leave(0); return; }
    for (;;) {
        const uint32_t e = m.r32(m.r32(self + 0x14));
        m.w32(esp0 - 0x18 + 0x10, e);   // (its local)
        const uint32_t n = m.r32(self + 0x18) - 1;
        m.w32(self + 0x18, n);
        if (n) {
            int32_t ecx = 1, ebx = 0;
            if ((int32_t)n > 1) {
                for (;;) {
                    const int32_t cnt = (int32_t)m.r32(self + 0x18);
                    const int32_t esi = ebx * 2 + 2;
                    const uint32_t h = m.r32(self + 0x14);
                    bool viaFirst = true;
                    if (esi < cnt) {
                        const uint32_t a = m.r32(h + (uint32_t)ecx * 4), b = m.r32(h + (uint32_t)esi * 4);
                        if (key(a) > key(b)) {   // the second child is the smaller
                            viaFirst = false;
                            if (!(key(m.r32(h + (uint32_t)cnt * 4)) > key(b))) break;
                            m.w32(h + (uint32_t)ebx * 4, b);
                            ebx = esi; ecx = esi * 2 + 1;
                        }
                    }
                    if (viaFirst) {
                        const uint32_t c = m.r32(h + (uint32_t)ecx * 4);
                        if (!(key(m.r32(h + (uint32_t)cnt * 4)) > key(c))) break;
                        m.w32(h + (uint32_t)ebx * 4, c);
                        ebx = ecx; ecx = ecx * 2 + 1;
                    }
                    if (!(ecx < (int32_t)m.r32(self + 0x18))) break;
                }
            }
            const uint32_t h = m.r32(self + 0x14);
            m.w32(h + (uint32_t)ebx * 4, m.r32(h + m.r32(self + 0x18) * 4));
            m.ebx = (uint32_t)ebx;
        }
        const int32_t kind = (int32_t)m.r32(e + 4);
        if (m.r8(e) != 0) {
            if (kind >= 0 && kind <= 2) {
                m.edi = self; m.esp = esp0 - 0x18;
                call(m, 0x5189c0, self, {m.r32(e + 8), m.r32(e + 0xc)});
            }
        } else {
            bool covered = false;
            if (kind >= 0) {
                if (kind <= 2) {
                    const int32_t cnt = (int32_t)m.r32(self + 0xb70);
                    if (cnt) {
                        const int32_t hi0 = cnt - 1;
                        m.w32(esp0 - 0x18 + 0x14, (uint32_t)hi0);   // (its local)
                        auto search = [&](float k) {
                            int32_t lo = 0, hi = hi0;
                            if (hi < 0) return lo;
                            while (lo <= hi) {
                                const int32_t s = (int32_t)((uint32_t)hi + (uint32_t)lo);
                                const int32_t mid = s / 2;
                                if (!(m.rf(self + 0x30 + (uint32_t)mid * 4) >= k)) lo = mid + 1;   // C0: below, or unordered
                                else hi = mid - 1;
                            }
                            return lo;
                        };
                        const int32_t a = search(m.rf(e + 8)), b = search(m.rf(e + 0xc));
                        covered = a != b || (a % 2) != 0;
                    }
                } else if (kind == 3) covered = true;
            }
            if ((m.r8(self + 0xb74) == 0) != covered) {
                m.w32(out, m.r32(e + 0x10)); m.w32(out + 4, m.r32(e + 0x14)); m.w32(out + 8, m.r32(e + 0x18));
                m.ecx = out; m.edx = m.r32(e + 0x14);
                leave((m.r32(e + 0x18) & 0xffffff00u) | 1u);
                return;
            }
        }
        if (!m.r32(self + 0x18)) { leave(0); return; }
    }
}

} // namespace

void h_lightTouches(x86::M& m) { x86::nativeEntry(m, 0x509110, lightTouches, "lightTouches"); }
void h_occPopVisible(x86::M& m) { x86::nativeEntry(m, 0x518bf0, occPopVisible, "occPopVisible"); }

} // namespace slrr
