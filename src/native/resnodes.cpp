// Resource nodes (the scene's streaming tree) and the engine's timers.
// Names in the comments are those of the IDA database (tools/ida/).
#include "calls.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace slrr {
namespace {
using namespace native;

// x87 condition bits as the original tests them: C0 (below or unordered),
// C3 (equal or unordered)
bool c0(double a, double b) { return a < b || std::isnan(a) || std::isnan(b); }
bool c3(double a, double b) { return a == b || std::isnan(a) || std::isnan(b); }

// the spatial test both loops of 0x498B10 make: 0xE when either node's
// volume state (+0x80) is 2, else the volume test of `x`'s volume against
// `s`'s centre (+0x84) and size (+0x90): by value (state 0, 0x54B850) or
// by reference (state 1, 0x54BA20); bit 8 of the answer means inside
uint32_t spatialTest(M& m, uint32_t x, uint32_t s) {
    if (m.r32(x + 0x80) == 2) return 0xe;
    const uint32_t st = m.r32(s + 0x80);
    if (st == 2) return 0xe;
    if (st == 0) { call(m, 0x54b850, x + 0x80, {s + 0x84, m.r32(s + 0x90)}); return m.eax; }
    if (st == 1) { call(m, 0x54ba20, x + 0x80, {s + 0x84, s + 0x90}); return m.eax; }
    return 0;
}

// 0x498B10  bool ResNode_drainSpatial(ResNode* s)  (cdecl)
//
// Moves a node to where it belongs in the tree. First up: from its parent
// (+0x14) towards the root while the ancestor still has a parent, is not
// locked (+0x54 & 0x30) and does not contain the node. If that ancestor is
// in another group (+0x50), the node is unlinked and hung under it, and a
// handle to it (a 16-byte record on the stack) is registered with the
// ancestor's type-53 manager. Then down: among the new parent's children
// (list at +0x18) the first that is in another group, unlocked (+0x54 &
// 0x20), streamable (+0x64 & 1), a container (+0x4C == 1) whose current
// detail part (virtual +0xC(1.0)) has nothing loaded (+0x30), and that
// contains the node, becomes its parent (sibling list +0x30..+0x38). A node
// that moved gets a fresh local id unless its group is 0xFFFF.
void resNodeDrainSpatial(M& m) {
    const uint32_t esp0 = m.esp, s = m.r32(esp0 + 4);
    if (m.r32(s + 0x80) == 2) { m.eax = 0; m.esp = esp0 + 4; return; }
    m.esp = esp0 - 0x20;                 // sub esp, 0x14; push esi, ebp, edi
    uint32_t moved = 0;
    uint32_t x = m.r32(s + 0x14);
    if (x) {
        for (;;) {
            const uint32_t up = m.r32(x + 0x14);
            if (!up || (m.r32(x + 0x54) & 0x30)) break;
            if (spatialTest(m, x, s) & 8) break;
            x = up;
        }
    }
    if (m.r32(x + 0x50) != m.r32(m.r32(s + 0x14) + 0x50)) {
        m.w32(s + 0x14, 0);
        call(m, 0x4a5d00, s);                    // unlink from the old parent
        m.w32(s + 0x14, x);
        call(m, 0x4a5d20, x + 0x18, {s});        // into the ancestor's children
        moved = 1;
        const uint32_t h = esp0 - 0x10;
        m.w32(h, 0); m.w32(h + 4, 0); m.w32(h + 8, 0); m.w32(h + 0xc, 0);
        if (s) {
            call(m, 0x4290f0, s + 0x44, {h});
            m.w32(h + 8, m.r32(s + 0x50));
        }
        call(m, 0x48ae40, x + 0xc0);             // GameRef_type53Mgr_fromInnerC0
        if (m.eax) call(m, 0x4b3ee0, m.eax, {h, 0});   // Type53_ensureHandleSlot
        call(m, 0x45e520, h);                    // ResHandle_dtor_unlink
    }
    const uint32_t kids = m.r32(s + 0x14) + 0x18;
    call(m, 0x429390, kids);                     // empty?
    uint32_t e = m.eax ? 0 : m.r32(kids + 8);
    while (e) {
        if (m.r32(e + 0x50) != m.r32(s + 0x50) && !(m.r32(e + 0x54) & 0x20) && (m.r32(e + 0x64) & 1)
            && m.r32(e + 0x4c) == 1) {
            vcall(m, e, 0xc, &M::eax, {0x3f800000u});
            if ((!m.eax || !m.r32(m.eax + 0x30)) && (spatialTest(m, e, s) & 8)) {
                const uint32_t nx = m.r32(s + 8);
                m.w32(s + 0x14, 0);
                if (nx) {
                    const uint32_t pv = m.r32(s + 4);
                    if (pv) { m.w32(pv + 8, nx); m.w32(nx + 4, pv); }
                }
                m.w32(s + 4, 0); m.w32(s + 8, 0);
                m.w32(s + 0x14, e);
                const uint32_t tail = m.r32(e + 0x38);
                m.w32(tail + 4, s);
                m.w32(s + 4, e + 0x30);
                m.w32(s + 8, tail);
                m.w32(e + 0x38, s);
                moved = 1;
                break;
            }
        }
        e = m.r32(e + 4);
        if (!e || !m.r32(e + 4)) e = 0;
    }
    if (moved && (m.r32(s + 0x50) & 0xffff0000u) != 0xffff0000u) {
        call(m, 0x536ed0, m.r32(0x618d48));      // ResourceEngine_AllocLocalRid
        call(m, 0x5447b0, s, {m.eax});
    }
    m.eax = moved;
    m.esp = esp0 + 4;
}

// 0x427160  void Engine_TickTimers()  (thiscall)
//
// Walks the timer list (+0x94). A timer with no target (+0x14) is
// destroyed (virtual 0(1)) and the count (+0xD8) drops. A due timer (its
// time +0x1C not after the world clock, *[0x617650]) queues its event
// (0x4265C0 on the queue at 0x636338: target record +0xC, type +0x24 &
// 0x0FFFFFFF, +0x28, +0x2C); a one-shot (type bit 31) is then destroyed,
// otherwise it is due again after its period (+0x20).
// SLRR_TIMER_STATS=1: the list's length, due and destroyed timers, every 600 ticks
struct TimerStats { uint64_t ticks = 0, seen = 0, due = 0, killed = 0; };
TimerStats gTimerStats;
const bool gTimerStatsOn = std::getenv("SLRR_TIMER_STATS") != nullptr;
void engineTickTimers(M& m) {
    const uint32_t eng = m.ecx, esp0 = m.esp;
    if (gTimerStatsOn && ++gTimerStats.ticks % 600 == 0) {
        TimerStats& st = gTimerStats;
        std::fprintf(stderr, "[timers] per tick: %.1f timers, %.2f due, %.2f destroyed (count %u)\n", st.seen / 600.0, st.due / 600.0, st.killed / 600.0, m.r32(eng + 0xd8));
        st.seen = st.due = st.killed = 0;
    }
    m.esp = esp0 - 0xc;                  // push ebx, esi, edi
    uint32_t t = m.r32(eng + 0x94);
    m.eax = m.r32(t + 4);
    if (!m.eax || !t) { m.esp = esp0 + 4; return; }
    // Thousands of timers in Valo City (one-shots due seconds later), a handful due a tick: the
    // compare is done here in floats (x87 compares the same two floats, widened), and the x87
    // sequence the original runs (push, compare, pop, status word into ax) is made only for the
    // last compare before a call or the end, the one whose register, condition codes and ax are
    // still there afterwards (each compare writes the same register below the top).
    uint32_t pending = 0, pendingTarget = 0;
    auto flush = [&] {
        if (!pending) return;
        m.eax = pendingTarget;
        m.fpush((double)m.rf(pending + 0x1c)); m.fcom(m.ST(0), (double)m.rf(m.r32(0x617650))); m.fpop();
        fnstsw(m);
        pending = 0;
    };
    // The walk is a chain of loads each waiting on the last (about one cache miss a timer): the
    // timers the last tick saw, in its order, are fetched ahead of where this walk is. Only the
    // cache sees that list; the walk itself follows the engine's pointers.
    struct Seen { uint32_t eng = 0; std::vector<uint32_t> list; };
    static Seen lists[4];
    static std::vector<uint32_t> now;
    Seen* sl = &lists[0];
    for (Seen& e : lists) if (e.eng == eng) { sl = &e; break; } else if (!e.eng) { e.eng = eng; sl = &e; break; }
    std::vector<uint32_t>& seen = sl->list;
    now.clear();
    size_t at = 0;
    const uint8_t* const mem = m.mem;
    for (size_t k = 0; k < 16 && k < seen.size(); ++k) { __builtin_prefetch(mem + seen[k]); __builtin_prefetch(mem + seen[k] + 0x20); }
    for (;;) {
        if (at + 16 < seen.size()) { __builtin_prefetch(mem + seen[at + 16]); __builtin_prefetch(mem + seen[at + 16] + 0x20); }
        ++at;
        now.push_back(t);
        const uint32_t nx = m.r32(t + 4);
        const uint32_t next = (nx && m.r32(nx + 4)) ? nx : 0;
        bool kill = false;
        if (gTimerStatsOn) gTimerStats.seen++;
        const uint32_t target = m.r32(t + 0x14);
        if (!target) kill = true;
        else {
            pending = t; pendingTarget = target;
            const float when = m.rf(t + 0x1c), now = m.rf(m.r32(0x617650));
            if (!(when > now)) {   // C0 or C3: before or at the clock, or unordered
                flush();
                if (gTimerStatsOn) gTimerStats.due++;
                call(m, 0x4265c0, 0x636338, {t + 0xc, 0, m.r32(t + 0x24) & 0x0fffffffu, m.r32(t + 0x28), m.r32(t + 0x2c)});
                if (m.r32(t + 0x24) & 0x80000000u) kill = true;
                else m.wf(t + 0x1c, (float)((double)m.rf(t + 0x20) + (double)m.rf(t + 0x1c)));
            }
        }
        if (kill) {
            flush();
            if (gTimerStatsOn) gTimerStats.killed++;
            vcall(m, t, 0, &M::eax, {1});
            m.w32(eng + 0xd8, m.r32(eng + 0xd8) - 1);
        }
        if (!next) break;
        t = next;
    }
    flush();
    seen.swap(now);
    m.esp = esp0 + 4;
}

// 0x4988A0  void ResNode_unionChildAabb(ResNode* s)  (cdecl)
//
// The box around the node's children (list at +0x20, next +4) that are
// boxes (+0x4C == 2) with a volume (+0x80 != 2): centre +0x84, half
// extents +0x90. With at least one, the node's own volume becomes that box
// (+0x80 = 1).
void resNodeUnionChildAabb(M& m) {
    const uint32_t esp0 = m.esp, s = m.r32(esp0 + 4);
    const uint32_t head = m.r32(s + 0x20);
    m.eax = head;
    uint32_t c = m.r32(head + 4) ? head : 0;
    bool none = true;
    float mn[3] = {0, 0, 0}, mx[3] = {0, 0, 0};
    while (c) {
        const uint32_t ty = m.r32(c + 0x4c);
        m.eax = ty - 2;
        if (ty == 2 && m.r32(c + 0x80) != 2) {
            double C[3], H[3];
            for (int i = 0; i < 3; i++) { C[i] = m.rf(c + 0x84 + 4 * i); H[i] = m.rf(c + 0x90 + 4 * i); }
            m.eax = m.r32(c + 0x98);
            if (none) {
                for (int i = 0; i < 3; i++) { mn[i] = (float)(C[i] - H[i]); mx[i] = (float)(H[i] + C[i]); }
                none = false;
            } else {
                for (int i = 0; i < 3; i++) {
                    const double v = C[i] - H[i];
                    m.fpush(v); m.fcom(m.ST(0), (double)mn[i]); fnstsw(m); m.fpop();
                    if (m.eax & 0x100) mn[i] = (float)v;
                    const double w = H[i] + C[i];
                    m.fpush(w); m.fcom(m.ST(0), (double)mx[i]); fnstsw(m); m.fpop();
                    if (!(m.eax & 0x4100)) mx[i] = (float)w;
                }
            }
        }
        c = m.r32(c + 4);
        if (c) { m.eax = m.r32(c + 4); if (!m.eax) c = 0; }
    }
    if (!none) {
        m.w32(s + 0x80, 1);
        const double K = m.rf(0x5f09d0);    // 0.5
        const double dx = (double)mx[0] - mn[0];
        const float dy = (float)((double)mx[1] - mn[1]), dz = (float)((double)mx[2] - mn[2]);
        const float hx = (float)(dx * K), hy = (float)((double)dy * K), hz = (float)((double)dz * K);
        m.wf(s + 0x84, (float)((double)mn[0] + hx));
        m.wf(s + 0x88, (float)((double)mn[1] + hy));
        m.wf(s + 0x8c, (float)((double)mn[2] + hz));
        m.wf(s + 0x90, hx); m.wf(s + 0x94, hy); m.wf(s + 0x98, hz);
        m.eax = s + 0x90;
    }
    m.esp = esp0 + 4;
}

// 0x5447D0  int ResHandle_PrepareLod(uint32_t flags, float a, float b)
// (thiscall, ret 0xC)
//
// Decides whether a node's level of detail needs loading. Unless flags bit
// 30: a streamable node (+0x64 bit 0) whose wanted detail (+0x68) is below
// both its current one (+0x6C) and the floor at 0x5F08F0, or any
// non-streamable node, is queued for loading (0x537240) unless it is
// pinned (+0x64 bit 28) or, for nodes that only load at rest (+0x54 bit
// 25), a or b is not 0. Unless flags bit 29, a node that refreshes (+0x54
// bit 8) is offered to the resource manager (0x537790). Nodes of a type
// with levels (table 0x619DC0 by +0x4C) whose wanted and current detail
// differ ask their range (virtual +4, +8) and queue a load when the wanted
// detail is 0 or below the current one, or above it and inside the range.
// Returns 0x80000001 for a node that does not stream; otherwise touches it
// (0x537D10, unless flags bit 30 or it is already the current one,
// [0x6200A4]) and returns 0.
void resHandlePrepareLod(M& m) {
    const uint32_t o = m.ecx, esp0 = m.esp;
    const uint32_t a1 = m.r32(esp0 + 4), a2 = m.r32(esp0 + 8), a3 = m.r32(esp0 + 0xc);
    const double fa = m.rf(esp0 + 8), fb = m.rf(esp0 + 0xc);
    m.esp = esp0 - 0x18;                 // sub esp, 8; push ebx, ebp, esi, edi
    const uint32_t f40 = a1 & 0x40000000u;
    const double zero = m.rf(0x5e73cc);
    auto atRestOk = [&] { return !(m.r32(o + 0x54) & 0x2000000u) || (c3(fa, zero) && c3(fb, zero)); };
    auto enqueue = [&](uint32_t x) { call(m, 0x537240, m.r32(0x618d48), {o, x, a2, a3}); };
    if (!f40) {
        const uint32_t c = m.r32(o + 0x64);
        bool go = true;
        if (c & 1) {
            const double cur = m.rf(o + 0x6c), floor = m.rf(0x5f08f0);
            go = c0(m.rf(o + 0x68), c0(cur, floor) ? cur : floor);
        }
        if (go && !(c & 0x10000000u)) {
            const uint32_t x = m.r32(o + 0x6c);
            if (atRestOk()) enqueue(x);
        }
    }
    if (!(a1 & 0x20000000u) && (m.r32(o + 0x54) & 0x100)) {
        const float f = (float)(double)m.rf(o + 0x6c);   // fld/fstp
        uint32_t bits; std::memcpy(&bits, &f, 4);
        call(m, 0x537790, m.r32(0x618d48), {o, bits, a2, a3});
    }
    if (m.r32(0x619dc0 + 4 * m.r32(o + 0x4c))) {
        const double want = m.rf(o + 0x68);
        if (!c3(want, m.rf(o + 0x6c))) {
            vcall(m, o, 4, &M::eax);
            const double hi = (float)m.ST(0); m.fpop();
            vcall(m, o, 8, &M::edx);
            m.fpop();
            bool load;
            if (c3(want, zero) || c0(want, m.rf(o + 0x6c))) load = true;
            else {
                const double cur = m.rf(o + 0x6c);
                load = !c3(cur, zero) && !(c0(hi, cur) || c3(hi, cur)) && !c3(hi, zero);
            }
            if (load) {
                const uint32_t x = m.r32(o + 0x6c);
                if (!(m.r32(o + 0x64) & 0x10000000u) && atRestOk()) enqueue(x);
            }
        }
    }
    if (!(m.r32(o + 0x64) & 1)) m.eax = 0x80000001u;
    else {
        if (!f40 && m.r32(o + 0x74) != m.r32(0x6200a4)) call(m, 0x537d10, m.r32(0x618d48), {o});
        m.eax = 0;
    }
    m.esp = esp0 + 0x10;
}
} // namespace

void h_resNodeDrainSpatial(x86::M& m) { x86::nativeEntry(m, 0x498b10, resNodeDrainSpatial, "resNodeDrainSpatial"); }
void h_engineTickTimers(x86::M& m) { x86::nativeEntry(m, 0x427160, engineTickTimers, "engineTickTimers"); }
void h_resNodeUnionChildAabb(x86::M& m) { x86::nativeEntry(m, 0x4988a0, resNodeUnionChildAabb, "resNodeUnionChildAabb"); }
void h_resHandlePrepareLod(x86::M& m) { x86::nativeEntry(m, 0x5447d0, resHandlePrepareLod, "resHandlePrepareLod"); }

} // namespace slrr
