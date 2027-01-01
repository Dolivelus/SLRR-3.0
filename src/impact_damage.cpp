// SLRR 3.0 - damage from the impact's energy (docs/impact-damage.md).
//
// The car's collision callback (vtable slot 17, 0x457850; [esp+4] the car, [esp+8] the contact,
// [esp+0xC] the impulse) is where the game damages a car: it scales the impulse by the car's damage
// multiplier (car+0x1EF0) and bends the car's deformation lattice (a cubic Bezier box: 0x48E440
// maps a point into it, 0x48E240 its Bernstein weights) and its parts. Its own bending stays. On
// top, from the impact's energy E = J^2 / 2m (a 30 km/h hit on a tonne: ~35 kJ; a brush: < 1 kJ):
//
//   dents       a dent where it hit: radius 0.12 m + 0.12 m sqrt(E / 10 kJ) (at most 0.5 m), depth
//               4 mm sqrt(E / 100 J) (at most 0.12 m), into the body along the contact normal;
//               nearby dents deepen instead of piling up (24 a car)
//   scratches   every contact, a brush most of all, scrapes the paint there: strength grows with
//               each one (0.08 + E / 20 kJ, to 1), radius 0.2 m (16 a car)
//   alignment   a hit within 0.6 m of a wheel above 2 kJ knocks its toe (up to +-2 deg) and camber
//               (up to -2.5 deg) by E / 50 kJ: the car pulls and wears that tyre
//   radiator    a front hit above 4 kJ (the front 0.7 m of the car) cracks the radiator: share
//               E / 60 kJ, to 1, and the engine heats with it (src/engine_model.cpp)
//
// The renderer (src/d3d9gl.cpp) pushes the dents into the car's meshes and greys the scratched
// paint, in the generated vertex and fragment shaders.
//
// Parts falling off. The game's own: every part the hit reaches is damaged through its type's
// damage (vtable slot 0x44, 0x474DB0: this = the part's type, (instance, 0, amount, -1)), which
// takes amount x [0x6185C8] x type+0x11D4 / the part's strength (type+0x11D8, the cfg's `damage`)
// off its tear (instance+0xB4); at 0 the part is dropped (0x472B30, as the garage's `remove`:
// every connection marked loose, the part's own body freed with real physics) and its script's
// falloff() called. The amount is the impulse there, so a car leaning on a wall wore its bumper
// off as surely as a crash did. Here the amount is weighted by the hit's speed change
// (dv = J / m, over 5.5 m/s): damage ~ J dv ~ the energy, so a crash takes a part off and a lean
// or a nudge next to nothing (damage_detach_scale). A part with a hinge (doors, the bonnet, the
// boot: a `flap` in its slot) is sprung open first, below damage_flap_tear of its tear, and
// swings on it until it is torn off (the game's flap, 0x474B00, mode 3, done between the world's
// steps). The renderer splits a long part that fell to an off-centre hit (a bumper) in two: the
// half that was hit is the part that fell, the other stays on the car until it is hit too
// (damage_split_energy), then falls as a loose piece.
//
// A repair (the part type's repair, 0x4748F0, Vehicle.repair and the garage) clears it all.
#include "x86rt.h"
#include "x86host.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "impact_damage.h"
#include "softbeam.h"
#include "steering.h"
#include "x86verify.h"
#include "car_fx.h"
#include "nodebeam_tyre.h"

namespace slrr {
namespace impact {
namespace {

struct Cfg {
    bool on = false, visual = true, mechanical = true, log = false, zeroMulCrash = true; float eventScale = 1e4f;
    float dentScale = 1.f, scratchScale = 1.f;
    bool detach = true, split = true, flapOpen = true, flapShut = false, guard = true;
    float detachScale = 1.f, flapTear = 0.35f, splitEnergy = 8000.f;
};
bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }
bool apply(Cfg& c, const std::string& k, const std::string& v) {
    if (k == "damage_model") c.on = flag(v);
    else if (k == "damage_visual") c.visual = flag(v);
    else if (k == "damage_mechanical") c.mechanical = flag(v);
    else if (k == "damage_dent_scale") c.dentScale = std::max(0.f, std::min(5.f, num(v)));
    else if (k == "damage_scratch_scale") c.scratchScale = std::max(0.f, std::min(5.f, num(v)));
    else if (k == "damage_log") c.log = flag(v);
    else if (k == "damage_zero_multiplier_crash") c.zeroMulCrash = flag(v);
    else if (k == "damage_event_scale") c.eventScale = std::max(0.f, std::min(1e6f, num(v)));
    else if (k == "damage_detach") c.detach = flag(v);
    else if (k == "damage_detach_scale") c.detachScale = std::max(0.f, std::min(10.f, num(v)));
    else if (k == "damage_split") c.split = flag(v);
    else if (k == "damage_split_energy") c.splitEnergy = std::max(0.f, num(v));
    else if (k == "damage_flap_open") c.flapOpen = flag(v);
    else if (k == "damage_flap_shut") c.flapShut = flag(v);
    else if (k == "teleport_guard") c.guard = flag(v);
    else if (k == "damage_flap_tear") c.flapTear = std::max(0.f, std::min(1.f, num(v)));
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
    std::fprintf(stderr, "[damage] %s: dents %s (x%.2f), scratches (x%.2f), alignment and radiator %s\n", c.on ? "on" : "off",
                 c.visual ? "on" : "off", c.dentScale, c.scratchScale, c.mechanical ? "on" : "off");
    std::fprintf(stderr, "[damage] parts: falling off by energy %s (x%.2f), hinges spring open %s (below %.2f tear), split in two %s (%.0f J on the other half)\n",
                 c.detach ? "on" : "off", c.detachScale, c.flapOpen ? "on" : "off", c.flapTear, c.split ? "on" : "off", c.splitEnergy);
    return c;
}
const Cfg& cfg() { static const Cfg cc = load(); return cc; }

bool inHeap(uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= x86::space().heapNext; }

const auto gT0 = std::chrono::steady_clock::now();
double clockNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - gT0).count(); }
struct Hit { float p[3]; float E; double t; };
struct Episode { bool open = false; float E = 0, Jsum = 0, mass = 1; float pw[3] = {0, 0, 0}, nw[3] = {0, 0, 0}; uint64_t last = 0; };
struct CarDamage {
    Episode ep;
    float mount[4][3] = {}; int nWheels = 0;
    double born = clockNow();   // a repair starts a new one
    std::vector<Hit> hits;
    std::vector<Fall> falls;
    float vel[3] = {0, 0, 0};
    std::vector<Dent> dents;
    std::vector<Scratch> scratches;
    Pose pose; bool havePose = false;
    float toe[4] = {0, 0, 0, 0}, camber[4] = {0, 0, 0, 0};   // deg
    float radiator = 0.f;
};
std::mutex gMu;
std::unordered_map<uint32_t, CarDamage> gCars;

