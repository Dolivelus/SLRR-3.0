// Drives src/d3d9gl.cpp through its COM observer with a seeded stream of D3D9 calls, on a headless
// EGL context: prints a hash of every frame and the time the layer took. No game files needed.
// Two builds of d3d9gl.cpp that print the same hashes drew the same pixels.
//   g++ -std=c++17 -O2 -Isrc tests/d3d9gl_replay.cpp src/d3d9gl.cpp -lGLESv2 -lEGL -lpthread -o replay
//   ./replay [frames] [draws] [chance in 1000 of a state change per draw]
#include "d3d9gl.h"
#include "x86host.h"
#include "texture.h"
#include "cityprops.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <cmath>

using namespace slrr;
static std::vector<uint8_t> gMem(1 << 22);
static std::map<uint32_t, x86::ComInfo> gObj;
static x86::M* gM;
namespace slrr {
namespace x86 {
Space& space() { static Space s; s.base = gMem.data(); return s; }
ComInfo* comInfo(uint32_t o) { auto it = gObj.find(o); return it == gObj.end() ? nullptr : &it->second; }
const uint8_t* comLevelHost(uint32_t, uint32_t, uint32_t*) { return nullptr; }
uint32_t comLevelBytes(const ComInfo&, uint32_t, uint32_t*) { return 0; }
M* currentMachine() { return gM; }
int cpuSuspend() { return 0; }
void cpuResume(int) {}
bool detMode() { return false; }
}
bool writePng(const std::string&, const Image&) { return false; }
void decodeDxt(const uint8_t*, int, uint8_t (*)[4]) {}
namespace cityprops { void glDraw(const Look&, const Detail&) {} }
}

static uint32_t seed = 12345;
static uint32_t rnd(uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }
static float frnd() { return rnd(1000) / 1000.f; }

