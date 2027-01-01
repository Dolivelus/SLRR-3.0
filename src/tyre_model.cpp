// SLRR 3.0 - tyre deformation and suspension in the engine (docs/tyre-model.md).
//
// Three hooks, each a pass-through to the translation when its parts are off:
//
//  - Chassis_pacejkaForceClamp 0x43BA80 (thiscall, ecx = wheel+0x1E8, (slip, Fz) -> st0), only
//    when called from the wheel step (0x456357; told by ecx being a wheel of the caller frame's
//    car, since the lifted call leaves no return address). The caller's frame (0x454500)
//    holds the combined slip S [ebp-0x14], its direction th [ebp-0x10], the car in ebx (its wheels: an array at [car+0x13E4]),
//    dt [ebp+0xC] and the wheel's stiffness before the step's load scaling [ebp-0xEC]; after the
//    call the step splits the force by th, and stores S and th at wheel+0x154 / +0x150 (where
//    the FFB reads them). Here: sidewall flex (a distance lag on the lateral slip) and camber.
//  - the wheel spring's solve 0x491100 (thiscall, ecx = the constraint, wheel+0x30): the
//    constraint's rate +0x44, bound/rebound damping +0x48/+0x4C, rest/max/min length
//    +0x34/+0x38/+0x3C, last length +0xD8 and closing speed +0xE0. Here: motion ratio, the
//    tyre's vertical spring in series, progressive bump rubbers, a two-stage damper. Each is
//    a change of the coefficients for this step only (written before, put back after).
//  - FFB: steering.cpp asks ffbAxisTorque() for caster trail, kingpin jacking and scrub.
//
// Scripts tell the host what it cannot see in two rings in memory the game never uses
// (0x62A800, checked: zero and referenced nowhere in Slrr_GI.exe):
//   0x62A80C index, 0x62A810 + 16*i: {tyre stiffness (key: wheel slot 4), pressure bar,
//            vertical stiffness N/m, 0}     (physics mod Tyre.pmMailbox)
//   0x62A908 index, 0x62A910 + 16*i: {side*VICx (key: wheel+0x27C), camber roll rad (key),
//            caster deg, 0}                  (physics mod MrSir struts)
#include "tyre_model.h"
#include "nodebeam_tyre.h"
#include "steering.h"
#include "tyre_squeal.h"
#include "impact_damage.h"
#include "car_fx.h"
#include "ground_mesh.h"
#include "x86rt.h"
#include "x86host.h"
#include "x86verify.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace slrr {
namespace tyre {
namespace {

constexpr float kPi = 3.14159265f;
constexpr float kDeg = kPi / 180.f;

struct Cfg {
    // tyre
    bool relax = false;      float sigma = 0.45f, relaxV0 = 1.5f; int relaxAxis = 0;
    bool camber = false;     float camberGain = 0.045f, camberOpt = 2.5f, rollDeg = 4.f;
    bool tyreSpring = false; float ktDefault = 220000.f;
    // the tyre's own shape against the ground (tyre_contact): rays from a rounded-shoulder tyre
    bool contact = false, contactAll = false, contactLog = false; int cLat = 5, cAng = 7;
    float cSpan = 35.f, cShape = 4.f, cRound = 0.5f, cRefresh = 0.001f, cMaxJump = 0.15f;
    // suspension
    float mrFront = 1.f, mrRear = 1.f;
    bool bumpStops = false;  float bumpLen = 0.03f, bumpRate = 4.f;
    bool knee = false;       float kneeV = 0.13f, hsBound = 0.45f, hsRebound = 0.6f;
    // unsprung mass: the wheel gets a mass of its own between the spring and the tyre
    bool unsprung = false;   float unsprungKg = 0.f /* 0: from the radius */, tyreDamping = 400.f;
    // geometry: camber with travel from the instant centre, body roll from the travel itself
    bool geometry = false;   float bumpSteer = 0.f /* deg per cm of travel, toe-out positive */;
    // steering axis
    bool ffbAxis = false;    float casterDefault = 4.f, kpi = 12.f, scrub = 0.02f, ffbAxisGain = 1.f;
    bool log = false, driftLog = false;
};

bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }

bool apply(Cfg& c, const std::string& k, const std::string& v) {
    if (k == "tyre_relaxation") c.relax = flag(v);
    else if (k == "tyre_relaxation_length") c.sigma = std::max(0.05f, std::min(2.f, num(v)));
    else if (k == "tyre_relaxation_axis") c.relaxAxis = (int)num(v) ? 1 : 0;
    else if (k == "tyre_camber") c.camber = flag(v);
    else if (k == "tyre_camber_gain") c.camberGain = std::max(0.f, std::min(0.2f, num(v)));
    else if (k == "tyre_camber_optimum") c.camberOpt = std::max(0.5f, std::min(8.f, num(v)));
    else if (k == "body_roll_deg") c.rollDeg = std::max(0.f, std::min(10.f, num(v)));
    else if (k == "tyre_spring") c.tyreSpring = flag(v);
    else if (k == "tyre_contact") c.contact = flag(v);
    else if (k == "tyre_contact_all_cars") c.contactAll = flag(v);
    else if (k == "tyre_contact_log") c.contactLog = flag(v);
    else if (k == "tyre_contact_across") c.cLat = std::max(1, std::min(9, (int)num(v)));
    else if (k == "tyre_contact_around") c.cAng = std::max(1, std::min(15, (int)num(v)));
    else if (k == "tyre_contact_arc") c.cSpan = std::max(0.f, std::min(80.f, num(v)));
    else if (k == "tyre_contact_shape") c.cShape = std::max(2.f, std::min(20.f, num(v)));
    else if (k == "tyre_contact_round") c.cRound = std::max(0.05f, std::min(1.f, num(v)));
    else if (k == "tyre_contact_refresh_ms") c.cRefresh = std::max(0.f, std::min(50.f, num(v))) * 0.001f;
    else if (k == "tyre_contact_max_jump") c.cMaxJump = std::max(0.01f, std::min(1.f, num(v)));
    else if (k == "tyre_spring_default") c.ktDefault = std::max(50000.f, std::min(1e6f, num(v)));
    else if (k == "motion_ratio_front") c.mrFront = std::max(0.3f, std::min(1.5f, num(v)));
    else if (k == "motion_ratio_rear") c.mrRear = std::max(0.3f, std::min(1.5f, num(v)));
    else if (k == "bump_stops") c.bumpStops = flag(v);
    else if (k == "unsprung_mass") c.unsprung = flag(v);
    else if (k == "suspension_geometry") c.geometry = flag(v);
    else if (k == "bump_steer") c.bumpSteer = std::max(-1.f, std::min(1.f, num(v)));
    else if (k == "unsprung_mass_kg") c.unsprungKg = std::max(0.f, std::min(150.f, num(v)));
    else if (k == "tyre_damping") c.tyreDamping = std::max(0.f, std::min(5000.f, num(v)));
    else if (k == "bump_stop_length") c.bumpLen = std::max(0.005f, std::min(0.1f, num(v)));
    else if (k == "bump_stop_rate") c.bumpRate = std::max(0.5f, std::min(20.f, num(v)));
    else if (k == "damper_knee") c.knee = flag(v);
    else if (k == "damper_knee_speed") c.kneeV = std::max(0.02f, std::min(1.f, num(v)));
    else if (k == "damper_high_speed_bound") c.hsBound = std::max(0.05f, std::min(1.5f, num(v)));
    else if (k == "damper_high_speed_rebound") c.hsRebound = std::max(0.05f, std::min(1.5f, num(v)));
    else if (k == "ffb_steering_axis") c.ffbAxis = flag(v);
    else if (k == "caster_default") c.casterDefault = std::max(0.f, std::min(12.f, num(v)));
    else if (k == "kingpin_inclination") c.kpi = std::max(0.f, std::min(20.f, num(v)));
    else if (k == "scrub_radius") c.scrub = std::max(-0.1f, std::min(0.1f, num(v)));
    else if (k == "ffb_steering_axis_gain") c.ffbAxisGain = std::max(0.f, std::min(3.f, num(v)));
    else if (k == "tyre_log") c.log = flag(v);
    else if (k == "drift_log") c.driftLog = flag(v);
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
    // SLRR_TYRE_ON=key,key...: switch single parts on for a run (e.g. tyre_contact,tyre_contact_log)
    if (const char* e = std::getenv("SLRR_TYRE_ON")) {
        std::stringstream ss(e);
        std::string k;
        while (std::getline(ss, k, ',')) apply(c, k, "1");
    }
    // SLRR_TYRE_OFF=key,key...: switch single parts off for a run (e.g. tyre_relaxation,tyre_camber)
    if (const char* e = std::getenv("SLRR_TYRE_OFF")) {
        std::stringstream ss(e);
        std::string k;
        while (std::getline(ss, k, ','))
            if (!k.empty()) { apply(c, k, k.rfind("motion_ratio", 0) == 0 ? "1" : "0"); std::fprintf(stderr, "[tyre] SLRR_TYRE_OFF: %s off\n", k.c_str()); }
    }
    if (const char* e = std::getenv("SLRR_TYRE"); e && *e == '0') {
        Cfg off; off.log = c.log; c = off;
        std::fprintf(stderr, "[tyre] SLRR_TYRE=0: all off\n");
    }
    std::fprintf(stderr, "[tyre] sidewall flex %s (%.2f m), camber %s, tyre spring %s, bump rubbers %s, "
                         "two-stage dampers %s, motion ratio %.2f/%.2f, steering-axis FFB %s\n",
                 c.relax ? "on" : "off", c.sigma, c.camber ? "on" : "off", c.tyreSpring ? "on" : "off",
                 c.bumpStops ? "on" : "off", c.knee ? "on" : "off", c.mrFront, c.mrRear, c.ffbAxis ? "on" : "off");
    return c;
}

const Cfg& cfg() {
    static const Cfg c = load();
    return c;
}

// --- per wheel ---------------------------------------------------------------------------
struct Wheel {
    uint32_t car = 0;
    int idx = -1;
    float side = 0.f;          // +1 left, -1 right (Suspension SD_LEFT/SD_RIGHT), 0 unknown
    bool front = false;
    float syEff = 0.f; bool have = false;
    float fz = 0.f, fy = 0.f, fx = 0.f, mu = 1.f;   // last step: load, force split (signed), mu used
    float camberIn = 0.f;      // static camber, deg, positive = top toward the car's centre
    float travel = 0.f, partnerTravel = 0.f; bool haveTravel = false;   // m from the ride height, + = bump
    float icX = 0.f, mountX = 0.f, partnerMountX = 0.f;                 // m (car frame)
    float dmgToe = 0.f;                                                  // deg, a hit's bent toe (+ out)
    float kt = 0.f, pressure = 0.f, caster = -1.f;
    float speed = 0.f;         // |spin * radius|, m/s
    float key4 = -1.f, keyIc = 0.f, keyRoll = 0.f; // what the rings were matched against
};

// per car, for tyre_log: how hard each car (the player and the AI) uses its tyres
struct CarStat {
    double t = 0, sumV = 0, sumUse = 0; float maxV = 0, maxUse = 0; uint64_t n = 0, slide = 0, lockspin = 0;
};
std::unordered_map<uint32_t, CarStat> gCars;

// drift telemetry (tyre_log or drift_log): the car's slip angle at the rear axle (the rear
// wheels' slip angle th, averaged; the rears are not steered, so this is the body's slip there)
// and its speed, once a second while a car is sideways, with what the add-on maps' drift
// scorer (slip >= 0.2 rad, v^2 >= 90, 60*slip*v^2/100 a second) would give it.
struct DriftStat { double t = 0, sumTh = 0, sumV = 0, pts = 0, total = 0; float maxTh = 0; uint64_t n = 0; };
std::unordered_map<uint32_t, DriftStat> gDrift;
double gStatT = 0;

std::mutex gMu;                                    // the FFB thread reads front wheels
std::unordered_map<uint32_t, Wheel> gWheels;       // by wheel address
std::unordered_map<uint32_t, uint32_t> gSpring;    // constraint -> wheel
std::unordered_map<uint32_t, float> gDamperV;      // constraint -> damper speed behind the tyre
// the wheel's own vertical motion (unsprung mass): h = the hub's distance from the spring's top
// along the spring (the engine's lengths include the radius, so the road is at L and the hub at
// L - r when the tyre is not squashed), hv its rate (> 0 away from the body); fz the tyre's load
struct Hub { float h = 0, hv = 0, fz = 0, ps = 0; bool have = false; };
std::unordered_map<uint32_t, Hub> gHub;            // wheel -> its hub
// each wheel's suspension travel: compression now, and its slow average (the ride height it sits
// at), so the geometry acts on the travel from there (bump and roll), not on the static sag
struct Travel { float comp = 0, ride = 0; bool have = false; };
std::unordered_map<uint32_t, Travel> gTravel;      // wheel -> travel
void noteTravel(uint32_t w, float comp, float dt) {
    Travel& t = gTravel[w];
    if (!t.have) { t.ride = comp; t.have = true; }
    t.comp = comp;
    t.ride += (comp - t.ride) * std::min(1.f, dt / 3.f);
}
float gDt = 0.001f;                                // the last wheel step's dt

// The slip and its direction in the step's frame are also the engine's slip STATE: 0x43BBD0
// integrates the direction from wheel+0x150 each step (a low-speed transient below ~1 m/s), and
// after the split the step stores [ebp-0x10]/[ebp-0x14] back to wheel+0x150/+0x154. Lagging
// them in place compounded step after step (cars slid ~10x as much). So the lagged values are
// only there for the evaluation and the split; the second 0x43BBD0 call (after the split,
// before the store) puts the engine's own back.
struct Pending { uint32_t wheel = 0, ebp = 0; float S = 0.f, th = 0.f, k = 0.f; bool on = false; };
thread_local Pending tPending;

constexpr uint32_t kRingTyre = 0x62A810u, kRingSusp = 0x62A910u;

bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol * std::max(1.f, std::fabs(b)); }

