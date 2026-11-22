// The renderer's walk over the scene tree that sorts objects into its draw
// queues.
#include "calls.h"
#include <cmath>
#include <cstring>

namespace slrr {
namespace {
using namespace native;

bool c0(double a, double b) { return a < b || std::isnan(a) || std::isnan(b); }
bool c3(double a, double b) { return a == b || std::isnan(a) || std::isnan(b); }

// an object's record for this renderer: the object keeps one per renderer
// (+0xD0 count, +0xD4 array), each starting with its renderer
uint32_t findRecord(M& m, uint32_t r, uint32_t o) {
    const uint32_t n = m.r32(o + 0xd0), arr = m.r32(o + 0xd4);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t e = m.r32(arr + 4 * i);
        if (m.r32(e) == r) return e;
    }
    return 0;
}
// a new record from the renderer's pool (+0x668), appended to the object's
uint32_t newRecord(M& m, uint32_t r, uint32_t o) {
    call(m, 0x5159f0, r + 0x668);
    const uint32_t rec = m.eax;
    if (rec) call(m, 0x515850, rec, {r, o});
    m.w32(rec + 0x1c, m.r32(rec + 0x1c) | 1);
    ccall(m, 0x54f580, {m.r32(o + 0xd4), m.r32(o + 0xd0) * 4 + 4});   // Engine_realloc
    m.w32(o + 0xd4, m.eax);
    m.w32(m.eax + 4 * m.r32(o + 0xd0), rec);
    m.w32(o + 0xd0, m.r32(o + 0xd0) + 1);
    m.w32(rec + 0x1c, m.r32(rec + 0x1c) & 0x0fffffffu);
    m.w32(rec + 0x18, 0);
    return rec;
}
void markQueued(M& m, uint32_t rec) { m.w32(rec + 0x1c, (m.r32(rec + 0x1c) & ~3u) | 4); }
// the sort key: how far below full detail the object is (0x5F08F0 - its
// detail +0x70), or the constant at 0x65C2D0 for an object with no volume
uint32_t sortKey(M& m, uint32_t o) {
    if (m.r32(o + 0x80) == 2) return m.r32(0x65c2d0);
    const float k = (float)((double)m.rf(0x5f08f0) - (double)m.rf(o + 0x70));
    uint32_t b; std::memcpy(&b, &k, 4); return b;
}
float asFloat(uint32_t b) { float f; std::memcpy(&f, &b, 4); return f; }

// 0x511940  int Renderer::collect(Object* o)  (thiscall, ret 4)
//
// Containers (+0x4C == 2) are skipped. The object's detail is updated
// (0x513CC0); one below the cut-off (0x65C33C) is handed to 0x511E60.
// Otherwise its record for this renderer is found or made, and:
//   - a mesh (type 1) whose current part (virtual +0xC(1.0)) is loaded goes
//     into the mesh queue (heap at 0x65C388, ordered by 0x515910);
//   - type 3 goes into the queue at 0x65C3E0, ordered by sort key;
//     both are binary heaps of 16-byte entries {key, -, object, record}
//     and the record is marked queued (+0x1C low bits 4);
//   - a mesh with nothing loaded either goes to 0x511E60 (+0x54 bit 6) or,
//     when it refreshes (+0x54 bit 8) and has no handle yet (record +0x1C
//     bit 31), gets a 0x20-byte handle object (vtable 0x5F3048) registered
//     with the renderer's tables at +0x6D40.
// Everything not queued is placed (0x419860) and its children collected
// in turn; the answer is 1 when all of them were (and for a record already
// handled), else 0, the record then marked queued.
void rendererCollect(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp, o = m.r32(esp0 + 4);
    const uint32_t B = esp0 - 0x3c;      // esp after sub esp, 0x2c and four pushes
    auto ret = [&](uint32_t v) { m.eax = v; m.esp = esp0 + 8; };
    m.w32(B + 0x18, r);
    if (m.r32(o + 0x4c) == 2) { ret(0); return; }
    m.esp = B;
    call(m, 0x513cc0, r, {o, 0});
    if (c0(m.rf(o + 0x6c), m.rf(0x65c33c))) { call(m, 0x511e60, r, {o}); ret(0); return; }
    uint32_t rec = findRecord(m, r, o);
    const uint32_t type = m.r32(o + 0x4c);
    bool place = true;
    if (type == 3) {
        if (!rec) rec = newRecord(m, r, o);
        const uint32_t f = m.r32(rec + 0x1c);
        if (f & 0xb0000000u) { ret(1); return; }
        m.w32(rec + 0x1c, (f & ~3u) | 4);
        const uint32_t key = sortKey(m, o);
        m.w32(B + 0x2c, key);
        call(m, 0x515b80, 0x65c3e0);
        uint32_t i = m.eax;
        while (i) {
            const uint32_t base = m.r32(0x65c3e0), p = (uint32_t)(((int32_t)i - 1) / 2), e = base + p * 16;
            if (c0(m.rf(e), asFloat(key)) || c3(m.rf(e), asFloat(key))) break;
            for (int k = 0; k < 16; k += 4) m.w32(base + i * 16 + k, m.r32(e + k));
            i = p;
        }
        const uint32_t at = m.r32(0x65c3e0) + i * 16;
        m.w32(at, key); m.w32(at + 4, m.r32(B + 0x30)); m.w32(at + 8, o); m.w32(at + 0xc, rec);
        ret(0); return;
    }
    if (type == 1) {
        vcall(m, o, 0xc, &M::edx, {0x3f800000u});
        if (m.r32(m.eax + 0x30)) {
            if (!rec) rec = newRecord(m, r, o);
            const uint32_t f = m.r32(rec + 0x1c);
            if (f & 0x40000000u) { ret(1); return; }
            m.w32(rec + 0x1c, (f & ~3u) | 4);
            m.w32(B + 0x24, o); m.w32(B + 0x28, rec);
            m.w32(B + 0x1c, sortKey(m, o));
            call(m, 0x515b80, 0x65c388);
            uint32_t i = m.eax;
            while (i) {
                const uint32_t p = (uint32_t)(((int32_t)i - 1) / 2);
                call(m, 0x515910, m.r32(0x65c388) + p * 16, {B + 0x1c});   // does the parent come after it?
                if (!m.eax) break;
                const uint32_t base = m.r32(0x65c388);
                for (int k = 0; k < 16; k += 4) m.w32(base + i * 16 + k, m.r32(base + p * 16 + k));
                i = p;
            }
            const uint32_t at = m.r32(0x65c388) + i * 16;
            for (int k = 0; k < 16; k += 4) m.w32(at + k, m.r32(B + 0x1c + k));
            ret(0); return;
        }
        if (m.r32(o + 0x54) & 0x40) { call(m, 0x511e60, r, {o}); ret(1); return; }
        if (!rec) rec = newRecord(m, r, o);
        if ((m.r32(o + 0x54) & 0x100) && !(m.r32(rec + 0x1c) & 0x80000000u)) {
            markQueued(m, rec);
            const uint32_t h = B + 0x2c;             // a handle to the object, on the stack
            m.w32(h, 0); m.w32(h + 4, 0); m.w32(h + 8, 0); m.w32(h + 0xc, 0);
            if (o) {
                call(m, 0x4290f0, o + 0x44, {h});
                m.w32(h + 8, m.r32(o + 0x50));
            }
            ccall(m, 0x54f560, {0x20});              // Engine_malloc
            uint32_t obj = m.eax;
            if (obj) {
                call(m, 0x5157e0, obj);
                call(m, 0x428fc0, obj + 0x10);       // Engine_ResHandleSlot_clear
                m.w32(obj, 0x5f3048);
                call(m, 0x429060, obj + 0x10, {m.r32(h + 0xc)});   // ResHandle_Rebind
            } else obj = 0;
            m.w32(rec + 0x1c, (m.r32(rec + 0x1c) & 0x0fffffffu) | 0x80000000u);
            const uint32_t tabs = r + 0x6d40, slot = esp0 + 4;
            m.w32(rec + 0x18, obj);
            m.w32(slot, obj);
            call(m, 0x515930, tabs, {slot});
            const uint32_t id = m.eax;
            m.w32(B + 0x10, obj); m.w32(B + 0x14, id);
            m.w32(B + 0x20, obj); m.w32(B + 0x1c, id);
            call(m, 0x50d350, tabs + 0xc, {B + 0x10, B + 0x1c});
            call(m, 0x50d350, tabs + 0xf8, {B + 0x14, B + 0x1c});
            call(m, 0x515800, m.r32(slot), {tabs, obj});
            call(m, 0x45e520, h);                    // ResHandle_dtor_unlink
        }
    }
    (void)place;
    // place the object and collect its children
    m.w32(rec + 0x1c, (m.r32(rec + 0x1c) & ~6u) | 1);
    m.w32(rec + 0x14, m.r32(o + 0x54));
    call(m, 0x419860, o, {0x80000000u, 0x3f800000u, 0, 0x41200000u});
    if (!m.eax) { markQueued(m, rec); ret(0); return; }
    const uint32_t head = m.r32(o + 0x20);
    uint32_t c = m.r32(head + 4) ? head : 0;
    m.w32(esp0 + 4, 0);
    if (!c) { ret(1); return; }
    uint32_t total = 0, count = 0;
    for (;;) {
        call(m, 0x511940, r, {c});
        count++;
        m.w32(esp0 + 4, count);
        c = m.r32(c + 4);
        total += m.eax;
        if (!c || !m.r32(c + 4)) break;
    }
    if (count == total) { ret(1); return; }
    markQueued(m, rec);
    ret(0);
}
} // namespace

void h_rendererCollect(x86::M& m) { x86::nativeEntry(m, 0x511940, rendererCollect, "rendererCollect"); }

} // namespace slrr
