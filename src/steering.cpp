// SLRR 3.0 - steering for a real wheel (docs/steering.md).
//
// What the engine does (Slrr_GI.exe, read 2026-12-10):
//  - The car step (0x44E690) reads the driver's steering S, -1..1, from the controller (query 0x43,
//    channel 1; for the player Input_readLogicalAxis) and stores it at car+0x1DAC (0x44E75B).
//  - 0x44F4E0 turns the road wheels by [type+0xA0C] * S (the car's road lock, 0.65 rad = 37 deg on
//    every stock car, the first number of `maxsteer` in its cfg) and the cockpit wheel by
//    [type+0xA10] * S (the second number: 2.4-3.6 rad, 272-413 deg lock to lock). The car's type is
//    at car+0x1FBC.
//  - The input is linear: the whole travel of the player's wheel, whatever it is set to (270 deg or
//    1080), is the car's lock. A 900 deg wheel turned 45 deg is a fifth of lock.
//  - Force feedback (claude/force-feedback.md): each step the car sends the player {centre,
//    strength} (query 0x44 -> Input_setLogicalAxisForce 0x54D7F0). centre is where the steering
//    would give the front tyres no slip, in S; strength is the tyres' aligning curve times its load,
//    unbounded. The engine plays it as a DirectInput spring, clamped to +-1 (stock it is on/off: full
//    at 0.01 deg of slip), every 20 ms. A spring's stiffness tops out at full force over the wheel's
//    whole half-travel, so on a 900 deg wheel the pull is weak near the centre whatever is asked.
//
// What the host does instead, for the player's car:
//  - Full lock (steering.cfg full_lock 1, the default): the wheel's whole rotation is the car's lock
//    to lock, and the cockpit wheel is set to turn as far as the real one (see patchHit).
//  - Real steering ratio (full_lock 0): S = (the wheel's angle) / (the car's cockpit wheel half-angle), so the wheel
//    in the cockpit turns as far as the player's and the car reaches its lock where its own steering
//    wheel would. The wheel's angle is read from the device itself (steering.cfg `wheel_degrees`, the
//    angle the wheel is set to), so the controls' ramp and the emulated FFB do not stand between.
//  - Soft lock: past the car's lock the force pushes back.
//  - Force from the tyres: a constant force the host updates at every reading of the wheel,
//    torque = strength x the front tyres' slip angle (centre - where the wheel is now) with the
//    strength clamped to +-1 (the physics mod shapes it like a measured aligning moment; stock it is
//    1 whenever the car rolls). The engine's spring is left at nothing; its damper steadies the wheel.
#include "steering.h"
#include "tyre_model.h"
#include "hshifter.h"
#include "x86host.h"
#include "x86rt.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>

