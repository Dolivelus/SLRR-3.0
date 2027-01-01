// SLRR 3.0 - a soft-beam body, in the spirit of Rigs of Rods' (written here from scratch).
//
// Each car that is hit gets a lattice of 5 x 3 x 9 nodes laid in its box (across, up, along; the
// box from its wheels), every node joined to its neighbours - the 13 directions of a cube's faces,
// edges and corners - by a beam. The game's own rigid body still does the driving and the
// colliding; the lattice is what the hit does to the body:
//
//   a hit    each step of a contact does work on the body: the step's impulse times how fast the
//            car was closing on it along the normal (J v = F v dt), of which `softbeam_absorbed`
//            (0.6) goes into bending it. The structure gives way at `softbeam_crush_force`
//            (250 kN, what a car's crumple zone takes), so the contact point is pushed in by
//            work / force: a 50 km/h hit on a 1.3 t car (127 kJ) crushes it about 0.3 m, 15 km/h
//            about 3 cm, a nudge nothing. The push goes to the 8 nodes around the point (the
//            least-norm split of the trilinear weights, so the point itself moves by the push).
//   beams    position-based: each pass every beam is pulled toward its rest length (by
//            softbeam_beam_stiff of the error), the pushed nodes held harder, so the crush
//            spreads to the neighbours the way a panel drags the panel next to it. A beam strained
//            beyond softbeam_yield (1.5 %) takes that as its new rest length: it is bent for good.
//   the frame  every node is also held to its place on the frame: the cabin's (between the
//            axles, inside the sills) by softbeam_core_hold (0.35), the crumple zones ahead and
//            behind and the outer sides by 0.03; a node pushed more than 1 cm off its place takes
//            the new one. No node goes further than softbeam_max_crush (0.55 m) from where it began.
//
// Stable at any step (positions, not forces) and cheap: about 1,700 beams, 4 passes, only while a
// body is being hit and for 30 steps after. The renderer bends every mesh of the car through the
// lattice's displacement field (src/d3d9gl.cpp), so a wing and the engine behind it move together.
#include "softbeam.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

#include "x86host.h"

