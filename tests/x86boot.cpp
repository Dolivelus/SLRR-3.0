// Boots the engine's core (static constructors, resource manager, packs,
// world) in a fresh address space, from the game folder, with no snapshot.
#include "../src/x86host.h"
#include "../src/x86com.h"
#ifdef X86BOOT_GL
#include "../src/d3d9gl.h"
#include "../src/texture.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
// a surfaceless GL ES 3 context for the engine's renderer
static bool eglHeadless() {
    auto getPD = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay d = getPD ? getPD(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr) : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (d == EGL_NO_DISPLAY || !eglInitialize(d, nullptr, nullptr)) return false;
    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint cfga[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE};
    EGLConfig cfg; EGLint n = 0;
    if (!eglChooseConfig(d, cfga, &cfg, 1, &n) || n < 1) return false;
    const EGLint ca[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ca);
    return c != EGL_NO_CONTEXT && eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c);
}
static std::vector<uint64_t> gDumpAt;
static std::string gDumpDir = "/tmp/claude-0/frames";
static void onPresent(uint64_t frame, void*) {
    bool want = false;
    for (uint64_t f : gDumpAt) if (f == frame) want = true;
    if (!want) return;
    slrr::Image im; int w, h;
    if (!slrr::d3d9gl::readFrame(im.rgba, w, h)) return;
    im.width = (uint32_t)w; im.height = (uint32_t)h;
    char path[512]; std::snprintf(path, sizeof path, "%s/frame%06llu.png", gDumpDir.c_str(), (unsigned long long)frame);
    slrr::writePng(path, im);
    auto st = slrr::d3d9gl::stats();
    std::printf("dumped %s (draws %llu, programs %llu, uploads %llu)\n", path, (unsigned long long)st.draws, (unsigned long long)st.programs, (unsigned long long)st.textureUploads);
}
#endif
#include <csignal>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>
using namespace slrr;
static x86::M* gM = nullptr;
static void onSegv(int) {
    x86::M* c = x86::currentMachine();
    if (!c) c = gM;
    std::fprintf(stderr, "SEGV in engine block %08x esp %08x (%s thread)\n", c ? c->pc : 0, c ? c->esp : 0, c == gM ? "main" : "other");
    if (c) for (int k = 0; k < 64; ++k) { uint64_t v = c->ring[(c->ringi + k) & 63]; std::fprintf(stderr, "  %08x\n", (unsigned)v); }
    std::_Exit(11);
}
#include <map>
#include <chrono>
static std::map<std::string, long> gCalls;
static void dumpCalls() {
    std::vector<std::pair<long, std::string>> v;
    for (auto& kv : gCalls) v.push_back({kv.second, kv.first});
    std::sort(v.rbegin(), v.rend());
    for (auto& p : v) std::fprintf(stderr, "  %8ld %s\n", p.first, p.second.c_str());
}
static void onAlarm(int) {
    dumpCalls();
    std::fprintf(stderr, "TIMEOUT in engine block %08x esp %08x\n", gM ? gM->pc : 0, gM ? gM->esp : 0);
    if (gM) for (int k = 0; k < 64; ++k) { uint64_t v = gM->ring[(gM->ringi + k) & 63]; std::fprintf(stderr, "  %08x\n", (unsigned)v); }
    x86::traceDump();
    if (const char* e = std::getenv("X86_DUMP_ADDRS")) for (const char* p = e; *p;) {
        const uint32_t a = (uint32_t)std::strtoul(p, (char**)&p, 16);
        std::fprintf(stderr, "mem %08x:", a);
        for (int k = 0; k < 16; ++k) std::fprintf(stderr, " %08x", gM->r32(a + 4 * k));
        std::fprintf(stderr, "\n");
        if (*p == ',') ++p; else break;
    }
    if (gM) {
        const uint32_t rm = gM->r32(0x618d48);
        std::fprintf(stderr, "world time ptr %08x = %g; ", gM->r32(0x617650), gM->r32(0x617650) ? gM->rf(gM->r32(0x617650)) : 0.f);
        std::fprintf(stderr, "resource manager %08x loading %d; loader jobs:", rm, rm ? (int)gM->r32(rm + 0x106ed4) : -1);
        for (int k = 0; k < 64; ++k) { const uint32_t st = gM->r32(0x76aa30 + 0x11c * k); if (st) std::fprintf(stderr, " [%d]=%u", k, st); }
        std::fprintf(stderr, "\n");
    }
    int ti = 0;
    for (x86::M* t : x86::allMachines()) {
        std::fprintf(stderr, "thread %d pc %08x esp %08x site %08x ring:", ti++, t->pc, t->esp, t->site);
        for (int k = 48; k < 64; ++k) std::fprintf(stderr, " %08x", (unsigned)t->ring[(t->ringi + k) & 63]);
        std::fprintf(stderr, "\n");
    }
    std::_Exit(12);
}
static const uint32_t kInit[] = {
#include "boot_inits.inc"
};
int main(int argc, char** argv) {
    const char* root = argc > 1 ? argv[1] : "/home/claude/slrr-work";
    if (!x86::space().init(std::string(root) + "/Slrr_GI.exe")) { std::fprintf(stderr, "%s\n", x86::space().error.c_str()); return 1; }
    x86::setGameRoot(root);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    x86::M m; gM = &m; std::signal(SIGSEGV, onSegv); std::signal(SIGALRM, onAlarm); alarm(15);
    x86::initMachine(m, 0x0fe00000u);
    int n = 0;
    for (uint32_t f : kInit) { x86::call(m, f, 0, {}, true); n++; }
    std::printf("ran %d static constructors\n", n);
    if (argc > 2 && !std::strcmp(argv[2], "game")) {
        // the engine's own main (0x58C700): resources, game, renderer, then
        // the main loop until the game exits
        alarm(argc > 3 ? atoi(argv[3]) : 120);
#ifdef X86BOOT_GL
        if (!eglHeadless()) { std::fprintf(stderr, "no EGL context\n"); return 1; }
        { std::string err; if (!d3d9gl::init(&err)) { std::fprintf(stderr, "d3d9gl: %s\n", err.c_str()); return 1; } }
        if (const char* e = std::getenv("X86_DUMP")) { for (const char* p = e; *p;) { gDumpAt.push_back(std::strtoull(p, (char**)&p, 10)); if (*p == ',') ++p; else break; } }
        if (const char* e = std::getenv("X86_DUMP_DIR")) gDumpDir = e;
        d3d9gl::setPresentCallback(onPresent, nullptr);
#endif
        x86::setComObserver([](x86::M& mm, uint32_t self, x86::ComInfo& ci, const char* method, const uint32_t* args) {
            static int frames = 0;
#ifdef X86BOOT_GL
            {
                static std::map<std::string, double> tm;
                const auto t0 = std::chrono::steady_clock::now();
                d3d9gl::observe(mm, self, ci, method, args);
                double& t = tm[method];
                t += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                static double last = 0; double tot = 0; for (auto& kv : tm) tot += kv.second;
                if (tot - last > 5) { last = tot; for (auto& kv : tm) if (kv.second > 0.5) std::fprintf(stderr, "  gl %s %.1fs\n", kv.first.c_str(), kv.second); }
            }
#else
            (void)mm; (void)self; (void)args;
#endif
            gCalls[ci.iface + "::" + method]++;
            // X86_KEYS=frame:scancode[,frame:scancode...]: the key is down for 10 frames
            if (!std::strcmp(method, "GetDeviceState")) { static int n = 0; if (n++ < 4) std::fprintf(stderr, "GetDeviceState size %u dev %08x\n", args[0], self); }
            if (!std::strcmp(method, "GetDeviceState") && args[0] == 256) {
                static std::vector<std::pair<int, int>> keys;
                static bool parsed = false;
                if (!parsed) { parsed = true; if (const char* e = std::getenv("X86_KEYS")) for (const char* p = e; *p;) { int f = (int)std::strtol(p, (char**)&p, 10); if (*p == ':') ++p; int k = (int)std::strtol(p, (char**)&p, 10); keys.push_back({f, k}); if (*p == ',') ++p; else break; } }
                for (auto& fk : keys) if (frames >= fk.first && frames < fk.first + 10) mm.w8(args[1] + (uint32_t)fk.second, 0x80);
            }
            if (!std::strcmp(method, "Present")) {
                static const int pace = std::getenv("X86_PACE_MS") ? atoi(std::getenv("X86_PACE_MS")) : 0;
                if (pace) usleep(pace * 1000);
                if ((++frames % 50) == 0) std::printf("frame %d\n", frames);
            }
        });
        if (std::getenv("X86_NATIVE_TRACE")) {
            // which script natives run: counts, and the last ones before the alarm
            static std::map<uint32_t, std::string> names;
            std::FILE* f = std::fopen("/home/claude/slrr-vm/tools/natmap_gi.txt", "r");
            char line[512];
            while (f && std::fgets(line, sizeof line, f)) {
                char a[32], cls[256], meth[128], b[32], c[32];
                if (std::sscanf(line, "%31s %255s %127s %31s %31s", a, cls, meth, b, c) == 5) names[(uint32_t)std::strtoul(c, nullptr, 16)] = std::string(cls) + "." + meth;
            }
            if (f) std::fclose(f);
            x86::setIcallObserver([](x86::M&, uint32_t t) {
                auto it = names.find(t);
                if (it == names.end()) return;
                gCalls["native " + it->second]++;
                static int shown = 0;
                if (std::getenv("X86_NATIVE_TRACE")[0] == '2' && shown < 2000000) { shown++; std::fprintf(stderr, "  N %s\n", it->second.c_str()); }
            });
        }
        x86::call(m, 0x58c700, 0, {});
        std::printf("engine main returned\n");
        std::fflush(stdout);
        std::_Exit(0);
    }
    const uint32_t res = m.r32(0x618d48);
    std::printf("resource manager %08x\n", res);
    x86::call(m, 0x535e70, res, {});
    std::printf("resource manager initialised\n");
    const uint32_t pk = x86::call(m, 0x538380, res, {0x620110});
    std::printf("system.rpk -> %u\n", pk);
    const uint32_t r = x86::call(m, 0x538440, res, {0x60d740, 0x34, 8, 0});
    std::printf("system.rpk:0x34 kind 8 -> %08x\n", r);
    x86::call(m, 0x497fd0, 0x6409c0, {});
    std::printf("world initialised\n");
    x86::call(m, 0x427980, 0x636338, {});
    std::printf("game initialised\n");
    std::fflush(stdout);
    std::_Exit(0);   // engine threads are still running
}
