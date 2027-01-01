// The racers' drivers (the "native bot" of sl.rpk), made aware of their own size and of what is around them.
//
// The engine's driver stays, and drives while his line is free: 0x433BE0 follows the road or the racing line
// and passes the rival, 0x432070 steers to a point around what its sensor (a sphere ahead of the car,
// "bot_trigger") has in it, 0x431990 turns an angle and a speed into pedals. What was wrong with it:
//   - every car was 2.8 m wide to its driver (+0x2594 = 1.4 m to each side, a constant);
//   - others were taken to stand still: 0x58BAC0 is given their place now, and a speed of 0;
//   - it only ever steered: nothing in the way made it slow down.
// So when somebody is on his line, plan() takes over: see there.
// And all of them drove alike: they drew back to half of their courage once they were ahead of their rival by
// 33 m (from 8 m on, 0x435070), and the level the scripts give (AI_level) changed nothing above 0.5. Now a
// driver has a skill (the level) and a character (drawn from the same number, so it stays his): see Mind.
// SLRR_RACER=engine: the original. SLRR_RACER_LOG=1: what each one did and thought.
#include "calls.h"
#include "../x86host.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
namespace slrr {
float freeWayBetween(x86::M& m, const float* a, const float* b);   // camera.cpp
namespace {
using namespace native;
using x86::M;

int logLevel() { static const int l = std::getenv("SLRR_RACER_LOG") ? std::atoi(std::getenv("SLRR_RACER_LOG")) : 0; return l; }
bool engineOnly() { static const bool e = std::getenv("SLRR_RACER") && !std::strcmp(std::getenv("SLRR_RACER"), "engine"); return e; }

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
    // who he is
    float skill = 0.75f;                           // 0 to 1: how near the car's limits he drives
    float nerve = 0.5f;                            // 0 to 1: how close to others, how late on the brakes, how small a gap
    float steady = 0.75f;                          // 0 to 1: how much his corners differ
    bool told = false;                             // the scripts set his grip and brakes themselves (AI_params)
    float mood = 0; uint32_t moodAt = 0, roll = 1; // what he makes of this corner, and his own dice
    float brakes = 5.2f, lastV = 0;                // what his brakes really do (m/s2), learnt while he stands on them
    int tries = 0; float shove = 0;                // stuck: how often he tried to get out, and how long he still pushes
    float held = 0;                                // how long something has kept him standing
    uint32_t frame = 0, car = 0;
    float w = 0.95f, l = 2.2f;                     // half its width and length
    bool planned = false;
    float calm = 9;                                // how long nobody has been on his line
    bool around = false; float off = 0;            // whether he goes around something, and which line of the road he took (m from its middle)
    // for the log
    struct Look { float x, z, v, asked, given, hx, hz, wx, wz, angle; } past[32]; uint32_t looks = 0;
    float vx = 0, vz = 0, blow = 0, way = 0, stuck = 0, time = 0, braked = 0; int ticks = 0, hits = 0; uint32_t last = 0;
};
std::unordered_map<uint32_t, Mind> gMinds;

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
}

float dice(Mind& d) { d.roll = d.roll * 1664525u + 1013904223u; return (float)(d.roll >> 16) / 65535.f; }

