// SLRR 3.0 - brakes that heat, fade and glow; surfaces; backfire; an engine that can blow.
//
// BRAKES (brake_temperature 1). The car step (0x454500) works out each rolling wheel's resisting
// torque at 0x455C12:
//     (wheel+0xFC + car+0x1DB8 pedal) x engineType+0xD8 x wheel+0xD8
//   + engineType+0xDC x car+0x1DC0 handbrake x wheel+0xDC             (+ the 2.3.1 patch's drag)
// and at 0x455C47 takes it off the wheel's spin. Here, at 0x455C47: the brake part of it is worked
// out again and scaled by the pads' grip at the disc's temperature, and it heats the disc by its
// power (torque x spin). Each disc is a thermal mass (brake_disc_mass, 7 kg of iron at 460 J/kg K)
// cooled by the air, (8 + 2.5 v) W/K, and by radiation (0.12 m^2 at emissivity 0.8). The pads grip
// fully from 100 to brake_fade_start (400 deg C), falling to brake_fade_min (0.5) at
// brake_fade_full (750); cold they give 0.92. A 200-0 km/h stop of a 1.3 t car puts about 190 K
// into a front disc, so a few hard stops in a row fade them. The renderer makes a disc glow
// (brake_glow) from about 450 deg C: dull red, orange by 800, yellow at 1000.
//
// SURFACES (surfaces 1). The wheel's ground is the material at [[wheel+0x30]+0x94]: its friction at
// +0x50 (times the wheel's own, into wheel+0x1F0, which the tyre evaluator - and so the node-beam
// tyre's calibration - already uses) and a second value at +0x54. What was missing is that loose
// ground drags: a rolling resistance by the ground's friction, tarmac (0.95 and up) nothing extra,
// 0.75-0.95 (packed dirt, gravel) 0.02, 0.5-0.75 (grass) 0.05, below (sand, mud) 0.10, of the
// wheel's load, at the wheel (added to its resisting torque). surface_log names each new ground a
// player's wheel meets, with both values, so the classes can be set from what the maps hold.
//
// ENGINE (engine_wear 1). Past the end of its torque table by more than 2 % an engine wears,
// (over - 0.02) x 4 a second (10 % over for 2 s: 0.64), and above 120 deg C by (T - 120) / 100 a
// second. Worn, it loses up to 30 % of its torque; at 1 it blows: a bang, then 5 % of its torque,
// and smoke (the renderer). A repair (the car's) makes it whole.
//
// BACKFIRE (backfire 1). Lifting off from high in the revs (over 55 % of the table's end, the
// throttle from over 0.5 to under 0.05 within 0.4 s) fires 2-6 pops over 0.7 s, more with a
// turbo's blow-off or a rich mixture's unburnt fuel (backfire_chance scales). The pops are made
// here: a short burst of noise through a falling low-pass with a thump under it.
#include "car_fx.h"