namespace slrr {
namespace softbeam {
namespace {

bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }
bool apply(Config& c, const std::string& k, const std::string& v) {
    if (k == "softbeam") c.on = flag(v);
    else if (k == "softbeam_log") c.log = flag(v);
    else if (k == "softbeam_crush_force") c.crushForce = std::max(1000.f, num(v));
    else if (k == "softbeam_absorbed") c.absorbed = std::max(0.f, std::min(1.f, num(v)));
    else if (k == "softbeam_beam_stiff") c.beamStiff = std::max(0.01f, std::min(1.f, num(v)));
    else if (k == "softbeam_yield") c.yield = std::max(0.001f, std::min(0.5f, num(v)));
    else if (k == "softbeam_core_hold") c.coreHold = std::max(0.f, std::min(1.f, num(v)));
    else if (k == "softbeam_max_crush") c.maxCrush = std::max(0.01f, std::min(2.f, num(v)));
    else if (k == "softbeam_iterations") c.iterations = std::max(1, std::min(32, (int)num(v)));
    else if (k == "softbeam_primary") c.primary = flag(v);
    else return false;
    return true;
}
Config load() {
    Config c;
    std::ifstream f(x86::gameRoot() + "/physics.cfg");
    std::string line;
    while (std::getline(f, line)) {
        if (const size_t h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream ss(line);
        std::string k, v;
        if (ss >> k >> v) apply(c, k, v);
    }
    std::fprintf(stderr, "[softbeam] %s: %dx%dx%d nodes, gives way at %.0f kN (%.0f %% of the energy), beams %.2f, yield %.1f %%, cabin hold %.2f, at most %.2f m\n",
                 c.on ? "on" : "off", kNX, kNY, kNZ, c.crushForce / 1000.f, 100.f * c.absorbed, c.beamStiff, 100.f * c.yield, c.coreHold, c.maxCrush);
    return c;
}

constexpr float kAnchorYield = 0.01f;
constexpr float kOuterHold = 0.03f;

struct Node { float x[3], orig[3], rest[3]; float hold; float pin; };
struct Beam { uint16_t a, b; float L0; };
struct Body {
    float lo[3], hi[3];
    Node n[kNodes];
    std::vector<Beam> beams;
    int relax = 0;
    float most = 0.f;
    // a hit arrives whole (the game's collision event carries the contact's impulse once), so its
    // crush is spread over the steps after it, at most 2 cm a step, as the beams give way
    struct Pending { float p[3], n[3], left; };
    std::vector<Pending> pending;
};
std::mutex gMu;
std::unordered_map<uint32_t, Body> gBodies;
std::unordered_map<uint32_t, std::pair<std::array<float, 3>, std::array<float, 3>>> gBoxes;

int idx(int ix, int iy, int iz) { return (iz * kNY + iy) * kNX + ix; }

void build(Body& b, const float lo[3], const float hi[3]) {
    std::memcpy(b.lo, lo, 12); std::memcpy(b.hi, hi, 12);
    for (int iz = 0; iz < kNZ; ++iz)
        for (int iy = 0; iy < kNY; ++iy)
            for (int ix = 0; ix < kNX; ++ix) {
                Node& q = b.n[idx(ix, iy, iz)];
                const float f[3] = {(float)ix / (kNX - 1), (float)iy / (kNY - 1), (float)iz / (kNZ - 1)};
                for (int k = 0; k < 3; ++k) q.orig[k] = q.x[k] = q.rest[k] = lo[k] + (hi[k] - lo[k]) * f[k];
                // the cabin: between the axles (the middle 5 of 9 along), inside the sills
                const bool core = iz >= 2 && iz <= kNZ - 3 && ix >= 1 && ix <= kNX - 2;
                q.hold = core ? -1.f : kOuterHold;   // (-1: the configured cabin hold)
                q.pin = 0.f;
            }
    b.beams.clear();
    static const int dirs[13][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, -1, 0}, {1, 0, 1}, {1, 0, -1}, {0, 1, 1}, {0, 1, -1},
                                    {1, 1, 1}, {1, 1, -1}, {1, -1, 1}, {1, -1, -1}};
    for (int iz = 0; iz < kNZ; ++iz)
        for (int iy = 0; iy < kNY; ++iy)
            for (int ix = 0; ix < kNX; ++ix)
                for (const auto& d : dirs) {
                    const int jx = ix + d[0], jy = iy + d[1], jz = iz + d[2];
                    if (jx < 0 || jy < 0 || jz < 0 || jx >= kNX || jy >= kNY || jz >= kNZ) continue;
                    Beam e; e.a = (uint16_t)idx(ix, iy, iz); e.b = (uint16_t)idx(jx, jy, jz);
                    float L = 0; for (int k = 0; k < 3; ++k) { const float t = b.n[e.b].orig[k] - b.n[e.a].orig[k]; L += t * t; }
                    e.L0 = std::sqrt(L);
                    b.beams.push_back(e);
                }
    b.relax = 0; b.most = 0.f;
}

Body* bodyOf(uint32_t car) {
    auto it = gBodies.find(car);
    if (it != gBodies.end()) return &it->second;
    auto bx = gBoxes.find(car);
    if (bx == gBoxes.end()) return nullptr;
    Body& b = gBodies[car];
    build(b, bx->second.first.data(), bx->second.second.data());
    return &b;
}

void relaxBody(Body& b, const Config& c) {
    for (int it = 0; it < c.iterations; ++it) {
        for (const Beam& e : b.beams) {
            Node& p = b.n[e.a]; Node& q = b.n[e.b];
            float d[3], L = 0;
            for (int k = 0; k < 3; ++k) { d[k] = q.x[k] - p.x[k]; L += d[k] * d[k]; }
            L = std::sqrt(L);
            if (L < 1e-6f) continue;
            const float wp = 1.f - p.pin, wq = 1.f - q.pin, ws = wp + wq;
            if (ws < 1e-4f) continue;
            const float C = (L - e.L0) / L * c.beamStiff;
            for (int k = 0; k < 3; ++k) { p.x[k] += d[k] * C * wp / ws; q.x[k] -= d[k] * C * wq / ws; }
        }
        for (Node& q : b.n) {
            if (q.pin >= 1.f) continue;
            const float h = (q.hold < 0.f ? c.coreHold : q.hold) * (1.f - q.pin);
            for (int k = 0; k < 3; ++k) q.x[k] += (q.rest[k] - q.x[k]) * h;
        }
    }
    // what is bent stays bent: beams past their yield, nodes pushed off their place
    for (Beam& e : b.beams) {
        float L = 0; for (int k = 0; k < 3; ++k) { const float t = b.n[e.b].x[k] - b.n[e.a].x[k]; L += t * t; }
        L = std::sqrt(L);
        const float s = (L - e.L0) / e.L0;
        if (s > c.yield) e.L0 = L / (1.f + c.yield);
        else if (s < -c.yield) e.L0 = L / (1.f - c.yield);
    }
    b.most = 0.f;
    for (Node& q : b.n) {
        float d[3], l = 0;
        for (int k = 0; k < 3; ++k) { d[k] = q.x[k] - q.rest[k]; l += d[k] * d[k]; }
        l = std::sqrt(l);
        if (l > kAnchorYield) for (int k = 0; k < 3; ++k) q.rest[k] += d[k] * (1.f - kAnchorYield / l);
        float o[3], lo = 0;
        for (int k = 0; k < 3; ++k) { o[k] = q.x[k] - q.orig[k]; lo += o[k] * o[k]; }
        lo = std::sqrt(lo);
        if (lo > c.maxCrush) {
            for (int k = 0; k < 3; ++k) { q.x[k] = q.orig[k] + o[k] * c.maxCrush / lo; q.rest[k] = q.x[k]; }
            lo = c.maxCrush;
        }
        b.most = std::max(b.most, lo);
        q.pin = 0.f;
    }
}

void push(Body& b, const float p[3], const float n[3], float delta) {
    float u[3]; int i0[3]; float f[3];
    const int dims[3] = {kNX, kNY, kNZ};
    for (int k = 0; k < 3; ++k) {
        u[k] = (p[k] - b.lo[k]) / std::max(1e-3f, b.hi[k] - b.lo[k]) * (dims[k] - 1);
        u[k] = std::max(0.f, std::min((float)(dims[k] - 1) - 1e-4f, u[k]));
        i0[k] = std::min(dims[k] - 2, (int)std::floor(u[k]));
        f[k] = u[k] - i0[k];
    }
    float w[8], w2 = 0;
    int id[8];
    for (int c = 0; c < 8; ++c) {
        const int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
        w[c] = (dx ? f[0] : 1 - f[0]) * (dy ? f[1] : 1 - f[1]) * (dz ? f[2] : 1 - f[2]);
        id[c] = idx(i0[0] + dx, i0[1] + dy, i0[2] + dz);
        w2 += w[c] * w[c];
    }
    if (w2 < 1e-8f) return;
    for (int c = 0; c < 8; ++c) {
        Node& q = b.n[id[c]];
        const float s = delta * w[c] / w2;
        // crushed: the push is plastic at the point itself (its place on the frame moves with it)
        for (int k = 0; k < 3; ++k) { q.x[k] += n[k] * s; q.rest[k] += n[k] * s; }
        q.pin = std::max(q.pin, std::min(1.f, 4.f * w[c]));
    }
}

}  // namespace

const Config& cfg() { static const Config c = load(); return c; }
bool isSetting(const std::string& key) { Config c; return apply(c, key, "0"); }

void setBox(uint32_t car, const float lo[3], const float hi[3]) {
    std::lock_guard<std::mutex> lk(gMu);
    auto& bx = gBoxes[car];
    for (int k = 0; k < 3; ++k) { bx.first[k] = lo[k]; bx.second[k] = hi[k]; }
}
bool haveBody(uint32_t car) { std::lock_guard<std::mutex> lk(gMu); return gBodies.count(car) != 0; }

void contact(uint32_t car, const float p[3], const float nIn[3], float J, float closing) {
    const Config& c = cfg();
    if (!c.on || !(J > 0.f) || !(closing > 0.05f)) return;
    const float work = J * closing * c.absorbed;            // J
    const float total = std::min(c.maxCrush, work / c.crushForce);   // m, over the next steps
    if (total < 1e-6f) return;
    std::lock_guard<std::mutex> lk(gMu);
    Body* b = bodyOf(car);
    if (!b) return;
    const float now = std::min(0.02f, total);
    push(*b, p, nIn, now);
    if (total > now && b->pending.size() < 16) {
        Body::Pending q; std::memcpy(q.p, p, 12); std::memcpy(q.n, nIn, 12); q.left = total - now;
        b->pending.push_back(q);
    }
    b->relax = 30;
    if (c.log) std::fprintf(stderr, "[softbeam] car %08x: a hit of %.0f J crushes %.3f m at (%.2f %.2f %.2f)\n", car, work / std::max(1e-3f, c.absorbed), total, p[0], p[1], p[2]);
}

void step(uint32_t car) {
    const Config& c = cfg();
    if (!c.on) return;
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gBodies.find(car);
    if (it == gBodies.end()) return;
    Body& b = it->second;
    for (size_t i = 0; i < b.pending.size();) {
        Body::Pending& q = b.pending[i];
        const float d = std::min(0.02f, q.left);
        push(b, q.p, q.n, d);
        q.left -= d; b.relax = 30;
        if (q.left <= 1e-6f) { b.pending[i] = b.pending.back(); b.pending.pop_back(); } else ++i;
    }
    if (b.relax <= 0) return;
    relaxBody(it->second, c);
    --it->second.relax;
}

bool field(uint32_t car, Field& out) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gBodies.find(car);
    if (it == gBodies.end() || it->second.most < 0.002f) return false;
    const Body& b = it->second;
    std::memcpy(out.lo, b.lo, 12); std::memcpy(out.hi, b.hi, 12);
    for (int i = 0; i < kNodes; ++i) for (int k = 0; k < 3; ++k) out.d[i][k] = b.n[i].x[k] - b.n[i].orig[k];
    out.most = b.most;
    return true;
}

