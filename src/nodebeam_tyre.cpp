// SLRR 3.0 - node-beam tyre (docs/nodebeam-tyre.md, src/nodebeam_tyre.h).
//
// The ring: N nodes fixed on the rim at psi_i = 2 pi i / N, turning with it. Each node can move
// against the rim sideways (y) and along the tread (x): the sidewall holds it (kappa per metre of
// circumference) and the cords tie it to its neighbours (tension T, from the inflation pressure).
// For a node that is a cyclic tridiagonal stiffness
//     (k_s + 2 k_c) u_i - k_c (u_{i-1} + u_{i+1}) = f_i,   k_s = kappa ds, k_c = T / ds
// so a load at the patch bends the carcass over a length sqrt(T / kappa) either side, as a real
// tyre does (the string-on-a-foundation carcass).
//
// The rubber: under every node a tread block. In the patch its tip holds on to the road while its
// base, on the carcass, moves with the slip, so it shears: b grows by the slip velocity times dt
// plus whatever the carcass under it gave. Its force is k_b b (plus a little damping), limited to
// mu q_i, q_i being that node's share of the load (a parabola over the patch, which also makes a
// node enter and leave the patch with no force). A block that hits the limit slides at the
// sliding friction. A block leaving the patch lets go; one entering starts unsheared.
//
// The patch: deflection delta = Fz / k_t (the tyre spring, from the pressure), half-length
// a = sqrt(2 r delta - delta^2).
//
// Each step the carcass and the sticking blocks are solved together (the blocks' stiffness goes on
// the diagonal), then which blocks slide is re-decided, three times. Nothing explicit, so it is
// stable at any rate.
//
// Calibration: the car's own tyre (the game's evaluator, src/tyre_model.cpp) is asked at a few
// slips for the current load every 50 ms: its peak (mu_peak), its slide at S = 1 (mu_slide) and its
// slope at S = 0.02 (the cornering stiffness). The blocks' stiffness is set from that slope and then
// trimmed while driving so the whole tyre (blocks in series with the carcass) has the same slope.
// So a car keeps its grip and its feel at small slip; what is new is everything past that.
#include "nodebeam_tyre.h"

#include "steering.h"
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
#include <unordered_map>

