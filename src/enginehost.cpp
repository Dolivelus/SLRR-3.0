// The platform under the translated engine. See enginehost.h.
#include "enginehost.h"

#if defined(SLRR_HAVE_GL) && defined(SLRR_HAVE_ENGINE)
#include "audio.h"
#include "d3d9gl.h"
#include "glrender.h"
#include "texture.h"
#include "window.h"
#include "x86com.h"
#include "x86dsound.h"
#include "x86host.h"
#include "x86verify.h"
#include <algorithm>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#endif
#include <atomic>
#include <chrono>
#include <csignal>
#include <unistd.h>
#if !defined(_WIN32) && !defined(__ANDROID__)
#include <execinfo.h>
#include <link.h>
#include <dlfcn.h>
#include <sys/time.h>
#include <ucontext.h>
#endif
#if defined(__ANDROID__)
#include <dlfcn.h>
#include <sched.h>
#include <sys/syscall.h>
#include <sys/ucontext.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <map>
#include <thread>

namespace slrr { namespace x86 {
void detFrame();   // SLRR_DETERMINISTIC: the end of a frame, the other engine threads run (x86threads.cpp)
bool detMode();    // SLRR_DETERMINISTIC is on
std::vector<std::pair<uint32_t, uint32_t>> threadStacks();   // the other engine threads' stacks
} }

namespace slrr {
void applyPendingDetail(x86::M& m);   // native/passthrough.cpp
namespace x86 { void semStatsDump(); void fileStatsDump(); void fileCounters(uint64_t&, uint64_t&, uint64_t&); void fileTimes(double&, uint64_t&); double listingMs(); }
void engineExitDump();
std::atomic<uint64_t> gFrameCount{0};   // frames presented (passErrorLog tells an endless loop by it)

namespace {

const uint32_t kStaticInit[] = {
#include "gen/boot_inits.inc"
};

struct Host;
Host* gHost = nullptr;
GlRenderer* gHostGl = nullptr;

// The window's keyboard and mouse as the engine's DirectInput devices.
struct Host : x86::InputProvider {
    EngineOptions opt;
    Window win;
    bool windowed = false;
    bool direct = false;                 // GL draws into the window itself (no read back)
    int winW = 0, winH = 0;              // the window's client size: kept equal to the back buffer
    uint64_t frame = 0;
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    // keyboard: the held state the engine last saw, and the transitions it
    // has not read yet (GetDeviceData)
    bool held[256] = {false};
    struct Ev { uint8_t dik; bool down; uint32_t ms; };
    std::deque<Ev> queue;
    uint32_t seq = 0;
    // mouse: the pointer in back-buffer pixels
    float px = 400, py = 300, lastPx = 400, lastPy = 300;
    float wheel = 0;
    bool btn[3] = {false, false, false};
    int fsOverride = -1;                 // Alt+Enter: 1 full screen, 0 a window, -1 as the game asks
    bool altEnter = false;
    int msgX = -1, msgY = -1;            // what the window procedure was last told
    bool msgBtn[3] = {false, false, false};

    uint64_t scriptFrame = 0;            // frames in which the engine was not loading (the script's clock)
    bool scriptedKey(int dik) const {
        const int64_t frame = (int64_t)scriptFrame;
        for (const auto& k : opt.keys) if (k.dik == dik && frame >= k.frame && frame < k.frame + k.len) return true;
        return false;
    }

#if defined(__ANDROID__)
    struct TouchBtn { int phase = 0, frames = 0, pending = 0; };   // phase 0 up, 1 pointer placed, 2 down
    TouchBtn touch[2];
    void touchButtons() {
        for (int b = 0; b < 2; ++b) {
            TouchBtn& t = touch[b];
            const bool raw = win.button(b);
            t.pending += win.takePresses(b);
            switch (t.phase) {
                case 0: btn[b] = false; if (t.pending > 0) { --t.pending; t.phase = 1; t.frames = 0; } break;
                case 1: btn[b] = false; if (++t.frames >= 2) { t.phase = 2; t.frames = 0; btn[b] = true; } break;
                default:
                    btn[b] = true;
                    if (++t.frames >= 3 && (!raw || t.pending > 0)) { btn[b] = false; t.phase = 0; }
                    break;
            }
        }
    }
#endif

    // after each frame: read the window, update what the engine will see
    void poll(int bw, int bh) {
        // a scripted run (click/key/hold options) takes no input from the real mouse and keyboard:
        // the pointer over the window would move the scripted clicks, a stray key would add to them
        const bool scripted = !opt.clicks.empty() || !opt.keys.empty();
        if (windowed) {
            if (!win.pump()) { std::fprintf(stderr, "[engine] window closed\n"); std::fflush(stdout); engineExitDump(); std::_Exit(0); }
            float x01, y01;
            if (!scripted && win.pointer(x01, y01)) {
                // fractions of the window; the frame may sit between bars in it
                int lx, ly, lw, lh;
                d3d9gl::fitRect(winW, winH, lx, ly, lw, lh);
                const float fx = lw > 0 ? (x01 * winW - lx) / lw : x01, fy = lh > 0 ? (y01 * winH - ly) / lh : y01;
                px = std::min(std::max(fx, 0.f), 1.f) * bw; py = std::min(std::max(fy, 0.f), 1.f) * bh;
            }
            const bool ae = (win.heldDik(0x38) || win.heldDik(0xB8)) && win.heldDik(0x1C);
            if (ae && !altEnter) fsOverride = win.fullscreen() ? 0 : 1;
            altEnter = ae;
            if (!scripted) { for (int b = 0; b < 3; ++b) btn[b] = win.button(b); wheel += win.takeWheel(); }
#if defined(__ANDROID__)
            // A touch screen as the mouse: a finger puts the pointer where it lands, and the button
            // goes down two frames later, held at least three - the engine reads its cursor from the
            // mouse's movement, so a press in the same frame as the jump would click where the
            // pointer was. Every press is counted (Window::notifyPress), so a tap quicker than a
            // frame still clicks, and two quick taps click twice.
            if (!scripted) touchButtons();
#endif
        }
        // SLRR_POKE=FRAME:ADDR:FLOAT[,...]: a float into the engine's memory at a frame (a test: what
        // a setting changed mid-game does, e.g. the object detail at 0x65C424)
        {
            struct Poke { int64_t frame; uint32_t addr; float v; };
            static std::vector<Poke> pokes = [] {
                std::vector<Poke> v;
                if (const char* e = std::getenv("SLRR_POKE")) {
                    std::string s(e);
                    size_t at = 0;
                    while (at < s.size()) {
                        const size_t end = s.find(',', at);
                        const std::string one = s.substr(at, end == std::string::npos ? std::string::npos : end - at);
                        long long f = 0; unsigned a = 0; float x = 0;
                        if (std::sscanf(one.c_str(), "%lld:%x:%f", &f, &a, &x) == 3) v.push_back({f, a, x});
                        if (end == std::string::npos) break;
                        at = end + 1;
                    }
                }
                return v;
            }();
            for (const Poke& k : pokes)
                if ((int64_t)scriptFrame == k.frame) {
                    std::memcpy(x86::space().base + k.addr, &k.v, 4);
                    std::fprintf(stderr, "[test] frame %lld: %08x = %g\n", (long long)k.frame, k.addr, k.v);
                }
        }
        for (const auto& c : opt.clicks) {
            const int64_t sf = (int64_t)scriptFrame;
            if (c.dur < 0) { if (sf == c.frame) { px = c.x * bw; py = c.y * bh; } continue; }   // a move: no button
            if (c.dur > 0) {
                // a drag: the pointer at the start, the button down two frames later, then moved
                // to the end over dur frames, and up
                if (sf >= c.frame && sf <= c.frame + 2 + c.dur) {
                    const float k = sf < c.frame + 2 ? 0.f : (float)(sf - c.frame - 2) / (float)c.dur;
                    px = (c.x + (c.x1 - c.x) * k) * bw; py = (c.y + (c.y1 - c.y) * k) * bh;
                }
                if (sf >= c.frame + 2 && sf < c.frame + 2 + c.dur) btn[0] = true;
                if (sf == c.frame + 2 + c.dur) btn[0] = false;
                continue;
            }
            if (sf == c.frame) { px = c.x * bw; py = c.y * bh; }
            if (sf >= c.frame + 2 && sf < c.frame + 6) btn[0] = true;
            if (sf == c.frame + 6) btn[0] = false;
        }
        x86::setEngineCursor((int)px, (int)py);
        x86::setEngineAsyncKey(1, btn[0]); x86::setEngineAsyncKey(2, btn[1]); x86::setEngineAsyncKey(4, btn[2]);
        // the same as window messages, for the engine's window procedure
        // (its cursor follows WM_MOUSEMOVE when the SysCursor option is on)
        const uint32_t lp = ((uint32_t)(int)py << 16) | ((uint32_t)(int)px & 0xffff);
        const uint32_t mk = (btn[0] ? 1u : 0u) | (btn[1] ? 2u : 0u) | (btn[2] ? 0x10u : 0u);
        if ((int)px != msgX || (int)py != msgY) { x86::postEngineMessage(0x200, mk, lp); msgX = (int)px; msgY = (int)py; }
        static const uint32_t kDown[3] = {0x201, 0x204, 0x207};
        for (int b = 0; b < 3; ++b) if (btn[b] != msgBtn[b]) { x86::postEngineMessage(kDown[b] + (btn[b] ? 0 : 1), mk, lp); msgBtn[b] = btn[b]; }
        if (windowed && !scripted) for (int ch : win.takeChars()) x86::postEngineMessage(0x102, (uint32_t)ch, 1);
        const uint32_t ms = (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        for (int k = 1; k < 256; ++k) {
            const bool h = (windowed && !scripted && win.heldDik(k)) || scriptedKey(k);
            if (h != held[k]) {
                held[k] = h; x86::setEngineKey(k, h); if (queue.size() < 256) queue.push_back({(uint8_t)k, h, ms});
                static const bool trace = std::getenv("SLRR_ENGINE_KEY_TRACE") != nullptr;
                if (trace) std::fprintf(stderr, "[engine] key %02x %s at frame %llu\n", k, h ? "down" : "up", (unsigned long long)frame);
            }
        }
    }

    void state(int kind, uint8_t* buf, uint32_t size) override {
        if (kind == 0) { for (uint32_t k = 0; k < size && k < 256; ++k) buf[k] = held[k] ? 0x80 : 0; return; }
        if (kind == 1 && size >= 16) {
            // DIMOUSESTATE(2): lX lY lZ, then the buttons
            const int32_t dx = (int32_t)(px - lastPx), dy = (int32_t)(py - lastPy), dz = (int32_t)(wheel * 120);
            lastPx += (float)dx; lastPy += (float)dy; wheel -= (float)dz / 120.f;
            std::memcpy(buf, &dx, 4); std::memcpy(buf + 4, &dy, 4); std::memcpy(buf + 8, &dz, 4);
            static const bool trace = std::getenv("SLRR_ENGINE_MOUSE_TRACE") != nullptr;
            if (trace && (dx || dy || btn[0])) std::fprintf(stderr, "[engine] mouse frame %llu d %d %d btn %d\n", (unsigned long long)frame, dx, dy, btn[0]);
            for (int b = 0; b < 3; ++b) buf[12 + b] = btn[b] ? 0x80 : 0;
        }
    }
    uint32_t events(int kind, uint8_t* out, uint32_t max, uint32_t objSize) override {
        if (kind != 0 || objSize < 16) return 0;
        uint32_t n = 0;
        while (n < max && !queue.empty()) {
            const Ev e = queue.front(); queue.pop_front();
            uint8_t* r = out + (size_t)n * objSize;
            std::memset(r, 0, objSize);
            const uint32_t ofs = e.dik, data = e.down ? 0x80 : 0, s = ++seq;
            std::memcpy(r, &ofs, 4); std::memcpy(r + 4, &data, 4); std::memcpy(r + 8, &e.ms, 4); std::memcpy(r + 12, &s, 4);
            ++n;
        }
        return n;
    }
};

// SLRR_PROFILE=FILE: sample every engine thread's last block 2000 times a
// second and write the counts (thread, block address) at exit. The blocks
// are mapped to functions afterwards (tools/profmap.py).
struct Profiler {
    std::map<std::pair<int, uint32_t>, uint64_t> hits;
    std::mutex mu;
    std::string path;
    void start(const char* p) {
        path = p;
        std::thread([this] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::microseconds(500));
                static const char* range = std::getenv("SLRR_PROFILE_FRAMES");   // "FROM-TO"
                static long from = range ? std::atol(range) : 0, to = range && std::strchr(range, '-') ? std::atol(std::strchr(range, '-') + 1) : -1;
                if (gHost && ((long)gHost->frame < from || (to >= 0 && (long)gHost->frame > to))) continue;
                const auto ms = x86::allMachines();
                x86::M* const owner = x86::cpuOwner();   // only the thread that is running counts
                std::lock_guard<std::mutex> lk(mu);
                if (owner) for (size_t i = 0; i < ms.size(); ++i) if (ms[i] == owner) hits[{(int)i, ms[i]->pc}]++;
            }
        }).detach();
    }
    void dump() {
        if (path.empty()) return;
        std::lock_guard<std::mutex> lk(mu);
        if (FILE* f = std::fopen(path.c_str(), "w")) {
            for (auto& kv : hits) std::fprintf(f, "%d %08x %llu\n", kv.first.first, kv.first.second, (unsigned long long)kv.second);
            std::fclose(f);
        }
    }
};
Profiler gProf;