// the collision being handled (the engine's thread): what a part's damage call is weighted by
struct HitCtx { bool on = false; uint32_t car = 0; float J = 0, mass = 1, pl[3] = {0, 0, 0}; };
thread_local HitCtx gHit;
// hinged parts to spring open between the world's steps
struct FlapReq { uint32_t type, inst, car; };
std::vector<FlapReq> gFlaps;
// open hinges that touched something: shut between the steps (an open bonnet driven into a wall went
// through it and its hinge dragged the car after it)
struct ShutReq { uint32_t joint, car; };
std::vector<ShutReq> gShut;
bool nodebeamRacer(uint32_t car) { return nodebeam::forCar(car); }
// every car's body where the last world step left it: a step that throws it across a wall is undone
struct Prev { float pos[3] = {0, 0, 0}; bool have = false; uint64_t seen = 0; uint32_t type = 0; };
std::unordered_map<uint32_t, Prev> gPrev;
uint64_t gSteps = 0;

uint32_t rootBody(x86::M& m, uint32_t car) {
    uint32_t body = m.r32(car + 0x13BCu);
    for (int i = 0; i < 8 && inHeap(body, 0x220) && (m.r32(body + 0x58) & 4u); ++i) body = m.r32(body + 0x20);
    return inHeap(body, 0x220) ? body : 0u;
}
bool poseOf(x86::M& m, uint32_t body, Pose& p) {
    const uint32_t k = m.r32(body + 0x20C);
    if (k > 1u) return false;
    const uint32_t st = body + 0x64u + 0xD4u * k;
    for (int i = 0; i < 3; ++i) {
        p.pos[i] = m.rf(st + 4u * i);
        for (int j = 0; j < 3; ++j) p.rot[i][j] = m.rf(st + 0x40u + 0x10u * i + 4u * j);
    }
    return std::isfinite(p.pos[0]) && std::isfinite(p.rot[0][0]);
}
void velOf(x86::M& m, uint32_t body, float v[3]) {
    const uint32_t k = m.r32(body + 0x20C);
    const uint32_t st = body + 0x64u + 0xD4u * (k > 1u ? 0u : k);
    for (int i = 0; i < 3; ++i) { v[i] = m.rf(st + 0xCu + 4u * i); if (!std::isfinite(v[i])) v[i] = 0.f; }
}

}  // namespace

bool isSetting(const std::string& key) { Cfg c; return apply(c, key, "0"); }
bool on() { return cfg().on; }
bool visualOn() { return cfg().on && cfg().visual; }
bool detachOn() { return cfg().on && cfg().detach; }
bool splitOn() { return cfg().on && cfg().detach && cfg().split; }
float splitEnergy() { return cfg().splitEnergy; }
double now() { return clockNow(); }

std::atomic<double> gPainted{-1e9};
void notePainting() { gPainted = clockNow(); }
bool painting() { return clockNow() - gPainted.load() < 3.0; }

int clearScratches(uint32_t car, const float lo[3], const float hi[3]) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gCars.find(car);
    if (it == gCars.end()) return 0;
    auto& v = it->second.scratches;
    const size_t n0 = v.size();
    v.erase(std::remove_if(v.begin(), v.end(), [&](const Scratch& x) {
        for (int k = 0; k < 3; ++k) if (x.p[k] < lo[k] - 0.05f || x.p[k] > hi[k] + 0.05f) return false;
        return true;
    }), v.end());
    const int gone = (int)(n0 - v.size());
    if (gone && cfg().log) std::fprintf(stderr, "[damage] car %08x: repainted, %d scratch%s gone\n", car, gone, gone == 1 ? "" : "es");
    return gone;
}

float energyNear(uint32_t car, const float p[3], float r, double since) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gCars.find(car);
    if (it == gCars.end()) return 0.f;
    float e = 0.f;
    for (const Hit& h : it->second.hits) {
        if (h.t < since) continue;
        const float dx = h.p[0] - p[0], dy = h.p[1] - p[1], dz = h.p[2] - p[2];
        if (dx * dx + dy * dy + dz * dz < r * r) e += h.E;
    }
    return e;
}

// the wheel step keeps each damaged car's pose current (src/tyre_model.cpp calls this)
void notePose(x86::M& m, uint32_t car, uint32_t carType) {
    if (!cfg().on) return;
    { std::lock_guard<std::mutex> lk(gMu); Prev& p = gPrev[car]; p.seen = gSteps; if (inHeap(carType, 0x2000)) p.type = carType; }
    {
        std::lock_guard<std::mutex> lk(gMu);
        if (!gCars.count(car)) return;
    }
    const uint32_t body = rootBody(m, car);
    Pose p;
    if (body && poseOf(m, body, p)) {
        float v[3];
        velOf(m, body, v);
        std::lock_guard<std::mutex> lk(gMu);
        CarDamage& d = gCars[car];
        d.pose = p; d.havePose = true;
        std::memcpy(d.vel, v, 12);
    }
}

