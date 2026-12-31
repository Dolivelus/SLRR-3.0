// SLRR 3.0 - the engine while driving: part throttle, engine braking, and the heat lean or
// knocking running makes (docs/fuel-model.md). One hook, on the full-throttle torque lookup the
// car step makes once per step (0x43BE70, called at 0x4547FC with (rpm, type); ebx = the car,
// ebp = the step's frame), switched in physics.cfg and passing straight through when off.
//
// What the step does around it (Slrr_GI.exe 0x454701-0x454ACA):
//   friction  [ebp-4] = 0.05 [type+0x14] w friction_fwd (rev backwards), bounded, then copied
//             to the step's torque sum [ebp-0x14] just before the lookup;
//   torque    [ebp-0x10] = table(rpm) x car+0x1DD0 (dyno.torque x wear);
//   idle      below rpm_idle the throttle [ebp-0x18] is raised to hold it;
//   sum       [ebp-0x14] += 2 torque throttle;
//   heat      car+0x1E5C (temperature) += heat dt / car+0x1E58 (engine_mass x 8000).
#include "x86rt.h"
#include "x86host.h"
#include "x86verify.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <sstream>
#include <string>

namespace slrr {
namespace engine {
namespace {

struct Cfg {
    bool throttleMap = false; float throttleLow = 4.f;      // exponent at 0 rpm (1 = linear)
    bool brake = false;       float brakeConst = 0.5f, brakePump = 1.f;
    bool heat = false;        float heatGain = 1.5f;
    bool log = false;
};

bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }

bool apply(Cfg& c, const std::string& k, const std::string& v) {
    if (k == "throttle_map") c.throttleMap = flag(v);
    else if (k == "throttle_map_low_rpm") c.throttleLow = std::max(1.f, std::min(8.f, num(v)));
    else if (k == "engine_braking") c.brake = flag(v);
    else if (k == "engine_braking_constant") c.brakeConst = std::max(0.f, std::min(3.f, num(v)));
    else if (k == "engine_braking_pumping") c.brakePump = std::max(0.f, std::min(3.f, num(v)));
    else if (k == "fuel_heat") c.heat = flag(v);
    else if (k == "fuel_heat_gain") c.heatGain = std::max(0.f, std::min(5.f, num(v)));
    else if (k == "engine_log") c.log = flag(v);
    else return false;
    return true;
}

Cfg load() {
    Cfg c;
    std::ifstream f(x86::gameRoot() + "/physics.cfg");
    std::string line;
    while (std::getline(f, line)) {
        line = line.substr(0, line.find('#'));
        std::istringstream ss(line);
        std::string k, v;
        if (ss >> k >> v) apply(c, k, v);
    }
    if (const char* e = std::getenv("SLRR_ENGINE"); e && *e == '0') { Cfg off; off.log = c.log; c = off; }
    std::fprintf(stderr, "[engine-model] part throttle %s (x%.1f at 0 rpm), engine braking %s (constant %.2f, pumping %.2f), "
                         "fuel heat %s (gain %.2f)\n", c.throttleMap ? "on" : "off", c.throttleLow, c.brake ? "on" : "off",
                 c.brakeConst, c.brakePump, c.heat ? "on" : "off", c.heatGain);
    return c;
}

const Cfg& cfg() { static const Cfg c = load(); return c; }

// Chassis.pmTellHeat: starter_torque (type+0xCC) = whole + 0.0005 + code/1000,
// heat = 0.7 + code/450; anything else is no message (1).
float heatOf(float st) {
    const float frac = st - std::floor(st);
    const float q = (frac - 0.0005f) / 0.001f;
    const float code = std::round(q);
    if (frac < 0.0004f || std::fabs(q - code) > 0.2f || code < 0 || code > 999) return 1.f;
    return 0.7f + code / 450.f;
}

}  // namespace

bool isSetting(const std::string& key) { Cfg c; return apply(c, key, "0"); }

namespace {
struct TorqueSeen { float peak = 0, now = 0; };
std::mutex gTqMu;
std::unordered_map<uint32_t, TorqueSeen> gTq;
}
void noteTorque(uint32_t car, float full, float now) {
    std::lock_guard<std::mutex> lk(gTqMu);
    TorqueSeen& t = gTq[car];
    if (std::isfinite(full)) t.peak = std::max(t.peak, full);
    if (std::isfinite(now)) t.now = now;
}
float peakTorque(uint32_t car) { std::lock_guard<std::mutex> lk(gTqMu); auto it = gTq.find(car); return it == gTq.end() ? 0.f : it->second.peak; }
float torqueNow(uint32_t car) { std::lock_guard<std::mutex> lk(gTqMu); auto it = gTq.find(car); return it == gTq.end() ? 0.f : it->second.now; }

}  // namespace engine

