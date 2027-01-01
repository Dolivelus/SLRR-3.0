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
#include "x86rt.h"
#include "x86host.h"

#include <algorithm>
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

namespace slrr {
namespace impact {
namespace {

struct Cfg {
    bool on = false, visual = true, mechanical = true, log = false;
    float dentScale = 1.f, scratchScale = 1.f;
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
    return c;
}
const Cfg& cfg() { static const Cfg cc = load(); return cc; }

bool inHeap(uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= x86::space().heapNext; }

struct CarDamage {
    std::vector<Dent> dents;
    std::vector<Scratch> scratches;
    Pose pose; bool havePose = false;
    float toe[4] = {0, 0, 0, 0}, camber[4] = {0, 0, 0, 0};   // deg
    float radiator = 0.f;
};
std::mutex gMu;
std::unordered_map<uint32_t, CarDamage> gCars;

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

}  // namespace

bool isSetting(const std::string& key) { Cfg c; return apply(c, key, "0"); }
bool on() { return cfg().on; }
bool visualOn() { return cfg().on && cfg().visual; }

// the wheel step keeps each damaged car's pose current (src/tyre_model.cpp calls this)
void notePose(x86::M& m, uint32_t car) {
    if (!cfg().on) return;
    {
        std::lock_guard<std::mutex> lk(gMu);
        if (!gCars.count(car)) return;
    }
    const uint32_t body = rootBody(m, car);
    Pose p;
    if (body && poseOf(m, body, p)) {
        std::lock_guard<std::mutex> lk(gMu);
        CarDamage& d = gCars[car];
        d.pose = p; d.havePose = true;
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

bool nearCar(const float pos[3], float tol, Visual& out) {
    std::lock_guard<std::mutex> lk(gMu);
    for (const auto& kv : gCars) {
        const CarDamage& d = kv.second;
        if (!d.havePose || (d.dents.empty() && d.scratches.empty())) continue;
        const float dx = d.pose.pos[0] - pos[0], dy = d.pose.pos[1] - pos[1], dz = d.pose.pos[2] - pos[2];
        if (dx * dx + dy * dy + dz * dz > tol * tol) continue;
        out.pose = d.pose;
        out.nDents = (int)std::min<size_t>(d.dents.size(), kMaxDents);
        out.nScratches = (int)std::min<size_t>(d.scratches.size(), kMaxScratches);
        for (int i = 0; i < out.nDents; ++i) out.dents[i] = d.dents[i];
        for (int i = 0; i < out.nScratches; ++i) out.scratches[i] = d.scratches[i];
        return true;
    }
    return false;
}

// 0x457850: the car's collision callback
void collision(x86::M& m) {
    const Cfg& c = cfg();
    if (c.on) {
        const uint32_t car = m.r32(m.esp + 4), con = m.r32(m.esp + 8);
        const float J = m.rf(m.esp + 0xC);
        const uint32_t body = inHeap(car, 0x2000) ? rootBody(m, car) : 0u;
        if (body && inHeap(con, 0x80) && std::isfinite(J) && J > 0.f) {
            // which side of the contact is this car: the body whose +0x40 is the car's id
            const uint32_t id = m.r32(car + 8);
            int side = -1;
            for (int i = 0; i < 2; ++i) { const uint32_t b = m.r32(con + 0x30u + 8u * i); if (inHeap(b, 0x44) && m.r32(b + 0x40) == id) { side = i; break; } }
            const uint32_t params = m.r32(body + 0x5C);
            const float invM = inHeap(params, 0x18) ? m.rf(params + 0x14) : 0.f;
            Pose pose;
            if (side >= 0 && invM > 1e-5f && poseOf(m, body, pose)) {
                const float mass = 1.f / invM;
                const float E = J * J / (2.f * mass);
                // the contact point (world) and normal, into the car's frame (local = R^T (w - pos))
                float pw[3], nw[3], pl[3], nl[3];
                for (int i = 0; i < 3; ++i) { pw[i] = m.rf(con + 0x5Cu + 12u * side + 4u * i); nw[i] = m.rf(con + 0x74u + 4u * i); }
                float dw[3] = {pw[0] - pose.pos[0], pw[1] - pose.pos[1], pw[2] - pose.pos[2]};
                if (dw[0] * dw[0] + dw[1] * dw[1] + dw[2] * dw[2] > 64.f) { dw[0] = pw[0]; dw[1] = pw[1]; dw[2] = pw[2]; }   // already local
                for (int j = 0; j < 3; ++j) {
                    pl[j] = pose.rot[0][j] * dw[0] + pose.rot[1][j] * dw[1] + pose.rot[2][j] * dw[2];
                    nl[j] = pose.rot[0][j] * nw[0] + pose.rot[1][j] * nw[1] + pose.rot[2][j] * nw[2];
                }
                // the dent goes into the body: the normal pointing from the contact toward the car's middle
                if (nl[0] * pl[0] + nl[1] * pl[1] + nl[2] * pl[2] > 0.f) for (float& v : nl) v = -v;
                const float nlen = std::sqrt(nl[0] * nl[0] + nl[1] * nl[1] + nl[2] * nl[2]);
                if (nlen > 1e-4f && std::isfinite(E)) {
                    for (float& v : nl) v /= nlen;
                    std::lock_guard<std::mutex> lk(gMu);
                    CarDamage& d = gCars[car];
                    d.pose = pose; d.havePose = true;
                    bool dented = false;
                    if (c.visual && E > 300.f) {
                        const float R = std::min(0.5f, 0.12f + 0.12f * std::sqrt(E / 10000.f));
                        const float depth = std::min(0.12f, 0.004f * std::sqrt(E / 100.f)) * c.dentScale;
                        Dent* near = nullptr;
                        for (Dent& x : d.dents) {
                            const float ex = x.p[0] - pl[0], ey = x.p[1] - pl[1], ez = x.p[2] - pl[2];
                            if (ex * ex + ey * ey + ez * ez < 0.25f * x.radius * x.radius + 0.01f) { near = &x; break; }
                        }
                        if (near) {
                            near->depth = std::min(0.2f, std::sqrt(near->depth * near->depth + depth * depth));
                            near->radius = std::max(near->radius, R);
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
                    if (c.visual && c.scratchScale > 0.f) {
                        const float add = (0.08f + E / 20000.f) * c.scratchScale;
                        Scratch* near = nullptr;
                        for (Scratch& x : d.scratches) {
                            const float ex = x.p[0] - pl[0], ey = x.p[1] - pl[1], ez = x.p[2] - pl[2];
                            if (ex * ex + ey * ey + ez * ez < 0.04f) { near = &x; break; }
                        }
                        if (near) near->strength = std::min(1.f, near->strength + add);
                        else if (d.scratches.size() < kMaxScratches) { Scratch x; std::memcpy(x.p, pl, 12); x.radius = 0.2f; x.strength = std::min(1.f, add); d.scratches.push_back(x); }
                    }
                    if (c.mechanical) {
                        // a wheel nearby: its mount (wheel+0x78..0x80)
                        const uint32_t arr = m.r32(car + 0x13E4u), cnt = m.r32(car + 0x1F40u);
                        if (E > 2000.f && inHeap(arr, 0x2B4) && cnt >= 4 && cnt <= 16)
                            for (int i = 0; i < 4; ++i) {
                                const uint32_t w = arr + 0x2B4u * (uint32_t)i;
                                const float ex = m.rf(w + 0x78) - pl[0], ey = m.rf(w + 0x7C) - pl[1], ez = m.rf(w + 0x80) - pl[2];
                                if (ex * ex + ey * ey + ez * ez < 0.36f) {
                                    const float k = std::min(1.f, E / 50000.f);
                                    const float sgn = (pl[2] * (i & 1 ? 1.f : -1.f)) > 0.f ? 1.f : -1.f;
                                    d.toe[i] = std::max(-2.f, std::min(2.f, d.toe[i] + sgn * 2.f * k));
                                    d.camber[i] = std::max(-2.5f, d.camber[i] - 2.5f * k);
                                }
                            }
                        // the front 0.7 m (-z forward): the radiator
                        if (E > 4000.f && inHeap(arr, 0x2B4) && cnt >= 2) {
                            const float front = std::min(m.rf(arr + 0x80), m.rf(arr + 0x2B4u + 0x80)) - 0.7f;
                            if (pl[2] < front + 0.9f) d.radiator = std::min(1.f, d.radiator + E / 60000.f);
                        }
                    }
                    if (c.log) {
                        static int told = 0;
                        if (told++ < 200 && (E > 300.f || told < 20))
                            std::fprintf(stderr, "[damage] car %08x: impulse %.0f N s on %.0f kg -> %.0f J at (%.2f %.2f %.2f) n (%.2f %.2f %.2f)%s, radiator %.2f\n",
                                         car, J, mass, E, pl[0], pl[1], pl[2], nl[0], nl[1], nl[2], dented ? ", dented" : "", d.radiator);
                    }
                }
            }
        }
    }
    x86::translated(0x457850u)(m);
}

}  // namespace impact

void h_carCollision(x86::M& m) { impact::collision(m); }

}  // namespace slrr
