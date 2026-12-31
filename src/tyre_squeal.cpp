// SLRR 3.0 - tyre squeal made from the node-beam tyre (src/tyre_squeal.h).
//
// Per wheel:
//   loudness  L = 0.09 v P / (P + P0)     P = sliding power (W), P0 = 8 kW, v = the volume setting
//   tonal     t = 1 - |sliding - 0.45| / 0.45, clipped to 0..1 (part of the patch sliding: stick-slip)
//   pitch     f0 = 600 Hz + 14 Hz per m/s of rolling speed, less as the patch slides more and the
//               load grows; 500..1500 Hz, wandering a few per cent (blocks do not slip in step)
//   tone      sin(f0) + 0.45 sin(2 f0) + 0.2 sin(3 f0), amplitude-modulated at the rate the blocks
//               pass (rolling speed / 3 cm, folded below 40 Hz)
//   scrub     white noise through a band-pass at 1.8 kHz (Q 0.9), for the part that is not tonal
// Each target is followed over ~25 ms so the sound has no clicks. Left wheels lean left, right
// wheels right.
#include "tyre_squeal.h"

#include "x86host.h"

#include <algorithm>
#include <atomic>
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

namespace slrr {
namespace squeal {
namespace {

constexpr float kTwoPi = 6.2831853f;

struct Cfg { bool on = true; float volume = 1.f; bool replace = true; };

Cfg load() {
    Cfg c;
    std::ifstream f(x86::gameRoot() + "/physics.cfg");
    std::string line;
    while (std::getline(f, line)) {
        if (const size_t h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream ss(line);
        std::string k, v;
        if (!(ss >> k >> v)) continue;
        const bool fl = v == "1" || v == "on" || v == "yes" || v == "true";
        if (k == "tyre_squeal") c.on = fl;
        else if (k == "tyre_squeal_volume") c.volume = std::max(0.f, std::min(3.f, (float)std::atof(v.c_str())));
        else if (k == "tyre_squeal_replace") c.replace = fl;
    }
    return c;
}
const Cfg& cfg() { static const Cfg c = load(); return c; }

struct Target { float power = 0, sliding = 0, slipV = 0, vRoll = 0, fz = 0, side = 0; double at = 0; };
struct Voice {
    float amp = 0, tonal = 0, f0 = 800, pan = 0;
    double ph1 = 0, ph2 = 0, ph3 = 0, phAm = 0;
    float wander = 0;
    float b1 = 0, b2 = 0;            // band-pass state
    uint32_t rnd = 0x12345678u;
};
std::mutex gMu;
std::unordered_map<uint32_t, Target> gTarget;
std::unordered_map<uint32_t, Voice> gVoice;
std::atomic<double> gClock{0};       // seconds of physics, for stale wheels

// the game's skid sounds' first samples
std::vector<std::vector<unsigned char>> gSkids;
void loadSkids() {
    static bool done = false;
    if (done) return;
    done = true;
    for (const char* n : {"skid.wav", "skid_ok.wav", "skid_sand.wav", "Slip.wav", "Slip3.wav"}) {
        std::ifstream f(x86::gameRoot() + "/sound/wav/surface/" + n, std::ios::binary);
        std::vector<unsigned char> d((std::istreambuf_iterator<char>(f)), {});
        // RIFF: find the data chunk
        size_t p = 12;
        while (p + 8 <= d.size()) {
            uint32_t len; std::memcpy(&len, &d[p + 4], 4);
            if (!std::memcmp(&d[p], "data", 4)) {
                const size_t take = std::min<size_t>(256, std::min<size_t>(len, d.size() - p - 8));
                if (take >= 64) gSkids.emplace_back(d.begin() + p + 8, d.begin() + p + 8 + take);
                break;
            }
            p += 8 + len + (len & 1);
        }
    }
    std::fprintf(stderr, "[squeal] %zu of the game's skid sounds known (sound/wav/surface)\n", gSkids.size());
}

float noise(uint32_t& s) { s = s * 1664525u + 1013904223u; return (float)((int32_t)s) / 2147483648.f; }

}  // namespace

bool replaceEngineSkid() { return cfg().on && cfg().replace; }

bool isEngineSkid(const unsigned char* pcm, unsigned bytes) {
    loadSkids();
    for (const auto& s : gSkids) {
        if (bytes < s.size()) continue;
        // skip leading silence in both (the engine may start the copy a little later)
        if (!std::memcmp(pcm, s.data(), s.size())) return true;
    }
    return false;
}

void feed(uint32_t wheel, float power, float sliding, float slipV, float vRoll, float fz, float side) {
    if (!cfg().on) return;
    std::lock_guard<std::mutex> lk(gMu);
    Target& t = gTarget[wheel];
    t.power = power; t.sliding = sliding; t.slipV = slipV; t.vRoll = vRoll; t.fz = fz; t.side = side;
    t.at = 1;   // fresh: fed since the last block
}

void mix(float* out, int frames, int rate) {
    const Cfg& c = cfg();
    if (!c.on || frames <= 0 || rate <= 0) return;
    std::lock_guard<std::mutex> lk(gMu);
    const float dt = 1.f / rate;
    const float follow = 1.f - std::exp(-dt / 0.025f);
    // a wheel not fed since the last block fades out
    for (auto& kv : gTarget) {
        Target& t = kv.second;
        if (t.at <= 0) { t.power = 0; t.sliding = 0; }
        t.at = 0;
    }
    // band-pass at 1.8 kHz, Q 0.9 (RBJ), its coefficients for this rate
    const float w0 = kTwoPi * 1800.f / rate, alpha = std::sin(w0) / (2.f * 0.9f);
    const float a0 = 1.f + alpha;
    const float bb0 = alpha / a0, bb2 = -alpha / a0, aa1 = -2.f * std::cos(w0) / a0, aa2 = (1.f - alpha) / a0;
    for (auto& kv : gTarget) {
        const Target& t = kv.second;
        Voice& v = gVoice[kv.first];
        const float P0 = 8000.f;
        const float loud = c.volume * 0.09f * t.power / (t.power + P0);
        const float tonal = std::max(0.f, std::min(1.f, 1.f - std::fabs(t.sliding - 0.45f) / 0.45f));
        float f0 = 600.f + 14.f * t.vRoll;
        f0 *= 1.f - 0.25f * t.sliding;
        f0 *= std::pow(4000.f / std::max(800.f, t.fz), 0.15f);
        f0 = std::max(500.f, std::min(1500.f, f0));
        const float pan = t.side > 0 ? -0.35f : t.side < 0 ? 0.35f : 0.f;
        float amRate = t.vRoll / 0.03f;
        while (amRate > 40.f) amRate *= 0.5f;
        if (loud < 1e-5f && v.amp < 1e-5f) continue;
        for (int i = 0; i < frames; ++i) {
            v.amp += follow * (loud - v.amp);
            v.tonal += follow * (tonal - v.tonal);
            v.f0 += follow * (f0 - v.f0);
            v.pan += follow * (pan - v.pan);
            v.wander += 0.002f * (noise(v.rnd) - 0.02f * v.wander * 50.f);
            v.wander = std::max(-0.04f, std::min(0.04f, v.wander));
            const double f = v.f0 * (1.0 + v.wander);
            v.ph1 += f * dt; v.ph2 += 2 * f * dt; v.ph3 += 3 * f * dt; v.phAm += amRate * dt;
            v.ph1 -= std::floor(v.ph1); v.ph2 -= std::floor(v.ph2); v.ph3 -= std::floor(v.ph3); v.phAm -= std::floor(v.phAm);
            const float tone = (std::sin(kTwoPi * (float)v.ph1) + 0.45f * std::sin(kTwoPi * (float)v.ph2) + 0.2f * std::sin(kTwoPi * (float)v.ph3)) / 1.65f;
            const float am = 1.f + 0.3f * std::sin(kTwoPi * (float)v.phAm);
            const float x = noise(v.rnd);
            const float y = bb0 * x + v.b1;
            v.b1 = -aa1 * y + v.b2;               // transposed direct form II (b1 = 0)
            v.b2 = bb2 * x - aa2 * y;
            const float s = v.amp * (v.tonal * tone * am + (1.f - v.tonal) * 1.6f * y + 0.15f * y);
            out[2 * i] += s * (1.f - v.pan);
            out[2 * i + 1] += s * (1.f + v.pan);
        }
    }
    gClock = gClock.load() + frames * (double)dt;
}

}  // namespace squeal
}  // namespace slrr
