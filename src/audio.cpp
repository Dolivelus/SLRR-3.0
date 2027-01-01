// The mixer and its output (see audio.h).
#include "audio.h"
#include "rpk.h"

#define STB_VORBIS_HEADER_ONLY
#include "third_party/stb_vorbis.c"
#define MINIMP3_IMPLEMENTATION
#include "third_party/minimp3.h"
#include "third_party/minimp3_ex.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <random>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <mmsystem.h>
#elif defined(__ANDROID__)
#include <aaudio/AAudio.h>
#endif

namespace slrr {

namespace {

constexpr int kRate = 44100;

struct Clip {
    int rate = 22050;
    int channels = 1;
    std::vector<float> data;          // interleaved, -1..1
    std::vector<int16_t> s16;         // or 16-bit (music: a song in floats is 85 MB)
    size_t frames() const {
        if (!channels) return 0;
        return (s16.empty() ? data.size() : s16.size()) / (size_t)channels;
    }
    float at(size_t k) const { return s16.empty() ? data[k] : (float)s16[k] * (1.f / 32768.f); }
};

struct Voice {
    int id = 0;
    std::shared_ptr<Clip> clip;
    double at = 0.0;                  // frames into the clip
    float volume = 1.f, pitch = 1.f;
    float gl = 0.f, gr = 0.f;         // the gains last mixed with (ramped)
    bool  loop = false, fresh = true;
    int   channel = kAudioEffects;
    bool  placed = false;
    float pos[3] = {0, 0, 0};
    float range = 0.f;
};

struct Engine {
    struct Row { EngineSample s; int voice = 0; bool load = false; float fadeIn = 0.f, fadeOut = 0.f; };
    std::vector<Row> rows;
    float exhaustMin = 0.3f;
    bool on = false;
};

struct State {
    std::mutex mu;
    std::string root;
    std::map<std::string, std::shared_ptr<Clip>> clips;
    std::vector<Voice> voices;
    int nextId = 1;
    float chan[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    float lpos[3] = {0, 0, 0}, lright[3] = {1, 0, 0};
    bool haveListener = false;
    Engine engine;
    // music: the voice playing the current track, and whether it ran out
    int musicVoice = 0;
    bool musicEnded = false;
    // output
    std::atomic<bool> run{false};
    std::thread worker;
    bool device = false;
    FILE* dump = nullptr;
    uint32_t dumpFrames = 0;
    double dumpDebt = 0.0;
};
State& st() { static State s; return s; }

// ----------------------------------------------------------------- .wav
std::shared_ptr<Clip> loadWav(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    std::vector<uint8_t> b;
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n > 12) { b.resize((size_t)n); if (std::fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); }
    std::fclose(f);
    if (b.size() < 44 || std::memcmp(b.data(), "RIFF", 4) || std::memcmp(b.data() + 8, "WAVE", 4)) return nullptr;
    auto u16 = [&](size_t o) { return (uint16_t)(b[o] | (b[o + 1] << 8)); };
    auto u32 = [&](size_t o) { return (uint32_t)(b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | ((uint32_t)b[o + 3] << 24)); };
    int fmt = 0, ch = 0, rate = 0, bits = 0;
    size_t dataOff = 0, dataLen = 0;
    for (size_t o = 12; o + 8 <= b.size(); ) {
        const uint32_t len = u32(o + 4);
        if (!std::memcmp(&b[o], "fmt ", 4) && o + 24 <= b.size()) {
            fmt = u16(o + 8); ch = u16(o + 10); rate = (int)u32(o + 12); bits = u16(o + 22);
        } else if (!std::memcmp(&b[o], "data", 4)) {
            dataOff = o + 8;
            dataLen = std::min((size_t)len, b.size() - dataOff);
            break;
        }
        o += 8 + (size_t)len + (len & 1);
    }
    if (fmt != 1 || ch < 1 || ch > 2 || rate < 4000 || (bits != 8 && bits != 16) || !dataLen) return nullptr;
    auto c = std::make_shared<Clip>();
    c->rate = rate; c->channels = ch;
    if (bits == 16) {
        const size_t ns = dataLen / 2;
        c->data.resize(ns);
        for (size_t i = 0; i < ns; i++)
            c->data[i] = (float)(int16_t)u16(dataOff + i * 2) / 32768.f;
    } else {
        c->data.resize(dataLen);
        for (size_t i = 0; i < dataLen; i++) c->data[i] = ((float)b[dataOff + i] - 128.f) / 128.f;
    }
    return c->frames() ? c : nullptr;
}

// ----------------------------------------------------------- .ogg, .mp3
// The music is whatever the player puts in Music\<set>; the original played
// it through DirectShow, so anything Windows could decode. These two cover
// what people actually have (both decoders are public domain).
std::shared_ptr<Clip> loadOgg(const std::string& path) {
    int ch = 0, rate = 0;
    short* pcm = nullptr;
    const int n = stb_vorbis_decode_filename(path.c_str(), &ch, &rate, &pcm);
    if (n <= 0 || !pcm || ch < 1) { std::free(pcm); return nullptr; }
    auto c = std::make_shared<Clip>();
    c->rate = rate;
    c->channels = ch >= 2 ? 2 : 1;
    c->s16.resize((size_t)n * (size_t)c->channels);
    for (int i = 0; i < n; i++)
        for (int k = 0; k < c->channels; k++) c->s16[(size_t)i * c->channels + k] = pcm[(size_t)i * ch + k];
    std::free(pcm);
    return c;
}
std::shared_ptr<Clip> loadMp3(const std::string& path) {
    mp3dec_t dec;
    mp3dec_file_info_t info;
    std::memset(&info, 0, sizeof info);
    if (mp3dec_load(&dec, path.c_str(), &info, nullptr, nullptr) || !info.buffer || info.samples == 0 || info.channels < 1) {
        std::free(info.buffer);
        return nullptr;
    }
    auto c = std::make_shared<Clip>();
    c->rate = info.hz;
    c->channels = info.channels >= 2 ? 2 : 1;
    const size_t frames = info.samples / (size_t)info.channels;
    c->s16.resize(frames * (size_t)c->channels);
    for (size_t i = 0; i < frames; i++)
        for (int k = 0; k < c->channels; k++) c->s16[i * c->channels + k] = info.buffer[i * info.channels + k];
    std::free(info.buffer);
    return c;
}
std::shared_ptr<Clip> loadAny(const std::string& path) {
    std::string ext = path.size() > 4 ? path.substr(path.size() - 4) : std::string();
    for (char& ch : ext) ch = (char)std::tolower((unsigned char)ch);
    if (ext == ".ogg") return loadOgg(path);
    if (ext == ".mp3") return loadMp3(path);
    return loadWav(path);
}

std::shared_ptr<Clip> clipFor(const std::string& file) {
    State& s = st();
    std::string key = file;
    for (char& c : key) { if (c == '\\') c = '/'; c = (char)std::tolower((unsigned char)c); }
    auto it = s.clips.find(key);
    if (it != s.clips.end()) return it->second;
    std::string rel = file;
    for (char& c : rel) if (c == '\\') c = '/';
    std::string path = resolveCaseInsensitive(s.root.empty() ? "." : s.root, rel);
    if (path.empty()) path = (s.root.empty() ? std::string(".") : s.root) + "/" + rel;
    std::shared_ptr<Clip> c = loadWav(path);
    if (!c) std::printf("[audio] cannot play %s\n", file.c_str());
    s.clips[key] = c;
    return c;
}

// ---------------------------------------------------------------- mixing
// Adds `frames` stereo frames to `out` (interleaved floats, already zeroed).
void mixInto(float* out, int frames) {
    State& s = st();
    for (size_t vi = 0; vi < s.voices.size(); ) {
        Voice& v = s.voices[vi];
        const Clip& c = *v.clip;
        const size_t cf = c.frames();
        float g = v.volume * s.chan[v.channel & 7];
        float pan = 0.f;
        if (v.placed && s.haveListener) {
            const float d[3] = {v.pos[0] - s.lpos[0], v.pos[1] - s.lpos[1], v.pos[2] - s.lpos[2]};
            const float dist = std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
            const float ref = v.range > 0.f ? v.range : 8.f;
            g *= dist > ref ? ref / dist : 1.f;
            if (dist > 0.01f) pan = (d[0]*s.lright[0] + d[1]*s.lright[1] + d[2]*s.lright[2]) / dist;
        }
        // Constant-power pan; a centred voice is 0.707 a side.
        const float ang = (pan * 0.5f + 0.5f) * 1.5707963f;
        const float tl = g * std::cos(ang) * 1.41421356f * 0.7071f;
        const float tr = g * std::sin(ang) * 1.41421356f * 0.7071f;
        if (v.fresh) { v.gl = tl; v.gr = tr; v.fresh = false; }
        const float dl = (tl - v.gl) / (float)frames, dr = (tr - v.gr) / (float)frames;
        const double step = (double)c.rate / kRate * (double)std::max(0.01f, v.pitch);
        bool done = false;
        for (int i = 0; i < frames; i++) {
            if (v.at >= (double)cf) {
                if (v.loop) v.at = std::fmod(v.at, (double)cf);
                else { done = true; break; }
            }
            const size_t i0 = (size_t)v.at;
            size_t i1 = i0 + 1;
            if (i1 >= cf) i1 = v.loop ? 0 : i0;
            const float fr = (float)(v.at - (double)i0);
            float a, b;
            if (c.channels == 2) {
                const float a0 = c.at(i0 * 2), b0 = c.at(i0 * 2 + 1);
                a = a0 + (c.at(i1 * 2) - a0) * fr;
                b = b0 + (c.at(i1 * 2 + 1) - b0) * fr;
            } else {
                const float a0 = c.at(i0);
                a = b = a0 + (c.at(i1) - a0) * fr;
            }
            v.gl += dl; v.gr += dr;
            out[i * 2]     += a * v.gl;
            out[i * 2 + 1] += b * v.gr;
            v.at += step;
        }
        if (done) {
            if (v.id == s.musicVoice) { s.musicVoice = 0; s.musicEnded = true; }
            s.voices[vi] = s.voices.back(); s.voices.pop_back();
        }
        else vi++;
    }
}

void (*gExternal)(float* out, int frames) = nullptr;

std::atomic<bool> gPaused{false};
void render16(int16_t* dst, int frames) {
    if (gPaused.load()) { std::memset(dst, 0, (size_t)frames * 4); return; }
    static thread_local std::vector<float> acc;
    acc.assign((size_t)frames * 2, 0.f);
    {
        std::lock_guard<std::mutex> lk(st().mu);
        mixInto(acc.data(), frames);
    }
    if (gExternal) gExternal(acc.data(), frames);
    for (int i = 0; i < frames * 2; i++) {
        // A soft knee instead of a hard clip when a lot is playing at once.
        float x = acc[(size_t)i];
        if (x > 0.8f) x = 0.8f + 0.2f * std::tanh((x - 0.8f) / 0.2f);
        else if (x < -0.8f) x = -0.8f + 0.2f * std::tanh((x + 0.8f) / 0.2f);
        dst[i] = (int16_t)std::lrintf(x * 32767.f);
    }
}

Voice* findVoice(int id) {
    for (Voice& v : st().voices) if (v.id == id) return &v;
    return nullptr;
}

#if defined(_WIN32)
constexpr int kBuffers = 4, kBufFrames = 1024;
void deviceThread() {
    WAVEFORMATEX wf;
    std::memset(&wf, 0, sizeof wf);
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = kRate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = kRate * 4;
    HWAVEOUT dev = nullptr;
    if (waveOutOpen(&dev, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        std::printf("[audio] no output device (waveOutOpen failed)\n");
        st().device = false;
        return;
    }
    // the test runner's games are silent: they run while someone works at the PC (SLRR_MUTE=1 / 0 decides otherwise)
    const char* mu = std::getenv("SLRR_MUTE");
    const bool mute = mu ? *mu != '0' : std::getenv("SLRR_FRAME_MS") && std::getenv("SLRR_WRITE_ROOT");
    static int16_t pcm[kBuffers][kBufFrames * 2];
    WAVEHDR hdr[kBuffers];
    std::memset(hdr, 0, sizeof hdr);
    for (int i = 0; i < kBuffers; i++) {
        hdr[i].lpData = (LPSTR)pcm[i];
        hdr[i].dwBufferLength = sizeof pcm[i];
        waveOutPrepareHeader(dev, &hdr[i], sizeof(WAVEHDR));
        hdr[i].dwFlags |= WHDR_DONE;
    }
    while (st().run.load()) {
        bool fed = false;
        for (int i = 0; i < kBuffers; i++)
            if (hdr[i].dwFlags & WHDR_DONE) {
                render16(pcm[i], kBufFrames);
                if (mute) std::memset(pcm[i], 0, sizeof pcm[i]);
                hdr[i].dwFlags &= ~WHDR_DONE;
                waveOutWrite(dev, &hdr[i], sizeof(WAVEHDR));
                fed = true;
            }
        if (!fed) Sleep(4);
    }
    waveOutReset(dev);
    for (int i = 0; i < kBuffers; i++) waveOutUnprepareHeader(dev, &hdr[i], sizeof(WAVEHDR));
    waveOutClose(dev);
}
#elif defined(__ANDROID__)
// Android: an AAudio output stream, 16-bit stereo, written to from this thread with blocking
// writes (the same shape as the waveOut thread: the mixer fills a buffer, the device takes it).
constexpr int kBufFrames = 512;
void deviceThread() {
    AAudioStreamBuilder* b = nullptr;
    AAudioStream* as = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) { st().device = false; return; }
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, kRate);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &as);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK || !as) {
        std::printf("[audio] no output device (AAudio: %s)\n", AAudio_convertResultToText(r));
        st().device = false;
        return;
    }
    // the device may not take 44.1 kHz as asked; it resamples when it says it does
    if (AAudioStream_getSampleRate(as) != kRate)
        std::printf("[audio] the device runs at %d Hz (asked for %d)\n", AAudioStream_getSampleRate(as), kRate);
    AAudioStream_setBufferSizeInFrames(as, kBufFrames * 4);
    AAudioStream_requestStart(as);
    static int16_t pcm[kBufFrames * 2];
    while (st().run.load()) {
        render16(pcm, kBufFrames);
        const aaudio_result_t w = AAudioStream_write(as, pcm, kBufFrames, 200 * 1000 * 1000LL);
        if (w < 0) {   // the device went away (headphones, a call): open it again
            AAudioStream_requestStop(as); AAudioStream_close(as); as = nullptr;
            AAudioStreamBuilder* b2 = nullptr;
            if (AAudio_createStreamBuilder(&b2) != AAUDIO_OK) break;
            AAudioStreamBuilder_setFormat(b2, AAUDIO_FORMAT_PCM_I16);
            AAudioStreamBuilder_setChannelCount(b2, 2);
            AAudioStreamBuilder_setSampleRate(b2, kRate);
            const aaudio_result_t r2 = AAudioStreamBuilder_openStream(b2, &as);
            AAudioStreamBuilder_delete(b2);
            if (r2 != AAUDIO_OK || !as) { as = nullptr; break; }
            AAudioStream_requestStart(as);
        }
    }
    if (as) { AAudioStream_requestStop(as); AAudioStream_close(as); }
}
#endif

