// SLRR 3.0 - aerodynamics (docs/aero.md). The game has one drag force, -Cd* |v|^2 v_hat at a drag
// centre (type+0x8FC, coefficient type+0x908; 0x456A80-0x456D2D), and nothing else: no lift or
// downforce, nothing from yaw or ride height. Added here, at the car step's aero prelude (0x456A57;
// ebx = the car), for the player's car and the racers:
//
//   air        the body's velocity in its own frame (-z forward, y up, x right); V_fwd = -v_z,
//              yaw beta = atan2(v_x, V_fwd); q = 1/2 rho V^2, rho = 1.2
//   downforce  per axle, q_fwd ClA (m^2, + = down) x ground effect, at that axle (the wheels' mounts):
//              ground effect = clamp(1 + ge x the axle's travel from its ride height / 0.1 m, 0.5, 1.8)
//              (lower = more), so braking (nose down) loads the front and squat the rear
//   yaw        drag grows with yaw (x (1 + yaw_drag sin^2 beta), the car's own Cd*), and a side
//              force q CyA sin beta cos beta at the centre of pressure (cp_offset behind the middle
//              of the axles): the weathervane that steadies a car at speed
// Forces go straight into the body's accumulators: force at state+0x28, torque (r x F) at +0x88,
// the state double-buffered at +0x64 + 0xD4 [body+0x20C], rotation rows at +0x40/+0x50/+0x60,
// velocity at +0xC (Phys_accumForceAtLocalPoint 0x4A6520 does the same).
#include "x86rt.h"
#include "x86host.h"
#include "impact_damage.h"
#include "car_fx.h"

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
namespace nodebeam { bool forCar(uint32_t car); }
namespace tyre { bool travelOf(uint32_t wheel, float& travel); }
namespace engine {
struct CarInfo { float claF = 0, claR = 0, cr = 0, tOpt = 0, tRange = 0, tMul = 1, pMax = 0, pWaste = 0; bool have = false; };
bool carInfo(uint32_t car, CarInfo& out);
}
namespace aero {
namespace {

struct Cfg {
    bool on = false;
    float claFront = 0.05f, claRear = 0.10f;   // m^2, + = downforce (a road car: about nil)
    float ge = 0.6f;                           // ground effect per 0.1 m of travel
    float yawDrag = 1.5f, cya = 1.2f, cpOffset = 0.3f;
    bool log = false;
};
bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }
bool apply(Cfg& c, const std::string& k, const std::string& v) {
    if (k == "aero") c.on = flag(v);
    else if (k == "aero_cla_front") c.claFront = std::max(-2.f, std::min(5.f, num(v)));
    else if (k == "aero_cla_rear") c.claRear = std::max(-2.f, std::min(5.f, num(v)));
    else if (k == "aero_ground_effect") c.ge = std::max(0.f, std::min(5.f, num(v)));
    else if (k == "aero_yaw_drag") c.yawDrag = std::max(0.f, std::min(5.f, num(v)));
    else if (k == "aero_side_area") c.cya = std::max(0.f, std::min(5.f, num(v)));
    else if (k == "aero_cp_offset") c.cpOffset = std::max(-2.f, std::min(2.f, num(v)));
    else if (k == "aero_log") c.log = flag(v);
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
    std::fprintf(stderr, "[aero] %s: downforce ClA %.2f front / %.2f rear m^2, ground effect %.2f, yaw drag %.2f, side area %.2f m^2 at %.2f m behind\n",
                 c.on ? "on" : "off", c.claFront, c.claRear, c.ge, c.yawDrag, c.cya, c.cpOffset);
    return c;
}
const Cfg& cfg() { static const Cfg cc = load(); return cc; }

bool inHeap(uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= x86::space().heapNext; }

struct V3 { float x, y, z; };
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

// a force (world) at a point (body frame) into the body's accumulators
void addForce(x86::M& m, uint32_t st, V3 F, V3 rLocal) {
    V3 r;
    r.x = m.rf(st + 0x40) * rLocal.x + m.rf(st + 0x44) * rLocal.y + m.rf(st + 0x48) * rLocal.z;
    r.y = m.rf(st + 0x50) * rLocal.x + m.rf(st + 0x54) * rLocal.y + m.rf(st + 0x58) * rLocal.z;
    r.z = m.rf(st + 0x60) * rLocal.x + m.rf(st + 0x64) * rLocal.y + m.rf(st + 0x68) * rLocal.z;
    const V3 t = cross(r, F);
    m.wf(st + 0x28, m.rf(st + 0x28) + F.x); m.wf(st + 0x2C, m.rf(st + 0x2C) + F.y); m.wf(st + 0x30, m.rf(st + 0x30) + F.z);
    m.wf(st + 0x88, m.rf(st + 0x88) + t.x); m.wf(st + 0x8C, m.rf(st + 0x8C) + t.y); m.wf(st + 0x90, m.rf(st + 0x90) + t.z);
}
// a body-frame vector to the world
V3 toWorld(x86::M& m, uint32_t st, V3 l) {
    return {m.rf(st + 0x40) * l.x + m.rf(st + 0x44) * l.y + m.rf(st + 0x48) * l.z,
            m.rf(st + 0x50) * l.x + m.rf(st + 0x54) * l.y + m.rf(st + 0x58) * l.z,
            m.rf(st + 0x60) * l.x + m.rf(st + 0x64) * l.y + m.rf(st + 0x68) * l.z};
}

}  // namespace

bool isSetting(const std::string& key) { Cfg c; return apply(c, key, "0"); }

