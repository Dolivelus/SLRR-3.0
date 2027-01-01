// SLRR 3.0 - tyre squeal driven by the node-beam tyre (src/tyre_squeal.h).
//
// The game's own recordings (sound/wav/surface: skid.wav for the squeal, Slip.wav for a full
// slide's scrub), played per wheel of the player's car and driven by the tyre, not by the game's
// slip number:
//   loudness  L = v ((P - 2.5 kW) / 22.5 kW)^0.8, clipped 0..1   P = power the sliding blocks
//               turn into heat (friction x sliding speed): silent while the tyre only grips
//   scrub     share ((sliding - 0.7) / 0.3) x ((v_slip - 3) / 5 m/s), each clipped 0..1: the
//               whole patch sliding fast scrubs; part of it sliding squeals
//   pitch     0.92 + 0.12 min(1, v_slip / 10 m/s) (the recording's own pitch, barely moved)
// Each target is followed over 40 ms. Left wheels lean left, right wheels right.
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
struct Voice { float amp = 0, scrub = 0, pitch = 1, pan = 0; double pos1 = 0, pos2 = 0; };
std::mutex gMu;
std::unordered_map<uint32_t, Target> gTarget;
std::unordered_map<uint32_t, Voice> gVoice;

// a recording, mono, at its own rate
struct Clip { std::vector<float> s; int rate = 22050; };
Clip gSquealClip, gScrubClip;

// the game's skid sounds' first samples (to leave the game's own loop out)
std::vector<std::vector<unsigned char>> gSkids;

bool readWav(const std::string& path, Clip* clip, std::vector<unsigned char>* head) {
    std::ifstream f(path, std::ios::binary);
    std::vector<unsigned char> d((std::istreambuf_iterator<char>(f)), {});
    if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4)) return false;
    int ch = 1, rate = 22050, bits = 16;
    size_t p = 12;
    while (p + 8 <= d.size()) {
        uint32_t len; std::memcpy(&len, &d[p + 4], 4);
        if (!std::memcmp(&d[p], "fmt ", 4) && p + 24 <= d.size()) {
            uint16_t c16, b16; uint32_t r32;
            std::memcpy(&c16, &d[p + 10], 2); std::memcpy(&r32, &d[p + 12], 4); std::memcpy(&b16, &d[p + 22], 2);
            ch = std::max(1, (int)c16); rate = (int)r32; bits = b16;
        } else if (!std::memcmp(&d[p], "data", 4)) {
            const size_t n = std::min<size_t>(len, d.size() - p - 8);
            const unsigned char* q = &d[p + 8];
            if (head) {
                const size_t take = std::min<size_t>(256, n);
                if (take >= 64) head->assign(q, q + take);
            }
            if (clip) {
                const int bps = bits / 8;
                if (bps != 1 && bps != 2) return false;
                const size_t frames = n / (size_t)(bps * ch);
                clip->s.resize(frames); clip->rate = rate > 0 ? rate : 22050;
                for (size_t i = 0; i < frames; ++i) {
                    float acc = 0;
                    for (int k = 0; k < ch; ++k) {
                        const unsigned char* x = q + (i * ch + k) * bps;
                        acc += bps == 2 ? (float)(int16_t)(x[0] | x[1] << 8) / 32768.f : ((float)x[0] - 128.f) / 128.f;
                    }
                    clip->s[i] = acc / ch;
                }
            }
            return true;
        }
        p += 8 + len + (len & 1);
    }
    return false;
}

void loadSounds() {
    static bool done = false;
    if (done) return;
    done = true;
    const std::string dir = x86::gameRoot() + "/sound/wav/surface/";
    for (const char* n : {"skid.wav", "skid_ok.wav", "skid_sand.wav", "Slip.wav", "Slip3.wav"}) {
        std::vector<unsigned char> head;
        if (readWav(dir + n, nullptr, &head) && !head.empty()) gSkids.push_back(head);
    }
    readWav(dir + "skid.wav", &gSquealClip, nullptr);
    readWav(dir + "Slip.wav", &gScrubClip, nullptr);
    std::fprintf(stderr, "[squeal] %zu of the game's skid sounds known; squeal skid.wav %zu samples at %d Hz, scrub Slip.wav %zu at %d Hz\n",
                 gSkids.size(), gSquealClip.s.size(), gSquealClip.rate, gScrubClip.s.size(), gScrubClip.rate);
}

float sampleAt(const Clip& c, double& pos, double step) {
    if (c.s.empty()) return 0.f;
    const size_t n = c.s.size();
    const size_t i = (size_t)pos % n, j = (i + 1) % n;
    const float t = (float)(pos - std::floor(pos));
    const float v = c.s[i] + (c.s[j] - c.s[i]) * t;
    pos += step;
    if (pos >= (double)n) pos -= (double)n;
    return v;
}

}  // namespace

bool replaceEngineSkid() { return cfg().on && cfg().replace; }

bool isEngineSkid(const unsigned char* pcm, unsigned bytes) {
    loadSounds();
    for (const auto& s : gSkids) {
        if (bytes < s.size()) continue;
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
    loadSounds();
    std::lock_guard<std::mutex> lk(gMu);
    const float dt = 1.f / rate;
    const float follow = 1.f - std::exp(-dt / 0.04f);
    for (auto& kv : gTarget) {
        Target& t = kv.second;
        if (t.at <= 0) { t.power = 0; t.sliding = 0; t.slipV = 0; }
        t.at = 0;
    }
    auto clip01 = [](float x) { return std::max(0.f, std::min(1.f, x)); };
    for (auto& kv : gTarget) {
        const Target& t = kv.second;
        Voice& v = gVoice[kv.first];
        const float loud = c.volume * 0.35f * std::pow(clip01((t.power - 2500.f) / 22500.f), 0.8f);
        const float scrub = clip01((t.sliding - 0.7f) / 0.3f) * clip01((t.slipV - 3.f) / 5.f);
        const float pitch = 0.92f + 0.12f * std::min(1.f, t.slipV / 10.f);
        const float pan = t.side > 0 ? -0.35f : t.side < 0 ? 0.35f : 0.f;
        if (loud < 1e-5f && v.amp < 1e-5f) continue;
        const double st1 = (double)gSquealClip.rate / rate, st2 = (double)gScrubClip.rate / rate;
        for (int i = 0; i < frames; ++i) {
            v.amp += follow * (loud - v.amp);
            v.scrub += follow * (scrub - v.scrub);
            v.pitch += follow * (pitch - v.pitch);
            v.pan += follow * (pan - v.pan);
            const float a = sampleAt(gSquealClip, v.pos1, st1 * v.pitch);
            const float b = sampleAt(gScrubClip, v.pos2, st2 * v.pitch);
            const float sgl = v.amp * ((1.f - v.scrub) * a + v.scrub * b);
            out[2 * i] += sgl * (1.f - v.pan);
            out[2 * i + 1] += sgl * (1.f + v.pan);
        }
    }
}

}  // namespace squeal
}  // namespace slrr