void wheelOffsets(uint32_t car, int idx, float& toeDeg, float& camberDeg) {
    toeDeg = camberDeg = 0.f;
    if (!cfg().on || !cfg().mechanical || idx < 0 || idx > 3) return;
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gCars.find(car);
    if (it == gCars.end()) return;
    toeDeg = it->second.toe[idx]; camberDeg = it->second.camber[idx];
}

float radiator(uint32_t car) {
    if (!cfg().on || !cfg().mechanical) return 0.f;
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gCars.find(car);
    return it == gCars.end() ? 0.f : it->second.radiator;
}

namespace {
// A hit is over (no contact near it for 60 steps): what its energy did
void applyHit(CarDamage& d, uint32_t car, const float pl[3], const float nl[3], float E, float Jsum, float mass) {
    const Cfg& c = cfg();
    if (E > 100.f) {
        Hit h; std::memcpy(h.p, pl, 12); h.E = E; h.t = clockNow();
        if (d.hits.size() >= 96) d.hits.erase(d.hits.begin());
        d.hits.push_back(h);
    }
    bool dented = false;
    if (c.visual && !softbeam::cfg().on && E > 300.f) {
        const float R = std::min(0.5f, 0.12f + 0.12f * std::sqrt(E / 10000.f));
        const float depth = std::min(0.12f, 0.004f * std::sqrt(E / 100.f)) * c.dentScale;
        Dent* close = nullptr;
        for (Dent& x : d.dents) {
            const float ex = x.p[0] - pl[0], ey = x.p[1] - pl[1], ez = x.p[2] - pl[2];
            if (ex * ex + ey * ey + ez * ez < 0.25f * x.radius * x.radius + 0.01f) { close = &x; break; }
        }
        if (close) {
            close->depth = std::min(0.2f, std::sqrt(close->depth * close->depth + depth * depth));
            close->radius = std::max(close->radius, R);
        } else if (d.dents.size() < kMaxDents) {
            Dent x; std::memcpy(x.p, pl, 12); std::memcpy(x.n, nl, 12); x.radius = R; x.depth = depth;
            d.dents.push_back(x);
        } else {
            // full: deepen the shallowest
            auto it = std::min_element(d.dents.begin(), d.dents.end(), [](const Dent& a, const Dent& b) { return a.depth < b.depth; });
            std::memcpy(it->p, pl, 12); std::memcpy(it->n, nl, 12); it->radius = R; it->depth = std::max(it->depth, depth);
        }
        dented = true;
    }
    if (c.visual && c.scratchScale > 0.f && E > 50.f) {   // (the car resting on the ground: nothing)
        const float add = (0.08f + E / 20000.f) * c.scratchScale;
        Scratch* close = nullptr;
        for (Scratch& x : d.scratches) {
            const float ex = x.p[0] - pl[0], ey = x.p[1] - pl[1], ez = x.p[2] - pl[2];
            if (ex * ex + ey * ey + ez * ez < 0.04f) { close = &x; break; }
        }
        if (close) close->strength = std::min(1.f, close->strength + add);
        else if (d.scratches.size() < kMaxScratches) { Scratch x; std::memcpy(x.p, pl, 12); x.radius = 0.2f; x.strength = std::min(1.f, add); d.scratches.push_back(x); }
    }
    if (c.mechanical) {
        // a wheel nearby: its mount (wheel+0x78..0x80)
        if (E > 2000.f && d.nWheels >= 4)
            for (int i = 0; i < 4; ++i) {
                const float ex = d.mount[i][0] - pl[0], ey = d.mount[i][1] - pl[1], ez = d.mount[i][2] - pl[2];
                if (ex * ex + ey * ey + ez * ez < 0.36f) {
                    const float k = std::min(1.f, E / 50000.f);
                    const float sgn = (pl[2] * (i & 1 ? 1.f : -1.f)) > 0.f ? 1.f : -1.f;
                    d.toe[i] = std::max(-2.f, std::min(2.f, d.toe[i] + sgn * 2.f * k));
                    d.camber[i] = std::max(-2.5f, d.camber[i] - 2.5f * k);
                }
            }
        // the front 0.7 m (-z forward): the radiator
        if (E > 4000.f && d.nWheels >= 2) {
            const float front = std::min(d.mount[0][2], d.mount[1][2]) - 0.7f;
            if (pl[2] < front + 0.9f) d.radiator = std::min(1.f, d.radiator + E / 60000.f);
        }
    }
    if (c.log && (E > 300.f || dented))
        std::fprintf(stderr, "[damage] car %08x: a hit, %.0f N s on %.0f kg (%.1f m/s) -> %.0f J at (%.2f %.2f %.2f) n (%.2f %.2f %.2f)%s, radiator %.2f, bent in %.2f m\n",
                     car, Jsum, mass, Jsum / std::max(1.f, mass), E, pl[0], pl[1], pl[2], nl[0], nl[1], nl[2], dented ? ", dented" : "", d.radiator,
                     softbeam::crushNear(car, pl, 0.6f));
}
void closeEpisode(CarDamage& d, uint32_t car) {
    Episode& e = d.ep;
    if (!e.open) return;
    e.open = false;
    if (e.Jsum <= 0.f) return;
    float pl[3], nl[3], nlen = 0;
    for (int k = 0; k < 3; ++k) { pl[k] = e.pw[k] / e.Jsum; nl[k] = e.nw[k]; nlen += nl[k] * nl[k]; }
    nlen = std::sqrt(nlen);
    if (nlen < 1e-5f) return;
    for (float& v : nl) v /= nlen;
    applyHit(d, car, pl, nl, e.E, e.Jsum, e.mass);
}

void fill(uint32_t car, const CarDamage& d, Visual& out) {
    out.pose = d.pose;
    out.car = car;
    out.born = d.born;
    std::memcpy(out.vel, d.vel, 12);
    out.nFalls = (int)std::min<size_t>(d.falls.size(), kMaxFalls);
    for (int i = 0; i < out.nFalls; ++i) out.falls[i] = d.falls[d.falls.size() - 1 - (size_t)i];
    out.nDents = (int)std::min<size_t>(d.dents.size(), kMaxDents);
    out.nScratches = (int)std::min<size_t>(d.scratches.size(), kMaxScratches);
    for (int i = 0; i < out.nDents; ++i) out.dents[i] = d.dents[i];
    for (int i = 0; i < out.nScratches; ++i) out.scratches[i] = d.scratches[i];
}
}  // namespace