void readRings(x86::M& m, uint32_t w, Wheel& s, float stiff) {
    // tyre: keyed by the stiffness the script set (slot 4)
    if (stiff != s.key4) {
        s.key4 = stiff; s.kt = 0.f; s.pressure = 0.f;
        for (int i = 0; i < 16; ++i) {
            const uint32_t a = kRingTyre + 16u * i;
            const float key = m.rf(a);
            if (key > 0.f && near(key, stiff, 1e-5f)) { s.pressure = m.rf(a + 4); s.kt = m.rf(a + 8); break; }
        }
    }
    // suspension: keyed by the instant centre's x and the camber roll
    const float ic = m.rf(w + 0x27C);
    const float roll = std::atan2(m.rf(w + 0x90 + 0x10), m.rf(w + 0x90 + 0x14));
    if (ic != s.keyIc || std::fabs(roll - s.keyRoll) > 1e-5f) {
        s.keyIc = ic; s.keyRoll = roll; s.caster = -1.f;
        for (int i = 0; i < 16; ++i) {
            const uint32_t a = kRingSusp + 16u * i;
            if (m.rf(a) == ic && std::fabs(m.rf(a + 4) - roll) < 2e-4f) { s.caster = m.rf(a + 8); break; }
        }
    }
    // side: the instant centre's x is side*VICx when a suspension part set one; else the slot
    if (std::fabs(ic) > 1e-3f && std::fabs(ic) < 9000.f) s.side = ic > 0 ? 1.f : -1.f;
    else s.side = (s.idx & 1) ? -1.f : 1.f;
    s.camberIn = s.side != 0.f ? -roll * s.side / kDeg : 0.f;   // game camber -2 = top in by 2
    s.icX = ic; s.mountX = m.rf(w + 0x78);
    // a hit's bent camber (impact damage: - = top in)
    { float toe, cam; impact::wheelOffsets(s.car, s.idx, toe, cam); s.camberIn -= cam; s.dmgToe = toe; }
    if (const auto t = gTravel.find(w); t != gTravel.end() && t->second.have) {
        s.travel = t->second.comp - t->second.ride; s.haveTravel = true;
    }
}

// camber's effect on the grip this wheel can use: the tyre's lean toward the corner's centre
// (static camber, less the body's roll) against the optimum. A wheel on the inside of the turn
// leans the wrong way.
float camberMu(const Cfg& c, const Wheel& s, float partnerFz, float latFrac) {
    const float sum = s.fz + partnerFz;
    if (sum < 1.f) return 1.f;
    const float transfer = (s.fz - partnerFz) / sum;          // >0: this is the loaded, outer wheel
    float roll = c.rollDeg * std::fabs(transfer) * 2.f;        // deg, ~rollDeg at half the load moved
    float camber = s.camberIn;
    // suspension_geometry: the wheel swings about its instant centre, so its camber (top in) grows
    // by travel / |IC x| in bump; the body's roll is the travel difference across the track
    if (c.geometry && s.haveTravel) {
        const float swing = std::fabs(s.icX) > 0.15f && std::fabs(s.icX) < 50.f ? std::fabs(s.icX) : 0.f;
        if (swing > 0.f) camber += s.travel / swing / kDeg;
        const float track = std::fabs(s.mountX - s.partnerMountX);
        if (track > 0.8f && track < 2.5f) roll = std::fabs(s.travel - s.partnerTravel) / track / kDeg;
    }
    const float lean = (transfer >= 0 ? camber : -camber) - roll;
    // up to +gain at the optimum lean, falling off past it; leaning the wrong way loses grip
    // linearly, about as much per degree as the right way gains (a few % for street cambers)
    const float u = lean / c.camberOpt;
    const float f = u >= 0.f ? u * (2.f - u) : u;
    const float lat = std::max(0.92f, std::min(1.f + c.camberGain, 1.f + c.camberGain * f));
    const float lon = 1.f - 0.004f * s.camberIn * s.camberIn;               // narrower patch
    return latFrac * lat + (1.f - latFrac) * std::max(0.9f, lon);
}