// SLRR_HOSTPROF=FILE (Linux): sample where the host CPU is, in our own
// code, 1000 times a second of CPU time; written at exit as offsets into the
// executable (map with tools/hostprof.py). For host-side costs that the
// engine profile cannot see: COM dispatch, the GL layer, the runtime.
#if defined(__linux__) && !defined(__ANDROID__) && defined(__x86_64__)
struct HostProf {
    static constexpr int N = 1 << 22;
    std::atomic<uint64_t>* pcs = nullptr;
    std::atomic<uint32_t> n{0};
    std::string path;
    uintptr_t base = 0;
    static void onSig(int, siginfo_t*, void* uc) {
        HostProf& h = instance();
        const uint32_t i = h.n.fetch_add(1, std::memory_order_relaxed);
        if (i < (uint32_t)N) h.pcs[i].store((uint64_t)((ucontext_t*)uc)->uc_mcontext.gregs[REG_RIP], std::memory_order_relaxed);
    }
    static HostProf& instance() { static HostProf h; return h; }
    void start(const char* p) {
        path = p;
        pcs = new std::atomic<uint64_t>[N];
        dl_iterate_phdr([](dl_phdr_info* info, size_t, void* d) { *(uintptr_t*)d = info->dlpi_addr; return 1; }, &base);
        struct sigaction sa{}; sa.sa_sigaction = onSig; sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigaction(SIGPROF, &sa, nullptr);
        itimerval it{}; it.it_interval.tv_usec = 1000; it.it_value.tv_usec = 1000;
        setitimer(ITIMER_PROF, &it, nullptr);
    }
    void dump() {
        if (path.empty()) return;
        itimerval it{}; setitimer(ITIMER_PROF, &it, nullptr);
        std::map<uint64_t, uint64_t> c;
        std::map<std::string, uint64_t> libs;   // outside the executable: library!symbol
        const uint32_t k = std::min<uint32_t>(n.load(), (uint32_t)N);
        for (uint32_t i = 0; i < k; ++i) {
            const uint64_t pc = pcs[i].load();
            Dl_info di{};
            if (dladdr((void*)pc, &di) && di.dli_fbase && (uintptr_t)di.dli_fbase != base) {
                const char* lib = di.dli_fname ? std::strrchr(di.dli_fname, '/') : nullptr;
                libs[std::string(lib ? lib + 1 : "?") + "!" + (di.dli_sname ? di.dli_sname : "?")]++;
            } else c[pc - base]++;
        }
        if (FILE* f = std::fopen(path.c_str(), "w")) {
            for (auto& kv : c) std::fprintf(f, "%llx %llu\n", (unsigned long long)kv.first, (unsigned long long)kv.second);
            for (auto& kv : libs) std::fprintf(f, "%s %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
            std::fclose(f);
        }
    }
};
void hostProfStart(const char* p) { HostProf::instance().start(p); }
void hostProfDump() { HostProf::instance().dump(); }
#elif defined(_WIN32)
// Windows: a thread that stops the main thread 1000 times a second and
// reads where it is (SuspendThread + GetThreadContext). The engine's other
// threads (the loader) are sampled too, whichever of them holds the one CPU
// at the time: those go to FILE.workers.
std::mutex gProfThrMu;
std::map<x86::M*, HANDLE> gProfThreads;
// (from the start, so a profile begun later still knows the threads started before it)
const bool gProfThrHook = [] {
    if (!std::getenv("SLRR_HOSTPROF")) return false;
    x86::gThreadStartHook = [](x86::M* m) {
        HANDLE h = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
        std::lock_guard<std::mutex> lk(gProfThrMu);
        gProfThreads[m] = h;
    };
    return true;
}();
struct HostProf {
    std::vector<uint64_t> pcs, wpcs;
    std::mutex mu;
    std::string path;
    HANDLE target = nullptr;
    std::atomic<bool> stop{false};
    std::thread th;
    static HostProf& instance() { static HostProf h; return h; }
    void start(const char* p) {
        if (target) return;
        path = p;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &target,
                        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
        pcs.reserve(1 << 20);
        wpcs.reserve(1 << 20);
        stacks = std::getenv("SLRR_HOSTPROF_STACKS") != nullptr;
        th = std::thread([this] {
            const uint64_t lo = (uint64_t)GetModuleHandleA(nullptr);
            std::vector<uint64_t> frames;
            while (!stop) {
                Sleep(1);
                if (SuspendThread(target) == (DWORD)-1) continue;
                CONTEXT c{}; c.ContextFlags = stacks ? CONTEXT_FULL : CONTEXT_CONTROL;
                if (GetThreadContext(target, &c)) {
                    frames.clear();
                    if (stacks) walk(c, lo, frames);
                    std::lock_guard<std::mutex> lk(mu);
                    pcs.push_back(c.Rip);
                    if (stacks) stackCount[frames]++;
                }
                ResumeThread(target);
                // the worker holding the CPU, if one does
                HANDLE w = nullptr;
                if (x86::M* o = x86::cpuOwner()) {
                    std::lock_guard<std::mutex> lk(gProfThrMu);
                    auto it = gProfThreads.find(o);
                    if (it != gProfThreads.end()) w = it->second;
                }
                if (w && SuspendThread(w) != (DWORD)-1) {
                    CONTEXT wc{}; wc.ContextFlags = CONTEXT_CONTROL;
                    if (GetThreadContext(w, &wc)) { std::lock_guard<std::mutex> lk(mu); wpcs.push_back(wc.Rip); }
                    ResumeThread(w);
                }
            }
        });
    }
    // SLRR_HOSTPROF_STACKS=1: every sample's call stack too (the unwind tables x64 code carries), the
    // frames in our own executable as offsets, leaf first: "S count off,off,..." lines, for
    // tools/hostprof.py --incl (time including callees: which engine function a frame goes to)
    bool stacks = false;
    std::map<std::vector<uint64_t>, uint64_t> stackCount;
    static void walk(CONTEXT c, uint64_t base, std::vector<uint64_t>& out) {
        for (int i = 0; i < 96 && c.Rip; ++i) {
            HMODULE hm = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)c.Rip, &hm) && (uint64_t)hm == base)
                out.push_back(c.Rip - base);
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
            if (!fe) {   // a leaf: the return address is on top of the stack
                if (!c.Rsp) break;
                c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8;
            } else {
                PVOID handlerData = nullptr; DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, fe, &c, &handlerData, &establisher, nullptr);
            }
        }
    }
    void dump() {
        if (!target) return;
        stop = true; th.join();
        const uint64_t base = (uint64_t)GetModuleHandleA(nullptr);
        write(path, pcs, base, true);
        if (!wpcs.empty()) write(path + ".workers", wpcs, base, false);
        std::fprintf(stderr, "[hostprof] %zu samples of the main thread written to %s, %zu of the others (holding the CPU) to %s.workers\n",
                     pcs.size(), path.c_str(), wpcs.size(), path.c_str());
    }
    void write(const std::string& out, const std::vector<uint64_t>& list, uint64_t base, bool withStacks) {
        std::map<uint64_t, uint64_t> c;
        std::map<std::string, uint64_t> mods;
        for (uint64_t pc : list) {
            HMODULE hm = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)pc, &hm) && (uint64_t)hm == base)
                c[pc - base]++;
            else {
                char name[MAX_PATH] = "?";
                if (hm) GetModuleFileNameA(hm, name, MAX_PATH);
                const char* b = std::strrchr(name, '\\');
                mods[std::string(b ? b + 1 : name) + "!?"]++;
            }
        }
        if (FILE* f = std::fopen(out.c_str(), "w")) {
            for (auto& kv : c) std::fprintf(f, "%llx %llu\n", (unsigned long long)kv.first, (unsigned long long)kv.second);
            for (auto& kv : mods) std::fprintf(f, "%s %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
            if (withStacks) for (auto& kv : stackCount) {
                std::fprintf(f, "S %llu ", (unsigned long long)kv.second);
                for (size_t i = 0; i < kv.first.size(); ++i) std::fprintf(f, "%s%llx", i ? "," : "", (unsigned long long)kv.first[i]);
                std::fprintf(f, "\n");
            }
            std::fclose(f);
        }
    }
};
void hostProfStart(const char* p) { HostProf::instance().start(p); }
void hostProfDump() { HostProf::instance().dump(); }
#elif defined(__ANDROID__)
// Android (on by default; SLRR_HOSTPROF=0 turns it off): a thread signals the engine's thread 1000
// times a second (by the clock, waits included) and the handler keeps where it was. Every 30 s the
// log gets the places sampled most, as offsets into libslrr_vm.so with the symbol where the library
// exports one (tools/hostprof.py maps the offsets with the unstripped library of the same build):
// a phone's own profile, from a log the player sends anyway.
struct HostProf {
    static constexpr uint32_t N = 1u << 16;
    std::atomic<uint64_t> pcs[N];
    std::atomic<uint32_t> n{0};
    pid_t tid = 0;
    uintptr_t base = 0;
    static void onSig(int, siginfo_t*, void* uc) {
        HostProf& h = instance();
        const uint32_t i = h.n.fetch_add(1, std::memory_order_relaxed);
#if defined(__aarch64__)
        if (i < N) h.pcs[i].store((uint64_t)((ucontext_t*)uc)->uc_mcontext.pc, std::memory_order_relaxed);
#elif defined(__x86_64__)
        if (i < N) h.pcs[i].store((uint64_t)((ucontext_t*)uc)->uc_mcontext.gregs[REG_RIP], std::memory_order_relaxed);
#endif
    }
    static HostProf& instance() { static HostProf h; return h; }
    void report() {
        const uint32_t k = std::min<uint32_t>(n.load(), N);
        n.store(0);
        if (!k) return;
        std::map<uint64_t, uint64_t> at;   // function start (or the place itself) -> samples
        std::map<uint64_t, std::string> names;
        for (uint32_t i = 0; i < k; ++i) {
            const uint64_t pc = pcs[i].load(std::memory_order_relaxed);
            Dl_info di{};
            uint64_t key = pc;
            if (dladdr((void*)pc, &di) && di.dli_fbase) {
                if ((uintptr_t)di.dli_fbase != base) {   // another library: by name
                    const char* lib = di.dli_fname ? std::strrchr(di.dli_fname, '/') : nullptr;
                    key = std::hash<std::string>()(std::string(lib ? lib + 1 : "?") + (di.dli_sname ? di.dli_sname : "?")) | (1ull << 63);
                    if (!names.count(key)) names[key] = std::string(lib ? lib + 1 : "?") + "!" + (di.dli_sname ? di.dli_sname : "?");
                } else if (di.dli_saddr && di.dli_sname) {
                    key = (uint64_t)di.dli_saddr;
                    if (!names.count(key)) names[key] = di.dli_sname;
                }
            }
            at[key]++;
        }
        std::vector<std::pair<uint64_t, uint64_t>> v(at.begin(), at.end());
        std::sort(v.begin(), v.end(), [](const std::pair<uint64_t, uint64_t>& a, const std::pair<uint64_t, uint64_t>& b) { return a.second > b.second; });
        std::fprintf(stderr, "[hostprof] %u samples of the engine's thread (offsets into libslrr_vm.so):\n", k);
        for (size_t i = 0; i < v.size() && i < 40; ++i) {
            const auto nm = names.find(v[i].first);
            const bool other = v[i].first >> 63;
            std::fprintf(stderr, "[hostprof] %5.1f%% %s%llx %s\n", 100.0 * v[i].second / k, other ? "-" : "+",
                         other ? 0ull : (unsigned long long)(v[i].first - base), nm != names.end() ? nm->second.c_str() : "");
        }
    }
    void start(const char* p) {
        if (tid || (p && !std::strcmp(p, "0"))) return;
        tid = gettid();
        Dl_info di{};
        if (dladdr((void*)&HostProf::onSig, &di)) base = (uintptr_t)di.dli_fbase;
        struct sigaction sa{}; sa.sa_sigaction = onSig; sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigaction(SIGPROF, &sa, nullptr);
        std::thread([this] {
            auto last = std::chrono::steady_clock::now();
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                syscall(SYS_tgkill, getpid(), tid, SIGPROF);
                if (std::chrono::steady_clock::now() - last >= std::chrono::seconds(30)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));   // (the last signal handled)
                    report();
                    last = std::chrono::steady_clock::now();
                }
            }
        }).detach();
    }
    void dump() { report(); }
};
void hostProfStart(const char* p) { HostProf::instance().start(p); }
void hostProfDump() { HostProf::instance().dump(); }
#else
void hostProfStart(const char*) {}
void hostProfDump() {}
#endif
void loadTotalsDump();
} // namespace
// The game is ending: give the display and the wheel back before the process goes. Ending with the
// GL context alive in a full-screen window left Delo's desktop darker (HDR) until the graphics driver
// was reset, after Exit game as after a crash (crashReport does the same). The wheel's forces go to
// nothing. The context is deleted where it is current (the GL thread), with a time limit: a GL
// thread that does not answer must not keep the game from ending.
void releaseForExit() {
    static std::atomic<bool> once{false};
    if (once.exchange(true)) return;
    x86::joyShutdown();
#if defined(_WIN32)
    if (gHostGl && gHostGl->ok()) {
        if (!d3d9gl::threaded()) gHostGl->releaseForExit();
        else {
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::thread([done] { d3d9gl::runOnGl([] { gHostGl->releaseForExit(); }, true); *done = true; }).detach();
            for (int i = 0; i < 200 && !*done; ++i) Sleep(10);
            if (!*done) std::fprintf(stderr, "[engine] the GL thread did not let go of the context in 2 s\n");
        }
    }
    if (gHost && gHost->windowed) {
        if (HWND w = (HWND)(uintptr_t)gHost->win.nativeWindow()) ShowWindowAsync(w, SW_HIDE);
    }
    ChangeDisplaySettingsA(nullptr, 0);
    std::fprintf(stderr, "[engine] display and controllers given back\n");
#endif
}
// Profiles and statistics, written when the process ends however it ends
// (frame limit, window closed, the engine's ExitProcess).
void engineExitDump() {
    static std::atomic<bool> done{false};
    if (!done) { x86::callSitesDump(); x86::verifyTotals(); }
    releaseForExit();
    if (done.exchange(true)) return;
    gProf.dump();
    hostProfDump();
    x86::semStatsDump();
    x86::fileStatsDump();
    x86::importProfDump();
    loadTotalsDump();
}
namespace {

#if defined(__linux__) && !defined(__ANDROID__)
extern "C" void _mcleanup(void) __attribute__((weak));
#endif

// The window for a back buffer: the same size, unless that does not fit on
// the desktop (or fullscreen), then scaled to fit with the aspect kept. The
// mouse is passed as fractions of the window, so it maps either way.
void windowSizeFor(int bw, int bh, bool fullscreen, int& ww, int& wh) {
    int maxW = 1 << 16, maxH = 1 << 16;
#if defined(_WIN32)
    RECT r;
    if (fullscreen) { maxW = GetSystemMetrics(SM_CXSCREEN); maxH = GetSystemMetrics(SM_CYSCREEN); }
    else if (SystemParametersInfoA(SPI_GETWORKAREA, 0, &r, 0)) { maxW = (r.right - r.left) - 16; maxH = (r.bottom - r.top) - 40; }
#else
    (void)fullscreen;
#endif
    ww = bw; wh = bh;
    if (fullscreen && maxW < (1 << 16)) { ww = maxW; wh = maxH; return; }
    if (ww > maxW || wh > maxH) {
        const double k = std::min((double)maxW / bw, (double)maxH / bh);
        ww = (int)(bw * k); wh = (int)(bh * k);
    }
}

// Where the time goes, every few seconds in the log: the engine's own work
// per frame (simulation, scripts, building the frame), drawing it on the
// card, and waiting for the frame cap.
struct Perf {
    using clk = std::chrono::steady_clock;
    clk::time_point last = clk::now(), leftPresent = clk::now();
    double engineMs = 0, drawMs = 0, paceMs = 0;
    uint64_t frames = 0, loadingFrames = 0;
    double upMs0 = 0, gl0 = 0, wait0 = 0, resumeWait = 0;
    uint64_t draws0 = 0;
    double glWait0 = 0, thread0 = 0;
    uint64_t syncs0 = 0, opens0 = 0, imp0 = 0;
    double file0 = 0, drw0 = 0, st0 = 0, buf0 = 0, pres0 = 0, progMs0 = 0;
    uint64_t progC0 = 0, progK0 = 0, progR0 = 0;
} gPerf;

// The engine's background loader is busy (0x47C3B0: the resource manager's
// flag at +0x106ED4, which LoadingScreen waits on).
bool engineLoading() {
    const uint32_t rm = x86::currentMachine() ? x86::currentMachine()->r32(0x618d48) : 0;
    return rm && x86::currentMachine()->r32(rm + 0x106ed4) != 0;
}

// Where the player waits, in the log as [load] lines: when the first frame came (the boot), every
// frame that took more than a quarter of a second (a section change loads on the main thread
// between two frames), and every stretch with the background loader's busy flag set. At exit a
// total. (Wall time, whatever the frame clock says.)
const Perf::clk::time_point gProcStart = Perf::clk::now();
struct LoadTotals { double stalls = 0, busy = 0; int nStalls = 0; bool first = true; uint64_t o = 0, r = 0, b = 0, scans = 0; double fms = 0, lms = 0; } gLoad;
void loadTimeline(uint64_t frame, Perf::clk::time_point now, bool loading) {
    gFrameCount.fetch_add(1, std::memory_order_relaxed);
    static Perf::clk::time_point prev = gProcStart, busyFrom;
    static bool busy = false;
    static uint64_t busyFrame = 0;
    static const double minStall = std::getenv("SLRR_LOAD_STALL_MS") ? std::atof(std::getenv("SLRR_LOAD_STALL_MS")) / 1000.0 : 0.25;
    const double gap = std::chrono::duration<double>(now - prev).count();
    const double at = std::chrono::duration<double>(now - gProcStart).count();
    if (gLoad.first) {
        gLoad.first = false;
        std::fprintf(stderr, "[load] first frame %.2f s after the start\n", at);
#if defined(__ANDROID__)
        std::fprintf(stderr, "[engine] running\n");   // (the Android launcher's loading cover waits for this word)
#endif
    } else if (gap >= minStall) {
        gLoad.stalls += gap; gLoad.nStalls++;
        // with what the file calls took since the frame before (all threads): a long frame that is
        // mostly file calls is the storage, one that is not is the engine's own work
        uint64_t o, r, b, scans; double fms;
        x86::fileCounters(o, r, b); x86::fileTimes(fms, scans);
        std::fprintf(stderr, "[load] frame %llu came %.2f s after the one before (at %.2f s); file calls %.2f s: %llu opens, %llu reads, %.1f MB, %llu folders listed (%.2f s)\n",
                     (unsigned long long)frame, gap, at, (fms - gLoad.fms) / 1000.0, (unsigned long long)(o - gLoad.o), (unsigned long long)(r - gLoad.r),
                     (b - gLoad.b) / 1048576.0, (unsigned long long)(scans - gLoad.scans), (x86::listingMs() - gLoad.lms) / 1000.0);
    }
    {   // (the counters as of this frame, for the next stall line)
        uint64_t o, r, b, scans; double fms;
        x86::fileCounters(o, r, b); x86::fileTimes(fms, scans);
        gLoad.o = o; gLoad.r = r; gLoad.b = b; gLoad.scans = scans; gLoad.fms = fms; gLoad.lms = x86::listingMs();
    }
    // SLRR_LOAD_FRAMES=1: every frame of a load, how long it took and what it read
    static const bool perFrame = std::getenv("SLRR_LOAD_FRAMES") != nullptr;
    if (perFrame && (loading || busy)) {
        static uint64_t o0, r0, b0;
        uint64_t o, r, b; x86::fileCounters(o, r, b);
        std::fprintf(stderr, "[load] frame %llu %.1f ms, %llu opens, %llu reads, %.0f KB\n", (unsigned long long)frame, gap * 1000.0,
                     (unsigned long long)(o - o0), (unsigned long long)(r - r0), (b - b0) / 1024.0);
        o0 = o; r0 = r; b0 = b;
    }
    if (loading && !busy) { busy = true; busyFrom = now; busyFrame = frame; }
    if (!loading && busy) {
        busy = false;
        const double d = std::chrono::duration<double>(now - busyFrom).count();
        gLoad.busy += d;
        if (d >= minStall) std::fprintf(stderr, "[load] background loading, frames %llu-%llu: %.2f s (at %.2f s)\n",
                                        (unsigned long long)busyFrame, (unsigned long long)frame, d, at);
    }
    prev = now;
}
void loadTotalsDump() {
    const double at = std::chrono::duration<double>(Perf::clk::now() - gProcStart).count();
    std::fprintf(stderr, "[load] total: %.2f s run, %d stalls %.2f s, background loading %.2f s\n", at, gLoad.nStalls, gLoad.stalls, gLoad.busy);
}

void onPresent(uint64_t frame, void*) {
    Host& h = *gHost;
    h.frame = frame;
    x86::setEngineFrame(frame);
    const auto tIn = Perf::clk::now();
    gPerf.engineMs += std::chrono::duration<double, std::milli>(tIn - gPerf.leftPresent).count();
    // While the engine loads, every frame is a step of the loader (each
    // frame takes a bounded number of finished jobs): no frame cap and no
    // waiting for the display's refresh then, as the original's loading
    // screen ran as fast as it could.
    const bool loading = engineLoading();
    x86::cpuSetLoading(loading);
    loadTimeline(frame, tIn, loading);
    {
        // The resource manager finishes at most [0x618D6C] loaded resources
        // a frame (20), so streaming while driving never costs a frame much.
        // Behind a loading screen that only makes loading take more frames,
        // each of which also builds the whole scene: there it takes many.
        // Streaming while driving also sets the busy flag, in short bursts:
        // only a load that has gone on for a second counts.
        static const uint32_t batch = std::getenv("SLRR_LOAD_BATCH") ? (uint32_t)std::atoi(std::getenv("SLRR_LOAD_BATCH")) : 1000;
        static int loadingFor = 0;
        loadingFor = loading ? loadingFor + 1 : 0;
        if (x86::M* cm = x86::currentMachine()) {
            // A loading screen says so: System.setLdPriority(1) sets [0x640920] (and the main loop
            // then pumps every finished load each frame): the big batch at once, not after a second.
            const bool ldPriority = cm->r32(0x640920) != 0;
            x86::cpuSetLoadScreen(loading && ldPriority && !x86::detMode());
            if (loading && ldPriority) applyPendingDetail(*cm);   // (passthrough.cpp)
            // (not in a deterministic run: those keep the frames their baselines were made with)
            const uint32_t want = (loadingFor > 60 || (loading && ldPriority && !x86::detMode())) && batch ? batch : 20;
            if (cm->r32(0x618d6c) != want) cm->w32(0x618d6c, want);
        }
    }
    // SLRR_SCRIPT_IDLE: the script's clock also waits while the loader thread still works (up to 300
    // frames at a time), so a click does not come before what it clicks has finished loading on a
    // machine that draws faster than it loads
    // (SLRR_SCRIPT_IDLE=N: only for the script's first N frames, the career's start, where the menu
    // and its dialogs still load in the background)
    static const long idleUntil = std::getenv("SLRR_SCRIPT_IDLE") ? std::atol(std::getenv("SLRR_SCRIPT_IDLE")) : 0;
    static int busyFrames = 0;
    if (!loading) {
        if ((long)h.scriptFrame >= idleUntil || x86::engineThreadsIdle() || ++busyFrames > 300) { h.scriptFrame++; busyFrames = 0; }
    }
    static int swapInterval = -1;
    static const bool noVsync = std::getenv("SLRR_FRAME_MS") != nullptr;   // a scripted run: no vsync either
    const int wantSwap = (loading || noVsync) ? 0 : 1;
    if (h.direct && swapInterval != wantSwap) { swapInterval = wantSwap; d3d9gl::runOnGl([n = swapInterval] { gHostGl->setSwapInterval(n); }, false); }
    int bw, bh;
    d3d9gl::backBufferSize(bw, bh);
    x86::setEngineWindowSize((uint32_t)bw, (uint32_t)bh);   // the engine's window is its back buffer
    const bool record = !h.opt.recordDir.empty() && h.opt.recordEvery > 0 && frame % (uint64_t)h.opt.recordEvery == 0;
    // The window is the engine's back buffer, whatever video mode the game's
    // options chose (Window::present only blits a frame of its own size, so
    // a mismatch left the window white): resize it to the new mode.
    if (h.windowed) {
        // full screen: what the game's options ask for (its device's
        // Windowed flag), unless the command line or Alt+Enter says otherwise
        const bool wantFs = h.fsOverride >= 0 ? h.fsOverride == 1
                          : !h.opt.windowed && (h.opt.fullscreen || d3d9gl::wantsFullscreen());
        const bool wasFs = h.win.fullscreen();
        if (wantFs || wasFs) h.win.setFullscreen(wantFs);   // (also puts a full screen window back over the monitor)
        int ww, wh;
        if (h.win.fullscreen()) {
            // the window covers the monitor; the frame is fitted into it, never the other way
            int cw, ch;
            if (h.win.clientSize(cw, ch) && (cw != h.winW || ch != h.winH || !wasFs)) {
                h.winW = cw; h.winH = ch;
                std::fprintf(stderr, "[engine] full screen %dx%d for a %dx%d back buffer\n", cw, ch, bw, bh);
            }
            ww = h.winW; wh = h.winH;
        } else windowSizeFor(bw, bh, false, ww, wh);
        if (wasFs && !h.win.fullscreen()) { int cw, ch; if (h.win.clientSize(cw, ch)) { h.winW = cw; h.winH = ch; } }
        if (!h.win.fullscreen() && (ww != h.winW || wh != h.winH)) {
            if (h.win.resize(ww, wh)) {
                h.winW = ww; h.winH = wh;
                std::fprintf(stderr, "[engine] window %dx%d for a %dx%d back buffer\n", ww, wh, bw, bh);
            } else if (!h.direct) { h.windowed = false; std::fprintf(stderr, "[engine] could not resize the window to %dx%d\n", ww, wh); }
        }
    }
    // The frame to the window: with the render thread, queued behind the frame's draws and handed
    // over with them (from here, while this thread has the CPU: the recording is the engine's)
    const auto tDraw = Perf::clk::now();
    // The pointer: Windows' arrow in a window (hidden while the game hides its own, driving); in
    // full screen the driver puts the picture over that arrow, so the host draws one instead, at
    // the mouse as it is when the frame goes out
    static bool lastFsPtr = false;
    const bool wantPtr = x86::engineWantsPointer();
    int ptrX = -1, ptrY = -1;
    if (h.windowed) {
        const bool shown = wantPtr;
        if (shown != h.win.pointerShown() || h.win.fullscreen() != lastFsPtr) { h.win.setPointerShown(shown); h.win.refreshPointer(); }
        lastFsPtr = h.win.fullscreen();
#if defined(_WIN32)
        if (wantPtr && h.win.fullscreen()) {
            POINT p;
            if (GetCursorPos(&p) && ScreenToClient((HWND)(uintptr_t)h.win.nativeWindow(), &p)) { ptrX = p.x; ptrY = p.y; }
        }
#endif
    }
    if (h.direct) {
        const int ww = h.winW, wh = h.winH;
        d3d9gl::runOnGl([ww, wh, ptrX, ptrY] {
            const auto t0 = std::chrono::steady_clock::now();
            d3d9gl::presentToDefault(ww, wh);
            if (ptrX >= 0) d3d9gl::drawPointer(ptrX, ptrY, ww, wh);
            gHostGl->present();
            d3d9gl::notePresentMs(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }, false);
    }
    d3d9gl::submitFrame();
    gPerf.drawMs += std::chrono::duration<double, std::milli>(Perf::clk::now() - tDraw).count();
    // the main thread is outside engine code until it returns from Present:
    // the loader thread gets the CPU meanwhile
    const int cpu = x86::cpuSuspend();
    if ((h.windowed && !h.direct) || record) {
        Image im; int w, hh;
        if (d3d9gl::readFrame(im.rgba, w, hh)) {
            im.width = (uint32_t)w; im.height = (uint32_t)hh;
            if (h.windowed && !h.direct) {
                if (w == h.winW && hh == h.winH) h.win.present(im.rgba.data(), w, hh);
                else {
                    // the window is smaller than the frame: nearest-neighbour down to it
                    static std::vector<uint8_t> scaled;
                    scaled.resize((size_t)h.winW * h.winH * 4);
                    for (int y = 0; y < h.winH; ++y) {
                        const int sy = y * hh / h.winH;
                        for (int x = 0; x < h.winW; ++x)
                            std::memcpy(&scaled[((size_t)y * h.winW + x) * 4], &im.rgba[((size_t)sy * w + (size_t)(x * w / h.winW)) * 4], 4);
                    }
                    h.win.present(scaled.data(), h.winW, h.winH);
                }
            }
            if (record) {
                char path[1024];
                std::snprintf(path, sizeof path, "%s/engine%06llu.png", h.opt.recordDir.c_str(), (unsigned long long)frame);
                // SLRR_SHOT_HASH: a hash of the frame in the log instead of the picture (the runs compared by
                // tools/gh_detcheck.py need only that, and two dozen runs of PNGs filled the PC's disk)
                static const bool shotHash = std::getenv("SLRR_SHOT_HASH") != nullptr;
                if (shotHash) {
                    uint64_t fh = 1469598103934665603ull;
                    for (uint8_t b : im.rgba) fh = (fh ^ b) * 1099511628211ull;
                    std::fprintf(stderr, "[shot] frame %llu %016llx\n", (unsigned long long)frame, (unsigned long long)fh);
                } else writePng(path, im);
                static const auto t0 = std::chrono::steady_clock::now();
                std::printf("frame %llu -> %s (%.1f s, heap at %08x, %llu MB in use)\n", (unsigned long long)frame, path,
                            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), x86::space().heapNext, (unsigned long long)(x86::space().heapInUse >> 20));
                std::fflush(stdout);
            }
        }
    }
    h.poll(bw, bh);
    {
        static const char* hp = std::getenv("SLRR_HOSTPROF");
        static const long hpFrom = std::getenv("SLRR_HOSTPROF_FROM") ? std::atol(std::getenv("SLRR_HOSTPROF_FROM")) : -1;
        if (hp && hpFrom >= 0 && (long)frame == hpFrom) hostProfStart(hp);
    }
    if (!h.opt.wavPath.empty()) audioAdvance(1.f / (h.opt.fps > 0 ? (float)h.opt.fps : 60.f));
    if (h.opt.frames > 0 && frame >= (uint64_t)h.opt.frames) {
        const auto st = d3d9gl::stats();
        std::printf("engine: %llu frames, %llu draws, %llu programs\n", (unsigned long long)st.frames, (unsigned long long)st.draws, (unsigned long long)st.programs);
        std::fflush(stdout); std::fflush(stderr);
        engineExitDump();
#if defined(__linux__) && !defined(__ANDROID__)
        if (_mcleanup) _mcleanup();   // a -pg build: write gmon.out
#endif
        std::fflush(stdout); std::fflush(stderr);
        std::_Exit(0);
    }
    const auto tPace = Perf::clk::now();
    // a scripted run on the frame clock (SLRR_FRAME_MS) does not wait for real time: as fast as it goes
    static const bool frameClock = std::getenv("SLRR_FRAME_MS") != nullptr;
    if (h.opt.fps > 0 && !loading && !frameClock) {
        const auto period = std::chrono::microseconds(1000000 / h.opt.fps);
        const auto next = h.last + period;
        const auto now = std::chrono::steady_clock::now();
        if (next > now) std::this_thread::sleep_for(next - now);
        h.last = std::max(next, now - period);
    } else h.last = std::chrono::steady_clock::now();
    if (loading) std::this_thread::yield();   // the loader thread's turn
    // SLRR_STATE_HASH=N: every N frames a hash of the engine's memory (the exe's image and the heap,
    // not the stacks): with SLRR_DETERMINISTIC two runs that do the same have the same hashes, so a
    // run with rewrites native can be held against the translation's, all of its state at once
    static const long stateEvery = std::getenv("SLRR_STATE_HASH") ? std::atol(std::getenv("SLRR_STATE_HASH")) : 0;
    if (stateEvery > 0 && frame % (uint64_t)stateEvery == 0) {
        auto stacks = x86::threadStacks();
        std::sort(stacks.begin(), stacks.end());
        const uint8_t* base = x86::space().base;
        uint64_t hsh = 1469598103934665603ull;
        auto mixRange = [&](uint32_t lo, uint32_t hi) {
            for (uint32_t a = lo; a + 8 <= hi; a += 8) { uint64_t v; std::memcpy(&v, base + a, 8); hsh = (hsh ^ v) * 1099511628211ull; hsh ^= hsh >> 29; }
        };
        mixRange(0x400000u, 0x7c0000u);   // the exe's image (3.75 MB in both exes)
        uint32_t at = 0x10000000u;
        const uint32_t end = x86::space().heapNext & ~7u;
        for (const auto& st : stacks) { if (st.first > at && st.first <= end) mixRange(at, st.first); at = std::max(at, st.second); }
        if (at < end) mixRange(at, end);
        std::fprintf(stderr, "[state] frame %llu %016llx heap %08x\n", (unsigned long long)frame, (unsigned long long)hsh, end);
    }
    if (x86::detMode()) {
        x86::detFrame();   // the loader's turn, decided by the objects' state alone
        // the sound buffers' play cursors move by the frame clock, not by the sound card's
        static std::vector<float> scratch;
        static double carry = 0;
        const double fms = std::getenv("SLRR_FRAME_MS") ? std::atof(std::getenv("SLRR_FRAME_MS")) : 1000.0 / 60.0;
        carry += fms * 44.1;
        const int n = (int)carry; carry -= n;
        if (n > 0) { scratch.resize((size_t)n * 2); x86::dsMix(scratch.data(), n, 44100); }
    }
    const double w1 = x86::cpuWaitedMs();
    x86::cpuResume(cpu);
    gPerf.resumeWait += x86::cpuWaitedMs() - w1;
    const auto tOut = Perf::clk::now();
    gPerf.paceMs += std::chrono::duration<double, std::milli>(tOut - tPace).count();
    gPerf.frames++; if (loading) gPerf.loadingFrames++;
    // SLRR_DRAW_ALL: draw every frame of a nodraw run (what is drawn into textures, such as
    // the paint mode's strokes, is kept between frames and is lost on frames not drawn)
    static const bool drawAll = std::getenv("SLRR_DRAW_ALL") != nullptr;
    {
        const bool recordFrame = h.opt.recordEvery > 0 && (frame + 1) % (uint64_t)h.opt.recordEvery == 0;
        bool draw = !h.opt.nodraw || drawAll || recordFrame;
        // Behind a loading screen (System.setLdPriority(1): [0x640920]) the engine draws the world
        // every frame and covers it up. The GL side of that is only drawn every 100 ms (the
        // dialog's text still flashes; a frame not drawn presents the last one again): at 2560x1440
        // it was 10-13 ms of every loading frame. SLRR_LOAD_DRAW=1: every frame drawn.
        static const bool loadDraw = std::getenv("SLRR_LOAD_DRAW") && std::atoi(std::getenv("SLRR_LOAD_DRAW"));
        static Perf::clk::time_point lastDrawn;
        if (draw && !recordFrame && !loadDraw && loading && !x86::detMode()) {   // (by the clock: not deterministic)
            x86::M* cm = x86::currentMachine();
            if (cm && cm->r32(0x640920) != 0 && tOut - lastDrawn < std::chrono::milliseconds(100)) draw = false;
        }
        if (draw) lastDrawn = tOut;
        d3d9gl::setDrawing(draw);
    }
    gPerf.leftPresent = tOut;
    const double span = std::chrono::duration<double>(tOut - gPerf.last).count();
    if (span >= 5.0 && gPerf.frames) {
        const auto st = d3d9gl::stats();
        const double n = (double)gPerf.frames;
        const double waitAll = x86::cpuWaitedMs() - gPerf.wait0, waitIn = waitAll - gPerf.resumeWait, gl = st.glMs - gPerf.gl0;
        // the file calls of all engine threads, per frame (on a phone's shared storage, much of a load)
        double fms; uint64_t fscans, fopens, freads, fbytes;
        x86::fileTimes(fms, fscans); x86::fileCounters(fopens, freads, fbytes);
        char files[128];
        std::snprintf(files, sizeof files, ", file calls %.1f ms (%.1f opens), %.0f Win32 calls", (fms - gPerf.file0) / n, (double)(fopens - gPerf.opens0) / n,
                      (double)(x86::importCalls() - gPerf.imp0) / n);
        // new shader programs in this span: compiled, from the cache, and what they took (all frames)
        char progs[160] = "";
        if (st.programsCompiled + st.programsCached > gPerf.progC0 + gPerf.progK0)
            std::snprintf(progs, sizeof progs, " (new programs: %llu compiled, %llu from the cache, %llu rejected by the driver, %.0f ms)", (unsigned long long)(st.programsCompiled - gPerf.progC0),
                          (unsigned long long)(st.programsCached - gPerf.progK0), (unsigned long long)(st.programsRejected - gPerf.progR0), st.programMs - gPerf.progMs0);
        const char* what = gPerf.loadingFrames ? (gPerf.loadingFrames == gPerf.frames ? "loading" : "loading part of the time") : "playing";
        if (st.threaded)   // (D3D: recording the calls; GL thread: drawing them, a frame behind; handing over: waiting for it)
            std::fprintf(stderr, "[perf] %.0f fps | per frame: engine code %.1f ms, D3D %.1f ms (%.1f answers waited for), handing the frame over %.1f ms (waiting for GL %.1f ms in all), GL thread %.1f ms busy (%.0f draws: %.1f ms, of it state %.1f%s; buffers %.1f, textures %.1f, presenting %.1f), waiting for the loader thread %.1f ms%s, cap %.1f ms | %s\n",
                         n / span, (gPerf.engineMs - gl - waitIn) / n, gl / n, (double)(st.syncs - gPerf.syncs0) / n, gPerf.drawMs / n, (st.waitMs - gPerf.glWait0) / n, (st.threadMs - gPerf.thread0) / n,
                         (double)(st.draws - gPerf.draws0) / n, (st.drawMs - gPerf.drw0) / n, (st.stateMs - gPerf.st0) / n, progs, (st.bufMs - gPerf.buf0) / n,
                         (st.uploadMs - gPerf.upMs0) / n, (st.presentMs - gPerf.pres0) / n, waitAll / n, files, (gPerf.paceMs - gPerf.resumeWait) / n, what);
        else
        std::fprintf(stderr, "[perf] %.0f fps | per frame: engine code %.1f ms, D3D-on-GL %.1f ms (textures %.1f, %.0f draws), waiting for the loader thread %.1f ms%s, present %.1f ms, cap %.1f ms | %s\n",
                     n / span, (gPerf.engineMs - gl - waitIn) / n, gl / n, (st.uploadMs - gPerf.upMs0) / n, (double)(st.draws - gPerf.draws0) / n, waitAll / n, files, gPerf.drawMs / n, (gPerf.paceMs - gPerf.resumeWait) / n,
                     what);
        {   // the engine's resource budget (ResourceEngine_GCSweep 0x537ED0 frees down when one is over)
            const uint8_t* B = x86::space().base;
            auto rd = [&](uint32_t a) { uint32_t v; std::memcpy(&v, B + a, 4); return v; };
            std::fprintf(stderr, "[res] textures %u of %u MB, vertices %u of %u MB, instances %u of %u\n",
                         rd(0x65c234) >> 20, rd(0x618d54) >> 20, rd(0x65bd44) >> 20, rd(0x618d4c) >> 20, rd(0x765f60), rd(0x618d5c));
            std::fflush(stderr);
    }
#if defined(__ANDROID__)
        {   // memory: what ends a run on a phone without a word (the system kills the biggest app)
            long pages = 0, res = 0;
            if (FILE* f = std::fopen("/proc/self/statm", "r")) { if (std::fscanf(f, "%ld %ld", &pages, &res) != 2) res = 0; std::fclose(f); }
            std::fprintf(stderr, "[mem] resident %ld MB\n", res * (long)getpagesize() / (1024 * 1024));
        }
#endif
        gPerf = Perf{};
        gPerf.upMs0 = st.uploadMs; gPerf.gl0 = st.glMs; gPerf.draws0 = st.draws; gPerf.wait0 = x86::cpuWaitedMs();
        gPerf.glWait0 = st.waitMs; gPerf.thread0 = st.threadMs; gPerf.syncs0 = st.syncs;
        gPerf.drw0 = st.drawMs; gPerf.st0 = st.stateMs; gPerf.buf0 = st.bufMs; gPerf.pres0 = st.presentMs;
        gPerf.progC0 = st.programsCompiled; gPerf.progK0 = st.programsCached; gPerf.progR0 = st.programsRejected; gPerf.progMs0 = st.programMs;
        { double f; uint64_t sc, o, r, b; x86::fileTimes(f, sc); x86::fileCounters(o, r, b); gPerf.file0 = f; gPerf.opens0 = o; gPerf.imp0 = x86::importCalls(); }
        gPerf.leftPresent = tOut;
    }
}

// The script that was running when the engine crashed, as the engine's own error report walks it
// (0x4190D0): thread+0x20 is the innermost frame; frame+4 the caller's, +0x2C the instruction (its
// line at +2), +0x34 the method (its class at +4: names at +0x24, its own name at +0x3C), +0x38 the
// method's name). Every read is checked, since what crashed may have left anything behind.
void printScriptStack(int fd, x86::M* m) {
    const uint32_t top = x86::space().heapNext;
    auto ok = [&](uint32_t a) { return (a >= 0x10000000u && a + 4 <= top) || (a >= 0x401000u && a < 0x7a0000u); };
    auto rd = [&](uint32_t a) -> uint32_t { return ok(a) ? m->r32(a) : 0u; };
    auto str = [&](uint32_t a, char* out, size_t n) {
        size_t k = 0;
        for (; k + 1 < n && ok(a + (uint32_t)k); ++k) { const char c = (char)m->r8(a + (uint32_t)k); if (!c) break; if (c < 32 || c > 126) return false; out[k] = c; }
        out[k] = 0;
        return k > 0;
    };
    auto walk = [&](uint32_t thread) {
        uint32_t f = rd(thread + 0x20);
        int shown = 0;
        for (int n = 0; n < 12 && ok(f); ++n) {
            const uint32_t at = rd(f + 0x2c), ref = rd(f + 0x34);
            if (!at || !ref) break;
            const uint32_t method = rd(ref + 4), table = rd(method + 0x24), idx = rd(method + 0x3c);
            auto entry = [&](uint32_t i) { return i < rd(table + 8) ? rd(rd(table + 0xc) + i * 4) : 0u; };
            const uint32_t nameRef = entry(idx), name = entry(rd(nameRef + 8));
            char meth[96], cls[96];
            if (!str(rd(f + 0x38), meth, sizeof meth) || !str(rd(name + 8), cls, sizeof cls)) break;
            char b[256];
            const int l = std::snprintf(b, sizeof b, "[engine] script: %s:%s (line %d)\n", cls, meth, (int)(int16_t)(rd(at) >> 16));
            if (l > 0) { if (fd >= 0) { ssize_t w = write(fd, b, (size_t)l); (void)w; } else std::fputs(b, stderr); }
            ++shown;
            f = rd(f + 4);
        }
        return shown;
    };
    if (walk(m->ebx)) return;                 // the interpreter (0x420FF0) keeps its thread there
    for (uint32_t k = 0; k < 4096; ++k) {     // deeper: somewhere up the engine's stack
        const uint32_t a = m->esp + k * 4;
        if (a < 0x10000u || a >= 0x10000000u) break;
        const uint32_t v = m->r32(a);
        if (v >= 0x10000000u && ok(v) && walk(v)) return;
    }
}

// The engine thread that crashed: its registers, and the blocks it last
// entered when the engine was built with X86_TRACE_PC.
void printMachine(int fd) {
    x86::M* m = x86::currentMachine();
    if (!m) return;
    char b[512];
    int l = std::snprintf(b, sizeof b, "[engine] eax %08x ecx %08x edx %08x ebx %08x esp %08x ebp %08x esi %08x edi %08x pc %08x heap %08x\n[engine] ring:",
                          m->eax, m->ecx, m->edx, m->ebx, m->esp, m->ebp, m->esi, m->edi, m->pc, x86::space().heapNext);
    if (l > 0) { if (fd >= 0) { ssize_t w = write(fd, b, (size_t)l); (void)w; } else std::fputs(b, stderr); }
    for (int k = 24; k >= 1; --k) {
        const uint64_t e = m->ring[(m->ringi - k) & 63];
        if (!e) continue;
        l = std::snprintf(b, sizeof b, " %08x", (uint32_t)e);
        if (l > 0) { if (fd >= 0) { ssize_t w = write(fd, b, (size_t)l); (void)w; } else std::fputs(b, stderr); }
    }
    if (fd >= 0) { ssize_t w = write(fd, "\n", 1); (void)w; } else std::fputs("\n", stderr);
    // the thread's SEH chain (fs:[0]): where the original would have gone with this fault. An
    // MSVC frame (_except_handler3) is {prev, handler, scope table, try level} below the frame's
    // ebp; each scope entry is {enclosing level, filter, handler}.
    const uint32_t lim = 0x40000000u;   // the stacks and the heap
    uint32_t rec = m->fsbase ? m->r32(m->fsbase) : 0xffffffffu;
    l = std::snprintf(b, sizeof b, "[engine] seh:");
    if (l > 0) { if (fd >= 0) { ssize_t w = write(fd, b, (size_t)l); (void)w; } else std::fputs(b, stderr); }
    for (int n = 0; n < 8 && rec != 0xffffffffu && rec >= 0x10000u && rec + 16 < lim; ++n) {
        const uint32_t h = m->r32(rec + 4), st = m->r32(rec + 8), lvl = m->r32(rec + 12);
        l = std::snprintf(b, sizeof b, " [%08x handler %08x level %d", rec, h, (int)lvl);
        if ((int)lvl >= 0 && lvl < 64 && st > 0x400000 && st < 0x7a0000)
            l += std::snprintf(b + l, sizeof b - (size_t)l, " filter %08x at %08x", m->r32(st + lvl * 12 + 4), m->r32(st + lvl * 12 + 8));
        l += std::snprintf(b + l, sizeof b - (size_t)l, "]");
        if (l > 0) { if (fd >= 0) { ssize_t w = write(fd, b, (size_t)l); (void)w; } else std::fputs(b, stderr); }
        rec = m->r32(rec);
    }
    if (fd >= 0) { ssize_t w = write(fd, "\n", 1); (void)w; } else std::fputs("\n", stderr);
    printScriptStack(fd, m);
}

// A crash in the translated engine: say where, so a log from a machine with
// no debugger can be mapped back to an engine function (f_XXXXXX) against
// the unstripped build. The frames are a scan of the stack for addresses in
// this executable's code - not exact, but the right functions are in it.
#if defined(_WIN32)
// room for the crash report on this thread when what ended was its stack
} // namespace
void keepStackForCrash() { ULONG n = 256 * 1024; SetThreadStackGuarantee(&n); }
namespace {
LONG WINAPI crashReport(EXCEPTION_POINTERS* ep) {
    const HMODULE mod = GetModuleHandleA(nullptr);
    const uintptr_t base = (uintptr_t)mod;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
    const uintptr_t end = base + nt->OptionalHeader.SizeOfImage;
    const uintptr_t pc = (uintptr_t)ep->ExceptionRecord->ExceptionAddress;
    std::fprintf(stderr, "\n[engine] CRASH: exception %08lx at %p (exe+%llx)", ep->ExceptionRecord->ExceptionCode,
                 (void*)pc, (unsigned long long)(pc - base));
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2)
        std::fprintf(stderr, " %s %p", ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
                     (void*)ep->ExceptionRecord->ExceptionInformation[1]);
    std::fprintf(stderr, "\n");
    std::fflush(stderr);   // (what follows can fault itself)
    printMachine(-1);
    std::fflush(stderr);
    // Give the display back first: a full-screen GL window dying with HDR on
    // can leave the desktop's brightness wrong until the driver is reset.
    if (HWND w = FindWindowA("SlrrVmWindow", nullptr)) {
        wglMakeCurrent(nullptr, nullptr);
        ShowWindow(w, SW_HIDE);
        ChangeDisplaySettingsA(nullptr, 0);
    }
    std::fprintf(stderr, "[engine] stack:");
#if defined(_M_X64) || defined(__x86_64__)
    const uintptr_t* sp = (const uintptr_t*)ep->ContextRecord->Rsp;
#else
    const uintptr_t* sp = (const uintptr_t*)ep->ContextRecord->Esp;
#endif
    int shown = 0;
    for (int i = 0; i < 4096 && shown < 40; ++i) {
        MEMORY_BASIC_INFORMATION mbi;
        if ((i & 511) == 0 && (!VirtualQuery(sp + i, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT)) break;
        const uintptr_t v = sp[i];
        if (v > base + 0x1000 && v < end) { std::fprintf(stderr, " exe+%llx", (unsigned long long)(v - base)); ++shown; }
    }
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}
// A check build: a rewrite crashing while it is checked goes back to the check (verifyRecover
// does nothing when no check is running, and the exception goes on to the report).
LONG WINAPI verifyCrash(EXCEPTION_POINTERS* ep) {
    const DWORD c = ep->ExceptionRecord->ExceptionCode;
    if (c == EXCEPTION_ACCESS_VIOLATION || c == EXCEPTION_INT_DIVIDE_BY_ZERO || c == EXCEPTION_ILLEGAL_INSTRUCTION ||
        c == EXCEPTION_ARRAY_BOUNDS_EXCEEDED || c == EXCEPTION_INT_OVERFLOW)
        x86::verifyRecover();
    return EXCEPTION_CONTINUE_SEARCH;
}
void installCrashReport() {
    keepStackForCrash();
    SetUnhandledExceptionFilter(crashReport);
#ifdef X86_WLOG
    AddVectoredExceptionHandler(1, verifyCrash);
#endif
}
#elif defined(__ANDROID__)
// Android: no backtrace(); where it was in the engine and the machine's state go to the log (the
// launcher shows it), then the signal is raised again so the system records it too.
void crashSignalAndroid(int sig, siginfo_t* si, void*) {
    x86::verifyRecover();
    char b[200];
    const uintptr_t a = (uintptr_t)si->si_addr, base = (uintptr_t)x86::space().base;
    const int l = (a >= base && a - base < (1ull << 32))
        ? std::snprintf(b, sizeof b, "\n[engine] CRASH: signal %d at engine address %08llx\n", sig, (unsigned long long)(a - base))
        : std::snprintf(b, sizeof b, "\n[engine] CRASH: signal %d at %p\n", sig, si->si_addr);
    if (l > 0) { ssize_t w = write(2, b, (size_t)l); (void)w; }
    printMachine(2);
    usleep(400 * 1000);   // (the log's reader thread writes it to the file)
    signal(sig, SIG_DFL);
    raise(sig);
}
void installCrashReport() {
    struct sigaction sa = {};
    sa.sa_sigaction = crashSignalAndroid;
    sa.sa_flags = SA_ONSTACK | SA_SIGINFO;
    static char altstack[1 << 16];
    stack_t ss = {}; ss.ss_sp = altstack; ss.ss_size = sizeof altstack;
    sigaltstack(&ss, nullptr);
    sigaction(SIGSEGV, &sa, nullptr); sigaction(SIGBUS, &sa, nullptr); sigaction(SIGFPE, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr); sigaction(SIGABRT, &sa, nullptr);
}
#else
void crashSignal(int sig, siginfo_t* si, void*) {
    x86::verifyRecover();   // a rewrite under check crashed: back to the check
    void* fr[64];
    const int n = backtrace(fr, 64);
    char b[160];
    const uintptr_t a = (uintptr_t)si->si_addr, base = (uintptr_t)x86::space().base;
    const int l = (a >= base && a - base < (1ull << 32))
        ? std::snprintf(b, sizeof b, "\n[engine] CRASH: signal %d at engine address %08llx\n", sig, (unsigned long long)(a - base))
        : std::snprintf(b, sizeof b, "\n[engine] CRASH: signal %d at %p\n", sig, si->si_addr);
    if (l > 0) { ssize_t w = write(2, b, (size_t)l); (void)w; }
    if (*x86::verifyCurrent()) { const int k = std::snprintf(b, sizeof b, "[engine] during the check of %s\n", x86::verifyCurrent()); if (k > 0) { ssize_t w = write(2, b, (size_t)k); (void)w; } }
    printMachine(2);
    backtrace_symbols_fd(fr, n, 2);
    std::_Exit(128 + sig);
}
void installCrashReport() {
    if (std::getenv("SLRR_NO_CRASH_REPORT")) return;
    struct sigaction sa = {};
    sa.sa_sigaction = crashSignal;
    sa.sa_flags = SA_ONSTACK | SA_SIGINFO;
    static char altstack[1 << 16];
    stack_t ss = {}; ss.ss_sp = altstack; ss.ss_size = sizeof altstack;
    sigaltstack(&ss, nullptr);
    sigaction(SIGSEGV, &sa, nullptr); sigaction(SIGBUS, &sa, nullptr); sigaction(SIGFPE, &sa, nullptr); sigaction(SIGILL, &sa, nullptr);
}
#endif

// A phone has cores of two or three speeds, and the scheduler may leave the engine's thread on a
// slow one: it does most of a frame's work on one thread, so it goes to the fastest cores (those
// with the highest top clock), the GL thread to the two fastest kinds. SLRR_AFFINITY=0: left alone.
#if defined(__ANDROID__)
void pinToFastCores(const char* who, int tiers) {
    if (const char* e = std::getenv("SLRR_AFFINITY")) if (std::atoi(e) == 0) return;
    std::vector<std::pair<int, long>> cores;   // (cpu, top kHz)
    for (int c = 0; c < 32; ++c) {
        char path[96];
        std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE* f = std::fopen(path, "r");
        if (!f) continue;
        long khz = 0;
        if (std::fscanf(f, "%ld", &khz) == 1 && khz > 0) cores.push_back({c, khz});
        std::fclose(f);
    }
    std::vector<long> speeds;
    for (auto& c : cores) if (std::find(speeds.begin(), speeds.end(), c.second) == speeds.end()) speeds.push_back(c.second);
    std::sort(speeds.rbegin(), speeds.rend());
    if (speeds.size() < 2) return;   // all alike (or unreadable): nothing to choose
    const long floor = speeds[std::min<size_t>((size_t)tiers, speeds.size()) - 1];
    cpu_set_t set; CPU_ZERO(&set);
    std::string list;
    for (auto& c : cores) if (c.second >= floor) { CPU_SET(c.first, &set); list += (list.empty() ? "" : ",") + std::to_string(c.first); }
    if (list.empty()) return;
    const int r = sched_setaffinity(0, sizeof set, &set);
    std::fprintf(stderr, "[cpu] %s on cores %s (top %.2f GHz, %zu speeds)%s\n", who, list.c_str(), speeds[0] / 1e6, speeds.size(), r ? " - refused" : "");
}
#else
void pinToFastCores(const char*, int) {}
#endif

} // namespace