bool nearCar(const float pos[3], float tol, Visual& out) {
    std::lock_guard<std::mutex> lk(gMu);
    const std::pair<const uint32_t, CarDamage>* best = nullptr;
    float bestD = tol * tol;
    for (const auto& kv : gCars) {
        const CarDamage& d = kv.second;
        if (!d.havePose || (d.dents.empty() && d.scratches.empty() && d.hits.empty())) continue;
        const float dx = d.pose.pos[0] - pos[0], dy = d.pose.pos[1] - pos[1], dz = d.pose.pos[2] - pos[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= bestD) { bestD = d2; best = &kv; }
    }
    if (!best) return false;
    fill(best->first, best->second, out);
    return true;
}

bool carVisual(uint32_t car, Visual& out) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gCars.find(car);
    if (it == gCars.end() || !it->second.havePose) return false;
    fill(car, it->second, out);
    return true;
}

// damage_log: why contacts are or are not taken as hits, counted
struct Why { uint64_t calls = 0, noBody = 0, badJ = 0, noSide = 0, noMass = 0, noMul = 0, ground = 0, taken = 0; double Jmax = 0, vmax = 0; };
Why gWhy;
void whyReport() {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(5)) return;
    last = now;
    Why w; { std::lock_guard<std::mutex> lk(gMu); w = gWhy; gWhy = Why(); }
    if (w.calls) std::fprintf(stderr, "[damage] contacts 5 s: %llu calls; no car body %llu, no impulse %llu, not this car's body %llu, no mass %llu, damage off (x0) %llu, ground under the car %llu, taken %llu (largest impulse %.1f N s, closing %.2f m/s)\n",
        (unsigned long long)w.calls, (unsigned long long)w.noBody, (unsigned long long)w.badJ, (unsigned long long)w.noSide, (unsigned long long)w.noMass,
        (unsigned long long)w.noMul, (unsigned long long)w.ground, (unsigned long long)w.taken, w.Jmax, w.vmax);
}