void writeWavHeader(FILE* f, uint32_t frames) {
    const uint32_t bytes = frames * 4;
    uint8_t h[44];
    auto p32 = [&](int o, uint32_t v) { h[o] = v & 255; h[o+1] = (v >> 8) & 255; h[o+2] = (v >> 16) & 255; h[o+3] = (v >> 24) & 255; };
    auto p16 = [&](int o, uint16_t v) { h[o] = v & 255; h[o+1] = (v >> 8) & 255; };
    std::memcpy(h, "RIFF", 4); p32(4, 36 + bytes); std::memcpy(h + 8, "WAVEfmt ", 8);
    p32(16, 16); p16(20, 1); p16(22, 2); p32(24, kRate); p32(28, kRate * 4); p16(32, 4); p16(34, 16);
    std::memcpy(h + 36, "data", 4); p32(40, bytes);
    std::fseek(f, 0, SEEK_SET);
    std::fwrite(h, 1, 44, f);
}

} // namespace

// ------------------------------------------------- any of them, as WAV16
int audioKind(const uint8_t* h, size_t n) {
    if (n >= 12 && !std::memcmp(h, "RIFF", 4) && !std::memcmp(h + 8, "WAVE", 4)) return 1;
    if (n >= 4 && !std::memcmp(h, "OggS", 4)) return 2;
    if (n >= 3 && !std::memcmp(h, "ID3", 3)) return 3;
    if (n >= 2 && h[0] == 0xFF && (h[1] & 0xE0) == 0xE0 && (h[1] & 0x06)) return 3;   // an MPEG audio frame
    return 0;
}
namespace {
bool writeWav16(const std::string& out, const std::vector<int16_t>& pcm, int rate, int ch) {
    FILE* f = std::fopen(out.c_str(), "wb");
    if (!f) return false;
    const uint32_t data = (uint32_t)(pcm.size() * 2);
    uint8_t h[44] = {'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,0,0,0,0,0,0,0,0,0,0,0,0,16,0,'d','a','t','a'};
    auto put32 = [&](int o, uint32_t v) { h[o] = (uint8_t)v; h[o + 1] = (uint8_t)(v >> 8); h[o + 2] = (uint8_t)(v >> 16); h[o + 3] = (uint8_t)(v >> 24); };
    put32(4, 36 + data);
    h[22] = (uint8_t)ch;
    put32(24, (uint32_t)rate);
    put32(28, (uint32_t)rate * ch * 2);
    h[32] = (uint8_t)(ch * 2);
    put32(40, data);
    bool ok = std::fwrite(h, 1, 44, f) == 44 && std::fwrite(pcm.data(), 2, pcm.size(), f) == pcm.size();
    ok = std::fclose(f) == 0 && ok;
    if (!ok) std::remove(out.c_str());
    return ok;
}
// interleaved samples of `inCh` channels to mono or stereo
void toStereo(const std::vector<float>& in, int inCh, std::vector<int16_t>& out, int& outCh) {
    outCh = inCh >= 2 ? 2 : 1;
    const size_t frames = inCh > 0 ? in.size() / (size_t)inCh : 0;
    out.resize(frames * (size_t)outCh);
    for (size_t i = 0; i < frames; ++i) {
        float l = in[i * inCh], r = inCh >= 2 ? in[i * inCh + 1] : l;
        if (inCh > 2) {   // the rest folded in (centre and surrounds at -3 dB)
            for (int k = 2; k < inCh; ++k) { const float v = in[i * inCh + k] * 0.7071f; l += v; r += v; }
            l *= 0.5f; r *= 0.5f;
        }
        auto q = [](float v) { v = v > 1.f ? 1.f : v < -1.f ? -1.f : v; return (int16_t)std::lrintf(v * 32767.f); };
        out[i * outCh] = q(l);
        if (outCh == 2) out[i * outCh + 1] = q(r);
    }
}
} // namespace
bool audioToWav16(const std::string& in, const std::string& out, std::string* what) {
    auto say = [&](const char* w) { if (what) *what = w; return false; };
    FILE* f = std::fopen(in.c_str(), "rb");
    if (!f) return say("cannot be opened");
    std::vector<uint8_t> b;
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n > 0 && n < (512L << 20)) { b.resize((size_t)n); if (std::fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); }
    std::fclose(f);
    if (b.empty()) return say("empty or too big");
    const int kind = audioKind(b.data(), b.size());
    std::vector<int16_t> pcm;
    int rate = 0, ch = 0;
    if (kind == 2) {
        short* s = nullptr; int c = 0;
        const int frames = stb_vorbis_decode_memory(b.data(), (int)b.size(), &c, &rate, &s);
        if (frames <= 0 || !s || c < 1) { std::free(s); return say("OGG that does not decode"); }
        std::vector<float> fl((size_t)frames * c);
        for (size_t i = 0; i < fl.size(); ++i) fl[i] = s[i] / 32768.f;
        std::free(s);
        toStereo(fl, c, pcm, ch);
        if (what) *what = "OGG";
    } else if (kind == 3) {
        mp3dec_t dec;
        mp3dec_file_info_t info;
        std::memset(&info, 0, sizeof info);
        if (mp3dec_load_buf(&dec, b.data(), b.size(), &info, nullptr, nullptr) || !info.buffer || !info.samples || info.channels < 1) {
            std::free(info.buffer); return say("MP3 that does not decode");
        }
        rate = info.hz;
        std::vector<float> fl(info.samples);
        for (size_t i = 0; i < fl.size(); ++i) fl[i] = info.buffer[i] / 32768.f;
        std::free(info.buffer);
        toStereo(fl, info.channels, pcm, ch);
        if (what) *what = "MP3";
    } else if (kind == 1) {
        auto u16 = [&](size_t o) { return (uint32_t)(b[o] | (b[o + 1] << 8)); };
        auto u32 = [&](size_t o) { return (uint32_t)(b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | ((uint32_t)b[o + 3] << 24)); };
        uint32_t fmt = 0, tag = 0, c = 0, bits = 0, block = 0; rate = 0;
        size_t dataOff = 0, dataLen = 0;
        for (size_t o = 12; o + 8 <= b.size(); ) {
            const uint32_t len = u32(o + 4);
            if (!std::memcmp(&b[o], "fmt ", 4) && o + 24 <= b.size()) {
                fmt = tag = u16(o + 8); c = u16(o + 10); rate = (int)u32(o + 12); block = u16(o + 20); bits = u16(o + 22);
                if (fmt == 0xFFFE && len >= 40 && o + 34 <= b.size()) fmt = u16(o + 32);   // EXTENSIBLE: the sub-format's tag
            } else if (!std::memcmp(&b[o], "data", 4)) {
                dataOff = o + 8;
                dataLen = std::min((size_t)len, b.size() - dataOff);
                break;
            }
            o += 8 + (size_t)len + (len & 1);
        }
        if (!dataLen || !c || !rate || !block) return say("WAV without a format or data");
        if (tag == 1 && (bits == 8 || bits == 16) && c <= 2) return say("WAV the engine reads as it is");
        if (!(fmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) && !(fmt == 3 && (bits == 32 || bits == 64)))
            return say("WAV in a format other than PCM or float (ADPCM and the like)");
        const size_t frames = dataLen / block, bps = bits / 8;
        std::vector<float> fl(frames * c);
        for (size_t i = 0; i < frames; ++i)
            for (uint32_t k = 0; k < c; ++k) {
                const uint8_t* q = &b[dataOff + i * block + k * bps];
                float v;
                if (fmt == 3) { if (bits == 32) { float x; std::memcpy(&x, q, 4); v = x; } else { double x; std::memcpy(&x, q, 8); v = (float)x; } }
                else if (bits == 8) v = (q[0] - 128) / 128.f;
                else if (bits == 16) v = (int16_t)(q[0] | (q[1] << 8)) / 32768.f;
                else if (bits == 24) v = (float)((int32_t)((uint32_t)q[0] << 8 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 24) >> 8) / 8388608.f;
                else { int32_t x; std::memcpy(&x, q, 4); v = (float)(x / 2147483648.0); }
                fl[i * c + k] = v;
            }
        toStereo(fl, (int)c, pcm, ch);
        if (what) *what = "WAV";
    } else return say("not WAV, OGG or MP3");
    if (pcm.empty() || rate < 1000) return say("no sound in it");
    return writeWav16(out, pcm, rate, ch);
}