#include "x86rt.h"
#include "x86host.h"
#include "steering.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace slrr {
namespace fx {
namespace {

struct Cfg {
    bool brakes = false, glow = true, surfaces = false, surfaceLog = false, wear = false, backfire = false, log = false;
    float discMass = 7.f, fadeStart = 400.f, fadeFull = 750.f, fadeMin = 0.5f;
    float backfireChance = 1.f, volume = 1.f;
};
bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }
bool apply(Cfg& c, const std::string& k, const std::string& v) {
    if (k == "brake_temperature") c.brakes = flag(v);
    else if (k == "brake_glow") c.glow = flag(v);
    else if (k == "brake_disc_mass") c.discMass = std::max(1.f, std::min(40.f, num(v)));
    else if (k == "brake_fade_start") c.fadeStart = num(v);
    else if (k == "brake_fade_full") c.fadeFull = num(v);
    else if (k == "brake_fade_min") c.fadeMin = std::max(0.05f, std::min(1.f, num(v)));
    else if (k == "surfaces") c.surfaces = flag(v);
    else if (k == "surface_log") c.surfaceLog = flag(v);
    else if (k == "engine_wear") c.wear = flag(v);
    else if (k == "backfire") c.backfire = flag(v);
    else if (k == "backfire_chance") c.backfireChance = std::max(0.f, std::min(5.f, num(v)));
    else if (k == "car_fx_volume") c.volume = std::max(0.f, std::min(3.f, num(v)));
    else if (k == "car_fx_log") c.log = flag(v);
    else return false;
    return true;
}
Cfg load() {
    Cfg c;
    std::ifstream f(x86::gameRoot() + "/physics.cfg");
    std::string line;
    while (std::getline(f, line)) {
        if (const size_t h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream ss(line);
        std::string k, v;
        if (ss >> k >> v) apply(c, k, v);
    }
    if (c.fadeFull <= c.fadeStart + 10.f) c.fadeFull = c.fadeStart + 10.f;
    std::fprintf(stderr, "[car-fx] brakes %s (disc %.0f kg, fade %.0f-%.0f deg C to x%.2f, glow %s), surfaces %s%s, engine wear %s, backfire %s (x%.1f)\n",
                 c.brakes ? "on" : "off", c.discMass, c.fadeStart, c.fadeFull, c.fadeMin, c.glow ? "on" : "off", c.surfaces ? "on" : "off",
                 c.surfaceLog ? " (logged)" : "", c.wear ? "on" : "off", c.backfire ? "on" : "off", c.backfireChance);
    return c;
}
const Cfg& cfg() { static const Cfg c = load(); return c; }

bool inHeap(uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= x86::space().heapNext; }

constexpr float kAmb = 25.f;
struct Disc { float temp = kAmb; float fz = 0.f; };
struct CarState {
    uint32_t type = 0;
    uint32_t wheels[4] = {0, 0, 0, 0};
    float mount[4][3] = {}, radius[4] = {};
    int n = 0;
    // engine
    float wear = 0.f; bool blown = false;
    float prevTh = 0.f, highThAgo = 99.f;
    int popsLeft = 0; float popIn = 0.f;
    // where it is, while something on it is hot
    bool hot = false; float rot[3][3] = {}, pos[3] = {};
    long steps = 0;
};
std::mutex gMu;
std::unordered_map<uint32_t, Disc> gDisc;
std::unordered_map<uint32_t, CarState> gCar;
std::unordered_set<uint32_t> gGrounds;
std::mt19937 gRng(12345);
float rnd() { return std::uniform_real_distribution<float>(0.f, 1.f)(gRng); }

float padGrip(float t, const Cfg& c) {
    if (t < 100.f) return 0.92f + 0.08f * std::max(0.f, t - kAmb) / (100.f - kAmb);
    if (t <= c.fadeStart) return 1.f;
    const float u = std::min(1.f, (t - c.fadeStart) / (c.fadeFull - c.fadeStart));
    return 1.f - (1.f - c.fadeMin) * u;
}
float groundDrag(float friction) {
    if (!std::isfinite(friction) || friction >= 0.95f) return 0.f;
    if (friction >= 0.75f) return 0.02f;
    if (friction >= 0.5f) return 0.05f;
    return 0.10f;
}

// ---- the host's sounds ----
struct Voice { int kind; float t = 0.f, amp = 1.f, pan = 0.f, lp = 0.f, lp2 = 0.f; uint32_t seed; };
std::mutex gSndMu;
std::vector<Voice> gVoices;
void play(int kind, float amp) {
    std::lock_guard<std::mutex> lk(gSndMu);
    if (gVoices.size() > 24) return;
    Voice v; v.kind = kind; v.amp = amp; v.pan = 0.f; v.seed = (uint32_t)(rnd() * 4e9f);
    gVoices.push_back(v);
}

}  // namespace

bool isSetting(const std::string& key) { Cfg c; return apply(c, key, "0"); }

void noteLoad(uint32_t wheel, float fz) {
    if (!std::isfinite(fz)) return;
    std::lock_guard<std::mutex> lk(gMu);
    gDisc[wheel].fz = fz;
}

void brakePatch(x86::M& m) {
    const Cfg& c = cfg();
    if (!c.brakes && !c.surfaces) return;
    const uint32_t w = m.esi, car = m.ebx, etype = m.r32(m.ebp - 0x5C);
    if (!inHeap(w, 0x2B4) || !inHeap(car, 0x2000) || !inHeap(etype, 0x100)) return;
    float dt = m.rf(m.ebp + 0xC);
    if (!(dt > 0.f && dt < 0.1f)) dt = 0.001f;
    double T = m.ST(0);
    const float omega = m.rf(w + 0xC0);
    std::lock_guard<std::mutex> lk(gMu);
    Disc& d = gDisc[w];
    if (c.brakes) {
        const float Tb = (m.rf(w + 0xFC) + m.rf(car + 0x1DB8)) * m.rf(etype + 0xD8) * m.rf(w + 0xD8) +
                         m.rf(etype + 0xDC) * m.rf(car + 0x1DC0) * m.rf(w + 0xDC);
        if (std::isfinite(Tb) && Tb > 0.f) {
            const float g = padGrip(d.temp, c);
            T -= Tb * (1.f - g);
            const float P = Tb * g * std::fabs(omega);                    // W
            d.temp += P * dt / (c.discMass * 460.f);
            d.temp = std::min(d.temp, 1400.f);
        }
    }
    if (c.surfaces) {
        const uint32_t wo = m.r32(w + 0x30), mat = inHeap(wo, 0x98) ? m.r32(wo + 0x94) : 0u;
        if (inHeap(mat, 0x58)) {
            const float fr = m.rf(mat + 0x50);
            const float crr = groundDrag(fr);
            if (crr > 0.f && d.fz > 0.f) T += crr * d.fz * m.rf(w + 0x60);
            if (c.surfaceLog && car == steer::playerCar() && gGrounds.insert(mat).second)
                std::fprintf(stderr, "[surface] a new ground under the player: material %08x, friction %.3f, second value %.3f -> drag %.2f of the load\n",
                             mat, fr, m.rf(mat + 0x54), crr);
        }
    }
    m.ST(0) = T;
}

void carStep(x86::M& m, uint32_t car, uint32_t carType) {
    const Cfg& c = cfg();
    if (!c.brakes && !c.wear) return;
    const uint32_t arr = m.r32(car + 0x13E4u), cnt = inHeap(carType, 0x2000) ? m.r32(carType + 0x1F40u) : 0u;
    if (!inHeap(arr, 0x2B4u * 4) || cnt < 1 || cnt > 16) return;
    float dt = m.rf(m.ebp + 0xC);
    if (!(dt > 0.f && dt < 0.1f)) dt = 0.001f;
    std::lock_guard<std::mutex> lk(gMu);
    CarState& cs = gCar[car];
    cs.type = carType;
    cs.n = (int)std::min<uint32_t>(cnt, 4);
    for (int i = 0; i < cs.n; ++i) {
        const uint32_t w = arr + 0x2B4u * (uint32_t)i;
        cs.wheels[i] = w;
        for (int k = 0; k < 3; ++k) cs.mount[i][k] = m.rf(w + 0x78u + 4u * (uint32_t)k);
        cs.radius[i] = m.rf(w + 0x60);
        if (!c.brakes) continue;
        // a check for scripted runs: SLRR_BRAKE_POKE=<steps> sets each car's discs to 900 deg C at its own step N
        static const long poke = std::getenv("SLRR_BRAKE_POKE") ? std::atol(std::getenv("SLRR_BRAKE_POKE")) : -1;
        if (i == 0) ++cs.steps;
        if (poke > 0 && cs.steps == poke) { gDisc[w].temp = 900.f; std::fprintf(stderr, "[car-fx] poke: car %08x wheel %d disc at 900 deg C\n", car, i); }
        // the disc cools: the air over it, faster with speed, and its own glow
        Disc& d = gDisc[w];
        if (d.temp <= kAmb + 0.05f) continue;
        const float v = std::fabs(m.rf(w + 0xC0) * m.rf(w + 0x60));
        const float Tk = d.temp + 273.f, Ta = kAmb + 273.f;
        const float q = (8.f + 2.5f * v) * (d.temp - kAmb) + 5.67e-8f * 0.12f * 0.8f * (Tk * Tk * Tk * Tk - Ta * Ta * Ta * Ta);
        d.temp = std::max(kAmb, d.temp - q * dt / (c.discMass * 460.f));
    }
    // a hot car's pose, for the renderer
    float hottest = 0.f;
    for (int i = 0; i < cs.n; ++i) { auto d = gDisc.find(cs.wheels[i]); if (d != gDisc.end()) hottest = std::max(hottest, d->second.temp); }
    cs.hot = hottest > 400.f || cs.blown;
    if (cs.hot) {
        uint32_t body = m.r32(car + 0x13BCu);
        for (int i = 0; i < 8 && inHeap(body, 0x220) && (m.r32(body + 0x58) & 4u); ++i) body = m.r32(body + 0x20);
        if (inHeap(body, 0x220)) {
            const uint32_t k = m.r32(body + 0x20C);
            const uint32_t st = body + 0x64u + 0xD4u * (k > 1u ? 0u : k);
            for (int i = 0; i < 3; ++i) {
                cs.pos[i] = m.rf(st + 4u * (uint32_t)i);
                for (int j = 0; j < 3; ++j) cs.rot[i][j] = m.rf(st + 0x40u + 0x10u * (uint32_t)i + 4u * (uint32_t)j);
            }
        } else cs.hot = false;
    }
}

float engine(uint32_t car, float rpm, float topRpm, float th, float tempC, float dt, float T) {
    const Cfg& c = cfg();
    if (!c.wear && !c.backfire) return T;
    if (!(dt > 0.f && dt < 0.1f)) dt = 0.001f;
    const bool player = car == steer::playerCar();
    std::lock_guard<std::mutex> lk(gMu);
    CarState& cs = gCar[car];
    if (c.wear) {
        const float over = rpm / std::max(1000.f, topRpm) - 1.f;
        float dw = 0.f;
        if (over > 0.02f && over < 1.f) dw += (over - 0.02f) * 4.f * dt;   // (not the game's own queries far off the table)
        if (std::isfinite(tempC) && tempC > 120.f) dw += (tempC - 120.f) / 100.f * dt;
        if (dw > 0.f && !cs.blown) {
            const float was = cs.wear;
            cs.wear = std::min(1.f, cs.wear + dw);
            if (c.log && (int)(was * 10) != (int)(cs.wear * 10))
                std::fprintf(stderr, "[car-fx] car %08x: engine worn %.0f %% (%.0f rpm of %.0f, %.0f deg C)\n", car, 100.f * cs.wear, rpm, topRpm, tempC);
            if (cs.wear >= 1.f) {
                cs.blown = true;
                std::fprintf(stderr, "[car-fx] car %08x: the engine blew (%.0f rpm, %.0f deg C)\n", car, rpm, tempC);
                if (player) play(1, 1.f);
            }
        }
        T *= cs.blown ? 0.05f : 1.f - 0.3f * cs.wear;
    }
    if (c.backfire && player) {
        cs.highThAgo += dt;
        if (th > 0.5f) cs.highThAgo = 0.f;
        const bool lifted = th < 0.05f && cs.prevTh >= 0.05f && cs.highThAgo < 0.4f && rpm > 0.55f * topRpm;
        cs.prevTh = th;
        if (lifted && cs.popsLeft == 0 && rnd() < std::min(1.f, 0.6f * c.backfireChance)) {
            cs.popsLeft = 2 + (int)(rnd() * 5.f * std::min(2.f, c.backfireChance));
            cs.popIn = 0.03f + 0.08f * rnd();
        }
        if (cs.popsLeft > 0) {
            cs.popIn -= dt;
            if (cs.popIn <= 0.f) {
                play(0, 0.5f + 0.5f * rnd());
                --cs.popsLeft;
                cs.popIn = 0.05f + 0.15f * rnd();
                if (c.log && cs.popsLeft == 0) std::fprintf(stderr, "[car-fx] car %08x: backfire\n", car);
            }
            if (th > 0.3f) cs.popsLeft = 0;
        }
    }
    return T;
}

void repaired(uint32_t car) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gCar.find(car);
    if (it != gCar.end()) { it->second.wear = 0.f; it->second.blown = false; }
}