// 0x457850: the car's collision callback
void collision(x86::M& m) {
    const Cfg& c = cfg();
    if (c.log) whyReport();
    if (c.on && c.guard) { std::lock_guard<std::mutex> lk(gMu); auto it = gPrev.find(m.r32(m.esp + 4)); if (it != gPrev.end()) it->second.type = m.ecx; }
    if (c.on && c.flapShut) {
        // a hinged part's own body in the contact, open on its hinge: shut it after this step
        const uint32_t car = m.r32(m.esp + 4), con = m.r32(m.esp + 8), type = m.ecx;
        if (inHeap(car, 0x2000) && inHeap(con, 0x80) && inHeap(type, 0x1200)) {
            const uint32_t id = m.r32(car + 8), root = rootBody(m, car);
            for (int i = 0; i < 2; ++i) {
                const uint32_t b = m.r32(con + 0x30u + 8u * i);
                if (!inHeap(b, 0x44) || m.r32(b + 0x40) != id || b == root) continue;
                const uint32_t n = m.r32(type + 0x1150), arr = m.r32(car + 0x78);
                if (n == 0 || n > 256 || !inHeap(arr, 0x68u * n)) break;
                for (uint32_t k = 0; k < n; ++k) {
                    const uint32_t j = m.r32(arr + 0x68u * k + 0x28u);
                    if (inHeap(j, 0x90) && m.r32(j + 0x38) == b && (m.r32(j + 0x88) & 1u)) {
                        std::lock_guard<std::mutex> lk(gMu);
                        bool dup = false;
                        for (const ShutReq& q : gShut) dup |= q.joint == j;
                        if (!dup && gShut.size() < 16) gShut.push_back(ShutReq{j, car});
                    }
                }
            }
        }
    }
    if (c.on) {
        const uint32_t car = m.r32(m.esp + 4), con = m.r32(m.esp + 8), ctype = m.ecx;
        // the event hands the contact's impulse scaled by 1e-4 (0x45BDA2: [contact+0xA0] * 0.0001, the
        // game's damage units), so the impulse itself, N s, is that times 1e4
        const float J = m.rf(m.esp + 0xC) * c.eventScale;
        const uint32_t body = inHeap(car, 0x2000) ? rootBody(m, car) : 0u;
        { std::lock_guard<std::mutex> lk(gMu); ++gWhy.calls; if (!body || !inHeap(con, 0x80)) ++gWhy.noBody; else if (!(std::isfinite(J) && J > 0.f)) ++gWhy.badJ; else gWhy.Jmax = std::max(gWhy.Jmax, (double)J); }
        if (body && inHeap(con, 0x80) && std::isfinite(J) && J > 0.f) {
            // which side of the contact is this car: the body whose +0x40 is the car's id
            const uint32_t id = m.r32(car + 8);
            int side = -1;
            for (int i = 0; i < 2; ++i) { const uint32_t b = m.r32(con + 0x30u + 8u * i); if (inHeap(b, 0x44) && m.r32(b + 0x40) == id) { side = i; break; } }
            // or as the game's own contact code finds a body's owner: up its parents while flagged (+0x58 & 4)
            if (side < 0)
                for (int i = 0; i < 2 && side < 0; ++i) {
                    uint32_t b = m.r32(con + 0x30u + 8u * i);
                    for (int g = 0; g < 8 && inHeap(b, 0x220) && (m.r32(b + 0x58) & 4u); ++g) b = m.r32(b + 0x20);
                    if (b == body) side = i;
                }
            if (side < 0 && c.log) {
                static int told = 0;
                if (told < 12) {
                    ++told;
                    const uint32_t b0 = m.r32(con + 0x30), b1 = m.r32(con + 0x38);
                    std::fprintf(stderr, "[damage] a contact of car %08x (id %08x, body %08x) with neither side its own: %08x (+40 %08x +58 %08x +20 %08x) and %08x (+40 %08x +58 %08x +20 %08x), impulse %.2f\n",
                                 car, id, body, b0, inHeap(b0, 0x60) ? m.r32(b0 + 0x40) : 0u, inHeap(b0, 0x60) ? m.r32(b0 + 0x58) : 0u, inHeap(b0, 0x60) ? m.r32(b0 + 0x20) : 0u,
                                 b1, inHeap(b1, 0x60) ? m.r32(b1 + 0x40) : 0u, inHeap(b1, 0x60) ? m.r32(b1 + 0x58) : 0u, inHeap(b1, 0x60) ? m.r32(b1 + 0x20) : 0u, J);
                }
            }
            const uint32_t params = m.r32(body + 0x5C);
            const float invM = inHeap(params, 0x18) ? m.rf(params + 0x14) : 0.f;
            Pose pose;
            { std::lock_guard<std::mutex> lk(gMu); if (side < 0) ++gWhy.noSide; else if (!(invM > 1e-5f)) ++gWhy.noMass; }
            if (side >= 0 && invM > 1e-5f && poseOf(m, body, pose)) {
                const float mass = 1.f / invM;
                // the contact point (world) and normal, into the car's frame (local = R^T (w - pos))
                float pw[3], nw[3], pl[3], nl[3];
                for (int i = 0; i < 3; ++i) { pw[i] = m.rf(con + 0x5Cu + 12u * side + 4u * i); nw[i] = m.rf(con + 0x74u + 4u * i); }
                // the point is in the frame of its own body - the car's root, or one of its parts (a bumper,
                // a door) with a frame of its own: through that body's pose to the world, then into the root's
                float dw[3];
                {
                    const uint32_t cb = m.r32(con + 0x30u + 8u * side);
                    Pose pc;
                    if (cb != body && inHeap(cb, 0x220) && poseOf(m, cb, pc)) {
                        float w[3];
                        for (int i = 0; i < 3; ++i) w[i] = pc.pos[i] + pc.rot[i][0] * pw[0] + pc.rot[i][1] * pw[1] + pc.rot[i][2] * pw[2];
                        for (int i = 0; i < 3; ++i) dw[i] = w[i] - pose.pos[i];
                    } else {
                        // the root's own: local already (a point within 8 m of the origin), else a world one
                        for (int i = 0; i < 3; ++i) dw[i] = pw[i] - pose.pos[i];
                        if (pw[0] * pw[0] + pw[1] * pw[1] + pw[2] * pw[2] < 64.f) {
                            // rotate back so the R^T below gives pw itself
                            for (int i = 0; i < 3; ++i) dw[i] = pose.rot[i][0] * pw[0] + pose.rot[i][1] * pw[1] + pose.rot[i][2] * pw[2];
                        }
                    }
                }
                for (int j = 0; j < 3; ++j) {
                    pl[j] = pose.rot[0][j] * dw[0] + pose.rot[1][j] * dw[1] + pose.rot[2][j] * dw[2];
                    nl[j] = pose.rot[0][j] * nw[0] + pose.rot[1][j] * nw[1] + pose.rot[2][j] * nw[2];
                }
                // the dent goes into the body: the normal pointing from the contact toward the car's middle
                if (nl[0] * pl[0] + nl[1] * pl[1] + nl[2] * pl[2] > 0.f) for (float& v : nl) v = -v;
                float nlen = std::sqrt(nl[0] * nl[0] + nl[1] * nl[1] + nl[2] * nl[2]);
                // the game's damage multiplier (car+0x1EF0: 0 on the garage's lift, 0.8 for the player)
                const float dmul = m.rf(car + 0x1EF0);
                // 0 on the garage's lift - and also wherever the scripts never set it (a quick race): a
                // multiplier of 0 only rules out the slow contacts, the lift's, not a crash (below)
                const bool zeroMul = !(std::isfinite(dmul) && dmul > 0.f);
                if (zeroMul && !c.zeroMulCrash) { nlen = 0.f; std::lock_guard<std::mutex> lk(gMu); ++gWhy.noMul; }
                if (nlen > 1e-4f) {
                    for (float& v : nl) v /= nlen;
                    // the ground under the car (a push up into the floor): landing, the lift, bottoming out
                    if (nl[1] > 0.75f) { nlen = 0.f; std::lock_guard<std::mutex> lk(gMu); ++gWhy.ground; }
                }
                if (nlen > 1e-4f) {
                    // how fast it was closing on what it hit: the two bodies' velocities along the normal (into the car)
                    float vs[3], vo[3] = {0, 0, 0};
                    velOf(m, m.r32(con + 0x30u + 8u * side), vs);
                    const uint32_t ob = m.r32(con + 0x30u + 8u * (1 - side));
                    if (inHeap(ob, 0x220) && m.r32(ob + 0x20C) <= 1u) velOf(m, ob, vo);
                    float nIn[3];
                    for (int i = 0; i < 3; ++i) nIn[i] = pose.rot[i][0] * nl[0] + pose.rot[i][1] * nl[1] + pose.rot[i][2] * nl[2];
                    float closing = 0.f;
                    for (int i = 0; i < 3; ++i) closing -= (vs[i] - vo[i]) * nIn[i];
                    closing = std::max(0.f, std::min(120.f, closing));
                    if (zeroMul && closing < 3.f) { std::lock_guard<std::mutex> lk(gMu); ++gWhy.noMul; goto passOn; }
                    { std::lock_guard<std::mutex> lk(gMu); ++gWhy.taken; gWhy.vmax = std::max(gWhy.vmax, (double)closing); }
                    // the car's box, for its soft-beam body: from its wheels' mounts, 1 m beyond the axles
                    const uint32_t arr = m.r32(car + 0x13E4u), cnt = inHeap(ctype, 0x2000) ? m.r32(ctype + 0x1F40u) : 0u;
                    float mounts[4][3]; int nw2 = 0;
                    if (inHeap(arr, 0x2B4u * 4) && cnt >= 2 && cnt <= 16)
                        for (int i = 0; i < 4 && i < (int)cnt; ++i, ++nw2)
                            for (int k = 0; k < 3; ++k) mounts[i][k] = m.rf(arr + 0x2B4u * (uint32_t)i + 0x78u + 4u * (uint32_t)k);
                    if (softbeam::cfg().on && nw2 >= 4 && !softbeam::haveBody(car)) {
                        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
                        for (int i = 0; i < 4; ++i) for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], mounts[i][k]); hi[k] = std::max(hi[k], mounts[i][k]); }
                        const float bl[3] = {lo[0] - 0.12f, lo[1] - 0.2f, lo[2] - 0.95f}, bh[3] = {hi[0] + 0.12f, lo[1] + 1.1f, hi[2] + 0.95f};
                        softbeam::setBox(car, bl, bh);
                    }
                    softbeam::contact(car, pl, nl, J, closing);
                    // the hit as a whole: every step of contact near the last, until it has been quiet for 60 steps
                    std::lock_guard<std::mutex> lk(gMu);
                    CarDamage& d = gCars[car];
                    d.pose = pose; d.havePose = true;
                    if (nw2 >= 2) { std::memcpy(d.mount, mounts, sizeof mounts); d.nWheels = nw2; }
                    Episode& e = d.ep;
                    if (e.open) {
                        const float ex = e.pw[0] / std::max(1e-6f, e.Jsum) - pl[0], ey = e.pw[1] / std::max(1e-6f, e.Jsum) - pl[1], ez = e.pw[2] / std::max(1e-6f, e.Jsum) - pl[2];
                        if (gSteps - e.last > 60 || ex * ex + ey * ey + ez * ez > 0.8f * 0.8f) closeEpisode(d, car);
                    }
                    if (!e.open) { e = Episode(); e.open = true; e.mass = mass; }
                    e.E += J * closing; e.Jsum += J; e.last = gSteps;
                    for (int k = 0; k < 3; ++k) { e.pw[k] += pl[k] * J; e.nw[k] += nl[k] * J; }
                    gHit.on = true; gHit.car = car; gHit.J = e.Jsum; gHit.mass = mass; std::memcpy(gHit.pl, pl, 12);
                }
            }
        }
    }