// 0x42DF70 (driver, -, event, text): the scripts' orders. The level makes the man.
void passRacerOrders(M& m) {
    if (!engineOnly() && m.r32(m.esp + 12) == 16 && m.r32(m.esp + 16)) {
        const char* s = (const char*)(x86::space().base + m.r32(m.esp + 16));
        const uint32_t brain = m.r32(m.esp + 4);
        float level = 0;
        if (std::sscanf(s, "AI_level %f", &level) == 1) {
            Mind& d = gMinds[brain];
            d = Mind{};
            d.skill = std::min(std::max(level, 0.f), 1.f);
            uint32_t h = (uint32_t)(level * 4096 + 0.5f) * 2654435761u;
            h ^= h >> 15; h *= 2246822519u; h ^= h >> 13; d.roll = h | 1;
            d.nerve = dice(d);
            d.steady = std::min(1.f, 0.35f + 0.4f * d.skill + 0.35f * dice(d));
            if (logLevel()) std::fprintf(stderr, "[racer] %x level %.3f: skill %.2f nerve %.2f steady %.2f\n", brain, level, d.skill, d.nerve, d.steady);
        } else if (!std::strncmp(s, "AI_params", 9)) gMinds[brain].told = true;
    }
    x86::translated(0x42df70)(m);
}
// 0x433BE0 (driver, state, ...): along the road. What he counts on in corners (+0x2584, 0.5 is all the grip
// there is) and under the brakes (+0x2580, m/s2), on the way to a point (2); a recorded line (3) has its own.
void passRacerRoad(M& m) {
    const uint32_t brain = m.ecx, st = m.r32(m.esp + 4);
    Mind& d = gMinds[brain];
    if (!engineOnly() && !d.told && m.r32(brain + 0x259c) == 2) {
        const uint32_t frame = m.r32(0x6200a4);
        const float was = m.rf(brain + 0x2588), drawn = was > 0 ? std::min(m.rf(brain + 0x2580) / was, 1.f) : 1.f;  // 0.5 to 1: how far the engine lets him fall back
        const float wait = 0.1f + 0.3f * (1 - d.skill), ease = 1 - (1 - drawn) * wait;
        if (frame - d.moodAt > 150 + (uint32_t)(200 * d.steady)) { d.moodAt = frame; d.mood = (dice(d) - 0.55f) * (1 - d.steady); }
        const float v = 1 + 0.25f * d.mood;
        m.wf(brain + 0x2584, (0.35f + 0.06f * d.skill + 0.01f * d.nerve) * ease * v);
        m.wf(brain + 0x2580, std::min(6.f, d.brakes) * (0.88f + 0.14f * d.skill + 0.06f * d.nerve) * ease * v);
    }
    (void)st;
    x86::translated(0x433be0)(m);
}

// what it did: how far, how often and how hard it ran into something (a change of speed tyres cannot make)
void note(M& m, uint32_t brain, uint32_t st, Mind& s, float asked, float given, float angle) {
    const uint32_t frame = m.r32(0x6200a4);
    const float v = m.rf(st + 0xa4), dt = std::max(m.rf(st + 0xa8), 1e-3f), vx = v * m.rf(st + 0x10), vz = v * m.rf(st + 0x18);
    const int mode = (int)m.r32(brain + 0x259c);
    if (s.last && frame - s.last <= 20) {
        const float d = std::hypot(vx - s.vx, vz - s.vz);
        if (d > 25 * dt + 3.5f) {                                            // a hard one: what led to it, and what stands there
            for (uint32_t k = s.looks > 32 ? s.looks - 32 : 0; k < s.looks; k += 3) {
                const Mind::Look& q = s.past[k % 32];
                std::fprintf(stderr, "[racer]    -%u: %.1f %.1f %.0f km/h beside %.1f may %.0f goes %.2f %.2f wants %.2f %.2f wheel %.2f\n", s.looks - k, q.x, q.z, q.v * 3.6f, q.asked, q.given * 3.6f, q.hx, q.hz, q.wx, q.wz, q.angle);
            }
            for (uint32_t node = m.r32(brain + 0x26b4), k = 0; node && k < 400 && m.r32(node + 4); node = m.r32(node + 4), ++k) {
                const uint32_t b = m.r32(node + 0xc), kind = m.r32(node + 0x14);
                if (!b) continue;
                const uint32_t bs = state(m, b), top = topOf(m, b);
                for (uint32_t c = m.r32(node + 0x18), j = 0; c && j < 64; c = m.r32(c), ++j) {
                    const float ox = m.rf(c + 4) + (kind == 1 ? 0 : m.rf(bs)), oz = m.rf(c + 0xc) + (kind == 1 ? 0 : m.rf(bs + 8)), r = m.rf(c + 0x38);
                    const float far_ = std::hypot(ox - m.rf(st + 4), oz - m.rf(st + 0xc)) - r;
                    if (far_ < 5) std::fprintf(stderr, "[racer]    near: kind %u %x at %.1f %.1f r %.2f, %.1f m off, %.0f km/h, 1/mass %g\n", kind, top, ox, oz, r, far_, 3.6f * std::hypot(m.rf(bs + 0xc), m.rf(bs + 0x14)), m.rf(m.r32(top + 0x5c) + 0x14));
                }
            }
        }
        if (d > 25 * dt + 0.5f) { ++s.hits; s.blow += d; std::fprintf(stderr, "[racer] %x hit: %.1f m/s in one step at %.1f %.1f, %.0f km/h, mode %d\n", brain, d, m.rf(st + 4), m.rf(st + 0xc), v * 3.6f, mode); }
        s.time += dt; s.way += v * dt; if (v < 1.5f && mode != 1 && mode != 0 && mode != 8) s.stuck += dt;
        if (given < asked && given < v) s.braked += dt;
        if (v < 1 && mode == 2 && s.looks % 60 == 0) std::fprintf(stderr, "[racer] %x stands at %.1f %.1f: asked %.0f may %.0f beside %.1f held %.1f wheel %.2f gear %d state %d pedals %.0f %.0f reverse %.0f\n", brain, m.rf(st + 4), m.rf(st + 0xc), asked * 3.6f, given * 3.6f, s.off, s.held, angle, (int)m.r32(st), (int)m.r32(brain + 0x25bc), m.rf(brain + 0x224c), m.rf(brain + 0x2250), m.rf(brain + 0x22a4));
        if (++s.ticks % 100 == 0) std::fprintf(stderr, "[racer] %x mode %d: %.0f s, %.0f m, %d hits, %.1f m/s lost in them, stood %.0f s, braked for others %.1f s; now %.0f km/h, %.0f ms and %u frames since the last look\n",
            brain, mode, s.time, s.way, s.hits, s.blow, s.stuck, s.braked, v * 3.6f, dt * 1000, frame - s.last);
        if (logLevel() > 1) std::fprintf(stderr, "[racer] %x at %.1f %.1f %.0f km/h asked %.0f may %.0f\n", brain, m.rf(st + 4), m.rf(st + 0xc), v * 3.6f, asked * 3.6f, given * 3.6f);
    }
    s.past[s.looks++ % 32] = {m.rf(st + 4), m.rf(st + 0xc), v, s.off, given, m.rf(st + 0x10), m.rf(st + 0x18), m.rf(brain + 0x269c), m.rf(brain + 0x26a0), angle};
    s.vx = vx; s.vz = vz; s.last = frame;
}