bool heatOf(uint32_t car, Heat& out) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gCar.find(car);
    if (it == gCar.end()) return false;
    const CarState& cs = it->second;
    out.n = cs.n; out.hottest = 0.f; out.smoke = cs.blown;
    for (int i = 0; i < cs.n; ++i) {
        std::memcpy(out.disc[i], cs.mount[i], 12);
        out.discR[i] = cs.radius[i];
        auto d = gDisc.find(cs.wheels[i]);
        out.temp[i] = d != gDisc.end() ? d->second.temp : kAmb;
        out.hottest = std::max(out.hottest, out.temp[i]);
    }
    return true;
}

bool hotCarNear(const float pos[3], float tol, HotCar& out) {
    std::lock_guard<std::mutex> lk(gMu);
    for (const auto& kv : gCar) {
        const CarState& cs = kv.second;
        if (!cs.hot) continue;
        const float dx = cs.pos[0] - pos[0], dy = cs.pos[1] - pos[1], dz = cs.pos[2] - pos[2];
        if (dx * dx + dy * dy + dz * dz > tol * tol) continue;
        out.car = kv.first;
        std::memcpy(out.rot, cs.rot, 36); std::memcpy(out.pos, cs.pos, 12);
        Heat& h = out.heat;
        h.n = cs.n; h.smoke = cs.blown; h.hottest = 0.f;
        for (int i = 0; i < cs.n; ++i) {
            std::memcpy(h.disc[i], cs.mount[i], 12); h.discR[i] = cs.radius[i];
            auto d = gDisc.find(cs.wheels[i]);
            h.temp[i] = d != gDisc.end() ? d->second.temp : kAmb;
            h.hottest = std::max(h.hottest, h.temp[i]);
        }
        return true;
    }
    return false;
}