namespace slrr {
void h_gh_54d7f0(x86::M& m);   // Input_setLogicalAxisForce (decompiled)

namespace steer {
namespace {

using Clock = std::chrono::steady_clock;
constexpr float kPi = 3.14159265f;

struct Settings {
    float wheelDegrees = 900.f;   // 0: the engine's linear steering as it was
    bool hostFfb = true;
    float gain = 1.f;
    float fullSlip = 8.f;         // degrees of front tyre slip at full force
    float driftHold = 0.85f;      // past the tyres' peak the pull holds this share of the most it reached (0: the tyres' own fall)
    float softLock = 1.f;         // 0: none
    float lockRange = 8.f;        // degrees past the lock at full force
    float damping = 0.3f;
    int invert = -1;              // ffb_invert: -1 auto (measured when driving starts), 0, 1
    float padAlign = 1.f;         // keyboard/controller: self-aligning help, times the in-game steering help
    bool fullLock = true;         // full_lock: the wheel's whole rotation is the car's lock to lock, and
                                  // the cockpit wheel turns with it (1); 0: the car's own steering ratio
};

Settings load() {
    Settings s;
    const std::string path = x86::gameRoot() + "/steering.cfg";
    std::ifstream f(path);
    std::string line;
    int read = 0;
    while (std::getline(f, line)) {
        line = line.substr(0, line.find('#'));
        std::istringstream ss(line);
        std::string k, v;
        if (!(ss >> k >> v)) continue;
        ++read;
        const float x = (float)std::atof(v.c_str());
        if (k == "wheel_degrees") s.wheelDegrees = x;
        else if (k == "ffb") s.hostFfb = v != "engine";
        else if (k == "ffb_gain") s.gain = x;
        else if (k == "ffb_full_slip") s.fullSlip = x;
        else if (k == "ffb_drift_hold") s.driftHold = std::max(0.f, std::min(1.f, x));
        else if (k == "soft_lock") s.softLock = x;
        else if (k == "soft_lock_range") s.lockRange = x;
        else if (k == "damping") s.damping = x;
        else if (k == "pad_align") s.padAlign = std::max(0.f, std::min(3.f, x));
        else if (k == "full_lock") s.fullLock = x != 0.f;
        else if (k == "ffb_invert") s.invert = v == "auto" ? -1 : x != 0.f ? 1 : 0;
        else std::fprintf(stderr, "[steer] steering.cfg: unknown setting \"%s\"\n", k.c_str());
    }
    if (const char* e = std::getenv("SLRR_WHEEL_DEG")) s.wheelDegrees = (float)std::atof(e);
    if (const char* e = std::getenv("SLRR_FFB")) s.hostFfb = std::strcmp(e, "engine") != 0;
    if (const char* e = std::getenv("SLRR_FFB_GAIN")) s.gain = (float)std::atof(e);
    if (const char* e = std::getenv("SLRR_FFB_INVERT")) s.invert = !std::strcmp(e, "auto") ? -1 : std::atoi(e) != 0 ? 1 : 0;
    s.wheelDegrees = std::max(0.f, s.wheelDegrees);
    s.fullSlip = std::max(0.5f, s.fullSlip);
    s.lockRange = std::max(1.f, s.lockRange);
    s.damping = std::min(1.f, std::max(0.f, s.damping));
    std::fprintf(stderr, "[steer] %s: wheel %.0f deg%s, force feedback %s (gain %.2f, full at %.1f deg of slip), soft lock %.2f, damping %.2f%s\n",
                 read ? "steering.cfg" : "defaults (no steering.cfg)", s.wheelDegrees,
                 s.wheelDegrees > 0 ? " (real steering ratio)" : " (the engine's linear steering)",
                 s.hostFfb ? "from the tyres" : "the engine's spring", s.gain, s.fullSlip, s.softLock, s.damping,
                 s.invert < 0 ? ", direction measured when driving starts" : s.invert ? ", inverted" : "");
    return s;
}
const Settings& cfg() {
    static const Settings s = load();
    return s;
}

struct State {
    std::mutex mu;
    float n = 0.f;               // the wheel, as the engine reads it
    bool haveN = false;
    // which way the wheel's axis runs against the engine's input, learned while driving
    int votes = 0, sgn = 0;
    float agree = 0.5f;          // how well the engine's input follows the wheel (1: it is the wheel)
    uint32_t cur = 0, player = 0;
    float roadLock = 0.65f, wheelLock = 2.4f;   // the player's car: [type+0xA0C], [type+0xA10]
    uint32_t toldType = 0;
    float centre = 0.f, strength = 0.f, scale = 1.f;
    float rawWheel = 0.f; Clock::time_point rawAt{};   // the player's own input as read, for the cockpit wheel
    int trailVote = 0;           // which way the tyres' side force pulls the wheel, learned
    float holdMag = 0.f, holdAlpha = 0.f, holdT = 0.f; int holdSign = 0;   // the most the tyres pulled this side of centre, and at what slip
    Clock::time_point holdAt{};
    float padS = 0.f;            // keyboard/controller: the steering after the self-aligning help
    Clock::time_point padAt{};
    bool toldPad = false;
    Clock::time_point forceAt{};
    bool toldBound = false, toldShort = false;
    Clock::time_point toldAt{};
    int told = 0;
    // the runaway guard (output())
    float prevS = 0.f;
    Clock::time_point prevAt{};
    int strikes = 0;
    int toldLearn = 0;
    Clock::time_point learnAt{};
};
State& st() {
    static State s;
    return s;
}

bool bound(const State& s) { return s.sgn != 0 && s.agree > 0.6f; }
// The wheel's half-travel in radians, and whether the real ratio applies to this car: a wheel set to
// turn less than the car's own steering wheel keeps the linear mapping (the lock still reachable).
float halfTravel() { return cfg().wheelDegrees * 0.5f * kPi / 180.f; }
bool ratioOn(const State& s) { return cfg().wheelDegrees > 0 && bound(s) && halfTravel() > s.wheelLock * 1.02f; }
// where the wheel is, in the engine's S (past +-1 beyond the car's lock)
float wheelS(const State& s) {
    if (!s.sgn) return 0.f;
    return ratioOn(s) ? s.sgn * s.n * halfTravel() / s.wheelLock : s.sgn * s.n;
}

void learn(State& s, float raw) {
    if (!s.haveN) return;
    if (std::fabs(s.n) > 0.2f && std::fabs(raw) > 0.1f) {
        s.votes = std::max(-20, std::min(20, s.votes + (s.n * raw > 0 ? 1 : -1)));
        const int sg = s.votes >= 6 ? 1 : s.votes <= -6 ? -1 : s.sgn;
        if (sg != s.sgn) {
            s.sgn = sg;
            std::fprintf(stderr, "[steer] the wheel's axis runs %s the steering\n", sg > 0 ? "with" : "against");
        }
    }
    if (s.sgn && std::fabs(s.n) > 0.15f) {
        const bool ok = raw * s.sgn * s.n > 0 && std::fabs(raw) > 0.25f * std::fabs(s.n);
        s.agree = s.agree * 0.97f + (ok ? 0.03f : 0.f);
    }
    if (bound(s) != s.toldBound) {
        s.toldBound = bound(s);
        std::fprintf(stderr, "[steer] %s\n", s.toldBound ? "the player steers with the wheel: the host maps it"
                                                         : "the player's steering no longer follows the wheel: the engine's input as it is");
    }
}

}  // namespace

void deviceAxis(float n) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.n = n;
    s.haveN = true;
}

bool hostFfb() { return cfg().hostFfb; }

Output output() {
    const Settings& c = cfg();
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    Output o;
    o.on = c.hostFfb;
    o.invert = c.invert == 1;
    o.invertAuto = c.invert < 0;
    o.wheel = s.n;
    if (!o.on) return o;
    const auto now = Clock::now();
    o.driving = s.player != 0 && s.sgn != 0 && now - s.forceAt < std::chrono::milliseconds(300);
    if (!o.driving) return o;
    const float S = wheelS(s);
    // The engine plays its spring with a stiffness of minus the strength it sends (Delo's drive:
    // strength -1.3 while the engine's spring went out at +10000), so the tyres pull with -strength.
    const float g = std::max(-1.f, std::min(1.f, -s.strength));
    const float alpha = (S - s.centre) * s.roadLock;              // the front tyres' slip, rad
    // the tyres' part, scaled by the in-game "FFB strength"; the lock's is not
    float t = -c.gain * s.scale * g * alpha / (c.fullSlip * kPi / 180.f);   // in S: positive turns S up
    // Past the tyres' peak their aligning moment falls away (the pneumatic trail collapses), so in a
    // drift the wheel went stiff, light at the limit, and stiff again through the change of
    // direction. A car's caster keeps the pull there, so past the slip where the pull was greatest
    // it holds ffb_drift_hold of that most (decaying over a second when not renewed); through the
    // transition it then falls off smoothly to nothing at the centre and builds on the other side.
    if (c.driftHold > 0.f) {
        const int sg = alpha > 0.f ? 1 : (alpha < 0.f ? -1 : 0);
        const float a = std::fabs(t), aa = std::fabs(alpha);
        const float dtH = s.holdAt.time_since_epoch().count() ? std::min(0.1f, std::chrono::duration<float>(now - s.holdAt).count()) : 0.f;
        s.holdAt = now;
        if (sg != s.holdSign) { s.holdSign = sg; s.holdMag = 0.f; s.holdAlpha = 0.f; }
        s.holdMag *= std::exp(-dtH / 1.0f);
        if (a >= s.holdMag) { s.holdMag = a; s.holdAlpha = aa; s.holdT = t < 0.f ? -1.f : 1.f; }
        else if (aa > s.holdAlpha && sg != 0) {
            const float floorT = c.driftHold * s.holdMag;
            if (a < floorT || (t < 0.f ? -1.f : 1.f) != s.holdT) t = s.holdT * floorT;
        }
    }
    // the steering axis (tyre_model.cpp, physics.cfg ffb_steering_axis): caster trail times the
    // tyres' side force, kingpin jacking toward the centre, scrub radius times the drive/brake
    // difference. Which way the side force pulls is learned from the tyre term while cornering.
    if (const tyre::Axis ax = tyre::ffbAxis(s.player, S * s.roadLock); ax.on) {
        if (std::fabs(t) > 0.1f && std::fabs(ax.trail) > 0.05f)
            s.trailVote = std::max(-50, std::min(50, s.trailVote + ((t > 0) == (ax.trail > 0) ? 1 : -1)));
        const float trailSign = s.trailVote >= 0 ? 1.f : -1.f;
        t += c.gain * s.scale * (trailSign * ax.trail - (S > 0 ? 1.f : S < 0 ? -1.f : 0.f) * ax.jack
                                 + trailSign * ax.scrub);
    }
    if (ratioOn(s) && c.softLock > 0 && std::fabs(S) > 1.f) {
        const float over = (std::fabs(S) - 1.f) * s.wheelLock;    // steering wheel angle past the lock
        t -= (S > 0 ? 1.f : -1.f) * c.softLock * over / (c.lockRange * kPi / 180.f);
    }
    // a soft knee into the device's limit
    const float a = std::fabs(t);
    const float k = a < 0.7f ? a : 0.7f + 0.3f * std::tanh((a - 0.7f) / 0.3f);
    o.force = s.sgn * (t < 0 ? -k : k);                              // S runs with sgn * n
    // Which way a device's constant force pushes is the device's to say (DirectInput: a positive
    // magnitude toward larger raw values). If a wheel does it the other way, every force pushes the
    // wheel away; ffb_invert turns it over. The host only says what it sees (well past the lock, still
    // moving outward fast against a strong pull back): an automatic flip also fired on a hand
    // turning hard through the soft lock and undid a right ffb_invert.
    const float dt = std::chrono::duration<float>(now - s.prevAt).count();
    if (dt > 0.f && dt < 0.1f && ratioOn(s) && s.strikes >= 0) {
        const float out = (S - s.prevS) / dt * (S > 0 ? 1.f : -1.f);
        const bool runaway = std::fabs(S) > 1.3f && out > 2.f && t * S < 0 && std::fabs(t) > 0.5f;
        s.strikes = runaway ? s.strikes + 1 : 0;
        if (s.strikes >= 6) {
            s.strikes = -1;   // (said once)
            std::fprintf(stderr, "[steer] the wheel ran on past the lock against the pull back: if the force pushes away from the centre, set ffb_invert %d in steering.cfg\n",
                         c.invert == 1 ? 0 : 1);
        }
    }
    s.prevS = S;
    s.prevAt = now;
    o.damping = c.damping * std::min(1.f, s.scale);
    if (s.told < 40 && now - s.toldAt > std::chrono::seconds(2)) {
        s.toldAt = now; ++s.told;
        std::fprintf(stderr, "[steer] wheel %+.3f (S %+.3f), centre %+.3f, strength %.3f, slip %+.2f deg, force %+.3f%s\n",
                     s.n, S, s.centre, s.strength, alpha * 180.f / kPi, o.force, ratioOn(s) ? "" : " (linear)");
    }
    return o;
}

uint32_t playerCar() { return st().player; }

}  // namespace steer

