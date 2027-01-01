// SLRR 3.0 - clutch and differential (docs/drivetrain.md). Two patch points in the car step
// (Chassis_physWheelTick 0x454500; tools/lift_patches.txt), physics.cfg switches.
//
// The clutch (0x4558BB-0x45598C): the engine blends the crank's speed w_e' and the driven wheels'
// mean speed times the overall ratio, w_w G, toward their common speed V (inertia-weighted) by
// e k, e = 1 - clutch pedal. With the pedal up that locks them in one step whatever the torque:
// the clutch never slips. At 0x45594E (e just stored at [ebp+8], V at [ebp-0x34], st0 = w_w G,
// st1 = w_e'), e is held to what the clutch can pass: the crank's change I_e |V - w_e'| e k is
// an impulse in the step's own torque units (the crank gets sum / I_e a step), so
//     e <= C / (I_e |V - w_e'| k),   C = clutch_capacity x the engine's peak (2 T x multiplier).
//
// The differential (0x4554A0-0x455614): each driven wheel is pulled toward the driven wheels'
// mean spin by d x min(1, |d| c dt [type+0xA24]) (d = mean - spin): a viscous coupling whose
// strength is the transmission's diff_lock. At 0x4555E3 (st0 = that factor, st1 = d, ecx = the
// wheel) the factor becomes a torque limit instead: the wheel can be pulled by what the diff's
// lock torque J passes this step, factor = min(1, J / (I_w |d|)), I_w the driven wheels' inertia
// ([type+0xE4]) over their number. J by the model (diff_model):
//   original  the game's own viscous pull (left alone)
//   open      0
//   locked    everything (factor 1)
//   lsd       clutch type: preload + ramp |T_in|, ramp = 2 diff_lock on power, x lsd_decel off it
//             (1-way 0, 1.5-way 0.5, 2-way 1); diff_lock 1 locks, 0 is open
//   torsen    (TBR - 1) / (TBR + 1) |T_in|, TBR = 1 + 4 diff_lock (no preload: unloads lift-off)
// T_in = the engine's torque now times the overall ratio (both in the step's units).
#include "x86rt.h"
#include "x86host.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>