passOn:
    x86::translated(0x457850u)(m);
    gHit.on = false;
}

// 0x474DB0: a part type's damage (this = the type; [esp+4] the instance, [esp+0xC] the amount)
void partDamage(x86::M& m) {
    const Cfg& c = cfg();
    const uint32_t type = m.ecx, inst = m.r32(m.esp + 4);
    const bool track = c.on && c.detach && gHit.on && inHeap(inst, 0xC0) && inHeap(type, 0x1200);
    uint32_t st0 = 0; float tear0 = 0.f, k = 1.f;
    if (track) {
        st0 = m.r32(inst + 0x5C); tear0 = m.rf(inst + 0xB4);
        const float dv = gHit.J / std::max(1.f, gHit.mass);
        k = std::min(4.f, dv / 5.5f) * c.detachScale;
        m.wf(m.esp + 0xC, m.rf(m.esp + 0xC) * k);
    }
    x86::translated(0x474db0u)(m);
    if (!track) return;
    const float tear = m.rf(inst + 0xB4);
    const uint32_t st = m.r32(inst + 0x5C);
    if (st0 == 1 && st != 1) {
        std::lock_guard<std::mutex> lk(gMu);
        CarDamage& d = gCars[gHit.car];
        Fall f; std::memcpy(f.hit, gHit.pl, 12); f.t = clockNow();
        if (d.falls.size() >= 16) d.falls.erase(d.falls.begin());
        d.falls.push_back(f);
        if (c.log) std::fprintf(stderr, "[damage] car %08x: a part (type %08x) fell off, hit at (%.2f %.2f %.2f), dv %.1f m/s\n", gHit.car, type,
                                gHit.pl[0], gHit.pl[1], gHit.pl[2], gHit.J / std::max(1.f, gHit.mass));
    } else if (c.flapOpen && st == 1 && tear0 >= c.flapTear && tear < c.flapTear) {
        std::lock_guard<std::mutex> lk(gMu);
        if (gFlaps.size() < 32) gFlaps.push_back(FlapReq{type, inst, gHit.car});
    }
}

// 0x4748F0: a part type's repair (this = the type, [esp+4] the instance): the car is whole again
void partRepair(x86::M& m) {
    const uint32_t inst = m.r32(m.esp + 4);
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gCars.find(inst);
        if (it != gCars.end()) {
            if (cfg().log) std::fprintf(stderr, "[damage] car %08x repaired\n", inst);
            gCars.erase(it);
            softbeam::reset(inst);
            fx::repaired(inst);
        }
    }
    x86::translated(0x4748f0u)(m);
}