namespace slrr {
namespace nodebeam {
namespace {

constexpr float kPi = 3.14159265f;

struct Cfg {
    bool on = false;
    int nodes = 60;
    int cars = 1;              // 0 player only, 1 player and racers, 2 every car
    float width = 0.20f;       // tread width, m (the cords' tension is p r w)
    float kappa = 1.8e6f;      // sidewall foundation per metre, N/m^2, at 2.2 bar (lateral)
    float kappaX = 4.5e6f;     // the same along the tread
    float tensionX = 3.f;      // the tread band's tension against the cords'
    float tau = 0.0015f;       // block damping, s (k_b * tau)
    float peakSlip = 0.12f;    // the slip (of the speed) up to which the blocks slide at the peak friction
    float slideFall = 0.3f;    // past it the friction falls to sliding over this much more slip
    bool adapt = true;         // trim the blocks to the car's own tyre slope
    bool log = false;
    bool temperature = false;  // tread temperature: grip peaks at tempOpt, the pressure rises with heat
    float tempOpt = 85.f, tempAmb = 25.f;
    bool visual = true;        // bend the tyre meshes
    float visualScale = 1.f;   // exaggerate the bending (to check it)
    float bulge = 0.8f;        // the sidewall barrels out by this much of the deflection (drawn)
};

bool flag(const std::string& v) { return v == "1" || v == "on" || v == "yes" || v == "true"; }
float num(const std::string& v) { return (float)std::atof(v.c_str()); }

bool apply(Cfg& c, const std::string& k, const std::string& v) {
    if (k == "tyre_nodebeam") c.on = flag(v);
    else if (k == "nodebeam_nodes") c.nodes = std::max(24, std::min(180, (int)num(v)));
    else if (k == "nodebeam_cars") c.cars = v == "player" ? 0 : v == "all" ? 2 : 1;
    else if (k == "nodebeam_width") c.width = std::max(0.1f, std::min(0.45f, num(v)));
    else if (k == "nodebeam_sidewall") c.kappa = std::max(1e5f, std::min(5e6f, num(v)));
    else if (k == "nodebeam_sidewall_long") c.kappaX = std::max(1e5f, std::min(2e7f, num(v)));
    else if (k == "nodebeam_damping") c.tau = std::max(0.f, std::min(0.01f, num(v)));
    else if (k == "nodebeam_peak_slip") c.peakSlip = std::max(0.02f, std::min(0.5f, num(v)));
    else if (k == "nodebeam_slide_fall") c.slideFall = std::max(0.05f, std::min(2.f, num(v)));
    else if (k == "nodebeam_adapt") c.adapt = flag(v);
    else if (k == "nodebeam_log") c.log = flag(v);
    else if (k == "nodebeam_visual") c.visual = flag(v);
    else if (k == "tyre_temperature") c.temperature = flag(v);
    else if (k == "tyre_temperature_optimum") c.tempOpt = std::max(30.f, std::min(150.f, num(v)));
    else if (k == "tyre_temperature_ambient") c.tempAmb = std::max(-20.f, std::min(50.f, num(v)));
    else if (k == "nodebeam_visual_scale") c.visualScale = std::max(0.f, std::min(10.f, num(v)));
    else if (k == "tyre_sidewall_bulge") c.bulge = std::max(0.f, std::min(3.f, num(v)));
    else if (k == "tyre_squeal" || k == "tyre_squeal_volume" || k == "tyre_squeal_replace") {}   // src/tyre_squeal.cpp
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
    if (const char* e = std::getenv("SLRR_NODEBEAM")) c.on = *e != '0';
    std::fprintf(stderr, "[nodebeam] %s: %d nodes, cars %s, tread %.2f m, sidewall %.2g/%.2g N/m2, damping %.4f s%s\n",
                 c.on ? "on" : "off", c.nodes, c.cars == 0 ? "player" : c.cars == 2 ? "all" : "player and racers",
                 c.width, c.kappa, c.kappaX, c.tau, c.adapt ? ", trimmed to each tyre" : "");
    return c;
}

const Cfg& cfg() { static const Cfg c = load(); return c; }

std::mutex gMu;

// --- which cars --------------------------------------------------------------------------
// The racing brains (0x42D6A0 is a brain's step, [esp+4] the brain): mode at [brain+0x259C]
// (1 suspended, 2 AI_race, 3 AI_spline, 4 follow, 6 traffic, 7 go to a point, 8 the grid), its
// car at [[brain+0x2310+16*[brain+0x2424]+0xC]+0x124]. A car is a racer from its brain's first racing mode until it goes back
// to the traffic.
struct BrainSeen { uint32_t car = 0; int mode = -1; };
std::unordered_map<uint32_t, BrainSeen> gBrains;
std::unordered_map<uint32_t, bool> gRacer;     // car -> racing
std::vector<uint32_t> gSeenCars;               // cars whose wheels were stepped (for the brain scan)

bool inHeap(uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= x86::space().heapNext; }

// --- per wheel ---------------------------------------------------------------------------
struct Ring {
    int n = 0;
    float phase = 0;                       // rad, node 0's angle from the bottom
    std::vector<float> yl, yx;             // carcass displacement, lateral / along the tread
    std::vector<float> bl, bx;             // block shear
    std::vector<float> bl0, bx0;           // last step's block shear (for the damping)
    std::vector<unsigned char> in;         // in the patch last step
    std::vector<float> radial;             // flattening, for the renderer
    float bottom = 0;
    // calibration
    float muP = 1.f, muS = 0.8f, cGame = 0.f, probeT = 1e9f, probeFz = 0.f;
    float gain = 1.f;
    float sliding = 0, slipV = 0;          // last step: share of the patch sliding, slip speed
    float r = 0, delta = 0;                // last step: radius, deflection
    float temp = -1000.f;                  // tread temperature, deg C
    float hub[3] = {0, 0, 0}; uint64_t hubStep = 0;
    float bins[kVisualBins][2] = {};
    uint64_t steps = 0;
};
std::unordered_map<uint32_t, Ring> gRings;

// tridiagonal d_i u_i - c (u_{i-1} + u_{i+1}) = f_i with u = 0 past both ends (the carcass's
// response dies out a few decay lengths sqrt(T / kappa) from the patch, so only a window round it
// is solved). Thomas; n <= kMaxWin.
constexpr int kMaxWin = 128;
void solveWindow(int n, const float* d, float c, const float* f, float* u) {
    double cp[kMaxWin], dp[kMaxWin];
    double beta = d[0];
    dp[0] = f[0] / beta;
    for (int i = 1; i < n; ++i) {
        cp[i] = -c / beta;
        beta = d[i] + c * cp[i];
        dp[i] = (f[i] + c * dp[i - 1]) / beta;
    }
    u[n - 1] = (float)dp[n - 1];
    for (int i = n - 2; i >= 0; --i) u[i] = (float)(dp[i] - cp[i + 1] * u[i + 1]);
}

}  // namespace

bool isSetting(const std::string& key) { Cfg c; return apply(c, key, "0"); }
bool enabled() { return cfg().on; }

bool forCar(uint32_t car) {
    const Cfg& c = cfg();
    if (!c.on || !car) return false;
    if (c.log) {
        static std::unordered_map<uint32_t, int> seen;
        std::lock_guard<std::mutex> lk(gMu);
        if (seen.size() < 40 && !seen.count(car)) {
            seen[car] = 1;
            gSeenCars.push_back(car);
            std::fprintf(stderr, "[nodebeam] car %08x first seen (player %08x, racer %d)\n", car, steer::playerCar(),
                         gRacer.count(car) ? (int)gRacer[car] : -1);
        }
    }
    if (c.cars == 2) return true;
    if (car == steer::playerCar()) return true;
    if (c.cars == 0) return false;
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gRacer.find(car);
    return it != gRacer.end() && it->second;
}

void calibrate(uint32_t wheel, float muP, float muS, float cGame) {
    std::lock_guard<std::mutex> lk(gMu);
    Ring& r = gRings[wheel];
    r.muP = std::max(0.05f, muP); r.muS = std::max(0.03f, std::min(muS, r.muP)); r.cGame = cGame;
}

bool needProbe(uint32_t wheel, float fz, float dt) {
    std::lock_guard<std::mutex> lk(gMu);
    Ring& r = gRings[wheel];
    r.probeT += dt;
    if (r.probeT < 0.05f && std::fabs(fz - r.probeFz) < 0.15f * std::max(500.f, r.probeFz)) return false;
    r.probeT = 0; r.probeFz = fz;
    return true;
}

Out step(const In& in) {
    const Cfg& c = cfg();
    Out out;
    std::lock_guard<std::mutex> lk(gMu);
    Ring& R = gRings[in.wheel];
    const int n = c.nodes;
    if (R.n != n) {
        R.n = n;
        R.yl.assign(n, 0); R.yx.assign(n, 0); R.bl.assign(n, 0); R.bx.assign(n, 0);
        R.bl0.assign(n, 0); R.bx0.assign(n, 0); R.in.assign(n, 0); R.radial.assign(n, 0);
    }
    const float r = std::max(0.15f, std::min(0.6f, in.radius));
    const float dt = in.dt;
    const float ds = 2.f * kPi * r / n;
    float p = in.pressure > 0.5f ? in.pressure : 2.2f;
    // tread temperature: grip 1 - 0.00004 (T - T_opt)^2 (cold 25 deg: -14 %, 55: -4 %), floor 0.75;
    // the air inside warms with it (ideal gas from the ambient), so a hot tyre is a harder tyre
    float gripT = 1.f;
    if (c.temperature) {
        if (R.temp < -500.f) R.temp = c.tempAmb;
        const float dTo = R.temp - c.tempOpt;
        gripT = std::max(0.75f, 1.f - 0.00004f * dTo * dTo);
        p *= (R.temp + 273.f) / (c.tempAmb + 273.f);
    }
    const float fz = std::max(0.f, in.fz);
    ++R.steps;

    // the ring turns with the tread (the patch's blocks move back at the tread's speed)
    R.phase -= in.tread / r * dt;
    R.phase = std::remainder(R.phase, 2.f * kPi);

    // patch
    const float kt = in.kt > 1000.f ? in.kt : 220000.f * (0.25f + 0.75f * p / 2.2f);
    const float delta = std::min(0.4f * r, fz / kt);
    const float a = std::max(1.6f * ds, std::sqrt(std::max(0.f, 2.f * r * delta - delta * delta)));
    out.patch = 2.f * a;

    // carcass
    const float width = in.width > 0.08f && in.width < 0.6f ? in.width : c.width;
    const float T = p * 1e5f * r * width + 1500.f;                   // cord tension, N
    const float soft = 0.3f + 0.7f * p / 2.2f;                        // the sidewall stiffens with the pressure
    const float ksL = c.kappa * soft * ds, kcL = T / ds;
    const float ksX = c.kappaX * soft * ds, kcX = c.tensionX * T / ds;

    // blocks: brush slope C = 2 c_p a^2 per unit slip for the blocks alone; start there, trimmed
    float cp = R.cGame > 0.f ? R.cGame / (2.f * a * a) : 6e6f;
    cp *= R.gain * 1.6f;                                               // the carcass takes some of it
    const float kb = cp * ds;
    const float damp = c.tau / std::max(1e-4f, dt);

    // the window: the node nearest the bottom, the patch's nodes either side, and two and a half carcass decay
    // lengths beyond (outside it the carcass is at rest and nothing touches the road)
    const float decay = std::sqrt(T / (c.kappa * soft));
    int half = (int)std::ceil(a / ds) + (int)std::ceil(2.5f * decay / ds) + 1;
    half = std::min(half, std::min(n / 2 - 1, (kMaxWin - 1) / 2));
    const int win = 2 * half + 1;
    const int i0 = ((int)std::lround(-R.phase / (2.f * kPi) * n) % n + n) % n;
    int idx[kMaxWin];
    float q[kMaxWin], sx[kMaxWin], pl[kMaxWin], px[kMaxWin], dL[kMaxWin], dX[kMaxWin], fL[kMaxWin], fX[kMaxWin], uL[kMaxWin], uX[kMaxWin];
    unsigned char inNow[kMaxWin], slide[kMaxWin];
    float qsum = 0;
    // every node outside the window: carcass at rest, out of the patch
    {
        static thread_local std::vector<unsigned char> mark;
        mark.assign(n, 0);
        for (int j = 0; j < win; ++j) { idx[j] = ((i0 - half + j) % n + n) % n; mark[idx[j]] = 1; }
        for (int i = 0; i < n; ++i)
            if (!mark[i]) { R.yl[i] = R.yx[i] = R.bl[i] = R.bx[i] = R.bl0[i] = R.bx0[i] = 0; R.in[i] = 0; R.radial[i] = 0; }
    }
    for (int j = 0; j < win; ++j) {
        const int i = idx[j];
        const float beta = std::remainder(R.phase + 2.f * kPi * i / n, 2.f * kPi);
        const float si = r * std::sin(beta);
        sx[j] = si; q[j] = 0; inNow[j] = 0; slide[j] = 0;
        if (std::cos(beta) > 0.f && std::fabs(si) < a) {
            const float x = si / a;
            q[j] = 1.f - x * x;
            qsum += q[j];
            inNow[j] = 1;
        }
        // flattening for the renderer: the node cannot go below the road (r - delta from the hub)
        R.radial[i] = std::cos(beta) > 0.f ? std::min(0.f, (r - delta) / std::max(0.05f, std::cos(beta)) - r) : 0.f;
    }
    if (qsum > 0) for (int j = 0; j < win; ++j) q[j] *= fz / qsum;
    R.bottom = -R.phase;

    // friction: the peak while holding and up to the car's own peak slip (~0.12 of the speed),
    // falling past it to the sliding value by S ~ 1, the same shape as the car's own curve
    const float slipV = std::sqrt(in.vLat * in.vLat + in.vLon * in.vLon);
    const float vref = std::max(0.5f, in.vRoll);
    const float over = std::max(0.f, slipV - c.peakSlip * vref);
    const float muK = (R.muS + (R.muP - R.muS) * std::exp(-over / (c.slideFall * vref + 0.5f))) * in.muScale * gripT;
    const float muH = R.muP * in.muScale * gripT;

    // predicted block shear before the carcass moves: last shear + slip * dt (new blocks start at 0);
    // the carcass's own give is added by the solve (b = pred + u)
    for (int j = 0; j < win; ++j) {
        const int i = idx[j];
        pl[j] = px[j] = 0;
        if (!inNow[j]) { R.bl[i] = R.bx[i] = R.bl0[i] = R.bx0[i] = 0; continue; }
        if (!R.in[i]) { R.bl[i] = R.bx[i] = R.bl0[i] = R.bx0[i] = 0; }
        pl[j] = R.bl[i] + in.vLat * dt - R.yl[i];
        px[j] = R.bx[i] + in.vLon * dt - R.yx[i];
    }
    // force of a sticking block on its node: k_b ((1 + damp) b - damp b0), b = pred + u
    // -> carcass: K u = -k_eff (pred + u) + k_b damp b0  =>  (K + k_eff) u = -k_eff pred + k_b damp b0
    const float kEff = kb * (1.f + damp);
    for (int it = 0; it < 3; ++it) {
        for (int j = 0; j < win; ++j) {
            const int i = idx[j];
            dL[j] = ksL + 2.f * kcL; dX[j] = ksX + 2.f * kcX; fL[j] = fX[j] = 0;
            if (!inNow[j]) continue;
            if (!slide[j]) {
                dL[j] += kEff; dX[j] += kEff;
                fL[j] = -kEff * pl[j] + kb * damp * R.bl0[i];
                fX[j] = -kEff * px[j] + kb * damp * R.bx0[i];
            } else {
                // sliding: the friction force, along the block's shear
                const float m = std::sqrt(pl[j] * pl[j] + px[j] * px[j]);
                if (m > 1e-9f) { fL[j] = -muK * q[j] * pl[j] / m; fX[j] = -muK * q[j] * px[j] / m; }
            }
        }
        solveWindow(win, dL, kcL, fL, uL);
        solveWindow(win, dX, kcX, fX, uX);
        bool changed = false;
        for (int j = 0; j < win; ++j) {
            if (!inNow[j] || slide[j]) continue;
            const int i = idx[j];
            const float bl = pl[j] + uL[j], bx = px[j] + uX[j];
            const float fl = kb * ((1.f + damp) * bl - damp * R.bl0[i]), fx = kb * ((1.f + damp) * bx - damp * R.bx0[i]);
            if (fl * fl + fx * fx > muH * muH * q[j] * q[j]) { slide[j] = 1; changed = true; }
        }
        if (!changed) break;
    }

    // the result: the blocks' shear, the forces on the road, the carcass
    float FL = 0, FX = 0, MZ = 0;
    int nin = 0, nsl = 0;
    for (int j = 0; j < win; ++j) {
        const int i = idx[j];
        R.yl[i] = uL[j]; R.yx[i] = uX[j];
        R.in[i] = inNow[j];
        if (!inNow[j]) continue;
        ++nin; nsl += slide[j];
        float bl = pl[j] + uL[j], bx = px[j] + uX[j];
        float fl, fx;
        if (slide[j]) {
            // the block sits at the shear the sliding friction holds
            const float m = std::sqrt(bl * bl + bx * bx);
            const float lim = muK * q[j] / std::max(1.f, kb);
            if (m > lim && m > 1e-9f) { bl *= lim / m; bx *= lim / m; }
            const float mf = std::sqrt(bl * bl + bx * bx);
            fl = mf > 1e-9f ? muK * q[j] * bl / mf : 0.f;
            fx = mf > 1e-9f ? muK * q[j] * bx / mf : 0.f;
            out.slideWork += muK * q[j] * slipV * dt;
        } else {
            fl = kb * ((1.f + damp) * bl - damp * R.bl0[i]);
            fx = kb * ((1.f + damp) * bx - damp * R.bx0[i]);
        }
        R.bl0[i] = bl; R.bx0[i] = bx;
        R.bl[i] = bl; R.bx[i] = bx;
        FL += fl; FX += fx;
        MZ -= fl * sx[j];      // the blocks move toward -s, so force behind the centre (s < 0) is a positive trail
    }
    out.sliding = nin ? (float)nsl / nin : 0.f;
    R.sliding = out.sliding; R.slipV = slipV;
    // the tread's heat: half the sliding work and the rolling hysteresis (1.2 % of the load times
    // the speed) in, the air carrying it away (15 + 4 W/K per m/s), 4.5 kJ/K of tread
    if (c.temperature) {
        const float heatIn = 0.5f * out.slideWork / std::max(1e-4f, dt) + 0.012f * fz * in.vRoll;
        const float cool = (15.f + 4.f * in.vRoll) * (R.temp - c.tempAmb);
        R.temp += (heatIn - cool) * dt / 4500.f;
        R.temp = std::max(c.tempAmb - 5.f, std::min(250.f, R.temp));
        out.temp = R.temp;
    }
    // for the renderer: the carcass's displacement by the angle from the road (ground-fixed bins)
    if (c.visual) {
        float sum[kVisualBins][2] = {}; int cnt[kVisualBins] = {};
        for (int j = 0; j < win; ++j) {
            const int i = idx[j];
            const float beta = std::remainder(R.phase + 2.f * kPi * i / n, 2.f * kPi);   // 0 at the road
            int b = (int)std::floor((beta / (2.f * kPi) + 0.5f) * kVisualBins);
            b = (b % kVisualBins + kVisualBins) % kVisualBins;
            sum[b][0] += R.yl[i]; sum[b][1] += R.yx[i]; ++cnt[b];
        }
        for (int b = 0; b < kVisualBins; ++b) {
            R.bins[b][0] = cnt[b] ? sum[b][0] / cnt[b] : 0.f;
            R.bins[b][1] = cnt[b] ? sum[b][1] / cnt[b] : 0.f;
        }
        R.r = r; R.delta = delta;
    }

    // trim the blocks so the tyre's slope at small slip is the car's own (only rolling, small slip)
    if (c.adapt && R.cGame > 0.f && in.vRoll > 5.f) {
        const float S = slipV / in.vRoll;
        const float F = std::sqrt(FL * FL + FX * FX);
        if (S > 0.004f && S < 0.03f && F < 0.5f * R.muP * fz) {
            const float ratio = R.cGame * S / std::max(1.f, F);
            R.gain *= std::pow(std::max(0.5f, std::min(2.f, ratio)), 0.002f);
            R.gain = std::max(0.3f, std::min(5.f, R.gain));
        }
    }

    out.fLat = FL; out.fLon = FX; out.mz = MZ; out.ok = true;

    if (c.log) {
        static double since = 0;
        static int first = 0;
        since += dt * 0.25;
        if (since > 1.0 || (first < 8 && fz > 100.f)) {
            since = 0; ++first;
            std::fprintf(stderr, "[nodebeam] car %08x wheel %08x: Fz %.0f patch %.0f mm (%d nodes, %d sliding) "
                                 "slip %.2f/%.2f m/s at %.1f -> Fy %.0f Fx %.0f Mz %.0f (trail %.0f mm) mu %.2f/%.2f C %.0f trim %.2f, %.0f deg C\n",
                         in.car, in.wheel, fz, 2000.f * a, nin, nsl, in.vLat, in.vLon, in.vRoll, FL, FX, MZ,
                         std::fabs(FL) > 50.f ? 1000.f * MZ / FL : 0.f, R.muP, R.muS, R.cGame, R.gain, R.temp);
        }
    }
    return out;
}

bool shape(uint32_t wheel, Shape& o) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gRings.find(wheel);
    if (it == gRings.end() || it->second.n == 0) return false;
    const Ring& R = it->second;
    o.nodes = R.n; o.phase = R.phase; o.bottom = R.bottom;
    o.radial = R.radial; o.lateral = R.yl; o.circ = R.yx;
    return true;
}

bool visualsOn() { return cfg().on && cfg().visual; }

void setHub(uint32_t wheel, const float hub[3]) {
    std::lock_guard<std::mutex> lk(gMu);
    Ring& R = gRings[wheel];
    std::memcpy(R.hub, hub, sizeof R.hub);
    R.hubStep = R.steps;
}

bool nearestHub(const float pos[3], float& dist, float hub[3]) {
    std::lock_guard<std::mutex> lk(gMu);
    float best = 1e30f; bool any = false;
    for (const auto& kv : gRings) {
        const Ring& R = kv.second;
        if (!R.r || R.hubStep == 0 || R.hubStep + 4 < R.steps) continue;
        const float dx = R.hub[0] - pos[0], dy = R.hub[1] - pos[1], dz = R.hub[2] - pos[2];
        const float d = dx * dx + dy * dy + dz * dz;
        if (d < best) { best = d; std::memcpy(hub, R.hub, 12); any = true; }
    }
    dist = std::sqrt(best);
    return any;
}

bool visualNear(const float pos[3], float tol, Visual& out) {
    const Cfg& c = cfg();
    std::lock_guard<std::mutex> lk(gMu);
    const Ring* best = nullptr;
    float bestD = tol * tol;
    for (const auto& kv : gRings) {
        const Ring& R = kv.second;
        if (!R.r || R.hubStep + 4 < R.steps || R.hubStep == 0) continue;   // a hub set with this ring's latest steps
        const float dx = R.hub[0] - pos[0], dy = R.hub[1] - pos[1], dz = R.hub[2] - pos[2];
        const float d = dx * dx + dy * dy + dz * dz;
        if (d < bestD) { bestD = d; best = &R; }
    }
    if (!best) return false;
    out.r = best->r; out.delta = best->delta; out.scale = c.visualScale; out.bulge = c.bulge;
    std::memcpy(out.bins, best->bins, sizeof out.bins);
    std::memcpy(out.hub, best->hub, sizeof out.hub);
    return true;
}

}  // namespace nodebeam