float crushNear(uint32_t car, const float p[3], float radius) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gBodies.find(car);
    if (it == gBodies.end()) return 0.f;
    float most = 0.f;
    for (const Node& q : it->second.n) {
        float d2 = 0, o2 = 0;
        for (int k = 0; k < 3; ++k) { const float t = q.orig[k] - p[k]; d2 += t * t; const float u = q.x[k] - q.orig[k]; o2 += u * u; }
        if (d2 < radius * radius) most = std::max(most, std::sqrt(o2));
    }
    return most;
}

void reset(uint32_t car) { std::lock_guard<std::mutex> lk(gMu); gBodies.erase(car); }

int selfTest() {
    // a 1.3 t car, 1.7 x 1.4 x 4.2 m, into a wall head on and into a pole on its side
    const float lo[3] = {-0.85f, -0.3f, -2.1f}, hi[3] = {0.85f, 1.1f, 2.1f};
    const float M = 1300.f, dt = 0.001f, T = 0.06f;
    std::printf("softbeam self-test: %.0f kg, box %.1f x %.1f x %.1f m, stopped over %.0f ms\n", M, hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1000 * T);
    const float speeds[] = {5.f, 15.f, 30.f, 50.f, 80.f};
    for (int side = 0; side < 2; ++side)
        for (float kmh : speeds) {
            const uint32_t car = 0xC0DE0000u + (uint32_t)kmh + 1000u * (uint32_t)side;
            reset(car); setBox(car, lo, hi);
            const float v0 = kmh / 3.6f;
            const float p[3] = {side ? -0.85f : 0.3f, 0.3f, side ? -0.3f : -2.1f};   // front, a little off centre / the driver's door
            const float n[3] = {side ? 1.f : 0.f, 0.f, side ? 0.f : 1.f};
            float v = v0;
            for (int s = 0; s < (int)(T / dt); ++s) {
                const float J = M * v0 * dt / T;
                contact(car, p, n, J, v);
                v = std::max(0.f, v - J / M);
                step(car);
            }
            for (int s = 0; s < 40; ++s) step(car);
            const float front[3] = {p[0], p[1], p[2]}, cabin[3] = {0.f, 0.4f, 0.f};
            std::printf("  %s %3.0f km/h (%6.1f kJ): %.3f m at the hit, %.3f m in the cabin, %.3f m most\n", side ? "side " : "front", kmh,
                        0.5f * M * v0 * v0 / 1000.f, crushNear(car, front, 0.5f), crushNear(car, cabin, 0.6f), [&] { Field f; return field(car, f) ? f.most : 0.f; }());
        }
    return 0;
}

}  // namespace softbeam
}  // namespace slrr