void audioSetExternalSource(void (*mix)(float* out, int frames)) { gExternal = mix; }
void audioSetPaused(bool paused) { gPaused = paused; }
void audioSetRoot(const std::string& root) { std::lock_guard<std::mutex> lk(st().mu); st().root = root; }

bool audioOpen(std::string* why) {
    State& s = st();
    if (s.device) return true;
#if defined(_WIN32) || defined(__ANDROID__)
    s.device = true;
    s.run = true;
    s.worker = std::thread(deviceThread);
    return true;
#else
    if (why) *why = "no audio device backend on this platform yet";
    return false;
#endif
}

void audioClose() {
    State& s = st();
    if (s.run.exchange(false) && s.worker.joinable()) s.worker.join();
    s.device = false;
    if (s.dump) {
        writeWavHeader(s.dump, s.dumpFrames);
        std::fclose(s.dump);
        s.dump = nullptr;
    }
}

bool audioActive() { return st().device || st().dump; }

bool audioDumpTo(const std::string& path) {
    State& s = st();
    s.dump = std::fopen(path.c_str(), "wb");
    if (!s.dump) return false;
    s.dumpFrames = 0;
    writeWavHeader(s.dump, 0);
    return true;
}

void audioAdvance(float seconds) {
    State& s = st();
    if (!s.dump) return;
    s.dumpDebt += (double)seconds * kRate;
    static std::vector<int16_t> pcm;
    while (s.dumpDebt >= 1.0) {
        const int n = (int)std::min(4096.0, std::floor(s.dumpDebt));
        pcm.resize((size_t)n * 2);
        render16(pcm.data(), n);
        std::fwrite(pcm.data(), 4, (size_t)n, s.dump);
        s.dumpFrames += (uint32_t)n;
        s.dumpDebt -= n;
    }
}