// 0x42D6A0, a brain's step ([esp+4] = the brain): note which car each brain drives and whether it races
void h_brainStep(x86::M& m) {
    using namespace nodebeam;
    const uint32_t brain = m.r32(m.esp + 4);
    if (cfg().log) {
        static int told = 0;
        if (told++ < 6)
            std::fprintf(stderr, "[nodebeam] brain step: %08x, mode %d\n", brain, inHeap(brain, 0x2800) ? (int)m.r32(brain + 0x259Cu) : -1);
    }
    if (cfg().on && inHeap(brain, 0x2800)) {
        const int mode = (int)m.r32(brain + 0x259Cu);
        // its car: the controllable it was given ("controllable <id>"), entry [brain+0x2424] of the
        // brain's object list at +0x2310 (16 bytes each, count +0x230C), object at entry+0xC, the
        // car at object+0x124 (found by scanning a quick race's brain for its car)
        uint32_t ix = m.r32(brain + 0x2424u);
        if (ix >= m.r32(brain + 0x230Cu) || ix > 64) ix = 0;
        const uint32_t obj = m.r32(brain + 0x2310u + 16u * ix + 0xCu);
        const uint32_t car = inHeap(obj, 0x200) ? m.r32(obj + 0x124u) : 0u;
        if (inHeap(car, 0x2000) && inHeap(m.r32(car + 0x1FBCu), 0x100) && inHeap(m.r32(car + 0x13E4u), 0x2B4)) {
            std::lock_guard<std::mutex> lk(gMu);
            BrainSeen& b = gBrains[brain];
            if (b.car != car || b.mode != mode) {
                const bool racing = mode == 2 || mode == 3 || mode == 8;
                bool& r = gRacer[car];
                if (racing) r = true;
                else if (mode == 6) r = false;
                if (cfg().log) {
                    static int told = 0;
                    if (told++ < 40)
                        std::fprintf(stderr, "[nodebeam] brain %08x drives car %08x, mode %d -> %s\n", brain, car, mode,
                                     r ? "node-beam tyres" : "the game's tyres");
                }
                b.car = car; b.mode = mode;
            }
        }
    }
    x86::translated(0x42D6A0u)(m);
}

}  // namespace slrr