// One script error, over and over with no frame shown in between: the interpreter is in a loop it
// will not leave (its value stack went out of step, 2026-12-17), and the game stands still behind a
// full-screen window while error.log grows. Say where it is and end.
void engineErrorLoop(x86::M& m, const char* text, uint64_t times) {
    std::fprintf(stderr, "\n[engine] STOPPED: the same script error %llu times without a frame: %.300s\n", (unsigned long long)times, text);
    std::fflush(stderr);
    printMachine(-1);
    std::fprintf(stderr, "[engine] called from:");
    for (uint32_t a = m.esp, n = 0; n < 60 && a < m.esp + 0x6000; a += 4) {
        const uint32_t v = m.r32(a);
        if (v >= 0x401000u && v < 0x5f0000u && x86::space().base[v - 5] == 0xe8) { std::fprintf(stderr, " %08x", v); ++n; }
    }
    std::fprintf(stderr, "\n");
    std::fflush(stdout); std::fflush(stderr);
#if defined(_WIN32)
    if (HWND w = FindWindowA("SlrrVmWindow", nullptr)) { ShowWindow(w, SW_HIDE); ChangeDisplaySettingsA(nullptr, 0); }
#endif
    std::_Exit(3);
}

bool engineAvailable() { return true; }

int runEngine(const std::string& root, const EngineOptions& o) {
    static Host host;
    gHost = &host;
    installCrashReport();
    if (const char* pp = std::getenv("SLRR_PROFILE")) gProf.start(pp);
    if (const char* hp = std::getenv("SLRR_HOSTPROF")) if (!std::getenv("SLRR_HOSTPROF_FROM")) hostProfStart(hp);
#if defined(__ANDROID__)
    pinToFastCores("engine thread", 1);
    if (!std::getenv("SLRR_HOSTPROF")) hostProfStart(nullptr);   // on by default on a phone (=0: off)
#endif
#if defined(_WIN32)
    // Draw at the monitor's real resolution. A program that does not say it
    // is DPI aware gets its window bitmap-stretched by Windows at any display
    // scale above 100%, which blurs every pixel the game draws.
    {
        typedef BOOL (WINAPI *SetCtx)(HANDLE);
        const HMODULE u32 = GetModuleHandleA("user32.dll");
        SetCtx f = u32 ? (SetCtx)(void*)GetProcAddress(u32, "SetProcessDpiAwarenessContext") : nullptr;
        if (!f || !f((HANDLE)(intptr_t)-4 /* PER_MONITOR_AWARE_V2 */)) SetProcessDPIAware();
    }
    // what the original does first: 1 ms timer resolution. Without it every
    // Sleep and timed wait the engine and its loader make (and the frame
    // pacing) is rounded up to Windows' 15.6 ms tick.
    timeBeginPeriod(1);
    // Ctrl+C (or closing the console) ends the run at once, as closing the window does: through
    // the C runtime's exit, the static threads still running (the sound) made it end in
    // std::terminate ("[engine] terminated: unknown")
    SetConsoleCtrlHandler([](DWORD) -> BOOL {
        std::fprintf(stderr, "[engine] stopped from the console\n");
        std::fflush(stdout); std::fflush(stderr);
        engineExitDump();
        std::_Exit(0);
    }, TRUE);
#endif
    host.opt = o;
    if (!x86::space().init(root + "/Slrr_GI.exe")) { std::fprintf(stderr, "engine: %s\n", x86::space().error.c_str()); return 1; }
    x86::setGameRoot(root);
    x86::setEngineWindowSize((uint32_t)o.width, (uint32_t)o.height);
    host.px = host.lastPx = o.width * 0.5f; host.py = host.lastPy = o.height * 0.5f;

    // a GL context for the engine's renderer (offscreen; frames are read back)
    // the window first, so GL can draw straight into it
    if (!o.headless && host.win.open(o.width, o.height, "Street Legal Racing: Redline", o.fullscreen)) {
        host.windowed = true;
        host.win.setEscQuits(false);
        host.winW = o.width; host.winH = o.height;
    }
    static GlRenderer gl;
    gHostGl = &gl;
    std::string err;
    bool glOk = false;
    if (host.windowed && !std::getenv("SLRR_ENGINE_READBACK")) {
        GlTarget tgt;
#if defined(_WIN32)
        tgt.platform = GlTarget::kWin32;
        tgt.nativeWindow = (void*)(uintptr_t)host.win.nativeWindow();
#elif defined(__ANDROID__)
        tgt.platform = GlTarget::kAndroid;
        tgt.nativeWindow = (void*)(uintptr_t)host.win.nativeWindow();
#else
        tgt.platform = GlTarget::kX11;
        tgt.nativeDisplay = host.win.nativeDisplay();
        tgt.nativeWindow = (void*)(uintptr_t)host.win.nativeWindow();
#endif
        glOk = gl.init(o.width, o.height, &err, &tgt) && gl.windowed();
        host.direct = glOk;
#if defined(__ANDROID__)
        // the app sent to the background and back: the same context on the new window
        // (where GL is: the render thread's, once it has one)
        if (glOk) slrrSetSurfaceHooks([] { d3d9gl::runOnGl([] { gHostGl->rebindWindow(nullptr); }, true); },
                                      [](void* w) { bool ok = false; d3d9gl::runOnGl([&] { ok = gHostGl->rebindWindow(w); }, true); return ok; });
#endif
        if (!glOk) std::fprintf(stderr, "[engine] GL in the window: %s; reading frames back instead\n", err.c_str());
    }
    if (!glOk && !gl.init(o.width, o.height, &err)) { std::fprintf(stderr, "engine: no GL (%s)\n", err.c_str()); return 1; }
    std::fprintf(stderr, "[engine] GL: %s (%s)\n", gl.info().c_str(), host.direct ? "drawing into the window" : "frames read back");
    if (!d3d9gl::init(&err)) { std::fprintf(stderr, "engine: %s\n", err.c_str()); return 1; }
    d3d9gl::setStretch(o.stretch);
    d3d9gl::setPresentCallback(onPresent, nullptr);
    x86::setComObserver(d3d9gl::observe);
    // GL on a thread of its own: the engine's next frame runs while GL draws this one
    d3d9gl::startThread([] { gHostGl->doneCurrent(); }, [] { pinToFastCores("GL thread", 2); return gHostGl->makeCurrent(); });
    x86::setInputProvider(&host);
    // game controllers (wheels, pads) through DirectInput, for play; not for scripted or deterministic runs
    // (SLRR_JOY_SCRIPTED=1: in a scripted run too, to see the force feedback a drive makes)
    if (host.windowed && !x86::detMode() && ((o.clicks.empty() && o.keys.empty()) || std::getenv("SLRR_JOY_SCRIPTED")))
        x86::setJoyProvider(x86::makeDinputJoyProvider((void*)(uintptr_t)host.win.nativeWindow()));

    // sound: the engine's DirectSound buffers, mixed into the host's device
    audioSetRoot(root);
    audioSetExternalSource([](float* out, int frames) {
        if (x86::detMode()) return;   // the cursors move by the frame (onPresent); the sound card gets silence
        x86::dsMix(out, frames, 44100);
    });
    if (!o.wavPath.empty()) audioDumpTo(o.wavPath);
    else { std::string why; if (!audioOpen(&why)) std::fprintf(stderr, "engine: no sound (%s)\n", why.c_str()); }

    if (!host.windowed && o.recordDir.empty() && o.frames == 0)
        std::fprintf(stderr, "engine: no window and nothing recorded (pass record DIR or frames N)\n");

    // the engine's main thread: the C runtime's static constructors, then
    // its WinMain (resources, game, device, the main loop)
    static x86::M m;
    x86::initMachine(m, 0x0fe00000u);
    // The resource budget. The original read it from Config (mem_texture_max 80 MB ...); the GI exe
    // took those stores out (0x427FC7...) and left 1000 MB for textures and vertices, freeing down
    // to nothing, so a long drive keeps every map piece and car it ever met (Delo: the streaming
    // "needs to be cleaned more often"; 1.5 GB resident on a phone after an hour). The host sets a
    // budget the sweep keeps to: max and min in MB for textures and vertices (SLRR_RES_BUDGET=
    // "tmax tmin vmax vmin"; "off" leaves the exe's).
    {
#if defined(__ANDROID__)
        uint32_t tmax = 320, tmin = 192, vmax = 192, vmin = 96;
#else
        uint32_t tmax = 768, tmin = 448, vmax = 384, vmin = 192;
#endif
        const char* e = std::getenv("SLRR_RES_BUDGET");
        if (!(e && !std::strcmp(e, "off"))) {
            if (e) std::sscanf(e, "%u %u %u %u", &tmax, &tmin, &vmax, &vmin);
            uint8_t* B = x86::space().base;
            auto wr = [&](uint32_t a, uint32_t v) { std::memcpy(B + a, &v, 4); };
            wr(0x618d54, tmax << 20); wr(0x618d58, tmin << 20); wr(0x618d4c, vmax << 20); wr(0x618d50, vmin << 20);
            std::fprintf(stderr, "[res] budget: textures %u MB (freed down to %u), vertices %u MB (down to %u)\n", tmax, tmin, vmax, vmin);
        }
    }
    x86::cpuSetMain();
    x86::cpuAcquire();
    for (uint32_t f : kStaticInit) x86::call(m, f, 0, {}, true);
    x86::call(m, 0x58c700, 0, {});
    std::printf("engine: main returned\n");
    std::fflush(stdout);
    engineExitDump();
#if defined(__ANDROID__)
    return 0;   // android_main finishes the activity; the process ends after Android takes the window back
#else
    std::_Exit(0);
#endif
}

} // namespace slrr

#else   // built without the translated engine or without GL
#include <cstdio>

namespace slrr {
bool engineAvailable() { return false; }
int runEngine(const std::string&, const EngineOptions&) {
    std::fprintf(stderr, "this build has no translated engine (src/gen) or no GL\n");
    return 1;
}
} // namespace slrr

#endif