int audioPlay(const std::string& file, float volume, float pitch, bool loop,
              int channel, const float* pos, float range) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::shared_ptr<Clip> c = clipFor(file);
    if (!c) return 0;
    // Nobody listening: a one-shot has nowhere to play out and would only
    // pile up. Loops are kept, so they are there when a device appears.
    if (!s.device && !s.dump && !loop) return 0;
    if (s.voices.size() >= 64) return 0;
    Voice v;
    v.id = s.nextId++;
    if (s.nextId > 0x3FFFFFFF) s.nextId = 1;
    v.clip = c;
    v.volume = volume; v.pitch = pitch; v.loop = loop; v.channel = channel;
    if (pos) { v.placed = true; for (int k = 0; k < 3; k++) v.pos[k] = pos[k]; v.range = range; }
    s.voices.push_back(v);
    return v.id;
}

void audioStop(int voice) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    for (size_t i = 0; i < s.voices.size(); i++)
        if (s.voices[i].id == voice) { s.voices[i] = s.voices.back(); s.voices.pop_back(); return; }
}

void audioStopAll() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.voices.clear();
    s.engine.rows.clear();
    s.engine.on = false;
}

void audioSetVoice(int voice, float volume, float pitch) {
    std::lock_guard<std::mutex> lk(st().mu);
    if (Voice* v = findVoice(voice)) { v->volume = volume; v->pitch = pitch; }
}