static x86::ComInfo gDev;
static void call(const char* name, std::initializer_list<uint32_t> args) {
    uint32_t a[8] = {0}; int i = 0; for (uint32_t v : args) a[i++] = v;
    d3d9gl::observe(*gM, 1, gDev, name, a);
}
static uint32_t put(uint32_t at, const void* p, size_t n) { std::memcpy(&gMem[at], p, n); return at; }
static uint32_t fu(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
static void transform(uint32_t which, float tx, float ty, float tz, float ang) {
    float m[16] = {std::cos(ang), std::sin(ang), 0, 0, -std::sin(ang), std::cos(ang), 0, 0, 0, 0, 1, 0, tx, ty, tz, 1};
    call("SetTransform", {which, put(0x1000, m, 64)});
}
static void light(int i) {
    uint8_t b[104] = {0}; const uint32_t type = 1 + rnd(3); std::memcpy(b, &type, 4);
    float f[25] = {0};
    for (int k = 0; k < 12; ++k) f[k] = frnd();
    f[12] = frnd() * 2 - 1; f[13] = frnd() * 2 - 1; f[14] = -frnd();   // position
    f[15] = frnd() - .5f; f[16] = frnd() - .5f; f[17] = 1;             // direction
    f[18] = 10; f[19] = 1; f[20] = 1; f[21] = frnd(); f[22] = 0; f[23] = .5f; f[24] = 2;
    std::memcpy(b + 4, f, 100);
    call("SetLight", {(uint32_t)i, put(0x2000, b, 104)});
}
static void material() { float m[17]; for (float& v : m) v = frnd(); m[16] = 8; call("SetMaterial", {put(0x3000, m, 68)}); }

int main(int argc, char** argv) {
    const int frames = argc > 1 ? std::atoi(argv[1]) : 40, draws = argc > 2 ? std::atoi(argv[2]) : 2000;
    const uint32_t churn = argc > 3 ? (uint32_t)std::atoi(argv[3]) : 100;
    auto getDisplay = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay d = getDisplay(0x31DD /* surfaceless */, EGL_DEFAULT_DISPLAY, nullptr);
    if (!eglInitialize(d, nullptr, nullptr)) { std::puts("no EGL"); return 1; }
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint ca[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext ctx = eglCreateContext(d, (EGLConfig)0, EGL_NO_CONTEXT, ca);
    if (!eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { std::puts("no context"); return 1; }
    static x86::M m; m.mem = gMem.data(); gM = &m;
    std::string err; if (!d3d9gl::init(&err)) { std::puts(err.c_str()); return 1; }
    gDev.iface = "IDirect3DDevice9"; gDev.width = 320; gDev.height = 240;
    { const uint32_t dev = 1; put(0x100, &dev, 4); }
    gObj[1] = gDev;
    call("CreateDevice", {0, 0, 0, 0, 0, 0x100});
    const uint32_t vsObj = 2;
    bool useVs = false;
    gObj[vsObj].iface = "IDirect3DVertexShader9";
    {
        const uint32_t code[] = {0xfffe0101u, 0x1f, 0x80000000u, 0x900f0000u, 0x14, 0xc00f0000u, 0x90e40000u, 0xa0e40000u,
                                 0x01, 0xd00f0000u, 0xa0e40004u, 0x0000ffffu};
        put(0x110, &vsObj, 4);
        call("CreateVertexShader", {put(0x6000, code, sizeof code), 0x110});
    }
    uint64_t all = 1469598103934665603ull;
    double ms = 0;
    for (int f = 0; f < frames; ++f) {
        const auto t0 = std::chrono::steady_clock::now();
        call("Clear", {0, 0, 7, 0xff203040u, fu(1.f), 0});
        transform(2, 0, 0, .5f, 0); transform(3, 0, 0, 0, 0);
        for (int i = 0; i < 4; ++i) { light(i); call("LightEnable", {(uint32_t)i, 1}); }
        material();
        for (int n = 0; n < draws; ++n) {
            // what the engine does: everything set again before every draw, mostly unchanged
            call("SetFVF", {0x52});
            call("SetRenderState", {137, 1}); call("SetRenderState", {22, 1}); call("SetRenderState", {143, 1});
            call("SetTextureStageState", {0, 1, 2}); call("SetTextureStageState", {0, 2, 0});   // SELECTARG1 diffuse
            transform(256, frnd() * 1.6f - .8f, frnd() * 1.6f - .8f, 0, frnd() * 6.28f);
            if (rnd(1000) < churn) switch (rnd(16)) {
                case 0: light((int)rnd(4)); break;
                case 1: call("LightEnable", {rnd(4), rnd(2)}); break;
                case 2: material(); break;
                case 3: call("SetRenderState", {139, rnd(0x1000000)}); break;          // ambient
                case 4: call("SetRenderState", {28, rnd(2)}); call("SetRenderState", {140, 3}); call("SetRenderState", {34, rnd(0x1000000)});
                        call("SetRenderState", {36, fu(frnd())}); call("SetRenderState", {37, fu(1 + frnd() * 2)}); break;
                case 5: transform(2, frnd() * .2f, 0, .5f, frnd() * .2f); break;      // view
                case 6: call("SetRenderState", {29, rnd(2)}); break;                   // specular
                case 7: call("SetRenderState", {60, rnd(0xffffffu) | 0xff000000u}); call("SetTextureStageState", {0, 2, rnd(2) ? 3u : 0u}); break;
                case 8: { const uint32_t vp[6] = {0, 0, 200 + rnd(120), 160 + rnd(80), fu(0), fu(1)}; call("SetViewport", {put(0x4000, vp, 24)}); break; }
                case 9: call("SetRenderState", {137, rnd(2)}); break;
                case 10: call("SetRenderState", {15, rnd(2)}); call("SetRenderState", {25, 5}); call("SetRenderState", {24, rnd(200)}); break;
                case 11: transform(3, frnd() * .1f, 0, 0, 0); break;                  // projection
                case 12: call("SetRenderState", {151, rnd(2) ? 0u : 256u}); call("SetRenderState", {167, 0}); transform(257, frnd() * .3f, 0, 0, 0); break;
                case 13: transform(16, frnd(), frnd(), 0, frnd()); break;             // texture matrix
                case 14: call("SetTextureStageState", {0, 32, rnd(0xffffffu) | 0xff000000u});
                         call("SetTextureStageState", {0, 2, rnd(2) ? 6u : 0u}); break; // stage constant
                case 15: useVs = !useVs; break;
            }
            if (useVs) {   // a small vs_1_1: m4x4 oPos, v0, c0 and mov oD0, c4
                call("SetVertexShader", {vsObj});
                float c[20] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1, 0,0,0,1};
                c[3] = frnd() - .5f; c[16] = (float)(n % 7) / 7.f; c[17] = .5f;
                call("SetVertexShaderConstantF", {0, put(0x5000, c, sizeof c), 5});
            } else call("SetVertexShader", {0});
            struct V { float p[3], n[3]; uint32_t c; } v[3];
            for (int k = 0; k < 3; ++k) v[k] = {{(k == 1) * .08f, (k == 2) * .08f, 0}, {0, 0, -1}, 0xffc0c0c0u};
            call("DrawPrimitiveUP", {4, 1, put(0x8000, v, sizeof v), sizeof(V)});
        }
        ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::vector<uint8_t> px; int w, h;
        if (!d3d9gl::readFrame(px, w, h)) { std::puts("readFrame failed"); return 1; }
        uint64_t hash = 1469598103934665603ull;
        for (uint8_t b : px) { hash ^= b; hash *= 1099511628211ull; }
        all = (all ^ hash) * 1099511628211ull;
        if (f == frames - 1) { int lit = 0; for (int i = 0; i < w * h; ++i) lit += px[4*i] != 0x20 || px[4*i+1] != 0x30 || px[4*i+2] != 0x40; std::printf("pixels drawn over the clear colour: %d of %d\n", lit, w * h); }
    }
    const d3d9gl::Stats s = d3d9gl::stats();
    std::printf("frames %d draws/frame %d programs %llu hash %016llx\n", frames, draws, (unsigned long long)s.programs, (unsigned long long)all);
    std::printf("per frame: %.2f ms total, %.2f ms in state/uniforms/binds\n", ms / frames, s.stateMs / frames);
}