// drift telemetry: one rear wheel's slip angle (rad) and speed this step (see DriftStat)
void driftSample(uint32_t car, float a, float v, float dt) {
    DriftStat& d = gDrift[car];
    d.t += dt * 0.5; ++d.n; d.sumTh += a; d.sumV += v; d.maxTh = std::max(d.maxTh, a);
    if (a >= 0.2f && v * v >= 90.f) { const double p = dt * 0.5 * 60.0 * a * v * v / 100.0; d.pts += p; d.total += p; }
    if (d.t >= 1.0) {
        const double th1 = d.sumTh / d.n, v1 = d.sumV / d.n;
        if (th1 > 0.1)
            std::fprintf(stderr, "[drift] car %08x: slip %.1f deg (max %.1f) at %.1f m/s, scorer %.0f pts this second, %.0f in this drift\n",
                         car, th1 / kDeg, d.maxTh / kDeg, v1, d.pts, d.total);
        const double total = th1 > 0.1 ? d.total : 0.0;
        d = DriftStat(); d.total = total;
    }
}

// The game's evaluator at another slip, with this call's load and tyre (the call's own arguments
// put back afterwards): F(S).
float evalAt(x86::M& m, float S) {
    const uint32_t esp = m.esp, ecx = m.ecx, eax = m.eax, edx = m.edx;
    const float s0 = m.rf(esp + 4), fz0 = m.rf(esp + 8);
    const int top = m.top;
    m.wf(esp + 4, S);
    x86::translated(0x43BA80u)(m);
    const float F = (float)m.st[m.top];
    m.top = top;
    m.esp = esp; m.ecx = ecx; m.eax = eax; m.edx = edx;
    m.wf(esp + 4, s0); m.wf(esp + 8, fz0);
    return F;
}

// The node-beam tyre for this wheel (src/nodebeam_tyre.cpp): its force in place of the evaluator's.
// The step's slip velocities, in the engine's slip frame (0x43BBD0's arguments: [ebp-0x34] the tread,
// [ebp-0xC8] the ground along the wheel, [wheel+0x140] across it): lat = [w+0x140],
// lon = tread - ground. Its force goes back through the same split, Fy = F sin th / S and
// Fx = F cos th k / S, with S = 1, sin th = Fy / F and k = Fx / (F cos th).
bool nodeBeamForce(x86::M& m, Wheel& s, uint32_t w, uint32_t car, float fz, float dt, float S, float th, float muScale) {
    const uint32_t ebp = m.ebp;
    if (nodebeam::needProbe(w, fz, dt) && fz > 100.f) {
        float peak = 0.f;
        for (float x : {0.04f, 0.07f, 0.1f, 0.14f, 0.2f, 0.28f}) peak = std::max(peak, evalAt(m, x));
        const float slide = evalAt(m, 1.f);
        const float lin = evalAt(m, 0.02f) / 0.02f;
        nodebeam::calibrate(w, peak / fz, slide / fz, lin);
    }
    nodebeam::In in;
    in.wheel = w; in.car = car;
    const float tread = m.rf(ebp - 0x34), ground = m.rf(ebp - 0xC8);
    in.vLat = m.rf(w + 0x140);
    // a hit's bent toe: extra lateral slip, toe-out on either side
    if (s.dmgToe != 0.f)
        in.vLat += std::fabs(m.rf(ebp - 0xC8)) * std::tan(s.dmgToe * kDeg) * (s.side >= 0 ? 1.f : -1.f);
    // bump steer (bump_steer deg per cm, toe-out positive): the wheel's toe changes with its
    // travel, which reads as extra lateral slip; the side flips it so both toe out together
    if (cfg().geometry && cfg().bumpSteer != 0.f && s.haveTravel)
        in.vLat += std::fabs(m.rf(ebp - 0xC8)) * std::tan(cfg().bumpSteer * 100.f * s.travel * kDeg) * (s.side >= 0 ? 1.f : -1.f);
    in.vLon = tread - ground;
    in.vRoll = std::fabs(ground);
    in.tread = tread;
    in.fz = fz; in.radius = m.rf(w + 0x60); in.dt = dt;
    if (cfg().unsprung) {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gHub.find(w);
        if (it != gHub.end() && it->second.have) in.fz = it->second.fz;   // the tyre's load (it rides on the hub)
    }
    in.pressure = s.pressure; in.kt = s.kt; in.muScale = muScale;
    in.width = 2.f * m.rf(w + 0x1D4);   // WheelRef.setWidth keeps half of it (0x4416C0)
    if (!std::isfinite(in.vLat) || !std::isfinite(in.vLon) || !std::isfinite(in.radius)) return false;
    const nodebeam::Out o = nodebeam::step(in);
    if (!o.ok) return false;
    // the hub in the world, for the renderer: the wheel's mount (wheel+0x78) on the body its spring
    // pulls on ([[wheel+0x30]+0x7C], read as the wheel step does at 0x455799); the body's state is
    // double-buffered at +0x64 + 0xD4 [body+0x20C]: position +0, rotation rows +0x40/+0x50/+0x60
    // (Phys_localToWorldPoint 0x4A6F30)
    if (nodebeam::visualsOn()) {
        const uint32_t top = x86::space().heapNext;
        const uint32_t con = m.r32(w + 0x30u);
        const uint32_t body = con >= 0x10000000u && con + 0x100u < top ? m.r32(con + 0x7Cu) : 0u;
        if (body >= 0x10000000u && body + 0x300u < top) {
            const uint32_t k = m.r32(body + 0x20Cu);
            if (k <= 1u) {
                const uint32_t st = body + 0x64u + 0xD4u * k;
                const float lx = m.rf(w + 0x78), ly = m.rf(w + 0x7C), lz = m.rf(w + 0x80);
                float hub[3];
                for (int i = 0; i < 3; ++i)
                    hub[i] = m.rf(st + 0x40u + 0x10u * i) * lx + m.rf(st + 0x44u + 0x10u * i) * ly + m.rf(st + 0x48u + 0x10u * i) * lz + m.rf(st + 4u * i);
                if (std::isfinite(hub[0]) && std::isfinite(hub[1]) && std::isfinite(hub[2])) nodebeam::setHub(w, hub);
            }
        }
    }
    const float F = std::sqrt(o.fLat * o.fLat + o.fLon * o.fLon);
    const float kx = m.rf(ebp - 4);
    tPending = {w, ebp, S, th, kx, true};
    if (F > 1e-3f) {
        const float sn = std::max(-0.9999f, std::min(0.9999f, o.fLat / F));
        const float cs = std::sqrt(1.f - sn * sn);
        m.wf(ebp - 0x14, 1.f);
        m.wf(ebp - 0x10, std::asin(sn));
        m.wf(ebp - 4, (o.fLon / F) / cs);
    } else {
        m.wf(ebp - 0x14, 1.f); m.wf(ebp - 0x10, 0.f); m.wf(ebp - 4, 0.f);
    }
    m.wf(m.esp + 4, 1.f);
    x86::translated(0x43BA80u)(m);
    m.st[m.top] = F;
    s.fy = o.fLat; s.fx = o.fLon; s.mu = muScale;
    if (car == steer::playerCar())
        squeal::feed(w, o.slideWork / std::max(1e-4f, dt), o.sliding, std::sqrt(in.vLat * in.vLat + in.vLon * in.vLon),
                     in.vRoll, fz, s.side);
    return true;
}

