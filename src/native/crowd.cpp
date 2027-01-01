// Traffic cars and pedestrians far from the camera, or behind it, are moved less often than the near
// ones. The idea is OpenSLRR's (its issues #620 and #647: far cars stepped at a lower rate); the code is
// not. Each of them goes on by the time since its own last move, so that it is at the same place on
// its lane at the same time, in fewer and longer steps. SLRR_FAR_CROWD=0: all of them on every tick, as the
// original does. SLRR_CROWD_STATS=1: how many were moved and how many were left.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include "calls.h"

namespace slrr {
namespace {
using namespace native;
using x86::M;

bool crowdOn() {
    static const bool on = !std::getenv("SLRR_EVERY_FRAME") && !(std::getenv("SLRR_FAR_CROWD") && std::atoi(std::getenv("SLRR_FAR_CROWD")) == 0);
    return on;
}
float engineTime(M& m) { return m.rf(m.r32(0x617650)); }

// The seconds between two moves of what stands at x, y, z; 0: on every tick. `full`: the distance up to
// which nothing changes, wherever the camera looks.
float period(M& m, uint32_t at, float full, float mid, float far) {
    if ((int32_t)m.r32(0x63c550) <= 0) return 0;            // no camera yet
    const float dx = m.rf(at) - m.rf(0x636480), dy = m.rf(at + 4) - m.rf(0x636484), dz = m.rf(at + 8) - m.rf(0x636488);
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (!(d2 > full * full)) return 0;                      // (also for a place that is not a number)
    // the camera's axis (third column of its matrix at 0x636498), which points out of its back
    const float ax = m.rf(0x6364a0), ay = m.rf(0x6364b0), az = m.rf(0x6364c0);
    const float along = -(dx * ax + dy * ay + dz * az);
    if (along < 0.35f * std::sqrt(d2)) return 1.f / 12;     // 70 degrees and more off the axis: not in the picture
    if (d2 > far * far) return 1.f / 20;
    if (d2 > mid * mid) return 1.f / 30;
    return 0;
}
// Whether one of them is due: once in a period, each at its own moment in it
bool due(uint32_t who, float last, float now, float p) {
    if (!(now > last) || now - last > 0.1f) return true;
    const float phase = (float)(((who >> 4) * 2654435761u) >> 24) / 256.f;
    return std::floor(now / p + phase) != std::floor(last / p + phase);
}
uint64_t gMoved[2], gLeft[2];
void count(int kind, bool left) {
    static const bool log = std::getenv("SLRR_CROWD_STATS") != nullptr;
    ++(left ? gLeft : gMoved)[kind];
    if (log && (gLeft[0] + gMoved[0] + gLeft[1] + gMoved[1]) % 100000 == 0)
        std::fprintf(stderr, "[crowd] cars moved %llu left %llu; pedestrians moved %llu left %llu\n", (unsigned long long)gMoved[0], (unsigned long long)gLeft[0], (unsigned long long)gMoved[1], (unsigned long long)gLeft[1]);
}

// 0x577FA0 Traffic_car_frame_update(this): +0xE8 the time of its last move, +0x138 its object (0: a car
// that only exists on paper), +0x140 set up, +0x8C its place
void passTrafficCar(M& m) {
    const uint32_t c = m.ecx;
    if (crowdOn() && m.r32(c + 0xc) && m.r32(c + 0x138) && m.r8(c + 0x140)) {
        const float p = period(m, c + 0x8c, 50, 100, 200);
        const bool left = p > 0 && !due(c, m.rf(c + 0xe8), engineTime(m), p);
        count(0, left);
        if (left) { m.esp += 4; return; }
    }
    x86::translated(0x577fa0)(m);
}

// 0x587820 Pedestrian: turn, walk and place (this, dt): +0x10 its place on its way and +0x18 where that
// was a tick ago (its speed is the difference / dt), +0xB8 its object, +0xC4 where it was put last
struct Walker { float waited = 0; uint32_t frame = 0; };
std::unordered_map<uint32_t, Walker> gWalkers;
void passPedestrian(M& m) {
    const uint32_t w = m.ecx, sp = m.esp;
    if (!crowdOn() || !m.r32(w + 0xb8)) { x86::translated(0x587820)(m); return; }
    const float dt = m.rf(sp + 4), now = engineTime(m);
    const uint32_t frame = m.r32(0x6200a4);
    Walker& k = gWalkers[w];
    if (frame - k.frame > 2) k.waited = 0;                  // another one at this address, or a pause
    k.frame = frame;
    const float p = period(m, w + 0xc4, 30, 60, 120);
    const bool left = p > 0 && dt > 0 && !due(w, now - k.waited - dt, now, p);
    count(1, left);
    if (left) { k.waited += dt; m.esp += 8; return; }
    if (!(k.waited > 0) || !(dt > 0)) { k.waited = 0; x86::translated(0x587820)(m); return; }
    // as if it had walked all that time at the speed of this tick
    const float all = k.waited + dt, by = all / dt, x0 = m.rf(w + 0x18), y0 = m.rf(w + 0x1c);
    k.waited = 0;
    m.wf(w + 0x18, m.rf(w + 0x10) - (m.rf(w + 0x10) - x0) * by);
    m.wf(w + 0x1c, m.rf(w + 0x14) - (m.rf(w + 0x14) - y0) * by);
    m.wf(sp + 4, all);
    x86::translated(0x587820)(m);
    m.wf(w + 0x18, x0); m.wf(w + 0x1c, y0);
}
} // namespace
void h_passTrafficCar(x86::M& m) { x86::nativeEntry(m, 0x577fa0, passTrafficCar, "passTrafficCar"); }
void h_passPedestrian(x86::M& m) { x86::nativeEntry(m, 0x587820, passPedestrian, "passPedestrian"); }
} // namespace slrr