namespace {
// Undo a step that threw a car's body further than it can move in one: the engine's contact and
// hinge solving can push a body through a wall (an open bonnet driven into one went through, and
// its hinge dragged the car after it). The body (and its wheels' and hinged parts' bodies) goes
// back by the jump; its velocity is kept unless it jumped too.
void moveBody(x86::M& m, uint32_t body, const float d[3]) {
    if (!inHeap(body, 0x220)) return;
    for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t st = body + 0x64u + 0xD4u * k;
        for (int i = 0; i < 3; ++i) m.wf(st + 4u * (uint32_t)i, m.rf(st + 4u * (uint32_t)i) - d[i]);
    }
}
void snapStep(x86::M& m) {
    std::vector<uint32_t> cars;
    { std::lock_guard<std::mutex> lk(gMu); for (auto& kv : gPrev) cars.push_back(kv.first); }
    for (uint32_t car : cars) {
        if (!inHeap(car, 0x2000)) continue;
        const uint32_t body = rootBody(m, car);
        Pose pose;
        const bool ok = body && poseOf(m, body, pose);
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gPrev.find(car);
        if (it == gPrev.end()) continue;
        it->second.have = ok;
        if (ok) std::memcpy(it->second.pos, pose.pos, 12);
    }
}
void guardStep(x86::M& m, float dt) {
    std::vector<std::pair<uint32_t, Prev>> cars;
    {
        std::lock_guard<std::mutex> lk(gMu);
        for (auto it = gPrev.begin(); it != gPrev.end();) {
            if (gSteps - it->second.seen > 2000) it = gPrev.erase(it);
            else { cars.emplace_back(it->first, it->second); ++it; }
        }
    }
    for (auto& cp : cars) {
        const uint32_t car = cp.first;
        Prev& p = cp.second;
        if (!inHeap(car, 0x2000)) continue;
        const uint32_t body = rootBody(m, car);
        Pose pose;
        if (!body || !poseOf(m, body, pose)) continue;
        float v[3]; velOf(m, body, v);
        const float sp = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (p.have) {
            const float d[3] = {pose.pos[0] - p.pos[0], pose.pos[1] - p.pos[1], pose.pos[2] - p.pos[2]};
            const float jump = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            const float most = std::max(0.5f, 2.5f * std::min(sp, 120.f) * dt);
            if (jump > most && jump < 1000.f) {
                moveBody(m, body, d);
                // its wheels and open hinged parts went with it
                const uint32_t arr = m.r32(car + 0x13E4u), cnt = inHeap(p.type, 0x2000) ? m.r32(p.type + 0x1F40u) : 0u;
                if (inHeap(arr, 0x2B4) && cnt >= 1 && cnt <= 16)
                    for (uint32_t i = 0; i < cnt; ++i) {
                        const uint32_t w = arr + 0x2B4u * i, wo = m.r32(w + 0x30);
                        const uint32_t wb = inHeap(wo, 0x80) ? m.r32(wo + 0x7C) : 0u;
                        if (wb && wb != body) moveBody(m, wb, d);
                    }
                const uint32_t type = p.type, n = inHeap(type, 0x1200) ? m.r32(type + 0x1150) : 0u, carr = m.r32(car + 0x78);
                if (n > 0 && n <= 256 && inHeap(carr, 0x68u * n))
                    for (uint32_t k = 0; k < n; ++k) {
                        const uint32_t j = m.r32(carr + 0x68u * k + 0x28u);
                        if (inHeap(j, 0x90) && (m.r32(j + 0x88) & 1u)) { const uint32_t fb = m.r32(j + 0x38); if (fb != body) moveBody(m, fb, d); }
                    }
                std::fprintf(stderr, "[damage] car %08x: thrown %.2f m in one step (%.1f m/s) - put back\n", car, jump, sp);
                for (int i = 0; i < 3; ++i) pose.pos[i] -= d[i];
            }
        }
    }
}
}  // namespace

void beforeStep(x86::M& m) {
    if (!cfg().on || !cfg().guard) return;
    const uint32_t r0[8] = {m.eax, m.ecx, m.edx, m.ebx, m.esp, m.ebp, m.esi, m.edi};
    snapStep(m);
    m.eax = r0[0]; m.ecx = r0[1]; m.edx = r0[2]; m.ebx = r0[3]; m.esp = r0[4]; m.ebp = r0[5]; m.esi = r0[6]; m.edi = r0[7];
}