void wheelForce(x86::M& m) {
    const Cfg& c = cfg();
    const uint32_t w = m.ecx - 0x1E8u;   // (the step's esi)
    const uint32_t ebp = m.ebp;
    const uint32_t car = m.ebx;
    float dt = m.rf(ebp + 0xC);
    if (!(dt > 0.f && dt < 0.1f)) dt = 0.001f;
    float S = m.rf(ebp - 0x14), th = m.rf(ebp - 0x10);
    const float rawS = S, rawLat = S > 1e-6f ? std::sin(th) * std::sin(th) / (S * S) : 0.f;   // the engine's, for tyre_log
    const float fz = m.rf(m.esp + 8);
    const float stiff = m.rf(ebp - 0xEC);
    // a damaged car's pose for the renderer's dents, once a step (its first wheel)
    // (a damaged car's pose: noted at the car step's aero prelude, src/aero.cpp)
    fx::noteLoad(w, fz);   // the wheel's load, for loose ground's drag (src/car_fx.cpp)

    float latFrac = 1.f, partnerFz = 0.f;
    if (nodebeam::enabled() && nodebeam::forCar(car)) {
        float muScale = 1.f;
        Wheel copy;
        {
            std::lock_guard<std::mutex> lk(gMu);
            Wheel& s = gWheels[w];
            if (s.car != car) { s = Wheel(); s.car = car; }
            if (s.idx < 0 && car) {
                const int32_t off = (int32_t)(w - m.r32(car + 0x13E4u));
                if (off >= 0 && off % 0x2B4 == 0 && off / 0x2B4 < 16) s.idx = off / 0x2B4;
                s.front = s.idx >= 0 && s.idx < 2;
            }
            gSpring[m.r32(w + 0x30)] = w;
            readRings(m, w, s, stiff);
            s.fz = fz;
            s.speed = std::fabs(m.rf(w + 0xC0) * m.rf(w + 0x60));
            for (auto& kv : gWheels)
                if (kv.second.car == car && s.idx >= 0 && kv.second.idx == (s.idx ^ 1)) {
                    partnerFz = kv.second.fz; s.partnerTravel = kv.second.travel; s.partnerMountX = kv.second.mountX;
                }
            gDt = dt;
            if (c.camber) muScale = camberMu(c, s, partnerFz, rawLat);
            copy = s;
        }
        if (nodeBeamForce(m, copy, w, car, fz, dt, S, th, muScale)) {
            std::lock_guard<std::mutex> lk(gMu);
            Wheel& s = gWheels[w];
            s.fy = copy.fy; s.fx = copy.fx; s.mu = copy.mu;
            if ((c.log || c.driftLog) && s.idx >= 2 && s.idx < 4) {
                const float ground = std::fabs(m.rf(ebp - 0xC8)), lat = std::fabs(m.rf(w + 0x140));
                driftSample(car, ground > 0.5f ? std::atan(lat / ground) : 0.f, std::sqrt(ground * ground + lat * lat), dt);
            }
            return;
        }
    }
    {
        std::lock_guard<std::mutex> lk(gMu);
        Wheel& s = gWheels[w];
        if (s.car != car) { s = Wheel(); s.car = car; }
        if (s.idx < 0 && car) {
            const int32_t off = (int32_t)(w - m.r32(car + 0x13E4u));
            if (off >= 0 && off % 0x2B4 == 0 && off / 0x2B4 < 16) s.idx = off / 0x2B4;
            s.front = s.idx >= 0 && s.idx < 2;
            if (c.log && s.idx < 0) {
                static int told = 0;
                if (told++ < 6)
                    std::fprintf(stderr, "[tyre] wheel %08x of car %08x: not in its wheel array (offset %d); [car+0x1F40] %u\n",
                                 w, car, off, m.r32(car + 0x1F40));
            }
        }
        gSpring[m.r32(w + 0x30)] = w;
        readRings(m, w, s, stiff);
        s.fz = fz;
        s.speed = std::fabs(m.rf(w + 0xC0) * m.rf(w + 0x60));

        // sidewall flex: the lateral part of the slip follows the true one over the relaxation
        // length, so the force builds as the tyre rolls (and does not appear in one step).
        // The step's slip is S = |(sin th, cos th * k)|, k = [ebp-4] (the longitudinal state),
        // and it splits the force the same way: Fy = F sin th / S, Fx = F cos th k / S.
        const float kx = m.rf(ebp - 4);
        float lat = std::sin(th), lon = std::cos(th) * kx;
        // the other wheel on this axle (same car, idx ^ 1), and the car's speed over the
        // ground: its slowest wheel (a spinning wheel overstates it, a locked one says 0)
        float ground = s.speed;
        for (auto& kv : gWheels) {
            const Wheel& o = kv.second;
            if (o.car != car || o.idx < 0) continue;
            if (s.idx >= 0 && o.idx == (s.idx ^ 1)) { partnerFz = o.fz; s.partnerTravel = o.travel; s.partnerMountX = o.mountX; }
            ground = std::min(ground, o.speed);
        }
        gDt = dt;
        if (c.relax && ground > 2.f) {
            // rolling: the lag is a distance (sigma) over the ground speed. Below ~2 m/s the
            // engine's own low-speed slip state (0x43BBD0) carries the tyre, and a lag there
            // only fights it (revving on the spot with lock on); full from 6 m/s.
            const float v = ground;
            const float fade = std::min(1.f, (ground - 2.f) / 4.f);
            float sigma = c.sigma * (0.6f + 0.4f * std::min(2.f, fz / 4000.f));
            if (s.pressure > 0.5f) sigma *= std::sqrt(2.2f / s.pressure);   // soft tyres respond later
            const float g = std::min(1.f, dt * v / sigma);
            if (!s.have) { s.syEff = lat; s.have = true; }
            s.syEff += g * (lat - s.syEff);
            const float lat2 = std::max(-0.999f, std::min(0.999f, lat + fade * (s.syEff - lat)));
            // the same form with the lagged lateral part: sin th' = lat2, cos th' k' = lon
            const float c2 = std::copysign(std::sqrt(1.f - lat2 * lat2), std::cos(th));
            const float S2 = std::sqrt(lat2 * lat2 + lon * lon);
            if (S2 > 1e-6f && std::fabs(c2) > 1e-3f) {
                tPending = {w, ebp, S, th, kx, true};
                lat = lat2;
                S = S2; th = std::atan2(lat2, c2);
                m.wf(ebp - 0x14, S);
                m.wf(ebp - 0x10, th);
                m.wf(ebp - 4, lon / c2);
                m.wf(m.esp + 4, S);
            }
        } else {
            s.syEff = lat; s.have = true;     // stopped: start from the engine's slip next time
        }
        latFrac = S > 1e-6f ? (lat * lat) / (S * S) : 0.f;
    }

    x86::translated(0x43BA80u)(m);
    float F = (float)m.st[m.top];

    std::lock_guard<std::mutex> lk(gMu);
    Wheel& s = gWheels[w];
    s.mu = 1.f;
    if (c.camber) {
        s.mu = camberMu(c, s, partnerFz, latFrac);
        F *= s.mu;
        m.st[m.top] = F;
    }
    // the step splits F by th (Fy = F sin th / S, Fx = F cos th k / S): keep the parts for the FFB
    if (S > 1e-6f) {
        s.fy = F * std::sin(th) / S;
        s.fx = F * std::cos(th) * m.rf(ebp - 4) / S;
    }

    if (c.log && s.idx >= 0) {
        CarStat& cs = gCars[car];
        const float v = std::fabs(m.rf(w + 0xC0) * m.rf(w + 0x60));
        const float use = fz > 200.f ? F / fz : 0.f;
        cs.t += dt * 0.25; ++cs.n; cs.sumV += v; cs.maxV = std::max(cs.maxV, v);
        cs.sumUse += use; cs.maxUse = std::max(cs.maxUse, use);
        // counted on the engine's own slip (before the sidewall lag), so on/off compare alike
        if (rawS > 0.25f && rawLat > 0.3f) ++cs.slide;          // sliding sideways
        if (rawS > 0.25f && rawLat <= 0.3f) ++cs.lockspin;      // spinning up or locking
        gStatT += dt * 0.25 / std::max<size_t>(1, gCars.size());
        if (gStatT > 15.0) {
            gStatT = 0;
            for (auto& kv : gCars) {
                const CarStat& x = kv.second;
                if (x.n < 400) continue;
                std::fprintf(stderr, "[tyre] car %08x over %.0f s: speed avg %.1f max %.1f m/s, grip use avg %.2f max %.2f, "
                                     "sliding %.1f%%, wheelspin/locking %.1f%% of wheel-steps\n",
                             kv.first, x.t, x.sumV / x.n, x.maxV, x.sumUse / x.n, x.maxUse,
                             100.0 * x.slide / x.n, 100.0 * x.lockspin / x.n);
            }
            gCars.clear();
        }
    }
    if ((c.log || c.driftLog) && s.idx >= 2 && s.idx < 4)
        driftSample(car, std::fabs(th), std::fabs(m.rf(w + 0xC0) * m.rf(w + 0x60)), dt);
    if (c.log && s.idx >= 0) {
        static double since = 0.0;
        static uint32_t told = 0;
        since += dt * 0.25;   // four wheels a step
        if (since > 2.0 || told < 8) {
            if (since > 2.0) since = 0.0;
            ++told;
            std::fprintf(stderr, "[tyre] car %08x wheel %d %s%s: Fz %.0f S %.4f th %+.3f F %.0f (lat %.0f lon %.0f) mu %.3f "
                                 "spin*r %.2f camber %+.2f caster %.1f kt %.0f p %.2f\n",
                         car, s.idx, s.front ? "front" : "rear", s.side > 0 ? " left" : s.side < 0 ? " right" : "",
                         fz, S, th, F, s.fy, s.fx, s.mu, m.rf(w + 0xC0) * m.rf(w + 0x60), s.camberIn, s.caster, s.kt, s.pressure);
        }
    }
}