void audioSetChannelVolume(int channel, float v) {
    std::lock_guard<std::mutex> lk(st().mu);
    if (channel >= 0 && channel < 8) st().chan[channel] = v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
}
float audioChannelVolume(int channel) {
    return (channel >= 0 && channel < 8) ? st().chan[channel] : 0.f;
}

void audioSetVoicePos(int voice, const float pos[3]) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    for (Voice& v : s.voices)
        if (v.id == voice) { v.placed = true; for (int k = 0; k < 3; k++) v.pos[k] = pos[k]; return; }
}

void audioSetListener(const float pos[3], const float right[3]) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    for (int k = 0; k < 3; k++) { s.lpos[k] = pos[k]; s.lright[k] = right[k]; }
    s.haveListener = true;
}

size_t audioVoices() { std::lock_guard<std::mutex> lk(st().mu); return st().voices.size(); }

// ------------------------------------------------------------ the engine
void audioEngineStart(const std::vector<EngineSample>& idle,
                      const std::vector<EngineSample>& load, float exhaustMin) {
    audioEngineStop();
    State& s = st();
    Engine e;
    e.exhaustMin = exhaustMin;
    auto add = [&](const std::vector<EngineSample>& rows, bool isLoad) {
        const size_t first = e.rows.size();
        for (const EngineSample& r : rows) {
            Engine::Row row;
            row.s = r; row.load = isLoad;
            row.voice = audioPlay(r.file, 0.f, 1.f, true, kAudioEngine);
            if (row.voice) e.rows.push_back(row);
        }
        // Neighbouring rows overlap; across the overlap one fades out as
        // the next fades in, so a sweep through the revs has no step in it.
        for (size_t i = first; i < e.rows.size(); i++) {
            if (i > first) {
                const float ov = e.rows[i - 1].s.pmax - e.rows[i].s.pmin;
                if (ov > 0.f) { e.rows[i].fadeIn = ov; e.rows[i - 1].fadeOut = ov; }
            }
        }
    };
    add(idle, false);
    add(load, true);
    e.on = !e.rows.empty();
    std::lock_guard<std::mutex> lk(s.mu);
    s.engine = e;
}