void h_engineTorque(x86::M& m) {
    const engine::Cfg& c = engine::cfg();
    const uint32_t car = m.ebx, type = m.r32(m.esp + 8);
    // From other callers ebx is not a car: only read through pointers that land in the heap.
    const auto inHeap = [](uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= x86::space().heapNext; };
    const bool ours = (c.throttleMap || c.brake || c.heat || c.log) && inHeap(car, 0x2000) && inHeap(type, 0x100) &&
                      m.r32(car + 0x1FBC) == type;
    const float rpm = m.rf(m.esp + 4);
    const uint32_t ebp = m.ebp;
    x86::translated(0x43BE70u)(m);
    if (!ours) return;

    float T = (float)m.st[m.top];
    const float th = m.rf(car + 0x1DB4);
    const int n = (int)m.r32(type);
    const uint32_t tab = m.r32(type + 4);
    const float topRpm = (n > 1 && n < 400 && inHeap(tab, 8u * (uint32_t)n)) ? m.rf(tab + 8u * (uint32_t)(n - 1)) : 8000.f;
    const float x = std::max(0.f, std::min(1.f, rpm / std::max(1000.f, topRpm)));
    float factor = 1.f;

    // Part throttle: a throttle plate passes most of the air an engine can take at low rpm and
    // little at high rpm, so torque rises fast with the pedal low down and nearly linearly near
    // the top: torque fraction 1 - (1 - th)^k, k from throttle_map_low_rpm at 0 rpm to 1 at the
    // top of the table. (The step multiplies by the throttle afterwards, so this returns the
    // table times fraction / throttle.)
    if (c.throttleMap && T > 0.f) {
        const float k = c.throttleLow + (1.f - c.throttleLow) * x;
        if (th >= 0.999f) factor = 1.f;
        else if (th > 0.02f) factor = (1.f - std::pow(1.f - th, k)) / th;
        else factor = k;   // the slope at a closed throttle (the idle control works on it)
        T *= factor;
        m.st[m.top] = T;
    }

    // Engine braking: the game's friction is only viscous (in proportion to crank speed). Add
    // a constant part (rings, bearings, valve train) and, with the throttle shut, pumping
    // against the vacuum. As a scale on the step's friction, so its sign and bound carry over.
    const float w = rpm * 0.10472f;
    float f0 = m.rf(ebp - 0x14), f1 = f0;
    if (c.brake && w > 10.f && f0 != 0.f) {
        const float scale = 1.f + c.brakeConst * (105.f / w) + c.brakePump * (1.f - std::min(1.f, th));
        f1 = f0 * std::min(4.f, scale);
        m.wf(ebp - 0x14, f1);
    }

    // Heat from lean or knocking running (Chassis.pmFuel), on top of the engine's own: a share
    // of the output power, into the engine's thermal mass.
    float dT = 0.f, h = 1.f;
    if (c.heat) {
        h = engine::heatOf(m.rf(type + 0xCC));
        const float dt = m.rf(ebp + 0xC);
        const float C = m.rf(car + 0x1E58);
        if (h != 1.f && dt > 0.f && dt < 0.1f && C > 1.f) {
            const float P = std::max(0.f, T * std::min(1.f, th) * w);
            dT = std::max(-0.05f, std::min(0.05f, (h - 1.f) * c.heatGain * P * dt / C));
            m.wf(car + 0x1E5C, m.rf(car + 0x1E5C) + dT);
        }
    }

    // for the drivetrain (src/drivetrain.cpp): the engine's peak torque and what it gives now, in the
    // units the step sums its torque in ([ebp-0x14], crank speed += sum / inertia)
    {
        const float mult = m.rf(car + 0x1DD0);
        const float k = std::isfinite(mult) && mult > 0.f && mult < 100.f ? mult : 1.f;
        engine::noteTorque(car, 2.f * T * k, 2.f * T * k * std::max(0.f, std::min(1.f, th)));   // the step adds 2 torque throttle
    }

    if (c.log) {   // Chassis.pmFuel's results, as cars are assembled (0x62AA0C index, 0x62AA10 + 32 i)
        static uint32_t seen = 0;
        const uint32_t idx = m.r32(0x62AA0Cu);
        while (seen != idx && idx - seen < 64) {
            const uint32_t a = 0x62AA10u + 32u * (seen & 7u);
            std::fprintf(stderr, "[fuel] lambda %.2f, CR %.2f (knock %.2f), heat x%.2f: %.1f Nm, %.1f hp (the game's: %.1f Nm, %.1f hp)\n",
                         m.rf(a), m.rf(a + 4), m.rf(a + 8), m.rf(a + 12), m.rf(a + 16), m.rf(a + 20), m.rf(a + 24), m.rf(a + 28));
            ++seen;
        }
        if (idx - seen >= 64) seen = idx;
    }
    if (c.log) {
        static double since = 0;
        const float dt = m.rf(ebp + 0xC);
        since += (dt > 0.f && dt < 0.1f) ? dt : 0.001;
        if (since > 3.0 && rpm > 300.f) {
            since = 0;
            std::fprintf(stderr, "[engine-model] car %08x rpm %.0f throttle %.2f torque %.1f (x%.2f) friction %.2f -> %.2f "
                                 "temp %.1f heat x%.2f (+%.4f/step) mass %.0f\n",
                         car, rpm, th, T, factor, f0, f1, m.rf(car + 0x1E5C), h, dT, m.rf(car + 0x1E58));
        }
    }
}

}  // namespace slrr