// The wheel with a mass of its own (unsprung_mass 1; the player's car and the racers, with the
// node-beam tyre). Along the spring, positive away from the body:
//   spring/damper (body - hub):  P_s = k_s (rest - r - h) - 2 c hv            (pushes them apart)
//   tyre (hub - road):           P_t = k_t (h + r - L) + c_t (hv - Ldot), only while squashed
//   the hub:                     m_u h'' = P_s - P_t + m_u g
// two substeps a step, semi-implicit. The body gets P_s (through the engine's own solve, with the
// rate set so its push is P_s and no damping); the tyre's load is P_t. So the wheel can leave the
// road over a bump while the body barely moves, and the load ripples as it does on a real car.
void unsprungSolve(x86::M& m, const Wheel& s) {
    const Cfg& c = cfg();
    const uint32_t k = m.ecx;
    const float k0 = m.rf(k + 0x44), cb0 = m.rf(k + 0x48), cr0 = m.rf(k + 0x4C);
    const float rest = m.rf(k + 0x34), minL = m.rf(k + 0x3C);
    const float L = m.rf(k + 0xD8), Ldot = m.rf(k + 0xE0);
    uint32_t w = 0;
    { std::lock_guard<std::mutex> lk(gMu); auto it = gSpring.find(k); if (it != gSpring.end()) w = it->second; }
    float r = w ? m.rf(w + 0x60) : 0.3f;
    if (!(r > 0.1f && r < 0.8f)) r = 0.3f;
    const float mr = s.front ? c.mrFront : c.mrRear;
    const float ks = k0 * mr * mr, cbs = cb0 * mr * mr, crs = cr0 * mr * mr;
    const float kt = s.kt > 1000.f ? s.kt : c.ktDefault;
    const float mu = c.unsprungKg > 0.f ? c.unsprungKg : 10.f + 80.f * r;    // hub, brake, rim, tyre: ~34 kg at r 0.3
    float dt = gDt > 0.f && gDt < 0.05f ? gDt : 0.001f;

    Hub hb;
    { std::lock_guard<std::mutex> lk(gMu); hb = gHub[w]; }
    if (!hb.have || !std::isfinite(hb.h)) {
        // start where the springs balance with the tyre at the road
        hb.h = L - r; hb.hv = Ldot; hb.have = true;
    }
    const int n = 2;
    const float h_dt = dt / n;
    float Ps = 0, Pt = 0;
    for (int i = 0; i < n; ++i) {
        const float comp = (rest - r) - hb.h;                     // spring compression past rest
        float kEff = ks;
        if (c.bumpStops && comp > 1e-3f) {
            const float gap = (hb.h + r) - minL;                   // room before the hard stop
            if (gap < c.bumpLen) {
                const float x = std::min(1.f, (c.bumpLen - std::max(0.f, gap)) / c.bumpLen);
                kEff += c.bumpRate * ks * c.bumpLen * x * x * (1.f + 2.f * x) / comp;
            }
        }
        float cd = hb.hv < 0 ? cbs : crs;                          // closing (bump) / opening (rebound)
        if (c.knee) {
            const float a = std::fabs(hb.hv);
            if (a > c.kneeV) cd *= (c.kneeV + (hb.hv > 0 ? c.hsRebound : c.hsBound) * (a - c.kneeV)) / a;
        }
        Ps = comp > 0.f ? kEff * comp : 0.f;                         // the spring only pushes
        Ps -= 2.f * cd * hb.hv;
        if (Ps < 0.f) Ps = 0.f;                                      // ... and so does the strut as a whole
        const float d = hb.h + r - L;                                // tyre squash
        Pt = d > 0.f ? kt * d + c.tyreDamping * (hb.hv - Ldot) : 0.f;
        if (Pt < 0.f) Pt = 0.f;
        const float acc = (Ps - Pt) / mu + 9.81f;
        hb.hv += acc * h_dt;
        hb.h += hb.hv * h_dt;
        // the hub cannot go into the body past the hard stop, nor further than the spring's travel
        const float hMin = minL - r, hMax = m.rf(k + 0x38) - r;
        if (hb.h < hMin) { hb.h = hMin; if (hb.hv < 0) hb.hv = 0; }
        if (hb.h > hMax) { hb.h = hMax; if (hb.hv > 0) hb.hv = 0; }
    }
    hb.fz = Pt; hb.ps = Ps;
    { std::lock_guard<std::mutex> lk(gMu); gHub[w] = hb; noteTravel(w, (rest - r) - hb.h, dt); }

    // the engine's solve pushes (rest - L) k: set k so that is P_s, no damping (it is in P_s)
    const float gapL = rest - L;
    const float kSet = gapL > 1e-4f ? Ps / gapL : 0.f;
    m.wf(k + 0x44, kSet);
    m.wf(k + 0x48, 0.f);
    m.wf(k + 0x4C, 0.f);
    x86::translated(0x491100u)(m);
    m.wf(k + 0x44, k0);
    m.wf(k + 0x48, cb0);
    m.wf(k + 0x4C, cr0);

    if (c.log) {
        static double since = 0.0;
        since += dt * 0.25;
        if (since > 1.0) {
            since = 0.0;
            std::fprintf(stderr, "[unsprung] car %08x wheel %d: m %.0f kg, L %.3f hub %.3f (squash %.1f mm) v %+.2f -> body %.0f N, tyre %.0f N\n",
                         s.car, s.idx, mu, L, hb.h, 1000.f * std::max(0.f, hb.h + r - L), hb.hv, Ps, Pt);
        }
    }
}