void mix(float* out, int frames, int rate) {
    if (frames <= 0 || rate <= 0) return;
    const float vol = cfg().volume;
    std::lock_guard<std::mutex> lk(gSndMu);
    if (gVoices.empty()) return;
    const float dt = 1.f / rate;
    for (Voice& v : gVoices) {
        // 0 a pop: 60 ms of noise through a low-pass falling from 3 kHz, a 70 Hz thump under it
        // 1 a blow: 0.6 s of heavier noise and a 45 Hz thump, then a rattle
        const float len = v.kind == 0 ? 0.09f : 0.8f;
        for (int i = 0; i < frames && v.t < len; ++i, v.t += dt) {
            v.seed = v.seed * 1664525u + 1013904223u;
            const float noise = ((v.seed >> 8) & 0xFFFF) / 32768.f - 1.f;
            const float env = v.kind == 0 ? std::exp(-v.t / 0.018f) : std::exp(-v.t / 0.15f);
            const float fc = v.kind == 0 ? 3000.f * std::exp(-v.t / 0.02f) + 300.f : 1800.f * std::exp(-v.t / 0.2f) + 150.f;
            const float a = 1.f - std::exp(-2.f * 3.14159f * fc * dt);
            v.lp += a * (noise - v.lp);
            v.lp2 += a * (v.lp - v.lp2);
            const float thump = std::sin(2.f * 3.14159f * (v.kind == 0 ? 70.f : 45.f) * v.t) * std::exp(-v.t / (v.kind == 0 ? 0.03f : 0.25f));
            const float s = vol * v.amp * (v.kind == 0 ? 0.9f : 1.2f) * (env * 1.6f * v.lp2 + 0.7f * thump);
            out[2 * i] += s;
            out[2 * i + 1] += s;
        }
    }
    gVoices.erase(std::remove_if(gVoices.begin(), gVoices.end(), [](const Voice& v) { return v.t >= (v.kind == 0 ? 0.09f : 0.8f); }), gVoices.end());
}

}  // namespace fx
}  // namespace slrr
