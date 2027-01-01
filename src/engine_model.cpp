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
#include "impact_damage.h"
#include "car_fx.h"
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
struct CarInfo { float claF = 0, claR = 0, cr = 0, tOpt = 0, tRange = 0, tMul = 1, pMax = 0, pWaste = 0; bool have = false; };
bool carInfo(uint32_t car, CarInfo& out);
namespace {

struct Cfg {
    bool throttleMap = false; float throttleLow = 4.f;      // exponent at 0 rpm (1 = linear)
                              float throttleHigh = 0.5f;    // ... at the top of the rev range
    bool friction = false;    float fr0 = 0.02f, fr1 = 0.03f, fr2 = 0.05f;   // share of peak torque: a + b x + c x^2 (2027-01-01: 10 % at the top, was 23 %, stacked on the pumping it made the revs fall like a handbrake)
    bool temp = false;        // engine temperature: cold oil drags, a hot engine loses power
    bool brake = false;       float brakeConst = 0.5f, brakePump = 1.f;
    bool heat = false;        float heatGain = 1.5f;
    bool turbo = false;       float spool = 0.6f, blowOff = 0.2f;        // s
    bool compression = false; float crRef = 9.8f;
    bool fuelUse = false;     float tankL = 50.f, bsfc = 0.30f;          // l, kg/kWh
    bool fuelStarve = false;  // an empty tank stops the engine (off: nothing fills a tank yet)
    bool log = false;
};

bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }

bool apply(Cfg& c, const std::string& k, const std::string& v) {
    if (k == "throttle_map") c.throttleMap = flag(v);
    else if (k == "throttle_map_low_rpm") c.throttleLow = std::max(1.f, std::min(8.f, num(v)));
    else if (k == "throttle_map_high_rpm") c.throttleHigh = std::max(0.2f, std::min(2.f, num(v)));
    else if (k == "engine_friction") c.friction = flag(v);
    else if (k == "engine_friction_idle") c.fr0 = std::max(0.f, std::min(0.5f, num(v)));
    else if (k == "engine_friction_linear") c.fr1 = std::max(0.f, std::min(0.5f, num(v)));
    else if (k == "engine_friction_square") c.fr2 = std::max(0.f, std::min(0.5f, num(v)));
    else if (k == "engine_temperature") c.temp = flag(v);
    else if (k == "engine_braking") c.brake = flag(v);
    else if (k == "engine_braking_constant") c.brakeConst = std::max(0.f, std::min(3.f, num(v)));
    else if (k == "engine_braking_pumping") c.brakePump = std::max(0.f, std::min(3.f, num(v)));
    else if (k == "fuel_heat") c.heat = flag(v);
    else if (k == "fuel_heat_gain") c.heatGain = std::max(0.f, std::min(5.f, num(v)));
    else if (k == "engine_log") c.log = flag(v);
    else if (k == "turbo_spool") c.turbo = flag(v);
    else if (k == "turbo_spool_time") c.spool = std::max(0.05f, std::min(5.f, num(v)));
    else if (k == "turbo_blow_off") c.blowOff = std::max(0.02f, std::min(2.f, num(v)));
    else if (k == "compression_model") c.compression = flag(v);
    else if (k == "compression_reference") c.crRef = std::max(6.f, std::min(16.f, num(v)));
    else if (k == "fuel_use") c.fuelUse = flag(v);
    else if (k == "fuel_starve") c.fuelStarve = flag(v);
    else if (k == "fuel_tank") c.tankL = std::max(1.f, std::min(500.f, num(v)));
    else if (k == "fuel_bsfc") c.bsfc = std::max(0.1f, std::min(1.f, num(v)));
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
    std::fprintf(stderr, "[engine-model] friction %s (%.2f + %.2f x + %.2f x^2 of the peak), temperature %s, throttle top exponent %.2f\n",
                 c.friction ? "on" : "off", c.fr0, c.fr1, c.fr2, c.temp ? "on" : "off", c.throttleHigh);
    std::fprintf(stderr, "[engine-model] part throttle %s (x%.1f at 0 rpm), engine braking %s (constant %.2f, pumping %.2f), "
                         "fuel heat %s (gain %.2f), turbo spool %s (%.2f s, blow-off %.2f s), compression %s (ref %.1f), "
                         "fuel use %s (%.0f l, %.2f kg/kWh)\n", c.throttleMap ? "on" : "off", c.throttleLow, c.brake ? "on" : "off",
                 c.brakeConst, c.brakePump, c.heat ? "on" : "off", c.heatGain, c.turbo ? "on" : "off", c.spool, c.blowOff,
                 c.compression ? "on" : "off", c.crRef, c.fuelUse ? "on" : "off", c.tankL, c.bsfc);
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
    if (std::isfinite(full) && full > 0.f) t.peak = full;   // (from the table: the engine's own peak)
    if (std::isfinite(now)) t.now = now;
}
float peakTorque(uint32_t car) { std::lock_guard<std::mutex> lk(gTqMu); auto it = gTq.find(car); return it == gTq.end() ? 0.f : it->second.peak; }
float torqueNow(uint32_t car) { std::lock_guard<std::mutex> lk(gTqMu); auto it = gTq.find(car); return it == gTq.end() ? 0.f : it->second.now; }