// One-off look at the ground a wheel stands on (SLRR_GROUND_DUMP=1): its body, the body's shape
// (+0x5C) and the shape's mesh (+0x78: faces at +0x98, count +0x94, 0x54 bytes each), raw, so the
// collision mesh's layout can be read.
// The engine's own scene ray (0x49E3D0, what Engine_pickAt casts): thiscall on the physics world,
// (segment: start xyz, end xyz; a scene handle whose +0xC is the root node; float* t out). 1 on a hit;
// t is the fraction along the segment, the normal at 0x643590, the node hit at 0x6435B8.
// a guest call from inside a host rewrite: the guest clobbers the registers and the x87 stack the
// rewrite's own caller still needs, so they are put back
struct RegGuard {
    x86::M& m; x86::Flags f; uint32_t r[8]; double st[8]; int top; uint16_t fsw;
    explicit RegGuard(x86::M& mm) : m(mm), f(static_cast<x86::Flags&>(mm)) {
        r[0] = m.eax; r[1] = m.ebx; r[2] = m.ecx; r[3] = m.edx; r[4] = m.esi; r[5] = m.edi; r[6] = m.ebp; r[7] = m.esp;
        std::memcpy(st, m.st, sizeof st); top = m.top; fsw = m.fsw;
    }
    ~RegGuard() {
        static_cast<x86::Flags&>(m) = f;
        m.eax = r[0]; m.ebx = r[1]; m.ecx = r[2]; m.edx = r[3]; m.esi = r[4]; m.edi = r[5]; m.ebp = r[6]; m.esp = r[7];
        std::memcpy(m.st, st, sizeof st); m.top = top; m.fsw = fsw;
    }
};
struct RayHit { bool hit = false; float t = 1.f; float n[3] = {0, 1, 0}; uint32_t node = 0; };
uint32_t sceneRoot(x86::M& m) {
    RegGuard g(m);
    const uint32_t gfx = m.r32(0x6187b0u);
    if (!gfx) return 0;
    const uint32_t vp = x86::call(m, 0x4fdc40u, gfx, {0u});
    if (!vp) return 0;
    const uint32_t cam = x86::call(m, 0x4fdc80u, gfx, {vp});
    if (!cam || !m.r32(cam + 0x658u + 0xCu)) return 0;
    // the camera's node is under the car; the ground is under the topmost node (parent at +0x14)
    uint32_t n = m.r32(cam + 0x658u + 0xCu);
    // (the ray walks only nodes of types 1 and 2, so the topmost such ancestor)
    static int told = 0;
    std::string chain;
    for (int i = 0; i < 32; ++i) {
        const uint32_t up = m.r32(n + 0x14);
        if (up < 0x10000000u || up >= x86::space().heapNext || up == n) break;
        const uint32_t ty = m.r32(up + 0x4C);
        char b[32]; std::snprintf(b, sizeof b, " %08x:%u", up, ty); chain += b;
        if (ty < 1u || ty > 2u) break;
        n = up;
    }
    if (told < 3) { ++told; std::fprintf(stderr, "[ground-ray] camera node's ancestors:%s; using %08x\n", chain.c_str(), n); }
    static uint32_t handle = 0;
    if (!handle) handle = x86::space().alloc(32);
    m.w32(handle + 0xC, n);
    return handle;
}
RayHit sceneRay(x86::M& m, uint32_t root, const float a[3], const float b[3]) {
    RegGuard g(m);
    static uint32_t buf = 0;
    if (!buf) buf = x86::space().alloc(64);
    for (int i = 0; i < 3; ++i) { m.wf(buf + 4u * (uint32_t)i, a[i]); m.wf(buf + 12u + 4u * (uint32_t)i, b[i]); }
    m.wf(buf + 24u, 1.f);
    RayHit h;
    h.hit = x86::call(m, 0x49e3d0u, m.r32(0x617650u), {buf, root, buf + 24u}) != 0;
    if (h.hit) {
        h.t = m.rf(buf + 24u);
        for (int i = 0; i < 3; ++i) h.n[i] = m.rf(0x643590u + 4u * (uint32_t)i);
        h.node = m.r32(0x6435b8u);
    }
    return h;
}
// SLRR_GROUND_RAY: every 500th spring solve, the scene ray through the game's own wheel contact,
// from a metre above it (through the tyre and the car) to 0.3 m below: does it find the same ground?
void groundRayProbe(x86::M& m, uint32_t k) {
    static const bool on = std::getenv("SLRR_GROUND_RAY") != nullptr;
    static int n = 0, shown = 0;
    if (!on || shown >= 40 || (++n % 500) != 0) return;
    if (m.r32(k + 0xB8) == 0) return;
    const uint32_t root = sceneRoot(m);
    if (!root) { std::fprintf(stderr, "[ground-ray] no scene root\n"); ++shown; return; }
    float p[3], nn[3];
    for (int i = 0; i < 3; ++i) { p[i] = m.rf(k + 0xA0 + 4u * (uint32_t)i); nn[i] = m.rf(k + 0xAC + 4u * (uint32_t)i); }
    {
        const uint32_t node = m.r32(root + 0xC);
        std::fprintf(stderr, "[ground-ray] root %08x node %08x type %u\n", root, node, node ? m.r32(node + 0x4C) : 0u);
    }
    for (float sc : {1.f, 10.f}) for (float up : {1.0f, 0.15f}) {
        float a[3], b[3];
        for (int i = 0; i < 3; ++i) { a[i] = (p[i] + nn[i] * up) * sc; b[i] = (p[i] - nn[i] * 0.3f) * sc; }
        std::fprintf(stderr, "[ground-ray] scale %.0f:", sc);
        const auto t0 = std::chrono::steady_clock::now();
        const RayHit h = sceneRay(m, root, a, b);
        const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
        std::fprintf(stderr, "[ground-ray] wheel %08x from %.2f m up: %s at %.4f m above the game's point (t %.4f), normal (%.3f %.3f %.3f) node %08x; game ground %08x; %.1f us\n",
                     k, up, h.hit ? "hit" : "miss", h.hit ? up - h.t * (up + 0.3f) : 0.f, h.t, h.n[0], h.n[1], h.n[2], h.node, m.r32(k + 0xB8), us);
    }
    // the conventions: the attach point in the world, and the game's contact in the body's frame
    const uint32_t body = m.r32(k + 0x7C);
    if (body >= 0x10000000u && body < x86::space().heapNext) {
        const uint32_t kk = m.r32(body + 0x20C);
        if (kk <= 1u) {
            const uint32_t st = body + 0x64u + 0xD4u * kk;
            float pos[3], R[3][3], at[3], A[3], d[3], dl[3];
            for (int i = 0; i < 3; ++i) { pos[i] = m.rf(st + 4u * (uint32_t)i); at[i] = m.rf(k + 0x54 + 4u * (uint32_t)i);
                for (int j = 0; j < 3; ++j) R[i][j] = m.rf(st + 0x40u + 0x10u * (uint32_t)i + 4u * (uint32_t)j); }
            for (int i = 0; i < 3; ++i) { A[i] = pos[i] + R[i][0] * at[0] + R[i][1] * at[1] + R[i][2] * at[2]; d[i] = p[i] - A[i]; }
            for (int j = 0; j < 3; ++j) dl[j] = R[0][j] * d[0] + R[1][j] * d[1] + R[2][j] * d[2];
            std::fprintf(stderr, "[ground-ray] wheel %08x body %08x pos (%.3f %.3f %.3f) up (%.3f %.3f %.3f) attach world (%.3f %.3f %.3f); point - attach in the body frame (%.3f %.3f %.3f) |%.4f|; L %.4f radius %.4f rest %.4f max %.4f min %.4f; +9C %.4f dir global (%.3f %.3f %.3f)\n",
                         k, body, pos[0], pos[1], pos[2], R[0][1], R[1][1], R[2][1], A[0], A[1], A[2], dl[0], dl[1], dl[2],
                         std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), m.rf(k + 0xD8), m.rf(k + 0x50), m.rf(k + 0x34), m.rf(k + 0x38), m.rf(k + 0x3C),
                         m.rf(k + 0x9C), m.rf(0x6409a0u), m.rf(0x6409a4u), m.rf(0x6409a8u));
        }
    }
    ++shown;
}
// tyre_contact: the ground under the tyre's own shape, not under one point of it.
//
// The game finds a wheel's ground once (the wheel's primitive against the world) and the spring
// solve reads the result: L = +0xD8, the distance from the attach point A (+0x54, body frame) along
// the spring axis D (the body's down) to the ground point +0xA0, normal +0xAC; the wheel's centre
// is at A + (L - R) D. Here the tyre is a torus with a rounded shoulder: across its width y, its
// radius is (R - b) + b (1 - |y/w|^p)^(1/p), a superellipse (p = 2 a true ellipse, larger p a
// flatter tread with rounder edges), b = round * w the height of the rounding. Rays parallel to D
// from samples across the width and around the bottom arc find the ground under each; a sample at
// angle th and radius r touches when L = d + R - r cos(th), d its ground distance, so the tyre
// touches at the smallest L of them all: a kerb reaches the tyre's front before its bottom, and its
// shoulder rolls onto an edge instead of a cylinder's corner. The rays are cast every refresh (5 ms)
// and kept as planes (the hit point and normal), which each step's L is worked out against.
struct ColCache {
    static constexpr int kMax = 135;
    float H[kMax][3], N[kMax][3]; bool ok[kMax];
    float A[3] = {0, 0, 0}, cA[3] = {0, 0, 0}; double t = -1; int n = 0;
    float lastL = -1.f; uint64_t shown = 0, hits = 0, used = 0, steps = 0, castAt = 0;
};
std::unordered_map<uint32_t, ColCache> gCol;
std::mutex gColMu;
uint32_t gColRoot = 0; uint64_t gColRootAt = 0, gColSteps = 0;

