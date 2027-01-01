// DirectSound for translated engine code: the engine's sound buffers, played.
//
// The engine fills DirectSound buffers in its own memory (x86com gives them
// real memory, Lock hands it out) and drives them with Play/Stop, volume,
// pan, frequency and DirectSound3D positions; music and the engine sounds
// are streamed by writing behind the play cursor GetCurrentPosition reports.
// So the play cursor here is the truth: dsMix advances it as it mixes, at
// the buffer's frequency, and the mix goes to the host's output device
// (audio.cpp, audioSetExternalSource).
#include "x86dsound.h"
#include "x86host.h"
#include "tyre_squeal.h"
#include "car_fx.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>
#include <memory>

namespace slrr {
namespace x86 {

namespace {
struct Buf {
    std::shared_ptr<std::vector<uint8_t>> mem;   // shared by duplicates
    uint32_t bytes = 0;
    uint16_t channels = 2, bits = 16, block = 4;
    uint32_t rate = 44100, freq = 44100;
    int32_t volume = 0, pan = 0;           // hundredths of a dB
    bool primary = false, is3d = false, playing = false, looping = false;
    double frame = 0;                      // play cursor, in frames
    float pos[3] = {0, 0, 0};
    float minD = 1.f, maxD = 1e9f;
    uint32_t mode = 0;                     // 0 normal, 1 head-relative, 2 3D off
    int skid = -1;                         // one of the game's skid loops (tyre_squeal), -1 not checked
};
std::mutex gMu;
std::map<uint32_t, Buf> gBufs;
float gLPos[3] = {0, 0, 0}, gLFront[3] = {0, 0, 1}, gLTop[3] = {0, 1, 0};
float gRolloff = 1.f, gDistFactor = 1.f;

float fl(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
float gainOf(int32_t mB) { return mB <= -10000 ? 0.f : std::pow(10.f, (float)mB / 2000.f); }
} // namespace

void dsCreate(uint32_t buf, uint32_t bytes, uint32_t flags, const uint8_t* wfx) {
    std::lock_guard<std::mutex> lk(gMu);
    Buf b;
    b.mem = std::make_shared<std::vector<uint8_t>>(bytes ? bytes : 64, 0);
    b.bytes = bytes;
    b.primary = (flags & 1) != 0;
    b.is3d = (flags & 0x10) != 0;
    if (wfx) {
        uint16_t ch, bits, block; uint32_t rate;
        std::memcpy(&ch, wfx + 2, 2); std::memcpy(&rate, wfx + 4, 4); std::memcpy(&block, wfx + 12, 2); std::memcpy(&bits, wfx + 14, 2);
        if (ch) b.channels = ch;
        if (rate) b.rate = b.freq = rate;
        if (bits) b.bits = bits;
        b.block = block ? block : (uint16_t)(b.channels * b.bits / 8);
    }
    gBufs[buf] = b;
}

void dsDuplicate(uint32_t dup, uint32_t orig) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gBufs.find(orig);
    if (it == gBufs.end()) return;
    Buf b = it->second;
    b.playing = false; b.frame = 0;
    gBufs[dup] = b;
}

uint8_t* dsMemory(uint32_t buf, uint32_t* bytes) {
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gBufs.find(buf);
    if (it == gBufs.end() || !it->second.mem) return nullptr;
    if (bytes) *bytes = it->second.bytes;
    return it->second.mem->data();
}

void dsRelease(uint32_t buf) {
    std::lock_guard<std::mutex> lk(gMu);
    gBufs.erase(buf);
}

bool dsMethod(M& m, uint32_t buf, bool listener, const char* mn, const uint32_t* a) {
    std::lock_guard<std::mutex> lk(gMu);
    auto is = [&](const char* n) { return !std::strcmp(mn, n); };
    if (listener) {
        if (is("SetPosition")) { gLPos[0] = fl(a[0]); gLPos[1] = fl(a[1]); gLPos[2] = fl(a[2]); }
        else if (is("SetOrientation")) { gLFront[0] = fl(a[0]); gLFront[1] = fl(a[1]); gLFront[2] = fl(a[2]); gLTop[0] = fl(a[3]); gLTop[1] = fl(a[4]); gLTop[2] = fl(a[5]); }
        else if (is("SetRolloffFactor")) gRolloff = fl(a[0]);
        else if (is("SetDistanceFactor")) gDistFactor = fl(a[0]);
        else return false;
        m.eax = 0;
        return true;
    }
    auto it = gBufs.find(buf);
    if (it == gBufs.end()) return false;
    Buf& b = it->second;
    if (is("Play")) { b.playing = true; b.looping = (a[2] & 1) != 0; }
    else if (is("Stop")) b.playing = false;
    else if (is("GetStatus")) { if (a[0]) m.w32(a[0], (b.playing ? 1u : 0u) | (b.playing && b.looping ? 4u : 0u)); }
    else if (is("GetCurrentPosition")) {
        const uint32_t frames = b.block ? b.bytes / b.block : 0;
        const uint32_t play = frames ? ((uint32_t)b.frame % frames) * b.block : 0;
        // the write cursor runs a little ahead of the play cursor, as on hardware
        const uint32_t lead = ((b.freq / 66) * b.block);
        if (a[0]) m.w32(a[0], play);
        if (a[1]) m.w32(a[1], b.bytes ? (play + lead) % b.bytes : 0);
    }
    else if (is("SetCurrentPosition")) b.frame = b.block ? (double)(a[0] / b.block) : 0;
    // out of range is refused, as DirectSound does (DSERR_INVALIDPARAM) and the setting kept: the
    // music player sets its buffer's volume from a stray value (0x646F6D20, text) every time,
    // which DirectSound turned down; taken as given it drove the music 64 dB over full scale
    else if (is("SetVolume")) { const int32_t v = (int32_t)a[0]; if (v > 0 || v < -10000) { m.eax = 0x80070057u; return true; } b.volume = v; }
    else if (is("GetVolume")) { if (a[0]) m.w32(a[0], (uint32_t)b.volume); }
    else if (is("SetPan")) { const int32_t v = (int32_t)a[0]; if (v > 10000 || v < -10000) { m.eax = 0x80070057u; return true; } b.pan = v; }
    else if (is("GetPan")) { if (a[0]) m.w32(a[0], (uint32_t)b.pan); }
    else if (is("SetFrequency")) { if (a[0] && (a[0] < 100 || a[0] > 200000)) { m.eax = 0x80070057u; return true; } b.freq = a[0] ? a[0] : b.rate; }
    else if (is("GetFrequency")) { if (a[0]) m.w32(a[0], b.freq); }
    else if (is("GetCaps")) { if (a[0]) { m.w32(a[0] + 4, 0xe0 | (b.is3d ? 0x10 : 0)); m.w32(a[0] + 8, b.bytes); } }
    // DirectSound3D buffer
    else if (is("SetMinDistance")) b.minD = fl(a[0]);
    else if (is("SetMaxDistance")) b.maxD = fl(a[0]);
    else if (is("SetMode")) b.mode = a[0];
    else if (is("SetAllParameters")) {
        // DS3DBUFFER: size, position, velocity, cone in/out angles, orientation, outside volume, min, max, mode
        const uint32_t p = a[0];
        b.pos[0] = m.rf(p + 4); b.pos[1] = m.rf(p + 8); b.pos[2] = m.rf(p + 12);
        b.minD = m.rf(p + 52); b.maxD = m.rf(p + 56); b.mode = m.r32(p + 60);
    }
    else if (is("Restore") || is("SetFormat") || is("SetVelocity") || is("SetConeAngles") || is("SetConeOrientation") || is("SetConeOutsideVolume")) {}
    else if (!std::strcmp(mn, "SetPosition")) { b.pos[0] = fl(a[0]); b.pos[1] = fl(a[1]); b.pos[2] = fl(a[2]); }
    else return false;
    m.eax = 0;
    return true;
}

void dsMix(float* out, int frames, int outRate) {
    std::lock_guard<std::mutex> lk(gMu);
    // (buffer memory is the host's: Buf::mem)
    // the listener's right, DirectSound being left-handed: top x front
    const float rx = gLTop[1] * gLFront[2] - gLTop[2] * gLFront[1];
    const float ry = gLTop[2] * gLFront[0] - gLTop[0] * gLFront[2];
    const float rz = gLTop[0] * gLFront[1] - gLTop[1] * gLFront[0];
    int playing = 0;
    for (auto& kv : gBufs) {
        Buf& b = kv.second;
        if (!b.playing || b.primary || !b.mem || !b.block || b.bytes < b.block) continue;
        // the node-beam tyre's own squeal replaces the game's skid loop (physics.cfg tyre_squeal_replace)
        if (squeal::replaceEngineSkid()) {
            if (b.skid < 0) {
                b.skid = squeal::isEngineSkid(b.mem->data(), b.bytes) ? 1 : 0;
                if (b.skid) std::fprintf(stderr, "[squeal] buffer %08x is the game's skid sound: left out\n", kv.first);
            }
            if (b.skid) continue;
        }
        const uint32_t nfr = b.bytes / b.block;
        float g = gainOf(b.volume);
        float gl = 1.f, gr = 1.f;
        if (b.pan < 0) gr = gainOf(b.pan); else if (b.pan > 0) gl = gainOf(-b.pan);
        if (b.is3d && b.mode != 2) {
            float d[3] = {b.pos[0], b.pos[1], b.pos[2]};
            if (b.mode == 0) for (int k = 0; k < 3; ++k) d[k] -= gLPos[k];
            float dist = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) * gDistFactor;
            if (dist > b.maxD) dist = b.maxD;
            if (dist > b.minD && b.minD > 0) g *= b.minD / (b.minD + gRolloff * (dist - b.minD));
            if (dist > 1e-3f) {
                const float p = (d[0] * rx + d[1] * ry + d[2] * rz) / (dist / (gDistFactor > 0 ? gDistFactor : 1.f));
                const float ang = (p * 0.5f + 0.5f) * 1.5707963f;
                gl *= std::cos(ang) * 1.41421356f; gr *= std::sin(ang) * 1.41421356f;
            }
        }
        const double step = (double)b.freq / (double)outRate;
        const uint8_t* src = b.mem->data();
        // one frame of the buffer as left and right
        auto at = [&](uint32_t f, float& l, float& r) {
            const uint8_t* q = src + (size_t)f * b.block;
            if (b.bits == 16) {
                int16_t s0; std::memcpy(&s0, q, 2);
                l = s0 / 32768.f;
                if (b.channels >= 2) { int16_t s1; std::memcpy(&s1, q + 2, 2); r = s1 / 32768.f; } else r = l;
            } else {
                l = (q[0] - 128) / 128.f;
                r = b.channels >= 2 ? (q[1] - 128) / 128.f : l;
            }
        };
        ++playing;
        for (int i = 0; i < frames; ++i) {
            if (b.frame >= nfr) {
                if (b.looping) b.frame = std::fmod(b.frame, (double)nfr);
                else { b.playing = false; b.frame = 0; break; }
            }
            // between two frames, linearly (it took the nearer one: a pitched-up engine or a sound
            // at 22 kHz played at 44.1 came out gritty, with images of every partial above it)
            const uint32_t f0 = (uint32_t)b.frame;
            const uint32_t f1 = f0 + 1 < nfr ? f0 + 1 : (b.looping ? 0 : f0);
            const float t = (float)(b.frame - f0);
            float l0, r0, l1, r1;
            at(f0, l0, r0); at(f1, l1, r1);
            const float l = l0 + (l1 - l0) * t, r = r0 + (r1 - r0) * t;
            out[2 * i] += l * g * gl;
            out[2 * i + 1] += r * g * gr;
            b.frame += step;
        }
    }
    squeal::mix(out, frames, outRate);
    fx::mix(out, frames, outRate);   // backfire, an engine blowing (src/car_fx.cpp)
    // SLRR_SOUND_STATS: the most sounds playing at once, every 5 s of sound
    static const bool stats = std::getenv("SLRR_SOUND_STATS") != nullptr;
    if (stats) {
        static int peak = 0; static long long mixed = 0;
        if (playing > peak) peak = playing;
        mixed += frames;
        if (mixed >= 5LL * outRate) { std::fprintf(stderr, "[sound] at most %d sounds at once\n", peak); peak = 0; mixed = 0; }
    }
}

} // namespace x86
} // namespace slrr