uint32_t bitsOf(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// His look ahead. The engine's solver (0x58C0E0) turns away from what stands nearest on a straight line, anew
// at every look: it knows no bends, sees trouble only when it heads for it, and changes sides. Here he tries
// the line he wants and ten beside it along the road itself (+0x2604: pieces of 0x54 bytes, the way left
// counted down), for the next seconds, against where everything will be by then, and takes the one that
// costs him least; a change of mind costs too. What remains in the way sets how fast he may go.
inline float sq(float a) { return a * a; }
struct Thing { float x, y, z, r, h, vx, vz; bool still; };
bool roadAt(M& m, uint32_t road, float x, float z, float& left, float& lat) {            // 0x57EF20
    const uint32_t save = m.esp;
    m.esp -= 32;
    const uint32_t a = m.esp + 8;
    m.w32(a, 0); m.w32(a + 4, 0);
    native::call(m, 0x57ef20, road, {bitsOf(x), bitsOf(z), a, a + 4});
    left = m.rf(a); lat = m.rf(a + 4);
    const bool ok = m.eax & 0xff;
    m.esp = save;
    return ok;
}
void roadPoint(M& m, uint32_t road, float left, float lat, float* p) {                    // 0x57EA00
    const uint32_t save = m.esp;
    m.esp -= 32;
    const uint32_t a = m.esp + 8;
    native::call(m, 0x57ea00, road, {a, bitsOf(left), bitsOf(lat)});
    for (int i = 0; i < 3; ++i) p[i] = m.rf(a + 4 * i);
    m.esp = save;
}
float roadHalf(M& m, uint32_t road, float left) {                                        // as 0x57EC40
    const int n = (int)m.r32(road); const uint32_t s = m.r32(road + 4);
    int i = 0;
    for (; i < n - 1 && left >= m.rf(s + i * 0x54 + 0x30); ++i) left -= m.rf(s + i * 0x54 + 0x30);
    return m.rf(s + i * 0x54 + 0x3c);
}
bool plan(M& m, uint32_t brain, uint32_t st, Mind& d, float gx, float gz, float tx, float tz, float there, float asked, float& angle, float& top) {
    const uint32_t road = m.r32(brain + 0x2604);
    const int mode = (int)m.r32(brain + 0x259c);
    if (!road || (mode != 2 && mode != 3) || (int)m.r32(road) < 1) return false;
    const float px = m.rf(st + 4), py = m.rf(st + 8), pz = m.rf(st + 0xc), v = m.rf(st + 0xa4), fx = m.rf(st + 0x1c), fz = m.rf(st + 0x24);
    const float ux = m.rf(st + 0x10), uz = m.rf(st + 0x18), pace = std::max(v, 4.f);
    float s0, l0, sg, lg;
    s0 = l0 = sg = lg = 0;
    if (!roadAt(m, road, px, pz, s0, l0) || !roadAt(m, road, gx, gz, sg, lg) || s0 - sg > 700 || sg - s0 > 30 || std::fabs(l0) > 25) {
        if (logLevel() && d.looks % 6 == 0) std::fprintf(stderr, "[racer] %x no plan at %.1f %.1f: left %.1f lat %.1f, aim %.1f %.1f: left %.1f lat %.1f, road of %d\n", brain, px, pz, s0, l0, gx, gz, sg, lg, (int)m.r32(road));
        return false;
    }

    const float mu = std::min(std::max(m.rf(brain + 0x25d8), 0.7f), 1.5f), slow = d.brakes * (0.82f + 0.16f * d.nerve), room = 0.6f + (1 - d.nerve) * (1 + 0.05f * v);
    const float reach = std::min(std::max(v * v / (2 * slow) + 0.6f * v + 12, 25.f), 150.f), step = 3;
    // the road ahead
    enum { kMost = 54 };
    float P[kMost][3], N[kMost][2], W[kMost];
    const int pts = std::min((int)(reach / step) + 3, (int)kMost);
    for (int i = 0; i < pts; ++i) {
        const float s = s0 - i * step;
        if (s < 0.5f && i > 1) {                                                           // past the end: straight on
            for (int k = 0; k < 3; ++k) P[i][k] = 2 * P[i - 1][k] - P[i - 2][k];
            N[i][0] = N[i - 1][0]; N[i][1] = N[i - 1][1]; W[i] = W[i - 1];
            continue;
        }
        float a[3], b[3];
        roadPoint(m, road, std::max(s, 0.5f), 0, a); roadPoint(m, road, std::max(s, 0.5f), 1, b);
        for (int k = 0; k < 3; ++k) P[i][k] = a[k];
        N[i][0] = b[0] - a[0]; N[i][1] = b[2] - a[2]; W[i] = roadHalf(m, road, std::max(s, 0.5f));
    }
    const float ahead0 = std::hypot(P[1][0] - P[0][0], P[1][2] - P[0][2]);
    if (ahead0 < 0.5f || ahead0 > 9) {                                                     // (not the road it seemed)
        if (logLevel() && d.looks % 6 == 0) std::fprintf(stderr, "[racer] %x no plan at %.1f %.1f: left %.1f, its next point %.1f m on\n", brain, px, pz, s0, ahead0);
        return false;
    }
    const float sx = (P[1][0] - P[0][0]) / ahead0, sz = (P[1][2] - P[0][2]) / ahead0;

    float bend[kMost];                                                                     // how the road turns, 1/m, to its own side being +
    for (int i = 0; i < pts; ++i) {
        const int a = std::max(i - 2, 0), b = std::min(i + 2, pts - 1), c = (a + b) / 2;
        const float x1 = P[c][0] - P[a][0], z1 = P[c][2] - P[a][2], x2 = P[b][0] - P[c][0], z2 = P[b][2] - P[c][2], l1 = std::max(std::hypot(x1, z1), 0.1f), l2 = std::max(std::hypot(x2, z2), 0.1f);
        const float dx = x2 / l2 - x1 / l1, dz = z2 / l2 - z1 / l1;
        bend[i] = (dx * N[c][0] + dz * N[c][1]) / (0.5f * (l1 + l2));
    }
    const float grip = 9.81f * std::min(mu, 1.1f) * (0.72f + 0.1f * d.skill);                              // what his tyres hold sideways

    // what is around
    enum { kThings = 400 };
    static thread_local Thing T[kThings];
    int n = 0;
    for (uint32_t node = m.r32(brain + 0x26b4), k = 0; node && k < 500 && m.r32(node + 4); node = m.r32(node + 4), ++k) {
        const uint32_t b = m.r32(node + 0xc), kind = m.r32(node + 0x14);
        if (!b || (kind != 1 && kind != 2)) continue;
        const uint32_t s = state(m, b);
        for (uint32_t c = m.r32(node + 0x18), j = 0; c && j < 64 && n < kThings; c = m.r32(c), ++j) {
            Thing& o = T[n];
            o.x = m.rf(c + 4); o.y = m.rf(c + 8); o.z = m.rf(c + 0xc); o.r = m.rf(c + 0x38); o.h = m.rf(c + 0x3c); o.vx = o.vz = 0; o.still = kind == 1;
            if (kind == 2) {
                const float lx = o.x, ly = o.y, lz = o.z;
                o.x = m.rf(s) + lx * m.rf(s + 0x40) + ly * m.rf(s + 0x44) + lz * m.rf(s + 0x48);
                o.y = m.rf(s + 4) + lx * m.rf(s + 0x50) + ly * m.rf(s + 0x54) + lz * m.rf(s + 0x58);
                o.z = m.rf(s + 8) + lx * m.rf(s + 0x60) + ly * m.rf(s + 0x64) + lz * m.rf(s + 0x68);
                o.vx = m.rf(s + 0xc); o.vz = m.rf(s + 0x14);
            }
            const float dx = o.x - px, dz = o.z - pz, far2 = dx * dx + dz * dz;
            if (far2 > (reach + 60) * (reach + 60) || dx * sx + dz * sz < -d.l - 3 - std::max(0.f, (o.vx * sx + o.vz * sz - v) * 2)) continue;
            if (std::fabs(o.y - py) > o.h + 1.5f + 0.07f * std::sqrt(far2)) continue;
            if (kind == 1) {                                                               // what stands off the road does not matter
                bool by = false;
                for (int i = 0; i < pts && !by; ++i) by = sq(o.x - P[i][0]) + sq(o.z - P[i][2]) < sq(W[i] + o.r + 4);
                if (!by) continue;
            }
            ++n;
        }
    }
    const float touch = 0.12f + 0.3f * (1 - d.nerve) + 0.005f * v, nose = std::max(d.l - d.w, 0.f);
    static thread_local float R[kThings]; static thread_local uint8_t met[kThings];                                                      // how near each may come (less, if it is nearer already)
    for (int i = 0; i < n; ++i) {
        float near2 = 1e9f;
        for (int e = -1; e <= 1; ++e) { const float dx = T[i].x - px, dz = T[i].z - pz; near2 = std::min({near2, sq(dx - e * nose * fx) + sq(dz - e * nose * fz), sq(dx - e * nose * sx) + sq(dz - e * nose * sz)}); }
        R[i] = std::min(d.w + T[i].r + touch, std::max(std::sqrt(near2) - 0.1f, 0.3f));
    }

    // his own line: straight to the point the engine chose, which may be 300 m on (where the road lets him)
    float own[kMost];
    {
        const float gdx = gx - px, gdz = gz - pz, gd = std::max(std::hypot(gdx, gdz), 1e-3f);
        for (int i = 0; i < pts; ++i) {
            const float q = std::min(i * step / gd, 1.f), lim = std::max(W[i] - d.w, 0.3f);
            const float l = q < 1 ? (px + gdx * q - P[i][0]) * N[i][0] + (pz + gdz * q - P[i][2]) * N[i][1] : lg;
            own[i] = std::min(std::max(l, -std::max(lim, std::fabs(l0))), std::max(lim, std::fabs(l0)));
        }
    }
    lg = own[std::min((int)(std::max(8.f, v) / step), pts - 1)];
    // the lines: this one, and others over the whole width of the road
    float kOff[18]; int lines = 1;
    kOff[0] = 0;
    { const float edge = std::max(W[std::min(pts - 1, 4)] - d.w - 0.3f, 0.5f); const int k = std::min(std::max((int)(2 * edge / 1.2f + 0.5f), 2), 11); for (int i = 0; i <= k; ++i) kOff[lines++] = -edge + 2 * edge * i / k - lg; kOff[lines++] = -edge - 1.8f - lg; kOff[lines++] = edge + 1.8f - lg;
      if (W[0] < 3.5f) { kOff[lines++] = -edge - 3.4f - lg; kOff[lines++] = edge + 3.4f - lg; } }                          // (the last ones: over the kerb; the engine's "road" is one lane there)

    const float dt = std::min(0.1f, 2.2f / pace), lv0 = ux * v * N[0][0] + uz * v * N[0][1], most = std::min(0.28f * pace + 0.4f, 5.f), look = std::max(5.f, 0.55f * v);
    static thread_local char talk[1024]; int say = 0;
    float bestCost = 1e9f, bestTop = asked, bestStop = asked, bestAt = 0, bestAim = 1e9f, bestOff = 0, ax = gx, az = gz; bool clear = true, around = false, busy = false;
    for (int line = 0; line < lines; ++line) {
        const float off = kOff[line], aim = lg + off;
        float lat = l0, lv = lv0, way = 0, cap = asked, stop = asked, stopAt = 0, close = 1, out = 0, ex = 0, ez = 0;
        bool seen = false;
        std::memset(met, 0, n);
        for (float time = 0; way < reach && time < 5; ) {
            time += dt; way += pace * dt;
            const float q = way / step; const int i = std::min((int)q, pts - 2); const float k = std::min(q - i, 1.f);
            const float to = line ? aim : own[std::min(i + 3, pts - 1)], want = std::min(std::max((to - lat) * 1.3f, -most), most), turn = pace * pace * bend[i];
            const float a = std::min(std::max(std::min(std::max((want - lv) / dt, -4.5f), 4.5f) + turn, -grip), grip) - turn;   // the road turns under him: what is left of the grip steers him
            lv += a * dt; lat += lv * dt;
            const float x = P[i][0] + (P[i + 1][0] - P[i][0]) * k + (N[i][0] + (N[i + 1][0] - N[i][0]) * k) * lat, z = P[i][2] + (P[i + 1][2] - P[i][2]) * k + (N[i][1] + (N[i + 1][1] - N[i][1]) * k) * lat;
            float hx = P[i + 1][0] - P[i][0], hz = P[i + 1][2] - P[i][2]; { const float l = std::max(std::hypot(hx, hz), 1e-3f); hx /= l; hz /= l; }
            if (!seen && way >= look) { ex = x; ez = z; seen = true; }
            const float over = std::fabs(lat) + d.w - W[i];
            if (over > 0.5f && std::fabs(turn) > grip * 0.9f) cap = std::min(cap, std::sqrt(grip * 0.9f / std::max(std::fabs(bend[i]), 1e-3f) + 2 * slow * way));   // the bend throws him off: slower into it
            out = std::max(out, over);
            for (int j = 0; j < n; ++j) {
                if (met[j]) continue;
                const float ox = T[j].x + T[j].vx * time - x, oz = T[j].z + T[j].vz * time - z, rr = R[j] + 0.5f;
                if (ox * ox + oz * oz > (rr + nose) * (rr + nose)) continue;
                const float along = std::min(std::max(ox * hx + oz * hz, -nose), nose), cx = ox - along * hx, cz = oz - along * hz, c = std::sqrt(cx * cx + cz * cz) - R[j];
                if (along < 0.3f * nose && way < 6 && c > -0.3f) continue;                 // beside him now: no reason to stop
                if (!T[j].still) close = std::min(close, c * 2);
                if (c < 0) {                                                               // he would meet it: slower, so that it is gone or he stops short
                    met[j] = 1;
                    const float may = std::max(T[j].vx * hx + T[j].vz * hz, 0.f) + std::sqrt(2 * slow * std::max(way - pace * dt - room, way > 0.8f ? 0.15f : 0.f));
                    if (!T[j].still) cap = std::min(cap, may);
                    else if (may < stop) { stop = may; stopAt = way; }
                }
            }
        }
        if (!seen) { const int i = std::min((int)(look / step), pts - 1); ex = P[i][0] + N[i][0] * (lg + off); ez = P[i][2] + N[i][1] * (lg + off); }
        const float cost = std::max(0.f, std::min(asked, v + 5) - cap) + 0.5f * std::max(0.f, std::min({asked, v + 5, cap}) - stop) + 0.12f * std::fabs(off) + 0.25f * std::fabs(aim - d.off) * (line || d.around ? 1.f : 0.f) + 1.5f * (1 - std::max(close, 0.f)) * (1.2f - d.nerve) + (W[0] < 3.5f ? 0.9f : 2.2f) * std::max(0.f, line ? out : 0.f);
        say += std::snprintf(talk + say, sizeof talk - say, " %.1f:%.0f/%.0f/%.1f/%.1f@%.0f", off, cost, cap * 3.6f, close, out, way);
        if (!line) {
            // Nobody on his own line: the engine's driver does that well, and keeps clear of walls by itself.
            busy = cap < asked || close < 0.4f || (d.around && std::fabs(l0 - own[0]) > 0.5f && d.calm < 0.4f);
            d.calm = cap < asked || close < 0.4f ? 0 : d.calm + m.rf(st + 0xa8);
            if (!busy) { d.around = false; d.off = lg; return false; }
        }
        if (cost < bestCost) { bestCost = cost; bestTop = cap; bestStop = stop; bestAt = stopAt; bestAim = line ? aim : 1e9f; bestOff = off; around = line != 0; ax = ex; az = ez; clear = close >= 1 && cap >= asked; }
    }
    // What is fixed is known to the engine by its box, and a bent barrier's box has half the road in it. Before he
    // slows for it he looks: along his line, at both his sides.
    if (bestStop < bestTop) {
        float seen = 1e9f;
        const int i = std::min((int)((bestAt + 2) / step), pts - 1), h = i / 2;
        for (int side = -1; side <= 1; side += 2) {
            const float s = side * d.w * 0.85f, l1 = bestAim < 1e8f ? bestAim : own[h], l2 = bestAim < 1e8f ? bestAim : own[i];
            const float a[3] = {px + N[0][0] * s, py + 0.5f, pz + N[0][1] * s};
            const float b[3] = {P[h][0] + N[h][0] * (l1 + s), P[h][1] + (py - P[0][1]) + 0.5f, P[h][2] + N[h][1] * (l1 + s)};
            const float c[3] = {P[i][0] + N[i][0] * (l2 + s), P[i][1] + (py - P[0][1]) + 0.5f, P[i][2] + N[i][1] * (l2 + s)};
            const float ab = std::hypot(b[0] - a[0], b[2] - a[2]), bc = std::hypot(c[0] - b[0], c[2] - b[2]);
            float k = h > 0 ? freeWayBetween(m, a, b) : 1;
            if (k < 0.999f) { seen = std::min(seen, k * ab); continue; }
            k = freeWayBetween(m, h > 0 ? b : a, c);
            if (k < 0.999f) seen = std::min(seen, ab + k * bc);
        }
        if (seen < 1e8f) bestTop = std::min(bestTop, std::sqrt(2 * slow * std::max(seen - d.l - room, 0.15f)));
    }
    d.off = lg + bestOff; d.around = around;
    top = bestTop;
    float wx, wz;
    if (!around && clear) {
        // nothing to go around: the engine's own way to the point, mostly along the road there, a little to it
        const float gdx = gx - px, gdz = gz - pz, gd = std::max(std::hypot(gdx, gdz), 1e-3f), to = std::min(std::max(0.3f * (gd - 1), 0.f), 85.f);
        const float tl = std::max(std::hypot(tx, tz), 1e-3f); tx /= tl; tz /= tl;
        const float go = std::min(std::max(0.3f * (gdx * tx + gdz * tz), -0.5f * there), 85.f) + there;
        wx = gdx / gd * to + tx * go; wz = gdz / gd * to + tz * go;
    } else { wx = ax - px; wz = az - pz; }
    const float wl = std::hypot(wx, wz);
    if (wl < 1e-3f) return false;
    wx /= wl; wz /= wl;
    m.wf(brain + 0x269c, wx * 100); m.wf(brain + 0x26a0, wz * 100);
    angle = std::atan2(wz * fx - wx * fz, wx * fx + wz * fz);
    if (around && v > 5) angle = std::min(std::max(angle * 2.2f, -0.6f), 0.6f);           // (the pedals' code steers gently: fit for following a road, too slow to change lines)
    if (logLevel() && v > 8 && (bestTop < v || around || !clear) && d.looks % 6 == 0)
        std::fprintf(stderr, "[racer] %x weighs at %.1f %.1f %.0f km/h: lat %.1f line %.1f sideways %.1f road +-%.1f reach %.0f takes %.1f (wants %.2f) things %d brakes %.1f bend %.3f | offset:cost/may/near/out@way%s\n", brain, px, pz, v * 3.6f, l0, lg, lv0, W[0], reach, d.off, angle, n, d.brakes, bend[std::min(5, pts - 1)], talk);
    return true;
}

// 0x432070 (driver, state, x, z, dx, dz, speed there, top speed): steers to a point
void passRacerAim(M& m) {
    const uint32_t brain = m.ecx, st = m.r32(m.esp + 4);
    Mind& d = gMinds[brain];
    if (!engineOnly()) measure(m, brain, d);
    if (!engineOnly()) {
        float angle = 0, top = 0;
        if (m.r32(brain + 0x26d0) && plan(m, brain, st, d, m.rf(m.esp + 8), m.rf(m.esp + 12), m.rf(m.esp + 16), m.rf(m.esp + 20), m.rf(m.esp + 24), m.rf(m.esp + 28), angle, top)) {
            m.w8(brain + 0x25f0, 0);
            d.planned = true;
            native::call(m, 0x431990, brain, {st, bitsOf(angle), bitsOf(std::max(top, 0.f))});
            d.planned = false;
            m.esp += 4 + 0x1c;
            return;
        }
    }
    m.ecx = brain;
    x86::translated(0x432070)(m);
}
// 0x431990 (driver, state, angle, speed): the pedals and the wheel
void passRacerPedals(M& m) {
    const uint32_t brain = m.ecx, st = m.r32(m.esp + 4);
    Mind& d = gMinds[brain];
    const float asked = m.rf(m.esp + 12);
    float given = asked;
    if (!engineOnly()) {
        const float v = m.rf(st + 0xa4), dt = std::max(m.rf(st + 0xa8), 1e-3f), a = (d.lastV - v) / dt;
        if (m.rf(brain + 0x2250) > 100 && v > 8 && a > 1 && a < 14) d.brakes = std::min(std::max(d.brakes + (a - d.brakes) * std::min(dt * 1.5f, 0.2f), 3.5f), 9.f);
        d.lastV = v;
    }
    if (!engineOnly() && d.planned) {
        const float dt = m.rf(st + 0xa8), v = m.rf(st + 0xa4);
        d.held = given < 3 && v < 1.5f ? d.held + dt : std::max(0.f, d.held - dt);
        const int how = (int)m.r32(brain + 0x25bc);
        if (d.held > 0.8f + 1.2f * (1 - d.nerve) && (how < 4 || how > 6)) {                 // it will not clear by itself: back, and around (as the engine after 3 s of pushing)
            d.held = 0;
            if (d.tries++ % 2 == 0) { d.around = true; d.off = d.off > 0 ? -2.4f : 2.4f; m.w8(brain + 0x25c1, 1); m.w32(brain + 0x25bc, 5); }
            else d.shove = 2.5f;                                                            // there was no way back either
        }
        if (d.shove > 0) { d.shove -= dt; d.held = 0; given = std::max(given, 5.f); m.wf(m.esp + 12, given); }
        if (v > 6) { d.tries = 0; d.shove = 0; }
    }
    if (logLevel()) note(m, brain, st, d, asked, given, m.rf(m.esp + 8));
    m.ecx = brain;
    x86::translated(0x431990)(m);
}
} // namespace
void h_passRacerAim(x86::M& m) { x86::nativeEntry(m, 0x432070, passRacerAim, "passRacerAim"); }
void h_passRacerPedals(x86::M& m) { x86::nativeEntry(m, 0x431990, passRacerPedals, "passRacerPedals"); }
void h_passRacerOrders(x86::M& m) { x86::nativeEntry(m, 0x42df70, passRacerOrders, "passRacerOrders"); }
void h_passRacerRoad(x86::M& m) { x86::nativeEntry(m, 0x433be0, passRacerRoad, "passRacerRoad"); }
} // namespace slrr