void audioEngineUpdate(float rpm, float throttle) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.engine.on) return;
    throttle = throttle < 0.f ? 0.f : (throttle > 1.f ? 1.f : throttle);
    bool anyLoad = false, anyIdle = false;
    for (const Engine::Row& r : s.engine.rows) (r.load ? anyLoad : anyIdle) = true;
    for (Engine::Row& r : s.engine.rows) {
        Voice* v = findVoice(r.voice);
        if (!v) continue;
        const EngineSample& e = r.s;
        float g = 0.f;
        if (rpm >= e.pmin && rpm <= e.pmax && e.pmax > e.pmin) {
            const float t = (rpm - e.pmin) / (e.pmax - e.pmin);
            g = e.vmin + (e.vmax - e.vmin) * t;
            if (r.fadeIn > 0.f) g *= std::min(1.f, (rpm - e.pmin) / r.fadeIn);
            if (r.fadeOut > 0.f) g *= std::min(1.f, (e.pmax - rpm) / r.fadeOut);
        }
        // Off the throttle the engine's own noise; on it, the exhaust.
        if (r.load) g *= s.engine.exhaustMin + (1.f - s.engine.exhaustMin) * throttle;
        else if (anyLoad) g *= 1.f - 0.55f * throttle;
        v->volume = g * 0.8f;
        v->pitch = e.pitch > 1.f ? std::max(0.05f, rpm / e.pitch) : 1.f;
    }
    (void)anyIdle;
}

