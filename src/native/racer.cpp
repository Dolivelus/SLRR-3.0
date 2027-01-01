// The racers' drivers (the "native bot" of sl.rpk), made aware of their own size and of what is around them.
//
// The engine's driver stays: 0x433BE0 follows the road or the racing line and passes the rival, 0x432070
// steers to a point around what its sensor (a sphere ahead of the car, "bot_trigger") has in it, 0x431990
// turns an angle and a speed into pedals. Three things were missing in it:
//   - every car was 2.8 m wide to its driver (+0x2594 = 1.4 m to each side, a constant);
//   - others were taken to stand still: 0x58BAC0 is given their place now, and a speed of 0;
//   - it only ever steered: nothing in the way made it slow down.
// Not finished: only with SLRR_RACER=new. SLRR_RACER_LOG=1: what each one did, 2: every decision.
#include "calls.h"
#include "../x86host.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
namespace slrr {
namespace {
using namespace native;
using x86::M;

int logLevel() { static const int l = std::getenv("SLRR_RACER_LOG") ? std::atoi(std::getenv("SLRR_RACER_LOG")) : 0; return l; }
bool engineOnly() { static const bool e = !std::getenv("SLRR_RACER") || std::strcmp(std::getenv("SLRR_RACER"), "new"); return e; }   // (until it is done)

uint32_t topOf(M& m, uint32_t b) { for (int k = 0; k < 12 && (m.r32(b + 0x58) & 4) && m.r32(b + 0x20); ++k) b = m.r32(b + 0x20); return b; }
uint32_t state(M& m, uint32_t b) { return b + 0x64 + m.r32(b + 0x20c) * 212; }          // +0 place, +0xC speed, +0x40 axes
uint32_t carRef(M& m, uint32_t brain) { return brain + (0x231 + m.r32(brain + 0x2424)) * 16; }

// the body at the top of what a handle of the scripts stands for
uint32_t bodyOfThing(M& m, uint32_t ref) {
    const uint32_t save = m.esp;
    m.esp -= 32;
    const uint32_t out = m.esp;
    for (int i = 0; i < 4; ++i) m.w32(out + 4 * i, 0);
    native::call(m, 0x426470, 0x636338, {ref, 1, out});
    uint32_t b = 0;
    if (m.r32(out + 0xc)) {
        native::call(m, 0x48aea0, out);
        if (m.eax) b = m.r32(m.eax + 0x84);
        native::call(m, 0x45e520, out);
    }
    m.esp = save;
    return b ? topOf(m, b) : 0;
}
// half the width (x) and half the length (z) of a body's shape, as the engine's sensor reads them
bool halves(M& m, uint32_t body, float& w, float& l) {
    const uint32_t s = m.r32(m.r32(body + 0x5c) + 0x78);
    if (!s) return false;
    switch (m.r32(s + 8)) {
    case 1: w = l = m.rf(s + 0xc); return true;
    case 5: w = m.rf(s + 0x9c); l = m.rf(s + 0xa4); return true;
    case 6: w = m.rf(s + 0x14); l = m.rf(s + 0x1c); return true;
    }
    return false;
}

struct Mind {
    uint32_t frame = 0, car = 0;
    float w = 0.95f, l = 2.2f;                     // half its width and length
    bool aimed = false; float cap = 0;
    // for the log
    float vx = 0, vz = 0, blow = 0, way = 0, stuck = 0, time = 0, braked = 0; int ticks = 0, hits = 0; uint32_t last = 0;
};
std::unordered_map<uint32_t, Mind> gMinds;
Mind* gNow = nullptr;                              // the one that is looking for its way
uint32_t gState = 0;

void measure(M& m, uint32_t brain, Mind& d) {
    const uint32_t car = m.r32(carRef(m, brain) + 8), frame = m.r32(0x6200a4);
    if (!car || (car == d.car && frame - d.frame < 600)) return;
    const bool first = car != d.car;
    d.car = car; d.frame = frame;
    const uint32_t b = bodyOfThing(m, carRef(m, brain));
    float w = 0, l = 0;
    if (!b || !halves(m, b, w, l)) { if (first && logLevel()) std::fprintf(stderr, "[racer] %x: body %x has no size (shape kind %d)\n", brain, b, b ? (int)m.r32(m.r32(m.r32(b + 0x5c) + 0x78) + 8) : -1); return; }
    if (w > l) std::swap(w, l);
    d.w = std::min(std::max(w, 0.6f), 1.6f); d.l = std::min(std::max(l, 1.2f), 6.f);
    if (first && logLevel()) std::fprintf(stderr, "[racer] %x drives a car %.2f m wide and %.2f m long\n", brain, 2 * w, 2 * l);
    m.wf(brain + 0x2594, d.w + 0.3f);
}

// the fastest it may go and still not run into what is ahead
float mayGo(M& m, uint32_t brain, uint32_t st, const Mind& d, float speed) {
    const float px = m.rf(st + 4), py = m.rf(st + 8), pz = m.rf(st + 0xc), v = m.rf(st + 0xa4);
    float ux[2] = {m.rf(st + 0x10), m.rf(brain + 0x269c)}, uz[2] = {m.rf(st + 0x18), m.rf(brain + 0x26a0)};
    const int mode = (int)m.r32(brain + 0x259c);
    const uint32_t prey = mode == 4 ? m.r32(brain + 0x25a8) : 0;             // who it was told to follow or stop
    const float slow = 7;                                                    // m/s2 it counts on
    float cap = speed;
    for (int way = 0; way < 2; ++way) {                                      // where it slides to now, and where it wants to go
        const float n = std::hypot(ux[way], uz[way]);
        if (n < 1e-3f) continue;
        const float x = ux[way] / n, z = uz[way] / n, reach = way == 0 ? v * 0.7f : v * v / (2 * slow) + 15;
        if (way == 0 && v < 3) continue;
        for (uint32_t node = m.r32(brain + 0x26b4), k = 0; node && k < 400 && m.r32(node + 4); node = m.r32(node + 4), ++k) {
            const uint32_t b = m.r32(node + 0xc), kind = m.r32(node + 0x14);
            if (!b || (kind != 1 && kind != 2)) continue;
            const uint32_t s = state(m, b), top = topOf(m, b);
            if (prey && m.r32(top + 0x40) == prey) continue;
            const float vx = kind == 2 ? m.rf(s + 0xc) : 0, vz = kind == 2 ? m.rf(s + 0x14) : 0, along = vx * x + vz * z;
            for (uint32_t c = m.r32(node + 0x18), j = 0; c && j < 64; c = m.r32(c), ++j) {
                float ox = m.rf(c + 4), oy = m.rf(c + 8), oz = m.rf(c + 0xc);
                if (kind == 2) {
                    const float lx = ox, ly = oy, lz = oz;
                    ox = m.rf(s) + lx * m.rf(s + 0x40) + ly * m.rf(s + 0x44) + lz * m.rf(s + 0x48);
                    oy = m.rf(s + 4) + lx * m.rf(s + 0x50) + ly * m.rf(s + 0x54) + lz * m.rf(s + 0x58);
                    oz = m.rf(s + 8) + lx * m.rf(s + 0x60) + ly * m.rf(s + 0x64) + lz * m.rf(s + 0x68);
                }
                if (std::fabs(oy - py) > m.rf(c + 0x3c) + 1.5f) continue;
                const float r = m.rf(c + 0x38), dx = ox - px, dz = oz - pz;
                const float ahead = dx * x + dz * z, side = std::fabs(dx * z - dz * x), wide = d.w + r;
                if (ahead < d.l || side > wide) continue;
                const float gap = ahead - std::sqrt(wide * wide - side * side) - d.l + d.w;
                if (gap > reach) continue;
                cap = std::min(cap, std::max(along, 0.f) + std::sqrt(2 * slow * std::max(gap - 0.5f, 0.f)) );
            }
        }
    }
    return std::max(cap, std::min(speed, 2.f));
}

// what it did: how far, how often and how hard it ran into something (a change of speed tyres cannot make)
void note(M& m, uint32_t brain, uint32_t st, Mind& s, float asked, float given) {
    const uint32_t frame = m.r32(0x6200a4);
    const float v = m.rf(st + 0xa4), dt = std::max(m.rf(st + 0xa8), 1e-3f), vx = v * m.rf(st + 0x10), vz = v * m.rf(st + 0x18);
    const int mode = (int)m.r32(brain + 0x259c);
    if (s.last && frame - s.last <= 20) {
        const float d = std::hypot(vx - s.vx, vz - s.vz);
        if (d > 25 * dt + 0.5f) { ++s.hits; s.blow += d; std::fprintf(stderr, "[racer] %x hit: %.1f m/s in one step at %.1f %.1f, %.0f km/h, mode %d\n", brain, d, m.rf(st + 4), m.rf(st + 0xc), v * 3.6f, mode); }
        s.time += dt; s.way += v * dt; if (v < 1.5f && mode != 1 && mode != 0 && mode != 8) s.stuck += dt;
        if (given < asked && given < v) s.braked += dt;
        if (++s.ticks % 100 == 0) std::fprintf(stderr, "[racer] %x mode %d: %.0f s, %.0f m, %d hits, %.1f m/s lost in them, stood %.0f s, braked for others %.1f s; now %.0f km/h, %.0f ms and %u frames since the last look\n",
            brain, mode, s.time, s.way, s.hits, s.blow, s.stuck, s.braked, v * 3.6f, dt * 1000, frame - s.last);
        if (logLevel() > 1) std::fprintf(stderr, "[racer] %x at %.1f %.1f %.0f km/h asked %.0f may %.0f\n", brain, m.rf(st + 4), m.rf(st + 0xc), v * 3.6f, asked * 3.6f, given * 3.6f);
    }
    s.vx = vx; s.vz = vz; s.last = frame;
}

// 0x432070 (driver, state, x, z, dx, dz, speed there, top speed): steers to a point
void passRacerAim(M& m) {
    const uint32_t brain = m.ecx, st = m.r32(m.esp + 4);
    Mind& d = gMinds[brain];
    if (!engineOnly()) measure(m, brain, d);
    m.ecx = brain;
    gNow = engineOnly() ? nullptr : &d; gState = st; d.aimed = true;
    x86::translated(0x432070)(m);
    gNow = nullptr; d.aimed = false;
}
// 0x58BAC0 (solver, x, z, vx, vz, r): something in the way. A car is put where it will be when the two meet.
void passRacerSees(M& m) {
    // what stands still has its place in the list; what moves has it relative to its body, whose axes the caller holds
    if (gNow && (m.r32(m.esp + 4) != m.r32(m.esi + 4) || m.r32(m.esp + 8) != m.r32(m.esi + 0xc))) {
        const uint32_t s = m.edi - 0x40;                                     // (the caller has the axes of its state)
        const float px = m.rf(gState + 4), pz = m.rf(gState + 0xc), v = m.rf(gState + 0xa4);
        const float vx = m.rf(s + 0xc), vz = m.rf(s + 0x14), x = m.rf(m.esp + 4), z = m.rf(m.esp + 8);
        const float dx = x - px, dz = z - pz, away = std::hypot(dx, dz);
        if (away > 1 && std::hypot(vx, vz) > 1) {
            const float closing = ((v * m.rf(gState + 0x10) - vx) * dx + (v * m.rf(gState + 0x18) - vz) * dz) / away;
            const float t = std::min(away / std::max(closing, 4.f), 1.5f);
            m.wf(m.esp + 4, x + vx * t); m.wf(m.esp + 8, z + vz * t);
        }
    }
    x86::translated(0x58bac0)(m);
}
// 0x431990 (driver, state, angle, speed): the pedals and the wheel
void passRacerPedals(M& m) {
    const uint32_t brain = m.ecx, st = m.r32(m.esp + 4);
    Mind& d = gMinds[brain];
    const float asked = m.rf(m.esp + 12);
    float given = asked;
    if (!engineOnly() && d.aimed) { given = mayGo(m, brain, st, d, asked); m.wf(m.esp + 12, given); }
    if (logLevel()) note(m, brain, st, d, asked, given);
    m.ecx = brain;
    x86::translated(0x431990)(m);
}
} // namespace
void h_passRacerAim(x86::M& m) { x86::nativeEntry(m, 0x432070, passRacerAim, "passRacerAim"); }
void h_passRacerSees(x86::M& m) { x86::nativeEntry(m, 0x58bac0, passRacerSees, "passRacerSees"); }
void h_passRacerPedals(x86::M& m) { x86::nativeEntry(m, 0x431990, passRacerPedals, "passRacerPedals"); }
} // namespace slrr
