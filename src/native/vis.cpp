// The renderer's visibility pass: an angular occlusion sweep over the city's
// blocks (0x5121B0 and the functions it calls on the occlusion buffer at
// [0x65C428]). Hand-written from the translation, register for register where
// a caller can see it.
#include "calls.h"

namespace slrr {
namespace {
using namespace native;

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

void h_occPopVisible(x86::M& m) { x86::nativeEntry(m, 0x518bf0, occPopVisible, "occPopVisible"); }

} // namespace slrr