void audioEngineStop() {
    State& s = st();
    std::vector<int> ids;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        for (const Engine::Row& r : s.engine.rows) ids.push_back(r.voice);
        s.engine.rows.clear();
        s.engine.on = false;
    }
    for (int id : ids) audioStop(id);
}

// --- the world around the car ------------------------------------------------
namespace {
struct World {
    bool on = false;
    int road = 0, skid = 0, other = 0, horn = 0;
    std::string otherFile;
    float otherRef = 1000.f;
    int lastGear = 1;
    float hitCool = 0.f;
};
World& world() { static World w; return w; }
float clamp01(float x) { return x < 0.f ? 0.f : (x > 1.f ? 1.f : x); }
} // namespace

void audioWorldStart(bool ignition) {
    World& w = world();
    audioWorldStop();
    w.on = true;
    // Surface noise and the slide: looped, silent until the car moves.
    w.road = audioPlay("sound/wav/surface/Roadnois.wav", 0.f, 1.f, true, kAudioEffects);
    w.skid = audioPlay("sound/wav/surface/Slip.wav", 0.f, 1.f, true, kAudioEffects);
    if (ignition) audioPlay("sound/wav/engine/ignition.wav", 0.7f, 1.f, false, kAudioEngine);
    w.lastGear = 1;
}

void audioWorldOtherEngine(const std::string& sample, float refRpm) {
    World& w = world();
    if (w.other) { audioStop(w.other); w.other = 0; }
    w.otherFile = sample;
    w.otherRef = refRpm > 100.f ? refRpm : 1000.f;
}

void audioWorldUpdate(const WorldCar& me, const WorldCar* other, float dt) {
    World& w = world();
    if (!w.on) return;
    w.hitCool = w.hitCool > dt ? w.hitCool - dt : 0.f;
    const float v = me.speed;
    // Rolling noise rises with speed and its pitch with it.
    if (w.road) audioSetVoice(w.road, 0.35f * clamp01(v / 35.f) * clamp01(v / 3.f),
                              0.65f + clamp01(v / 45.f) * 0.7f);
    // A slide: the slip angle past where the tyre stops gripping cleanly,
    // and only when the car is actually moving.
    if (w.skid) {
        const float s = clamp01((me.slip - 0.10f) / 0.22f) * clamp01((v - 2.f) / 6.f);
        audioSetVoice(w.skid, 0.55f * s, 0.85f + 0.25f * s);
    }
    // The gearbox.
    if (me.gear != w.lastGear) {
        if (me.gear > w.lastGear && w.lastGear >= 1)
            audioPlay("sound/wav/engine/gear_up.WAV", 0.45f, 1.f, false, kAudioEngine);
        else if (me.gear < w.lastGear && me.gear >= 1)
            audioPlay("sound/wav/engine/gear_dn.WAV", 0.45f, 1.f, false, kAudioEngine);
        w.lastGear = me.gear;
    }
    // The other car, where it is.
    if (other && !w.otherFile.empty()) {
        if (!w.other)
            w.other = audioPlay(w.otherFile, 0.f, 1.f, true, kAudioEngine, other->pos, 70.f);
        if (w.other) {
            float p = other->rpm / w.otherRef;
            p = p < 0.25f ? 0.25f : (p > 4.f ? 4.f : p);
            audioSetVoice(w.other, 0.55f, p);
            audioSetVoicePos(w.other, other->pos);
        }
    }
}

void audioWorldImpact(float dv, const float* pos) {
    World& w = world();
    if (!w.on || dv < 0.8f || w.hitCool > 0.f) return;
    w.hitCool = 0.18f;
    const float vol = clamp01(dv / 9.f) * 0.9f + 0.1f;
    static unsigned n = 0;
    n++;
    const char* f = dv > 5.f ? ((n & 1) ? "sound/wav/collision/Metal_hit_01.wav"
                                        : "sound/wav/collision/Metal_hit_02.wav")
                  : dv > 2.5f ? "sound/wav/collision/Collision.wav"
                              : "sound/wav/collision/Plastic_hit_01.WAV";
    audioPlay(f, vol, 0.9f + 0.02f * (float)(n % 10), false, kAudioEffects, pos, pos ? 60.f : 0.f);
}

void audioWorldHorn(bool on) {
    World& w = world();
    if (!w.on) return;
    if (on && !w.horn) w.horn = audioPlay("sound/wav/misc/HornLp2.WAV", 0.8f, 1.f, true, kAudioEffects);
    else if (!on && w.horn) { audioStop(w.horn); w.horn = 0; }
}