// Chassis.pmTellCar (mods/physics): per car, at 0x62AC10 + 64 i (i at 0x62AC0C, 8 entries):
// {car (int: getIndexedAddr(0x70) - 0x70), wing downforce ClA front, rear (m^2), compression ratio,
//  turbo rpm_opt, rpm_range, rpm_mul, P_max, P_waste (the dyno's, bar)}
namespace {
std::unordered_map<uint32_t, CarInfo> gInfo;
uint32_t gInfoSeen = 0;
void readMailbox(x86::M& m) {
    const uint32_t idx = m.r32(0x62AC0Cu);
    if (idx == gInfoSeen) return;
    if (idx - gInfoSeen > 64) gInfoSeen = idx - 8;
    while (gInfoSeen != idx) {
        const uint32_t a = 0x62AC10u + 64u * (gInfoSeen & 7u);
        CarInfo ci;
        const uint32_t car = m.r32(a);
        ci.claF = m.rf(a + 4); ci.claR = m.rf(a + 8); ci.cr = m.rf(a + 12);
        ci.tOpt = m.rf(a + 16); ci.tRange = m.rf(a + 20); ci.tMul = m.rf(a + 24); ci.pMax = m.rf(a + 28); ci.pWaste = m.rf(a + 32);
        ci.have = car >= 0x10000000u && std::isfinite(ci.claF) && std::isfinite(ci.cr);
        if (ci.have) {
            gInfo[car] = ci;
            if (cfg().log)
                std::fprintf(stderr, "[engine-model] car %08x: wings ClA %.2f front / %.2f rear m^2, CR %.2f, turbo opt %.0f range %.0f x%.2f, %.2f bar (waste %.2f)\n",
                             car, ci.claF, ci.claR, ci.cr, ci.tOpt, ci.tRange, ci.tMul, ci.pMax, ci.pWaste);
        }
        ++gInfoSeen;
    }
}
}
bool carInfo(uint32_t car, CarInfo& out) {
    std::lock_guard<std::mutex> lk(gTqMu);
    auto it = gInfo.find(car);
    if (it == gInfo.end()) return false;
    out = it->second;
    return true;
}