void contactSolve(x86::M& m, uint32_t k) {
    const Cfg& c = cfg();
    if (!c.contact) return;
    if (m.r32(k + 0xB8) == 0) return;                          // the game found no ground: in the air
    const uint32_t body = m.r32(k + 0x7C);
    if (body < 0x10000000u || body >= x86::space().heapNext) return;
    uint32_t wheel = 0;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gSpring.find(k);
        if (it == gSpring.end()) return;
        wheel = it->second;
        auto jt = gWheels.find(wheel);
        if (jt == gWheels.end()) return;
        if (!c.contactAll && jt->second.car != steer::playerCar()) return;
    }
    const uint32_t kk = m.r32(body + 0x20C);
    if (kk > 1u) return;
    const uint32_t st = body + 0x64u + 0xD4u * kk;
    float R9[3][3], pos[3], at[3];
    for (int i = 0; i < 3; ++i) {
        pos[i] = m.rf(st + 4u * (uint32_t)i); at[i] = m.rf(k + 0x54 + 4u * (uint32_t)i);
        for (int j = 0; j < 3; ++j) R9[i][j] = m.rf(st + 0x40u + 0x10u * (uint32_t)i + 4u * (uint32_t)j);
    }
    float A[3], D[3], X[3], F[3];
    for (int i = 0; i < 3; ++i) {
        A[i] = pos[i] + R9[i][0] * at[0] + R9[i][1] * at[1] + R9[i][2] * at[2];
        D[i] = -R9[i][1]; X[i] = R9[i][0]; F[i] = R9[i][2];
    }
    const float Lg = m.rf(k + 0xD8), R = m.rf(k + 0x50), Lmax = m.rf(k + 0x38), Lmin = m.rf(k + 0x3C);
    const float w = std::max(0.03f, m.rf(wheel + 0x1D4));
    if (!(R > 0.05f && R < 2.f) || !std::isfinite(Lg) || !std::isfinite(A[0])) return;
    const float b = std::min(0.45f * R, c.cRound * w), p = c.cShape;
    const int nl = c.cLat, na = c.cAng, n = std::min(ColCache::kMax, nl * na);

    std::lock_guard<std::mutex> lk(gColMu);
    ColCache& cc = gCol[k];
    // once a step: the solve runs several times a step and the first run already wrote L
    const bool same = std::fabs(A[0] - cc.A[0]) + std::fabs(A[1] - cc.A[1]) + std::fabs(A[2] - cc.A[2]) < 1e-6f;
    if (same && Lg == cc.lastL) return;
    if (!same) { ++cc.steps; ++gColSteps; }

    auto sample = [&](int q, float& y, float& r, float& th) {
        const int j = q % nl, i = q / nl;
        y = nl > 1 ? 0.96f * w * (2.f * (float)j / (float)(nl - 1) - 1.f) : 0.f;
        th = na > 1 ? c.cSpan * (3.14159265f / 180.f) * (2.f * (float)i / (float)(na - 1) - 1.f) : 0.f;
        const float u = std::min(1.f, std::fabs(y) / w);
        r = (R - b) + b * std::pow(std::max(0.f, 1.f - std::pow(u, p)), 1.f / p);
    };
    const float moved = std::sqrt((A[0] - cc.cA[0]) * (A[0] - cc.cA[0]) + (A[1] - cc.cA[1]) * (A[1] - cc.cA[1]) + (A[2] - cc.cA[2]) * (A[2] - cc.cA[2]));
    const uint64_t every = (uint64_t)std::max(1.f, c.cRefresh * 1000.f);   // steps, at 1000 Hz
    if (cc.n != n || cc.t < 0 || cc.steps - cc.castAt >= every || moved > 0.02f) {
        // the ground's triangles around the car (copied out of the scene every 2 s, or 20 m on)
        if (!ground::refresh(m, A, 60.f, gColSteps, 8000)) { cc.lastL = Lg; return; }
        cc.n = n; cc.t = 0; cc.castAt = cc.steps;
        for (int i = 0; i < 3; ++i) cc.cA[i] = A[i];
        for (int q = 0; q < n; ++q) {
            float y, r, th; sample(q, y, r, th);
            float a[3];
            for (int i = 0; i < 3; ++i) a[i] = A[i] + y * X[i] + r * std::sin(th) * F[i] - D[i] * 0.05f;
            float t = 0.f, nn[3];
            cc.ok[q] = ground::ray(a, D, Lmax + 0.35f, t, nn);
            if (cc.ok[q]) {
                for (int i = 0; i < 3; ++i) { cc.H[q][i] = a[i] + t * D[i]; cc.N[q][i] = nn[i]; }
                ++cc.hits;
            }
        }
    }
    for (int i = 0; i < 3; ++i) cc.A[i] = A[i];
    // each sample against its plane: the L at which it touches
    float best = 1e9f, bp[3] = {0, 0, 0}, bn[3] = {0, 1, 0}; int bq = -1;
    for (int q = 0; q < n; ++q) {
        if (!cc.ok[q]) continue;
        float y, r, th; sample(q, y, r, th);
        float o[3];
        for (int i = 0; i < 3; ++i) o[i] = A[i] + y * X[i] + r * std::sin(th) * F[i];
        const float dn = D[0] * cc.N[q][0] + D[1] * cc.N[q][1] + D[2] * cc.N[q][2];
        if (dn > -0.2f) continue;                                // a wall, not ground under the tyre
        const float d = ((cc.H[q][0] - o[0]) * cc.N[q][0] + (cc.H[q][1] - o[1]) * cc.N[q][1] + (cc.H[q][2] - o[2]) * cc.N[q][2]) / dn;
        if (d < Lmin - R - 0.1f) continue;                       // above the wheel: the car itself
        const float L = d + R - r * std::cos(th);
        if (L < best) { best = L; bq = q; for (int i = 0; i < 3; ++i) { bp[i] = o[i] + d * D[i]; bn[i] = cc.N[q][i]; } }
    }
    if (bq < 0) { cc.lastL = Lg; return; }
    const float Ln = std::max(Lmin, std::min(Lmax, best));
    if (std::fabs(Ln - Lg) > c.cMaxJump) {                       // not the ground the game found: keep the game's
        if (c.contactLog && cc.shown < 20) { ++cc.shown; std::fprintf(stderr, "[tyre-contact] wheel %08x: rays say L %.3f, the game %.3f: kept the game's\n", k, Ln, Lg); }
        cc.lastL = Lg; return;
    }
    m.wf(k + 0xD8, Ln);
    for (int i = 0; i < 3; ++i) { m.wf(k + 0xA0 + 4u * (uint32_t)i, bp[i]); m.wf(k + 0xAC + 4u * (uint32_t)i, bn[i]); }
    cc.lastL = Ln; ++cc.used;
    if (c.contactLog && (cc.used % 2000) == 1) {
        unsigned nt = 0, nm = 0; double ms = 0; ground::stats(nt, nm, ms);
        std::fprintf(stderr, "[tyre-contact] the ground: %u triangles from %u meshes, copied in %.1f ms\n", nt, nm, ms);
        float y, r, th; sample(bq, y, r, th);
        std::fprintf(stderr, "[tyre-contact] wheel %08x: L %.4f (the game's %.4f), touching at %+.0f mm across, %+.0f deg around, normal (%.2f %.2f %.2f); %d samples, %llu ray hits\n",
                     k, Ln, Lg, y * 1000.f, th * 180.f / 3.14159265f, bn[0], bn[1], bn[2], n, (unsigned long long)cc.hits);
    }
}

void groundDump(x86::M& m, uint32_t k) {
    static const bool on = std::getenv("SLRR_GROUND_DUMP") != nullptr;
    static int done = 0;
    if (!on || done >= 3) return;
    const uint32_t gb = m.r32(k + 0xB8);
    if (gb < 0x10000000u || gb >= x86::space().heapNext) return;
    const uint32_t shape = m.r32(gb + 0x5C), mesh = shape >= 0x10000000u && shape < x86::space().heapNext ? m.r32(shape + 0x78) : 0u;
    if (mesh < 0x10000000u || mesh >= x86::space().heapNext) return;
    ++done;
    std::fprintf(stderr, "[ground] wheel contact %08x: L^2 %.4f L %.4f point (%.3f %.3f %.3f) normal (%.3f %.3f %.3f) attach (%.3f %.3f %.3f) ground body %08x shape %08x mesh %08x\n",
                 k, m.rf(k + 0x9C), m.rf(k + 0xD8), m.rf(k + 0xA0), m.rf(k + 0xA4), m.rf(k + 0xA8), m.rf(k + 0xAC), m.rf(k + 0xB0), m.rf(k + 0xB4),
                 m.rf(k + 0x54), m.rf(k + 0x58), m.rf(k + 0x5C), gb, shape, mesh);
    auto row = [&](const char* what, uint32_t a, int words) {
        std::string t;
        char b[64];
        for (int i = 0; i < words; ++i) {
            const uint32_t u = m.r32(a + 4u * (uint32_t)i);
            float f; std::memcpy(&f, &u, 4);
            std::snprintf(b, sizeof b, " %03x:%08x(%.4g)", 4 * i, u, f);
            t += b;
        }
        std::fprintf(stderr, "[ground] %s %08x:%s\n", what, a, t.c_str());
    };
    row("shape", shape, 48);
    // the ground geom's own pointers: the triangles are somewhere under them, two levels down
    row("geom", gb, 48);
    for (uint32_t o : {0x38u, 0x3Cu, 0x44u, 0x4Cu, 0x54u, 0x60u}) {
        const uint32_t g = m.r32(gb + o);
        if (g < 0x10000000u || g >= x86::space().heapNext) continue;
        char nm[32]; std::snprintf(nm, sizeof nm, "geom+%x ->", o); row(nm, g, 40);
        for (int i = 0; i < 24; ++i) {
            const uint32_t p = m.r32(g + 4u * (uint32_t)i);
            if (p >= 0x10000000u && p < x86::space().heapNext) { char n2[48]; std::snprintf(n2, sizeof n2, "geom+%x+%03x ->", o, 4 * i); row(n2, p, 24); }
        }
    }
    if (done > 1) return;
    const uint32_t faces = m.r32(mesh + 0x98), nf = m.r32(mesh + 0x94);
    std::fprintf(stderr, "[ground] %u faces at %08x\n", nf, faces);
    if (faces >= 0x10000000u && faces < x86::space().heapNext)
        for (int i = 0; i < 3; ++i) row("face", faces + 0x54u * (uint32_t)i, 21);
    // every pointer in the mesh header that points at floats, its first 12 words
    for (int i = 0; i < 56; ++i) {
        const uint32_t p = m.r32(mesh + 4u * (uint32_t)i);
        if (p >= 0x10000000u && p < x86::space().heapNext && p != faces) { char nm[32]; std::snprintf(nm, sizeof nm, "mesh+%03x ->", 4 * i); row(nm, p, 12); }
    }
}