void afterStep(x86::M& m, float dt) {
    if (!cfg().on) return;
    const uint32_t r0[8] = {m.eax, m.ecx, m.edx, m.ebx, m.esp, m.ebp, m.esi, m.edi};
    std::vector<uint32_t> bent;
    {
        std::lock_guard<std::mutex> lk(gMu);
        ++gSteps;
        for (auto& kv : gCars) {
            if (kv.second.ep.open && gSteps - kv.second.ep.last > 60) closeEpisode(kv.second, kv.first);
            bent.push_back(kv.first);
        }
    }
    for (uint32_t car : bent) softbeam::step(car);
    // a real crash for scripted runs (SLRR_RAM=<step>): at that world step the player's car is sent at
    // 60 km/h into the nearest other car, and the collision does the rest
    static const long ram = std::getenv("SLRR_RAM") ? std::atol(std::getenv("SLRR_RAM")) : -1;
    if (ram >= 0 && (long)gSteps == ram) {
        // every car at 60 km/h toward the middle of them all: head-ons and side hits, whatever the map
        std::vector<uint32_t> cars;
        { std::lock_guard<std::mutex> lk(gMu); for (auto& kv : gPrev) cars.push_back(kv.first); }
        std::vector<std::pair<uint32_t, Pose>> ps;
        float mid[3] = {0, 0, 0};
        for (uint32_t o : cars) { const uint32_t ob = rootBody(m, o); Pose po; if (ob && poseOf(m, ob, po)) { ps.push_back({ob, po}); for (int i = 0; i < 3; ++i) mid[i] += po.pos[i]; } }
        for (int i = 0; i < 3 && !ps.empty(); ++i) mid[i] /= (float)ps.size();
        for (auto& e : ps) {
            float d[3] = {mid[0] - e.second.pos[0], 0.f, mid[2] - e.second.pos[2]};
            const float l = std::sqrt(d[0] * d[0] + d[2] * d[2]);
            if (l < 0.5f) continue;
            const uint32_t st = e.first + 0x64u + 0xD4u * m.r32(e.first + 0x20C);
            for (int i = 0; i < 3; ++i) m.wf(st + 0xCu + 4u * (uint32_t)i, 16.7f * d[i] / l);
        }
        std::fprintf(stderr, "[damage] SLRR_RAM: %zu cars sent at 60 km/h toward their middle\n", ps.size());
    }
    // a check for scripted runs (SLRR_DAMAGE_POKE=<step>): at that world step every car takes a
    // 50 km/h hit on its rear corner, as the collision would report it
    static const long poke = std::getenv("SLRR_DAMAGE_POKE") ? std::atol(std::getenv("SLRR_DAMAGE_POKE")) : -1;
    if (poke > 0 && gSteps % 10000 == 0) std::fprintf(stderr, "[damage] step %llu\n", (unsigned long long)gSteps);
    if (poke > 0 && (long)gSteps == poke) {
        std::vector<std::pair<uint32_t, uint32_t>> cars;
        { std::lock_guard<std::mutex> lk(gMu); for (auto& kv : gPrev) if (kv.second.type && nodebeamRacer(kv.first)) cars.emplace_back(kv.first, kv.second.type); }
        std::fprintf(stderr, "[damage] poke at step %ld: %zu cars\n", poke, cars.size());
        for (auto& ct : cars) {
            const uint32_t car = ct.first;
            const uint32_t arr = m.r32(car + 0x13E4u), cnt = m.r32(ct.second + 0x1F40u), body = rootBody(m, car);
            Pose pose;
            const bool okPose = body && poseOf(m, body, pose);
            if (!inHeap(arr, 0x2B4u * 4) || cnt < 4 || cnt > 16 || !okPose) {
                std::fprintf(stderr, "[damage] poke: car %08x skipped (wheels %08x x %u, body %08x, pose %d)\n", car, arr, cnt, body, okPose ? 1 : 0);
                continue;
            }
            float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
            for (uint32_t i = 0; i < 4; ++i) for (uint32_t k = 0; k < 3; ++k) { const float v = m.rf(arr + 0x2B4u * i + 0x78u + 4u * k); lo[k] = std::min(lo[k], v); hi[k] = std::max(hi[k], v); }
            const float bl[3] = {lo[0] - 0.12f, lo[1] - 0.2f, lo[2] - 0.95f}, bh[3] = {hi[0] + 0.12f, lo[1] + 1.1f, hi[2] + 0.95f};
            if (softbeam::cfg().on && !softbeam::haveBody(car)) softbeam::setBox(car, bl, bh);
            // the rear corner (the chase camera sees it)
            const float p[3] = {0.5f * bl[0], lo[1] + 0.3f, bh[2]}, n[3] = {0.f, 0.f, -1.f};
            const float M = 1300.f, v0 = 50.f / 3.6f;
            float v = v0;
            for (int s2 = 0; s2 < 60; ++s2) { const float J = M * v0 / 60.f; softbeam::contact(car, p, n, J, v); v = std::max(0.f, v - J / M); softbeam::step(car); }
            std::lock_guard<std::mutex> lk(gMu);
            CarDamage& d = gCars[car];
            d.pose = pose; d.havePose = true;
            applyHit(d, car, p, n, 0.5f * M * v0 * v0 * 0.6f, M * v0, M);
            std::fprintf(stderr, "[damage] poke: car %08x hit at 50 km/h on its rear corner (%.2f %.2f %.2f): bent in %.2f m\n", car, p[0], p[1], p[2],
                         softbeam::crushNear(car, p, 0.6f));
        }
    }
    if (cfg().guard && dt > 0.f && dt < 0.2f) guardStep(m, dt);
    m.eax = r0[0]; m.ecx = r0[1]; m.edx = r0[2]; m.ebx = r0[3]; m.esp = r0[4]; m.ebp = r0[5]; m.esi = r0[6]; m.edi = r0[7];
    std::vector<FlapReq> q;
    std::vector<ShutReq> shut;
    {
        std::lock_guard<std::mutex> lk(gMu);
        if (gFlaps.empty() && gShut.empty()) return;
        q.swap(gFlaps);
        shut.swap(gShut);
    }
    // the engine's registers as the world step left them
    const uint32_t r[8] = {m.eax, m.ecx, m.edx, m.ebx, m.esp, m.ebp, m.esi, m.edi};
    for (const FlapReq& f : q) {
        if (!inHeap(f.inst, 0xC0) || !inHeap(f.type, 0x1200) || m.r32(f.inst + 0x5C) != 1u) continue;
        const uint32_t was = x86::call(m, 0x474b00u, f.type, {f.inst, 3u});
        if (cfg().log) std::fprintf(stderr, "[damage] car %08x: a hinged part (type %08x) sprung open (%08x)\n", f.car, f.type, was);
    }
    for (const ShutReq& s2 : shut) {
        if (!inHeap(s2.joint, 0x90) || !(m.r32(s2.joint + 0x88) & 1u)) continue;
        x86::call(m, 0x43f280u, s2.joint, {});   // as the game's flap, mode 1: shut, and mark it shut
        m.w32(s2.joint + 0x88, m.r32(s2.joint + 0x88) | 2u);
        if (cfg().log) std::fprintf(stderr, "[damage] car %08x: an open hinged part hit something and was shut\n", s2.car);
    }
    m.eax = r[0]; m.ecx = r[1]; m.edx = r[2]; m.ebx = r[3]; m.esp = r[4]; m.ebp = r[5]; m.esi = r[6]; m.edi = r[7];
}

}  // namespace impact

void h_carCollision(x86::M& m) { impact::collision(m); }
void h_partDamage(x86::M& m) { impact::partDamage(m); }
void h_partRepair(x86::M& m) { impact::partRepair(m); }
// 0x48DBB0: the game's crumple - a hit bends a car's (or a part's) lattice at +0x8C, which bends
// its body mesh (thiscall, 4 arguments). With the soft-beam body primary it is left out: the
// lattice stays straight and the soft-beam does all the bending (src/softbeam.cpp).
void h_gh_48dbb0(x86::M& m);
void h_latticeDent(x86::M& m) {
    if (!(softbeam::cfg().on && softbeam::cfg().primary)) { h_gh_48dbb0(m); return; }
    x86::nativeEntryF(m, 0x48dbb0u, [](x86::M& m) { m.esp += 4u + 16u; }, "latticeDent(off)", x86::kStack | x86::kNoEax);
}
void h_gh_4827d0(x86::M& m);
// the paint shop's natives (Painter.paintPart 0x4827D0, Painter.doPaint 0x482960): a repaint is going on
void h_paintPart(x86::M& m) { impact::notePainting(); h_gh_4827d0(m); }
void h_doPaint(x86::M& m) { impact::notePainting(); x86::translated(0x482960u)(m); }

}  // namespace slrr