namespace {
struct EngineState { float boost = 0.f, fuelKg = -1.f; double logT = 0; };
std::unordered_map<uint32_t, EngineState> gState;
// the dyno's boost at an rpm (Chassis.GetCurrentTurboValue's pressure): bar over the air's
float boostAt(const CarInfo& ci, float rpm) {
    if (!(ci.tOpt > 0.f && ci.tRange > 0.f && ci.pMax > 0.f && ci.pWaste > 0.f)) return 0.f;
    const float v = 1.f - std::fabs(rpm * ci.tMul - ci.tOpt) / ci.tRange;
    return std::min(ci.pWaste, std::max(0.f, v) * ci.pMax);
}
}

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
        // the throttle plate passes most of what the engine can take at low rpm and little at high
        // rpm: the exponent falls from throttle_map_low_rpm to throttle_map_high_rpm (< 1: a small
        // opening gives less than its share up high, so a blip cannot rev it out)
        const float k = c.throttleLow + (c.throttleHigh - c.throttleLow) * x;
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
        f1 = f0 * std::min(2.5f, scale);
        m.wf(ebp - 0x14, f1);
    }
    // A cracked radiator (impact damage): the engine heats with it while it runs, faster with the revs
    if (const float rad = impact::radiator(car); rad > 0.f) {
        const float dt0 = m.rf(ebp + 0xC);
        if (dt0 > 0.f && dt0 < 0.1f && rpm > 300.f)
            m.wf(car + 0x1E5C, m.rf(car + 0x1E5C) + rad * 0.6f * (0.3f + rpm / 6000.f) * dt0);
    }
    // Engine temperature (car+0x1E5C, deg C; about 90 warm): cold oil drags (friction up to 2x at
    // 0 deg), a hot engine retards its spark and breathes hot air (-1.2 % a degree past 105, to -40 %)
    const float tempC = m.rf(car + 0x1E5C);
    float fricTemp = 1.f, powTemp = 1.f;
    if (c.temp && std::isfinite(tempC)) {
        if (tempC < 70.f) { fricTemp = 1.f + std::min(1.f, (70.f - tempC) / 70.f); powTemp = 1.f - 0.002f * (70.f - tempC); }
        if (tempC > 105.f) powTemp = std::max(0.6f, 1.f - 0.012f * (tempC - 105.f));
        T *= powTemp;
        m.st[m.top] = T;
    }
    // Real friction: rings, bearings, valve train and pumping grow with rpm (friction mean effective
    // pressure ~ a + b x + c x^2): about 2 % of the peak torque at idle, 10 % at the top. In the
    // step's own units (the peak as the step sums torque), against the rotation, never more than
    // stops the crank in this step.
    if (c.friction && rpm > 200.f) {
        const float peak = engine::peakTorque(car);
        const uint32_t tyAddr = type;
        const float Ie = m.rf(tyAddr + 0xE0), wc = m.rf(car + 0x1E18);
        if (peak > 0.f && Ie > 0.f && std::isfinite(wc)) {
            float Tf = peak * (c.fr0 + c.fr1 * x + c.fr2 * x * x) * fricTemp;
            // faded out toward idle: the game's idle control opens the throttle against its own
            // friction only, so it would stall against this
            // (no friction at all below idle: cranking, the starter only turns what the game had; a
            // car whose type gives no idle is taken at 800)
            float idle = m.rf(tyAddr + 0xEC);
            if (!(idle > 100.f && idle < 3000.f)) idle = 800.f;
            Tf *= std::max(0.f, std::min(1.f, (rpm - idle) / (0.5f * idle)));
            Tf = std::min(Tf, 0.9f * Ie * std::fabs(wc));
            const float dir = wc >= 0.f ? -1.f : 1.f;
            f1 = m.rf(ebp - 0x14) + dir * Tf;
            m.wf(ebp - 0x14, f1);
        }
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

    // Turbo spool, compression across the rev range, fuel use (per car, from Chassis.pmTellCar)
    float fTurbo = 1.f, fCr = 1.f, fuelLeft = -1.f;
    { std::lock_guard<std::mutex> lk(engine::gTqMu); engine::readMailbox(m); }   // (also for the aero's wings)
    if (c.turbo || c.compression || c.fuelUse) {
        using namespace engine;
        std::lock_guard<std::mutex> lk(gTqMu);
        const auto it = gInfo.find(car);
        const float dt0 = m.rf(ebp + 0xC), dt = dt0 > 0.f && dt0 < 0.1f ? dt0 : 0.001f;
        EngineState& es = gState[car];
        if (it != gInfo.end()) {
            const CarInfo& ci = it->second;
            // the dyno's table is at full boost for each rpm; the turbo reaches it over its spool
            // time (longer off boost, at low rpm), and dumps it through the blow-off on a lift:
            // torque ~ manifold pressure, so x (1 + b P) / (1 + P)
            const float P = boostAt(ci, rpm);
            if (c.turbo && P > 0.01f) {
                const float target = std::min(1.f, std::max(0.f, (th - 0.1f) / 0.8f));
                float tau = target > es.boost ? c.spool * std::max(0.5f, std::min(3.f, ci.tOpt / std::max(1.f, rpm * ci.tMul))) : c.blowOff;
                es.boost += (target - es.boost) * std::min(1.f, dt / tau);
                fTurbo = (1.f + es.boost * P) / (1.f + P);
            }
            // the dyno gives compression its due low down and nothing at the top; the Otto
            // efficiency 1 - CR^-0.3 says it is worth as much at every rpm: the rest, growing with rpm
            if (c.compression && ci.cr > 4.f && ci.cr < 25.f) {
                const float eta = 1.f - std::pow(ci.cr, -0.3f), eta0 = 1.f - std::pow(c.crRef, -0.3f);
                fCr = 1.f + (eta / eta0 - 1.f) * x;
            }
        }
        T *= fTurbo * fCr;
        // fuel: power x brake-specific consumption; an empty tank starves the engine
        if (c.fuelUse) {
            if (es.fuelKg < 0.f) es.fuelKg = c.tankL * 0.745f;
            const float kW = std::max(0.f, T * std::min(1.f, th) * w) / 1000.f;
            es.fuelKg = std::max(0.f, es.fuelKg - kW * c.bsfc / 3600.f * dt);
            if (es.fuelKg <= 0.f && c.fuelStarve) T = 0.f;
            fuelLeft = es.fuelKg / 0.745f;
            es.logT += dt;
            if (c.log && es.logT > 30.0) { es.logT = 0; std::fprintf(stderr, "[engine-model] car %08x fuel %.1f l left\n", car, fuelLeft); }
        }
        m.st[m.top] = T;
    }
    (void)fuelLeft;

    // wear, a blown engine, backfire (src/car_fx.cpp)
    {
        float dtE = m.rf(ebp + 0xC);
        if (!(dtE > 0.f && dtE < 0.1f)) dtE = 0.001f;
        const float T2 = fx::engine(car, rpm, topRpm, th, m.rf(car + 0x1E5C), dtE, T);
        if (T2 != T) { T = T2; m.st[m.top] = T; }
    }
    // for the drivetrain (src/drivetrain.cpp): the engine's peak torque and what it gives now, in the
    // units the step sums its torque in ([ebp-0x14], crank speed += sum / inertia)
    {
        const float mult = m.rf(car + 0x1DD0);
        const float k = std::isfinite(mult) && mult > 0.f && mult < 1e5f ? mult : 1.f;   // (some cars scale a small table by hundreds)
        // the peak from the engine's own table (pairs of rpm, torque at type+4): T here is scaled up at
        // a small throttle (part throttle: the step multiplies by the throttle afterwards), so the
        // largest T seen was up to 4x the engine's real peak and made the friction and the clutch too big
        float tabPeak = 0.f;
        if (n > 1 && n < 400 && inHeap(tab, 8u * (uint32_t)n))
            for (int i = 0; i < n; ++i) tabPeak = std::max(tabPeak, m.rf(tab + 8u * (uint32_t)i + 4u));
        const float peakNow = tabPeak > 0.f ? 2.f * tabPeak * k : 2.f * T * k * std::max(0.f, std::min(1.f, th));
        engine::noteTorque(car, peakNow, 2.f * T * k * std::max(0.f, std::min(1.f, th)));   // the step adds 2 torque throttle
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