namespace slrr {
namespace engine { float peakTorque(uint32_t car); float torqueNow(uint32_t car); }
namespace drivetrain {
namespace {

enum Diff { D_ORIGINAL, D_OPEN, D_LOCKED, D_LSD, D_TORSEN };
struct Cfg {
    bool clutch = false; float capacity = 1.4f;
    int diff = D_ORIGINAL; float preload = 0.04f /* of the engine's peak */, decel = 0.5f;
    bool log = false;
};
bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }
bool apply(Cfg& c, const std::string& k, const std::string& v) {
    if (k == "clutch_limit") c.clutch = flag(v);
    else if (k == "clutch_capacity") c.capacity = std::max(0.3f, std::min(5.f, num(v)));
    else if (k == "diff_model") c.diff = v == "open" ? D_OPEN : v == "locked" ? D_LOCKED : v == "lsd" ? D_LSD : v == "torsen" ? D_TORSEN : D_ORIGINAL;
    else if (k == "lsd_preload") c.preload = std::max(0.f, std::min(1.f, num(v)));
    else if (k == "lsd_decel") c.decel = std::max(0.f, std::min(1.f, num(v)));
    else if (k == "drivetrain_log") c.log = flag(v);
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
    if (const char* e = std::getenv("SLRR_DRIVETRAIN"); e && *e == '0') { Cfg off; c = off; }
    static const char* names[] = {"original", "open", "locked", "lsd", "torsen"};
    std::fprintf(stderr, "[drivetrain] clutch limit %s (x%.2f the engine's peak), differential %s (preload %.2f, off-power %.2f)\n",
                 c.clutch ? "on" : "off", c.capacity, names[c.diff], c.preload, c.decel);
    return c;
}
const Cfg& cfg() { static const Cfg cc = load(); return cc; }

bool inHeap(uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= x86::space().heapNext; }

std::mutex gMu;
std::unordered_map<uint32_t, float> gRatio;   // car -> the overall ratio last step

}  // namespace

bool isSetting(const std::string& key) { Cfg c; return apply(c, key, "0"); }

// 0x45594E: hold the clutch's engagement to its torque
void clutch(x86::M& m) {
    const Cfg& c = cfg();
    const uint32_t car = m.ebx, ebp = m.ebp;
    const uint32_t type = m.r32(ebp - 0x5C);
    if (!inHeap(car, 0x2000) || !inHeap(type, 0x100)) return;
    const float G = m.rf(ebp - 0x10);
    { std::lock_guard<std::mutex> lk(gMu); if (std::isfinite(G)) gRatio[car] = G; }
    if (!c.clutch) return;
    const float e = m.rf(ebp + 8);
    const float V = m.rf(ebp - 0x34), we = (float)m.ST(1);
    const float Ie = m.rf(type + 0xE0), k = m.rf(0x5F1114u);
    const float peak = engine::peakTorque(car);
    if (!(e > 0.f) || !(Ie > 0.f) || !(peak > 0.f) || !std::isfinite(V) || !std::isfinite(we)) return;
    const float need = Ie * std::fabs(V - we) * std::max(1e-3f, k);
    const float C = c.capacity * peak;
    if (need * e > C) {
        const float e2 = C / need;
        m.wf(ebp + 8, e2);
        if (c.log) {
            static int told = 0;
            if (told++ < 40) std::fprintf(stderr, "[drivetrain] car %08x clutch slips: wants %.1f, holds %.1f (engagement %.2f -> %.2f), crank %.0f vs %.0f rpm\n",
                                         car, need * e, C, e, e2, we * 9.549f, V * 9.549f);
        }
    }
}

// 0x4555E3: the differential's lock as a torque
void diff(x86::M& m) {
    const Cfg& c = cfg();
    if (c.diff == D_ORIGINAL) return;
    const uint32_t car = m.ebx, w = m.ecx, type = m.edi;
    if (!inHeap(car, 0x2000) || !inHeap(type, 0x100) || !inHeap(w, 0x2B4)) return;
    const float d = (float)m.ST(1);
    float f;
    if (c.diff == D_OPEN) f = 0.f;
    else if (c.diff == D_LOCKED) f = 1.f;
    else {
        float G = 1.f;
        { std::lock_guard<std::mutex> lk(gMu); auto it = gRatio.find(car); if (it != gRatio.end()) G = std::fabs(it->second); }
        const float lock = std::max(0.f, std::min(1.f, m.rf(type + 0xA24)));
        const float peak = engine::peakTorque(car), now = engine::torqueNow(car);
        const float Tin = std::fabs(now) * std::max(0.5f, G);
        float J;
        if (c.diff == D_LSD) {
            if (lock >= 0.99f) J = 1e9f;
            else {
                const bool onPower = now > 0.05f * peak;
                const float ramp = 2.f * lock * (onPower ? 1.f : c.decel);
                J = (lock > 0.f ? c.preload * peak * std::max(0.5f, G) : 0.f) + ramp * Tin;
            }
        } else {   // torsen
            const float tbr = 1.f + 4.f * lock;
            J = (tbr - 1.f) / (tbr + 1.f) * Tin;
        }
        // the driven wheels' inertia at the wheels, shared
        int nd = 0;
        const uint32_t ctype = m.r32(m.ebp - 0xC);   // the car step's this: the car's type, which counts its wheels
        const uint32_t arr = m.r32(car + 0x13E4u), cnt = inHeap(ctype, 0x2000) ? m.r32(ctype + 0x1F40u) : 0u;
        if (inHeap(arr, 0x2B4) && cnt > 0 && cnt <= 16)
            for (uint32_t i = 0; i < cnt; ++i) if (std::fabs(m.rf(arr + 0x2B4u * i + 0xCCu)) > 1e-3f) ++nd;
        const float Iw = m.rf(type + 0xE4) / std::max(1, nd);
        f = Iw > 0.f && std::fabs(d) > 1e-6f ? std::min(1.f, J / (Iw * std::fabs(d))) : 1.f;
    }
    m.ST(0) = f;
}

}  // namespace drivetrain
}  // namespace slrr