void guardSceneNext(x86::M& m);   // src/native/guards.cpp
void guardAheadCar(x86::M& m);    // src/native/guards.cpp
namespace drivetrain { void clutch(x86::M& m); void diff(x86::M& m); }   // src/drivetrain.cpp
namespace aero { void step(x86::M& m); }   // src/aero.cpp
namespace fx { void brakePatch(x86::M& m); }   // src/car_fx.cpp
namespace tyre { void groundTrace(x86::M& m); }   // src/tyre_model.cpp

namespace x86 {
// lift.py --patch (tools/lift_patches.txt)
void patchHit(M& m, uint32_t at) {
    if (at == 0x51183fu) { slrr::guardSceneNext(m); return; }
    if (at == 0x42dab1u) { slrr::guardAheadCar(m); return; }
    if (at == 0x45594eu) { slrr::drivetrain::clutch(m); return; }
    if (at == 0x4555e3u) { slrr::drivetrain::diff(m); return; }
    if (at == 0x456a57u) { slrr::aero::step(m); return; }
    if (at == 0x455c47u) { slrr::fx::brakePatch(m); return; }
    if (at == 0x45c10cu) { slrr::tyre::groundTrace(m); return; }
    if (at == 0x44f656u) {
        // The cockpit's steering wheel turned by car+0x1DAC, which the game's steering help (and the
        // host's) move; for a wheel user it shows the real wheel: its position over the wheel's own
        // travel (steering.cfg wheel_degrees), or the car's steering wheel lock when that is unset
        using namespace steer;
        State& s = st();
        std::lock_guard<std::mutex> lk(s.mu);
        if (!bound(s) || m.ebx != s.player || Clock::now() - s.rawAt > std::chrono::milliseconds(300)) return;
        const float X = s.wheelLock > 0.f ? s.wheelLock : 1.f;
        const float ang = cfg().wheelDegrees > 0 ? s.rawWheel * cfg().wheelDegrees * 0.5f * kPi / 180.f : X * s.rawWheel;
        m.ST(0) = ang;
        return;
    }
    if (at != 0x44e75bu) return;
    using namespace steer;
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    const uint32_t car = m.esi;
    s.cur = car;
    if (!car || car != s.player) return;
    const uint32_t type = m.r32(car + 0x1fbc);
    if (!type) return;
    slrr::hshift::step(m, car, type);   // an H-pattern shifter's gear (hshifter.cpp)
    const float Y = m.rf(type + 0xa0c);
    float X = m.rf(type + 0xa10);
    if (Y > 0.05f && Y < 1.6f && X > 0.3f && X < 20.f) {
        const bool told = type == s.toldType;
        if (!told) {
            s.toldType = type;
            std::fprintf(stderr, "[steer] the player's car: road wheels lock %.1f deg, its steering wheel %.0f deg lock to lock\n",
                         Y * 180.f / kPi, 2.f * X * 180.f / kPi);
        }
        // full_lock: the wheel's whole rotation (wheel_degrees) is this car's lock to lock. The
        // cockpit wheel turns by type+0xA10 x S (0x44F64A, its only use besides this file), so
        // setting that to the wheel's half-travel makes it turn exactly as the real one, and S is
        // then the wheel's own position, end to end.
        if (cfg().fullLock && cfg().wheelDegrees > 0 && bound(s) && std::fabs(X - halfTravel()) > 1e-4f) {
            X = halfTravel();
            m.wf(type + 0xa10, X);
            std::fprintf(stderr, "[steer] full lock: the wheel's %.0f deg are the car's lock to lock; the cockpit wheel turns the same\n",
                         cfg().wheelDegrees);
        }
        s.roadLock = Y; s.wheelLock = X;
    }
    float raw;
    std::memcpy(&raw, &m.ecx, 4);
    learn(s, raw);
    s.rawWheel = raw; s.rawAt = Clock::now();
    // while the host has not taken the wheel: what it sees, every 2 s for the first 30 s of driving
    if (!bound(s) && s.toldLearn < 15) {
        const auto now = Clock::now();
        if (now - s.learnAt > std::chrono::seconds(2)) {
            s.learnAt = now; ++s.toldLearn;
            std::fprintf(stderr, "[steer] learning: the car's input %+.3f, the wheel %s%+.3f, votes %d, agreement %.2f\n",
                         raw, s.haveN ? "" : "(not read) ", s.n, s.votes, s.agree);
        }
    }
    // Keyboard or controller (no wheel found): what a wheel user feels as the tyres' and caster's
    // pull, done to the steering itself. The front wheels drift toward where they would have no
    // slip (the FFB's centre) the more the player lets go of the steering; scaled by the in-game
    // steering help (its own slider; car+0x70 bit 0x200 is the help switched off) and
    // steering.cfg pad_align. The engine's steering help then works on the result as before.
    if (!bound(s)) {
        const auto now = Clock::now();
        const float dt = std::min(0.05f, std::chrono::duration<float>(now - s.padAt).count());
        s.padAt = now;
        const float help = (m.r32(car + 0x70) & 0x200u) ? 0.f : m.rf(type + 0xa20);
        const float v = tyre::frontSpeed(car);
        const bool fresh = now - s.forceAt < std::chrono::milliseconds(300);
        float target = raw;
        if (fresh && help > 0.f && cfg().padAlign > 0.f && v > 1.f) {
            // how firmly it is held: a key held down or a stick at full lock is the player's
            // steering, untouched (overdrive the fronts and they push wide); only as it is let
            // go do the wheels follow the tyres
            const float hands = std::min(1.f, std::fabs(raw) / 0.6f);
            const float w = std::min(1.f, cfg().padAlign * help * (1.f - hands) * std::min(1.f, v / 8.f));
            target = raw + w * (std::max(-1.f, std::min(1.f, s.centre)) - raw);
            if (!s.toldPad) {
                s.toldPad = true;
                std::fprintf(stderr, "[steer] keyboard/controller: self-aligning help on (steering help %.2f x pad_align %.2f)\n",
                             help, cfg().padAlign);
            }
        }
        s.padS += (target - s.padS) * std::min(1.f, dt / 0.06f);   // the wheels turn, they do not jump
        if (target == raw && std::fabs(s.padS - raw) < 1e-3f) s.padS = raw;
        const float S = std::max(-1.f, std::min(1.f, s.padS));
        std::memcpy(&m.ecx, &S, 4);
        return;
    }
    if (!ratioOn(s)) {
        if (cfg().wheelDegrees > 0 && bound(s) && !s.toldShort) {
            s.toldShort = true;
            std::fprintf(stderr, "[steer] the wheel (%.0f deg) turns less than this car's steering wheel: linear steering\n", cfg().wheelDegrees);
        }
        return;
    }
    const float S = std::max(-1.f, std::min(1.f, wheelS(s)));
    std::memcpy(&m.ecx, &S, 4);
}
}  // namespace x86

// Input_setLogicalAxisForce(axis, centre, strength): only the player's car sends it (Player_query
// 0x44, from the car step that is running), so it also says which car is the player's.
void h_steerAxisForce(x86::M& m) {
    {
        steer::State& s = steer::st();
        std::lock_guard<std::mutex> lk(s.mu);
        s.centre = m.rf(m.esp + 8);
        s.strength = m.rf(m.esp + 12);
        s.scale = std::max(0.f, std::min(2.f, m.rf(0x61ac40) / 10000.f));   // FFB_strength * 10000
        s.forceAt = steer::Clock::now();
        if (s.cur && s.player != s.cur) {
            s.player = s.cur;
            std::fprintf(stderr, "[steer] the player's car is %08x\n", s.player);
        }
    }
    h_gh_54d7f0(m);
}

}  // namespace slrr