void springSolve(x86::M& m) {
    const Cfg& c = cfg();
    const uint32_t k = m.ecx;
    groundDump(m, k);
    groundRayProbe(m, k);
    contactSolve(m, k);
    Wheel s;
    bool known = false;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gSpring.find(k);
        if (it != gSpring.end()) {
            auto jt = gWheels.find(it->second);
            if (jt != gWheels.end()) { s = jt->second; known = true; }
        }
    }
    const bool any = known && (c.tyreSpring || c.bumpStops || c.knee || c.mrFront != 1.f || c.mrRear != 1.f || c.unsprung || c.geometry);
    if (!any) { x86::translated(0x491100u)(m); return; }
    if (c.unsprung && nodebeam::forCar(s.car)) { unsprungSolve(m, s); return; }

    const float k0 = m.rf(k + 0x44), cb0 = m.rf(k + 0x48), cr0 = m.rf(k + 0x4C);
    const float rest = m.rf(k + 0x34), minL = m.rf(k + 0x3C);
    const float L = m.rf(k + 0xD8), v = m.rf(k + 0xE0);

    if (c.geometry) {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gSpring.find(k);
        if (it != gSpring.end()) noteTravel(it->second, rest - L, gDt);
    }
    const float mr = s.front ? c.mrFront : c.mrRear;
    float ks = k0 * mr * mr, cb = cb0 * mr * mr, cr = cr0 * mr * mr;
    if (c.tyreSpring) {
        const float kt = s.kt > 1000.f ? s.kt : c.ktDefault;
        ks = ks * kt / (ks + kt);
    }
    float keff = ks;
    const float comp = rest - L;                       // >0: compressed past rest
    if (c.bumpStops && comp > 1e-3f) {
        const float gap = L - minL;                    // room left before the hard stop
        if (gap < c.bumpLen) {
            const float x = std::min(1.f, (c.bumpLen - std::max(0.f, gap)) / c.bumpLen);
            const float f = c.bumpRate * ks * c.bumpLen * x * x * (1.f + 2.f * x);   // rubber: soft first, then hard
            keff += f / comp;
        }
    }
    // The wheel has no mass of its own, so the damper acts straight on the ground and passes
    // every bump's speed to the body. With the tyre as a spring in series (k_t), the damper
    // sees the speed behind the tyre: low-passed over tau = 2c/k_t (the solve's force is
    // 2 c v), so a sharp edge reaches the body as the tyre squashes, not in one step.
    float vd = v;
    if (c.tyreSpring) {
        const float kt = s.kt > 1000.f ? s.kt : c.ktDefault;
        const float cnow = v < 0 ? cb : cr;
        const float tau = std::max(1e-4f, 2.f * cnow / kt);
        std::lock_guard<std::mutex> lk(gMu);
        float& f = gDamperV[k];
        f += (v - f) * std::min(1.f, gDt / tau);
        vd = f;
        if (std::fabs(v) > 0.02f) {
            const float scale = std::max(0.f, std::min(1.5f, vd / v));
            cb *= scale; cr *= scale;
        }
    }
    if (c.knee) {
        const float a = std::fabs(vd);
        if (a > c.kneeV) {
            const float hs = vd > 0 ? c.hsRebound : c.hsBound;   // > 0: opening (rebound, +0x4C)
            const float scale = (c.kneeV + hs * (a - c.kneeV)) / a;
            cb *= vd < 0 ? scale : 1.f;
            cr *= vd > 0 ? scale : 1.f;
        }
    }
    m.wf(k + 0x44, keff);
    m.wf(k + 0x48, cb);
    m.wf(k + 0x4C, cr);
    x86::translated(0x491100u)(m);
    m.wf(k + 0x44, k0);
    m.wf(k + 0x48, cb0);
    m.wf(k + 0x4C, cr0);

    if (c.log && L < rest - 1e-3f) {   // a wheel on the ground
        static double since = 0.0;
        since += 0.00025;
        if (since > 2.0) {
            since = 0.0;
            std::fprintf(stderr, "[tyre] spring wheel %d %s: L %.3f rest %.3f min %.3f v %+.3f k %.0f -> %.0f, c %.0f/%.0f -> %.0f/%.0f\n",
                         s.idx, s.front ? "front" : "rear", L, rest, minL, v, k0, keff, cb0, cr0, cb, cr);
        }
    }
}

}  // namespace

// SLRR_GROUND_DUMP: at 0x45C10C, where the car hands each wheel a contact from the collision system,
// the contact record and the guest call chain (saved ebp frames), to find the narrowphase that made it
void groundTrace(x86::M& m) {
    static const bool on = std::getenv("SLRR_GROUND_DUMP") != nullptr;
    static int done = 0;
    if (!on || done >= 2) return;
    ++done;
    const uint32_t rec = m.r32(m.ebp + 0x14);
    std::string t; char b[64];
    for (int i = 0; i < 40; ++i) {
        const uint32_t u = m.r32(rec + 4u * (uint32_t)i); float f; std::memcpy(&f, &u, 4);
        std::snprintf(b, sizeof b, " %03x:%08x(%.4g)", 4 * i, u, f); t += b;
    }
    std::fprintf(stderr, "[ground] contact record %08x:%s\n", rec, t.c_str());
    t.clear();
    uint32_t fp = m.ebp;
    for (int i = 0; i < 24 && fp >= 0x10000u; ++i) {
        const uint32_t ra = m.r32(fp + 4);
        std::snprintf(b, sizeof b, " %08x", ra); t += b;
        const uint32_t nx = m.r32(fp);
        if (nx <= fp || nx - fp > 0x100000u) break;
        fp = nx;
    }
    std::fprintf(stderr, "[ground] frames:%s\n", t.c_str());
    t.clear();
    for (uint32_t a = m.esp; a < m.esp + 0x800u; a += 4) {
        const uint32_t u = m.r32(a);
        if (u >= 0x401000u && u < 0x5e7000u) { std::snprintf(b, sizeof b, " +%03x:%08x", a - m.esp, u); t += b; }
    }
    std::fprintf(stderr, "[ground] stack code words:%s\n", t.c_str());
}

bool isSetting(const std::string& key) {
    Cfg c;
    return apply(c, key, "0");
}

float frontSpeed(uint32_t car) {
    std::lock_guard<std::mutex> lk(gMu);
    float v = 0.f; int n = 0;
    for (auto& kv : gWheels)
        if (kv.second.car == car && kv.second.front) { v += kv.second.speed; ++n; }
    return n ? v / n : 0.f;
}

Axis ffbAxis(uint32_t car, float steer) {
    const Cfg& c = cfg();
    Axis o;
    if (!c.ffbAxis || !car) return o;
    std::lock_guard<std::mutex> lk(gMu);
    float fy = 0.f, fz = 0.f, fxl = 0.f, fxr = 0.f, caster = 0.f;
    int n = 0;
    for (auto& kv : gWheels) {
        const Wheel& s = kv.second;
        if (s.car != car || !s.front) continue;
        ++n;
        fy += s.fy; fz += s.fz;
        (s.side >= 0 ? fxl : fxr) += s.fx;
        caster += s.caster >= 0.f ? s.caster : c.casterDefault;
    }
    if (n == 0 || fz < 100.f) return o;
    caster /= n;
    const float trail = 0.3f * std::tan(caster * kDeg);       // mechanical trail of a 0.3 m wheel
    const float ref = fz * 0.05f;
    o.on = true;
    o.trail = c.ffbAxisGain * fy * trail / ref;
    o.jack = c.ffbAxisGain * fz * 0.04f * std::sin(c.kpi * kDeg) * std::fabs(std::sin(steer)) / ref;
    o.scrub = c.ffbAxisGain * (fxl - fxr) * c.scrub / ref;
    return o;
}

bool travelOf(uint32_t wheel, float& travel) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gTravel.find(wheel);
    if (it == gTravel.end() || !it->second.have) return false;
    travel = it->second.comp - it->second.ride;
    return true;
}

}  // namespace tyre

void h_tyreForce(x86::M& m) {
    // Only the wheel step's call (0x456357): the lifted code leaves no return address to tell
    // callers apart. There esi is the wheel (ecx = esi+0x1E8) and ebx the car, whose wheels are
    // an array at [car+0x13E4] (stride 0x2B4); checked in that order, so nothing is read
    // through a register that is not a pointer.
    const uint32_t w = m.ecx - 0x1E8u, car = m.ebx;
    bool wheel = false;
    if (m.ecx != 0x60E0B0u && m.esi == w && car >= 0x10000000u && car + 0x2000u <= x86::space().heapNext) {
        const int32_t off = (int32_t)(w - m.r32(car + 0x13E4u));
        wheel = off >= 0 && off % 0x2B4 == 0 && off / 0x2B4 < 16;
    }
    const tyre::Cfg& c = tyre::cfg();
    const bool any = c.relax || c.camber || c.ffbAxis || c.tyreSpring || c.bumpStops || c.knee ||
                     c.mrFront != 1.f || c.mrRear != 1.f || c.log;
    if (c.log && m.ecx != 0x60E0B0u) {
        static int told = 0;
        if (told < 12) {
            ++told;
            std::fprintf(stderr, "[tyre] evaluator: wheel %08x car %08x dt %g -> %s\n",
                         w, car, m.rf(m.ebp + 0xC), wheel ? "wheel" : "not a wheel");
        }
    }
    if (!wheel || !any) { x86::translated(0x43BA80u)(m); return; }
    tyre::wheelForce(m);
}

void h_wheelSpring(x86::M& m) { tyre::springSolve(m); }

// 0x43BBD0, the engine's slip-state integrator: see tPending
void h_slipState(x86::M& m) {
    tyre::Pending& p = tyre::tPending;
    if (p.on && m.ebp == p.ebp && m.esi == p.wheel) {
        m.wf(p.ebp - 0x14, p.S);
        m.wf(p.ebp - 0x10, p.th);
        m.wf(p.ebp - 4, p.k);
        p.on = false;
    }
    x86::translated(0x43BBD0u)(m);
}

}  // namespace slrr