void audioWorldStop() {
    World& w = world();
    if (w.horn) audioStop(w.horn);
    w.horn = 0;
    if (w.road) audioStop(w.road);
    if (w.skid) audioStop(w.skid);
    if (w.other) audioStop(w.other);
    w.road = w.skid = w.other = 0;
    w.on = false;
}

// --- music -------------------------------------------------------------------
// Sound.changeMusicSet(n) picks a folder - Music\Garage_Shop, Roam_Ride,
// Race_Chase, Main_Menu, the four names in the exe - and the tracks in it play
// one after another on the music channel; nextTrack/prevTrack step through
// them. A track is decoded on a worker so a 5 MB mp3 does not stall a frame.
namespace {
struct Music {
    std::mutex mu;
    int set = -1;
    std::vector<std::string> files;
    int idx = 0;
    int want = -1;                         // a track to start when its decode lands
    std::shared_ptr<Clip> ready;
    int readyIdx = -1;
    bool decoding = false;
    unsigned gen = 0;                      // bumped on every set change
};
Music& music() { static Music m; return m; }

void musicDecode(int idx) {
    Music& m = music();
    std::string path;
    unsigned gen;
    {
        std::lock_guard<std::mutex> lk(m.mu);
        if (idx < 0 || idx >= (int)m.files.size()) return;
        path = m.files[(size_t)idx];
        m.decoding = true;
        gen = m.gen;
    }
    std::thread([path, idx, gen] {
        std::shared_ptr<Clip> c = loadAny(path);
        if (!c) std::printf("[audio] music: cannot decode %s\n", path.c_str());
        Music& mm = music();
        std::lock_guard<std::mutex> lk(mm.mu);
        mm.decoding = false;
        if (gen != mm.gen) return;                  // the set changed meanwhile
        mm.ready = c;
        mm.readyIdx = idx;
    }).detach();
}

void musicStopVoice() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    for (size_t i = 0; i < s.voices.size(); i++)
        if (s.voices[i].id == s.musicVoice) { s.voices[i] = s.voices.back(); s.voices.pop_back(); break; }
    s.musicVoice = 0;
    s.musicEnded = false;
}
} // namespace

void audioMusicSet(int set) {
    static const char* names[4] = {"Garage_Shop", "Roam_Ride", "Race_Chase", "Main_Menu"};
    Music& m = music();
    {
        std::lock_guard<std::mutex> lk(m.mu);
        if (set == m.set) return;
        m.set = set;
        m.gen++;
        m.files.clear();
        m.ready.reset();
        m.readyIdx = -1;
        m.want = -1;
    }
    musicStopVoice();
    if (set < 0 || set > 3) return;
    std::string root;
    { std::lock_guard<std::mutex> lk(st().mu); root = st().root.empty() ? "." : st().root; }
    std::string dir = resolveCaseInsensitive(root, std::string("Music/") + names[set]);
    if (dir.empty()) dir = root + "/Music/" + names[set];
    std::vector<std::string> files;
    std::error_code ec;
    for (const auto& de : std::filesystem::directory_iterator(dir, ec)) {
        std::string ext = de.path().extension().string();
        for (char& ch : ext) ch = (char)std::tolower((unsigned char)ch);
        if (ext == ".ogg" || ext == ".mp3" || ext == ".wav") files.push_back(de.path().string());
    }
    std::sort(files.begin(), files.end());
    std::lock_guard<std::mutex> lk(m.mu);
    m.files = files;
    if (files.empty()) return;
    static std::mt19937 rng(12345u);
    m.idx = (int)(rng() % files.size());               // start somewhere in the set
    m.want = m.idx;
    m.mu.unlock();
    musicDecode(m.idx);
    m.mu.lock();
}

static void musicStep(int d) {
    Music& m = music();
    int idx;
    {
        std::lock_guard<std::mutex> lk(m.mu);
        if (m.files.empty()) return;
        const int n = (int)m.files.size();
        m.idx = ((m.idx + d) % n + n) % n;
        m.want = idx = m.idx;
        m.gen++;
        m.ready.reset();
    }
    musicStopVoice();
    musicDecode(idx);
}
void audioMusicNext() { musicStep(1); }
void audioMusicPrev() { musicStep(-1); }

void audioMusicTick() {
    Music& m = music();
    State& s = st();
    bool ended;
    { std::lock_guard<std::mutex> lk(s.mu); ended = s.musicEnded; s.musicEnded = false; }
    if (ended) { musicStep(1); return; }
    std::shared_ptr<Clip> c;
    {
        std::lock_guard<std::mutex> lk(m.mu);
        if (!m.ready || m.readyIdx != m.want) return;
        c = m.ready;
        m.ready.reset();
        m.want = -1;
    }
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.device && !s.dump) return;
    Voice v;
    v.id = s.nextId++;
    v.clip = c;
    v.volume = 0.8f; v.pitch = 1.f; v.loop = false; v.channel = kAudioMusic;
    s.voices.push_back(v);
    s.musicVoice = v.id;
}

} // namespace slrr