void step(x86::M& m) {
    const Cfg& c = cfg();
    // every car, every step: where it is, for the damage (src/impact_damage.cpp)
    if (impact::on() && inHeap(m.ebx, 0x2000)) impact::notePose(m, m.ebx, m.r32(m.ebp - 0xC));
    if (inHeap(m.ebx, 0x2000)) fx::carStep(m, m.ebx, m.r32(m.ebp - 0xC));   // brakes cool (src/car_fx.cpp)
    if (!c.on) return;
    const uint32_t car = m.ebx, ebp = m.ebp;
    if (!inHeap(car, 0x2000) || !nodebeam::forCar(car)) return;
    if (m.r32(car + 0x70) & 1u) return;                       // the game skips its aero then too
    const uint32_t type = m.r32(ebp - 0x5C);
    uint32_t body = m.r32(car + 0x13BCu);
    for (int i = 0; i < 8 && inHeap(body, 0x220) && (m.r32(body + 0x58) & 4u); ++i) body = m.r32(body + 0x20);
    if (!inHeap(body, 0x220) || !inHeap(type, 0x910)) return;
    const uint32_t k = m.r32(body + 0x20C);
    if (k > 1u) return;
    const uint32_t st = body + 0x64u + 0xD4u * k;
    // the velocity in the body's frame (local = R^T world)
    const V3 vw = {m.rf(st + 0xC), m.rf(st + 0x10), m.rf(st + 0x14)};
    const V3 vl = {m.rf(st + 0x40) * vw.x + m.rf(st + 0x50) * vw.y + m.rf(st + 0x60) * vw.z,
                   m.rf(st + 0x44) * vw.x + m.rf(st + 0x54) * vw.y + m.rf(st + 0x64) * vw.z,
                   m.rf(st + 0x48) * vw.x + m.rf(st + 0x58) * vw.y + m.rf(st + 0x68) * vw.z};
    const float V2 = vw.x * vw.x + vw.y * vw.y + vw.z * vw.z;
    if (!(V2 > 4.f) || !std::isfinite(V2)) return;
    const float V = std::sqrt(V2), Vf = -vl.z;
    const float rho = 1.2f, q = 0.5f * rho * V2, qf = 0.5f * rho * Vf * std::fabs(Vf);
    const float beta = std::atan2(vl.x, std::max(0.5f, std::fabs(Vf)));
    // the axles: the wheels' mounts (wheel+0x78..0x80) and their travel
    const uint32_t ctype = m.r32(ebp - 0xC);   // the car step's this: the car's type, which counts its wheels
    const uint32_t arr = m.r32(car + 0x13E4u), cnt = inHeap(ctype, 0x2000) ? m.r32(ctype + 0x1F40u) : 0u;
    float zf = -1.3f, zr = 1.3f, yf = 0.f, yr = 0.f, tf = 0.f, tr = 0.f; int nf = 0, nr = 0;
    if (inHeap(arr, 0x2B4) && cnt >= 4 && cnt <= 16) {
        float sf = 0, sr = 0, syf = 0, syr = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t w = arr + 0x2B4u * i;
            const float z = m.rf(w + 0x80), y = m.rf(w + 0x7C);
            float t = 0.f; const bool ht = tyre::travelOf(w, t);
            if (i < 2) { sf += z; syf += y; ++nf; if (ht) tf += t * 0.5f; } else { sr += z; syr += y; ++nr; if (ht) tr += t * 0.5f; }
        }
        zf = sf / nf; zr = sr / nr; yf = syf / nf; yr = syr / nr;
    }
    auto ground = [&](float travel) { return std::max(0.5f, std::min(1.8f, 1.f + c.ge * travel / 0.1f)); };
    const float gf = ground(tf), gr = ground(tr);
    const V3 down = toWorld(m, st, {0.f, -1.f, 0.f});
    // the body's own (the settings) plus the wings the car carries (Chassis.pmTellCar: each wing's
    // area from its scale, its lift from its angle of attack)
    engine::CarInfo ci;
    const bool wings = engine::carInfo(car, ci);
    const float claF = c.claFront + (wings ? ci.claF : 0.f), claR = c.claRear + (wings ? ci.claR : 0.f);
    const float Ff = std::max(0.f, qf) * claF * gf, Fr = std::max(0.f, qf) * claR * gr;
    addForce(m, st, {down.x * Ff, down.y * Ff, down.z * Ff}, {0.f, yf, zf});
    addForce(m, st, {down.x * Fr, down.y * Fr, down.z * Fr}, {0.f, yr, zr});
    // yaw: more drag, and the side force at the centre of pressure
    const float cd = m.rf(type + 0x908);
    const float sb = std::sin(beta), cb = std::cos(beta);
    if (std::isfinite(cd) && cd > 0.f && c.yawDrag > 0.f) {
        const float extra = cd * V2 * c.yawDrag * sb * sb;
        addForce(m, st, {-vw.x / V * extra, -vw.y / V * extra, -vw.z / V * extra}, {m.rf(type + 0x8FC), m.rf(type + 0x900), m.rf(type + 0x904)});
    }
    const float side = q * c.cya * sb * cb;                      // against the sideways motion
    const V3 sideW = toWorld(m, st, {-side, 0.f, 0.f});
    addForce(m, st, sideW, {0.f, 0.5f * (yf + yr), 0.5f * (zf + zr) + c.cpOffset});

    if (c.log) {
        static double since = 0;
        const float dt = m.rf(ebp + 0xC);
        since += dt > 0.f && dt < 0.1f ? dt : 0.001f;
        if (since > 1.0) {
            since = 0;
            std::fprintf(stderr, "[aero] car %08x: %.1f m/s, yaw %.1f deg -> downforce %.0f N front (x%.2f) %.0f N rear (x%.2f), side %.0f N\n",
                         car, V, beta * 57.2958f, Ff, gf, Fr, gr, side);
        }
    }
}

}  // namespace aero
}  // namespace slrr
