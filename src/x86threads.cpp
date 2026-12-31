// Threads and synchronisation for translated engine code. The engine runs a
// loader thread and others; each CreateThread starts a host thread with its
// own machine and stack on the shared address space, and the Win32 waitable
// objects are real ones, so the original's threading behaves as it did.
#include "x86host.h"
#include "x86verify.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#if defined(__ANDROID__)
#include <pthread.h>
#endif
#include <vector>

namespace slrr {
namespace gh { extern x86::M* gm; extern uint32_t gEsp0; }   // what the running gh rewrite works on (native/gh/gh.h)
namespace x86 {
// a thread's own gm/gEsp0 while another thread has the CPU
struct GhRegs { M* m = nullptr; uint32_t e = 0; };
static GhRegs ghTake() { GhRegs r; r.m = gh::gm; r.e = gh::gEsp0; return r; }
static void ghPut(const GhRegs& r) { gh::gm = r.m; gh::gEsp0 = r.e; }
static thread_local GhRegs tGh;

volatile int gCpuWanted = 0;
extern M* volatile gCpuOwner;

// ---- one CPU ----
// The engine was written for, and is only stable on, one processor: its
// loader thread and main thread share resource lists with no locking beyond
// what a single core's time slicing made safe (the old fix for SLRR's random
// crashes was to pin it to one core). Here every thread that runs engine
// code holds this ticket lock while it does; it is handed over (in arrival
// order) wherever a thread blocks or sleeps, and at Win32 calls once a thread
// has had it for a time slice while another waits. (SLRR_ENGINE_SMP=1, which turned it off, is
// gone: the gh rewrites' machine is a global that this lock's hand-over switches.)
namespace {
std::mutex gCpuMu;
std::condition_variable gCpuCv;
uint64_t gCpuNext = 0, gCpuServing = 0;
thread_local int tCpuHeld = 0;
thread_local std::chrono::steady_clock::time_point tCpuSince;
bool cpuOn() {
    static const bool told = std::getenv("SLRR_ENGINE_SMP") && std::fprintf(stderr, "[x86] SLRR_ENGINE_SMP is no longer supported: ignored\n");
    (void)told;
    return true;
}
// SLRR_DETERMINISTIC=1: the same run every time (see "deterministic scheduling" below). The ticket
// lock and its time slices are not used then: the main thread hands the CPU over itself.
bool detOn() { static const bool on = std::getenv("SLRR_DETERMINISTIC") && cpuOn(); return on; }
}
thread_local double tCpuWaitMs = 0;
// while a native rewrite is checked against its translation (x86verify) the
// thread keeps the CPU: another thread running between the two runs would
// see, or change, state the check is about to undo
thread_local int tNoYield = 0;
void cpuNoYield(int d) { tNoYield += d; }
thread_local bool tCpuMain = false;
double cpuWaitedMs() { return tCpuWaitMs; }
void cpuSetMain() { tCpuMain = true; }
bool cpuIsMain() { return tCpuMain; }
// how many times an engine thread other than the main one got the CPU, and a wakeup each time
// one of them blocks: what a main-thread Sleep that polls the loader waits for (see "Sleep")
std::atomic<uint64_t> gWorkerRan{0};
std::mutex gIdleMu;
std::condition_variable gIdleCv;
void cpuAcquire() {
    if (detOn()) return;
    if (!cpuOn() || tCpuHeld++) return;
    const auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(gCpuMu);
    const uint64_t t = gCpuNext++;
    if (gCpuServing != t) {
        __atomic_add_fetch(&gCpuWanted, 1, __ATOMIC_SEQ_CST);
        gCpuCv.wait(lk, [&] { return gCpuServing == t; });
        __atomic_sub_fetch(&gCpuWanted, 1, __ATOMIC_SEQ_CST);
    }
    tCpuSince = std::chrono::steady_clock::now();
    tCpuWaitMs += std::chrono::duration<double, std::milli>(tCpuSince - t0).count();
    gCpuOwner = currentMachine();
    ghPut(tGh);
    if (!tCpuMain) gWorkerRan.fetch_add(1, std::memory_order_relaxed);
}
M* volatile gCpuOwner = nullptr;
M* cpuOwner() { return gCpuOwner; }
void (*gThreadStartHook)(M*) = nullptr;
void cpuRelease() {
    if (detOn()) return;
    if (!cpuOn() || !tCpuHeld || --tCpuHeld) return;
    gCpuOwner = nullptr;
    tGh = ghTake();
    std::lock_guard<std::mutex> lk(gCpuMu);
    ++gCpuServing;
    gCpuCv.notify_all();
}
// give it up entirely (however deeply held) for a blocking call; returns the depth to restore
void verifyAbortBlocking();   // x86verify.cpp
int cpuSuspend() {
    if (detOn() || !cpuOn() || !tCpuHeld) return 0;
    if (tNoYield) verifyAbortBlocking();   // a check cannot let other threads in: it gives up first
    const int d = tCpuHeld;
    tCpuHeld = 1;
    cpuRelease();
    return d;
}
void cpuResume(int d) {
    if (!d) return;
    cpuAcquire();
    tCpuHeld = d;
}
// The time slices: the main thread (the frame) runs up to 4 ms before it
// lets a waiting worker in; workers (the loader) give way after 1 ms while
// the game plays, so frames stay smooth, and after 8 ms while the engine is
// loading, when the loader's work is what everyone waits for.
std::atomic<bool> gCpuLoading{false}, gCpuLoadScreen{false};
void cpuSetLoading(bool on) { gCpuLoading = on; }
void cpuSetLoadScreen(bool on) { gCpuLoadScreen = on; }
// while a native rewrite is checked against its translation (x86verify) the
// thread keeps the CPU: another thread running between the two runs would
// see, or change, state the check is about to undo

void cpuMaybeYield() {
    if (detOn() || !cpuOn() || !tCpuHeld || !gCpuWanted || tNoYield) return;
    // Behind a loading screen the main thread's frame is wasted work and the loader's is what the
    // player waits for: there the main thread lets a waiting worker in after 0.1 ms (the city came
    // in 4.8 s instead of 16.8 s; SLRR_MAIN_SLICE_LOAD_US sets it)
    static const long mainLoadUs = std::getenv("SLRR_MAIN_SLICE_LOAD_US") ? std::atol(std::getenv("SLRR_MAIN_SLICE_LOAD_US")) : 100;
    const auto slice = tCpuMain ? std::chrono::microseconds(gCpuLoadScreen ? mainLoadUs : 4000) : std::chrono::microseconds(gCpuLoading ? 8000 : 1000);
    if (std::chrono::steady_clock::now() - tCpuSince < slice) return;
    cpuResume(cpuSuspend());
}
// From every translated block while another thread waits (the loader, nearly always while the city
// streams): look at the clock only every 4096th time. A block is a few nanoseconds and the clock
// (QueryPerformanceCounter) tens: every 64th, as it was, read it two million times a second - with
// the thread-local counter (an emulated TLS call per block on Windows) about 8% of the main thread.
// 4096 blocks are some tens of microseconds, against slices of 1 to 8 ms. (One thread runs engine
// code at a time, so a plain counter does.)
unsigned gPreemptN = 0;
void cpuPreempt() {
    if (++gPreemptN & 4095) return;
    cpuMaybeYield();
}

namespace {
enum Kind { K_SEM, K_EVENT, K_MUTEX, K_THREAD };
struct Obj {
    Kind kind;
    long count = 0, max = 0;       // semaphore
    bool manual = false, set = false;  // event; thread: set = finished
    uint32_t owner = 0; int rec = 0;   // mutex
};
std::mutex gMu;
std::condition_variable gCv;
std::map<uint32_t, std::shared_ptr<Obj>> gObjs;
// Waitable objects get handles of their own range: file handles count up
// from 0x1000 (x86files) and, after a few thousand opens, used to reach
// 0x5004 and up, where these started. Closing such a file closed the
// loader's semaphores; the loader then waited on handles that were gone,
// which return at once, and spun on the CPU for the rest of the game.
uint32_t gNext = 0x70000000;
// X86_SEM_STATS: per handle, who released it and how waits went (debugging)
struct SemStat { std::map<uint32_t, uint64_t> relBy; uint64_t refused = 0, waitNow = 0, waitBlock = 0, closed = 0; };
std::map<uint32_t, SemStat> gSemStat;
const bool gSemStatsOn = std::getenv("X86_SEM_STATS") != nullptr;
} // namespace
// SLRR_SLEEP_STATS=1: every Sleep the engine calls, by call site and thread (main or not): how
// many, the milliseconds asked for and the milliseconds it took. At exit.
struct SleepStat { uint64_t n = 0; double askedMs = 0, tookMs = 0; };
const bool gSleepStatsOn = std::getenv("SLRR_SLEEP_STATS") != nullptr;
std::mutex gSleepMu;
std::map<std::pair<uint32_t, bool>, SleepStat> gSleepStat;
void sleepStatsDump() {
    if (!gSleepStatsOn) return;
    std::lock_guard<std::mutex> lk(gSleepMu);
    for (auto& kv : gSleepStat)
        std::fprintf(stderr, "[sleep] from %08x (%s thread) x%llu, asked %.0f ms, took %.0f ms\n", kv.first.first,
                     kv.first.second ? "main" : "other", (unsigned long long)kv.second.n, kv.second.askedMs, kv.second.tookMs);
}
void semStatsDump() {
    sleepStatsDump();
    if (!gSemStatsOn) return;
    std::lock_guard<std::mutex> lk(gMu);
    for (auto& kv : gSemStat) {
        std::fprintf(stderr, "[sem] %x waits now %llu blocked %llu refused %llu closed %llu\n", kv.first, (unsigned long long)kv.second.waitNow, (unsigned long long)kv.second.waitBlock, (unsigned long long)kv.second.refused, (unsigned long long)kv.second.closed);
        for (auto& r : kv.second.relBy) std::fprintf(stderr, "[sem]    released from %08x x%llu\n", r.first, (unsigned long long)r.second);
    }
}
namespace {
std::atomic<uint32_t> gNextTid{100};
thread_local uint32_t tTid = 1;
thread_local std::map<uint32_t, uint32_t> tTls;
std::atomic<uint32_t> gNextTls{1};

struct CritSec { std::recursive_mutex mu; };
std::mutex gCsMu;
std::map<uint32_t, std::unique_ptr<CritSec>> gCs;
CritSec& cs(uint32_t a) {
    std::lock_guard<std::mutex> lk(gCsMu);
    auto& p = gCs[a];
    if (!p) p.reset(new CritSec);
    return *p;
}

uint32_t add(std::shared_ptr<Obj> o) {
    std::lock_guard<std::mutex> lk(gMu);
    const uint32_t h = gNext += 4;
    gObjs[h] = o;
    return h;
}

// Can thread tid (the calling one) take o now? (called with gMu held)
bool ready(Obj& o, uint32_t tid = tTid) {
    switch (o.kind) {
    case K_SEM: return o.count > 0;
    case K_EVENT: case K_THREAD: return o.set;
    case K_MUTEX: return o.rec == 0 || o.owner == tid;
    }
    return false;
}
void take(Obj& o, uint32_t tid = tTid) {
    switch (o.kind) {
    case K_SEM: o.count--; break;
    case K_EVENT: if (!o.manual) o.set = false; break;
    case K_MUTEX: o.owner = tid; o.rec++; break;
    case K_THREAD: break;
    }
}

// Engine threads other than the main one, and how many of them are blocked (in a wait or a Sleep):
// a scripted run can hold its clock while the loader thread still works (SLRR_SCRIPT_IDLE).
std::atomic<int> gEngineThreads{0}, gBlockedThreads{0};
struct Blocked {
    Blocked() { if (!tCpuMain) { gBlockedThreads++; gIdleCv.notify_all(); } }
    ~Blocked() { if (!tCpuMain) gBlockedThreads--; }
};


// ---- deterministic scheduling (SLRR_DETERMINISTIC=1) ----
// With the ticket lock, who runs when depends on the host's timing (time slices, which host thread
// woke first), so two runs of the same script drift apart. Here the main thread leads: the other
// engine threads (the loader) only run while it waits (in Present, a wait, a Sleep, a critical
// section), one at a time, the lowest thread id first, each until it blocks; the main thread goes on
// once none can run. A Sleep or a timed wait of another thread ends at the next frame boundary.
// Every decision is taken here, under gMu, from the objects' state: none from the host's timing.
enum DetSt { D_RUN, D_WANT, D_WAIT, D_SLEEP, D_CRIT, D_DONE };
struct DetT { DetSt st = D_WANT; std::vector<uint32_t> hs; bool all = false, timed = false; uint64_t gen = 0; uint32_t cs = 0, result = 0; };
std::map<uint32_t, DetT> gDet;    // the engine threads but the main one, by thread id
uint32_t gGrant = 0;              // the one running (0: the main thread)
uint64_t gGen = 0;                // frame boundaries so far
struct DetCs { uint32_t owner = 0; int rec = 0; };
std::map<uint32_t, DetCs> gDetCs;  // critical sections, by address

// is the wait on hs satisfied for tid? which handle (gMu held)
bool detCond(const std::vector<uint32_t>& hs, bool all, uint32_t tid, uint32_t& idx) {
    std::vector<Obj*> os;
    for (uint32_t h : hs) { auto it = gObjs.find(h); os.push_back(it == gObjs.end() ? nullptr : it->second.get()); }
    if (all) {
        for (Obj* o : os) if (o && !ready(*o, tid)) return false;
        idx = 0; return true;
    }
    for (size_t i = 0; i < os.size(); ++i) if (!os[i] || ready(*os[i], tid)) { idx = (uint32_t)i; return true; }
    return false;
}
void detTake(const std::vector<uint32_t>& hs, bool all, uint32_t tid, uint32_t idx) {
    for (size_t i = 0; i < hs.size(); ++i) {
        if (!all && i != idx) continue;
        auto it = gObjs.find(hs[i]);
        if (it != gObjs.end()) take(*it->second, tid);
    }
}
// can thread tid go on now? (and if so, it has what it waited for)
bool detEligible(uint32_t tid, DetT& t) {
    switch (t.st) {
    case D_WANT: return true;
    case D_WAIT: {
        uint32_t i = 0;
        if (detCond(t.hs, t.all, tid, i)) { detTake(t.hs, t.all, tid, i); t.result = i; return true; }
        if (t.timed && t.gen < gGen) { t.result = 0x102; return true; }
        return false;
    }
    case D_SLEEP: return t.gen < gGen;
    case D_CRIT: { DetCs& c = gDetCs[t.cs]; if (c.owner == 0) { c.owner = tid; c.rec = 1; return true; } return false; }
    default: return false;
    }
}
// the main thread: let the others run until none can; true if pred() holds then (else the ones in
// a Sleep or a timed wait are let go, as at a frame boundary, and it goes round again)
template <class P> bool detSchedule(std::unique_lock<std::mutex>& lk, P pred, bool boundary) {
    if (boundary) gGen++;
    for (long rounds = 0;; ++rounds) {
        for (;;) {
            uint32_t pick = 0;
            for (auto& kv : gDet) if (detEligible(kv.first, kv.second)) { pick = kv.first; break; }
            if (!pick) break;
            const GhRegs mine = ghTake();
            gGrant = pick; gDet[pick].st = D_RUN; gCv.notify_all();
            gCv.wait(lk, [] { return gGrant == 0; });
            ghPut(mine);
        }
        if (pred()) return true;
        bool sleepers = false;
        for (auto& kv : gDet) if (kv.second.st == D_SLEEP || (kv.second.st == D_WAIT && kv.second.timed)) sleepers = true;
        if (!sleepers || rounds > 100000) return false;
        gGen++;
    }
}
// another thread: give the CPU back (its state already set) and wait for its turn
void detPark(std::unique_lock<std::mutex>& lk) {
    const GhRegs mine = ghTake();
    gGrant = 0; gCv.notify_all();
    gCv.wait(lk, [] { return gGrant == tTid; });
    ghPut(mine);
}
uint32_t detWait(const std::vector<uint32_t>& hs, bool all, uint32_t ms) {
    {
        std::unique_lock<std::mutex> lk(gMu);
        uint32_t i = 0;
        if (detCond(hs, all, tTid, i)) { detTake(hs, all, tTid, i); return i; }
    }
    if (ms == 0) return 0x102;
    if (tNoYield) verifyAbortBlocking();   // a check cannot let other threads in: it gives up first
    std::unique_lock<std::mutex> lk(gMu);
    uint32_t i = 0;
    if (tCpuMain) {
        auto pred = [&] { return detCond(hs, all, tTid, i); };
        while (!detSchedule(lk, pred, false)) {
            if (ms != 0xffffffffu) return 0x102;
            static bool said = false;
            if (!said) { said = true; std::fprintf(stderr, "[x86] deterministic: the main thread waits for ever\n"); }
            gCv.wait_for(lk, std::chrono::milliseconds(10));
        }
        detTake(hs, all, tTid, i);
        return i;
    }
    DetT& t = gDet[tTid];
    t.st = D_WAIT; t.hs = hs; t.all = all; t.timed = ms != 0xffffffffu; t.gen = gGen;
    detPark(lk);
    return gDet[tTid].result;
}
} // namespace
// the main thread at the end of a frame (Present): the other threads run until they all wait
void detFrame() {
    if (!detOn() || !tCpuMain) return;
    std::unique_lock<std::mutex> lk(gMu);
    detSchedule(lk, [] { return true; }, true);
}
bool detMode() { return detOn(); }
std::vector<std::pair<uint32_t, uint32_t>> threadStacks();
namespace {

uint32_t wait(const std::vector<uint32_t>& hs, bool all, uint32_t ms) {
    if (detOn()) return detWait(hs, all, ms);
    std::unique_lock<std::mutex> lk(gMu);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    bool lastLook = false;
    int d = -1;   // the CPU, once given up to block
    auto finish = [&](uint32_t r) { lk.unlock(); if (d > 0) cpuResume(d); return r; };
    static int traceLeft = std::getenv("X86_WAIT_TRACE") ? std::atoi(std::getenv("X86_WAIT_TRACE")) : 0;
    if (traceLeft > 0) {
        --traceLeft;
        for (uint32_t h : hs) { auto it = gObjs.find(h); if (it == gObjs.end()) std::fprintf(stderr, "[wait] %x unknown ms %u\n", h, ms);
            else std::fprintf(stderr, "[wait] %x kind %d count %ld max %ld set %d manual %d ms %u\n", h, (int)it->second->kind, it->second->count, it->second->max, (int)it->second->set, (int)it->second->manual, ms); }
    }
    for (;;) {
        std::vector<std::shared_ptr<Obj>> os;
        for (uint32_t h : hs) { auto it = gObjs.find(h); os.push_back(it == gObjs.end() ? nullptr : it->second); }
        if (all) {
            bool ok = true;
            for (auto& o : os) if (o && !ready(*o)) ok = false;
            if (ok) { for (auto& o : os) if (o) take(*o); return finish(0); }
        } else {
            for (size_t i = 0; i < os.size(); ++i) {
                // a handle we never made (one in a snapshot of the original):
                // treat it as signalled, the thread that owned it is gone
                if (!os[i]) { if (gSemStatsOn) gSemStat[hs[i] | 0x80000000u].waitNow++; return finish((uint32_t)i); }
                if (ready(*os[i])) {
                    if (gSemStatsOn) { auto& st = gSemStat[hs[i]]; (d < 0 ? st.waitNow : st.waitBlock)++; }
                    take(*os[i]); return finish((uint32_t)i);
                }
            }
        }
        if (ms == 0 || lastLook) return finish(0x102);
        if (d < 0) {
            // about to block: let the other engine threads run meanwhile, then look again
            lk.unlock(); d = cpuSuspend(); lk.lock();
            continue;
        }
        Blocked b;
        if (ms == 0xffffffffu) gCv.wait(lk);
        else if (gCv.wait_until(lk, deadline) == std::cv_status::timeout) lastLook = true;   // a timeout only if still not signalled
    }
}

struct ThreadStart { uint32_t fn, param, handle, tid; };
std::vector<std::pair<uint32_t, uint32_t>> gThreadStacks;   // the other threads' stacks (SLRR_STATE_HASH leaves them out)
} // namespace
bool engineThreadsIdle() { return gBlockedThreads.load() >= gEngineThreads.load(); }
namespace {
void threadBody(ThreadStart st) {
    tTid = st.tid;
    gEngineThreads++;
    if (detOn()) { std::unique_lock<std::mutex> lk(gMu); gCv.wait(lk, [] { return gGrant == tTid; }); ghPut(GhRegs{}); }
    M m;
    const uint32_t stack = space().alloc(1u << 20, 4096);
    { std::lock_guard<std::mutex> lk(gMu); gThreadStacks.push_back({stack, stack + (1u << 20)}); }
    initMachine(m, stack + (1u << 20) - 64);
    if (gThreadStartHook) gThreadStartHook(&m);
    cpuAcquire();
    Fn f = lookup(st.fn);
    if (f) {
        m.push(st.param);
        m.push(0);
        f(m);
    } else {
        std::fprintf(stderr, "[x86] thread function %08x was not translated\n", st.fn);
        if (std::getenv("X86_ICALL_FATAL")) { std::fprintf(stderr, "[x86] ICALL %08x from thread\n", st.fn); std::exit(3); }
    }
    gEngineThreads--;
    while (tCpuHeld) cpuRelease();
    std::lock_guard<std::mutex> lk(gMu);
    auto it = gObjs.find(st.handle);
    if (it != gObjs.end()) it->second->set = true;
    if (detOn()) { gDet[tTid].st = D_DONE; gGrant = 0; }
    gCv.notify_all();
}
} // namespace

// timeSetEvent: the engine's music player refills its sound buffer from a 50 ms periodic timer
// (fptc, 0x55AD10). It was answered and never called, so a song could not have played past its
// first second. Each timer is a host thread that calls the engine's callback (stdcall, five
// arguments) every `delay` ms, holding the CPU like any engine thread while it runs.
namespace {
struct Timer { uint32_t id, delay, cb, user, flags; std::atomic<bool> alive{true}; };
std::mutex gTimerMu;
std::map<uint32_t, std::shared_ptr<Timer>> gTimers;
uint32_t gNextTimer = 0x7100;
void timerBody(std::shared_ptr<Timer> t) {
    tTid = gNextTid++;
    M m;
    const uint32_t size = 256u << 10;
    const uint32_t stack = space().alloc(size, 4096);
    { std::lock_guard<std::mutex> lk(gMu); gThreadStacks.push_back({stack, stack + size}); }
    initMachine(m, stack + size - 64);
    if (gThreadStartHook) gThreadStartHook(&m);
    const Fn f = lookup(t->cb);
    if (!f) { std::fprintf(stderr, "[x86] timer callback %08x was not translated\n", t->cb); return; }
    auto next = std::chrono::steady_clock::now();
    while (t->alive) {
        next += std::chrono::milliseconds(t->delay ? t->delay : 1);
        std::this_thread::sleep_until(next);
        const auto now = std::chrono::steady_clock::now();
        if (now - next > std::chrono::milliseconds(500)) next = now;   // (after a long stall: not every missed tick at once)
        if (!t->alive) break;
        cpuAcquire();
        if (t->alive) {
            m.esp = stack + size - 64;
            m.push(0); m.push(0); m.push(t->user); m.push(0); m.push(t->id);   // (id, msg, user, dw1, dw2)
            m.push(0);
            f(m);
        }
        while (tCpuHeld) cpuRelease();
        if (!(t->flags & 1)) break;   // TIME_ONESHOT
    }
}
} // namespace

bool threadImport(M& m, const char* name) {
    auto arg = [&](int i) { return m.r32(m.esp + 4 + 4 * i); };
    auto done = [&](uint32_t ret, int nargs) { m.eax = ret; m.esp += 4 + 4 * nargs; return true; };
    if (!std::strcmp(name, "timeSetEvent")) {
        if (detOn()) return done(0, 5);   // (a scripted, repeatable run: no timers)
        auto t = std::make_shared<Timer>();
        { std::lock_guard<std::mutex> lk(gTimerMu); t->id = ++gNextTimer; gTimers[t->id] = t; }
        t->delay = arg(0); t->cb = arg(2); t->user = arg(3); t->flags = arg(4);
#if defined(__ANDROID__)
        {
            pthread_attr_t a; pthread_attr_init(&a);
            pthread_attr_setstacksize(&a, 4u << 20);
            pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
            pthread_t th;
            auto* box = new std::shared_ptr<Timer>(t);
            pthread_create(&th, &a, [](void* p) -> void* { std::unique_ptr<std::shared_ptr<Timer>> b((std::shared_ptr<Timer>*)p); timerBody(*b); return nullptr; }, box);
            pthread_attr_destroy(&a);
        }
#else
        std::thread(timerBody, t).detach();
#endif
        return done(t->id, 5);
    }
    if (!std::strcmp(name, "timeKillEvent")) {
        std::lock_guard<std::mutex> lk(gTimerMu);
        auto it = gTimers.find(arg(0));
        if (it == gTimers.end()) return done(97, 1);   // MMSYSERR_INVALPARAM
        it->second->alive = false;
        gTimers.erase(it);
        return done(0, 1);
    }
    // Waits, locks, events and handles live outside engine memory: under a check (x86verify) a
    // semaphore taken in both runs was taken twice, and the game hung. The check gives up in the
    // translation's run; in the rewrite's run the call is not made (a difference anyway).
    struct Eff { const char* name; int nargs; uint32_t ret; };
    static const Eff kEffects[] = {
        {"CreateSemaphoreA", 4, 1}, {"CreateEventA", 4, 1}, {"CreateMutexA", 3, 1}, {"CreateThread", 6, 1},
        {"CloseHandle", 1, 1}, {"EnterCriticalSection", 1, 0}, {"LeaveCriticalSection", 1, 0},
        {"ReleaseMutex", 1, 1}, {"ReleaseSemaphore", 3, 1}, {"ResetEvent", 1, 1}, {"SetEvent", 1, 1},
        {"WaitForSingleObject", 2, 0}, {"WaitForMultipleObjects", 4, 0}, {"MsgWaitForMultipleObjects", 5, 0},
        {"Sleep", 1, 0}, {"ExitThread", 1, 0}, {"InitializeCriticalSection", 1, 0},
        {"DeleteCriticalSection", 1, 0}, {"TlsAlloc", 0, 1}, {"TlsSetValue", 2, 1}};
    for (const Eff& e : kEffects)
        if (!std::strcmp(name, e.name)) { if (verifyEffect()) return done(e.ret, e.nargs); break; }
    if (!std::strcmp(name, "CreateSemaphoreA")) {
        auto o = std::make_shared<Obj>(); o->kind = K_SEM; o->count = (long)arg(1); o->max = (long)arg(2);
        const uint32_t h = add(o);
        if (gSemStatsOn) std::fprintf(stderr, "[sem] create %x count %ld max %ld at block %08x tid %u\n", h, o->count, o->max, m.pc, tTid);
        return done(h, 4);
    }
    if (!std::strcmp(name, "CreateEventA")) {
        auto o = std::make_shared<Obj>(); o->kind = K_EVENT; o->manual = arg(1) != 0; o->set = arg(2) != 0;
        return done(add(o), 4);
    }
    if (!std::strcmp(name, "CreateMutexA")) {
        auto o = std::make_shared<Obj>(); o->kind = K_MUTEX;
        if (arg(1)) { o->owner = tTid; o->rec = 1; }
        return done(add(o), 3);
    }
    if (!std::strcmp(name, "ReleaseSemaphore")) {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gObjs.find(arg(0));
        if (it == gObjs.end()) return done(0, 3);
        // Windows refuses a release past the semaphore's maximum and leaves
        // the count alone. The engine wakes its loader by releasing a
        // semaphore of maximum 1 every frame; counting those up made the
        // loader find work in its job table millions of times over and spin
        // on the one CPU instead of sleeping.
        Obj& o = *it->second;
        if (arg(2)) m.w32(arg(2), (uint32_t)o.count);
        const bool refuse = (long)arg(1) <= 0 || (o.max > 0 && o.count + (long)arg(1) > o.max);
        if (gSemStatsOn) { auto& st = gSemStat[arg(0)]; if (refuse) st.refused++; else st.relBy[m.r32(m.esp) - 0x559880u < 0x40u ? m.r32(m.esp + 16) : m.r32(m.esp)]++; }
        if (refuse) return done(0, 3);
        o.count += (long)arg(1);
        gCv.notify_all();
        return done(1, 3);
    }
    if (!std::strcmp(name, "SetEvent") || !std::strcmp(name, "ResetEvent")) {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gObjs.find(arg(0));
        if (it != gObjs.end()) it->second->set = name[0] == 'S';
        gCv.notify_all();
        return done(1, 1);
    }
    if (!std::strcmp(name, "ReleaseMutex")) {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gObjs.find(arg(0));
        if (it != gObjs.end() && it->second->rec > 0) it->second->rec--;
        gCv.notify_all();
        return done(1, 1);
    }
    if (!std::strcmp(name, "WaitForSingleObject")) {
        const uint32_t h = arg(0), ms = arg(1);
        m.esp += 12;
        m.eax = wait({h}, false, ms);
        return true;
    }
    if (!std::strcmp(name, "WaitForMultipleObjects") || !std::strcmp(name, "MsgWaitForMultipleObjects")) {
        const uint32_t n = arg(0), hp = arg(1), all = arg(2), ms = arg(3);
        std::vector<uint32_t> hs;
        for (uint32_t i = 0; i < n; ++i) hs.push_back(m.r32(hp + 4 * i));
        const int nargs = name[0] == 'M' ? 5 : 4;
        m.esp += 4 + 4 * nargs;
        m.eax = wait(hs, all != 0, ms);
        return true;
    }
    if (!std::strcmp(name, "CreateThread")) {
        auto o = std::make_shared<Obj>(); o->kind = K_THREAD;
        const uint32_t h = add(o);
        ThreadStart st{arg(2), arg(3), h, gNextTid++};
        if (detOn()) { std::lock_guard<std::mutex> lk(gMu); gDet[st.tid].st = D_WANT; }   // runs when the main thread next waits
        if (arg(5)) m.w32(arg(5), h);
#if defined(__ANDROID__)
        // (bionic gives a thread 1 MB of stack; the desktops give 2-8 MB: the translated code nests deep)
        {
            pthread_attr_t a; pthread_attr_init(&a);
            pthread_attr_setstacksize(&a, 16u << 20);
            pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
            pthread_t t;
            auto* box = new ThreadStart(st);
            pthread_create(&t, &a, [](void* p) -> void* { std::unique_ptr<ThreadStart> b((ThreadStart*)p); threadBody(*b); return nullptr; }, box);
            pthread_attr_destroy(&a);
        }
#else
        std::thread(threadBody, st).detach();
#endif
        return done(h, 6);
    }
    if (!std::strcmp(name, "ExitThread")) {
        // unwinding a translated thread is not supported; park it
        while (tCpuHeld) cpuRelease();
        if (detOn()) { std::lock_guard<std::mutex> lk(gMu); gDet[tTid].st = D_DONE; gGrant = 0; gCv.notify_all(); }
        for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
    }
    if (!std::strcmp(name, "Sleep") && detOn()) {
        // the main thread: as at the end of a frame; another: until the next frame boundary
        if (tNoYield) verifyAbortBlocking();
        std::unique_lock<std::mutex> lk(gMu);
        if (tCpuMain) detSchedule(lk, [] { return true; }, true);
        else { DetT& t = gDet[tTid]; t.st = D_SLEEP; t.gen = gGen; detPark(lk); }
        return done(0, 1);
    }
    if (!std::strcmp(name, "Sleep")) {
        const uint32_t ms = arg(0);
        const auto t0 = std::chrono::steady_clock::now();
        const uint32_t from = m.pc;   // the block that called it (the translation keeps no return address for an import call)
        // Two sleeps of the main thread are there only to give the loader thread the CPU:
        // - the main loop, while a script has asked for System.setLdPriority(1) (every loading
        //   screen does), pumps the finished loads and then sleeps 10 ms each frame (Engine_SleepMs,
        //   block 0x551730, from 0x428EC1): 2.4 s of Valo City's 7.5 s here, most of the 40 s of a
        //   slower machine's;
        // - the file layer's waits (FileAsync_WaitSlotIdle and its kin, 0x555360-0x555A00) poll a
        //   request slot with Sleep(10) until the loader has read it, which takes far less.
        // With the one-CPU lock the loader runs whenever the main thread lets go of it, so such a
        // Sleep ends as soon as no engine thread but the main one can still run (for the file waits:
        // after the loader has run since the Sleep began), or when its time is up.
        // SLRR_SLEEP_EARLY=0: always the full time.
        static const bool early = !std::getenv("SLRR_SLEEP_EARLY") || std::atoi(std::getenv("SLRR_SLEEP_EARLY")) != 0;
        const bool filePoll = early && tCpuMain && ms > 0 && from >= 0x555360u && from < 0x555a00u;
        const bool loopSleep = early && tCpuMain && ms > 0 && from >= 0x551720u && from < 0x551740u;
        const uint64_t ran0 = gWorkerRan.load();
        const int d = cpuSuspend();
        {
            Blocked b;
            if (filePoll || loopSleep) {
                std::this_thread::yield();   // a thread that was waiting for the CPU takes it now
                std::unique_lock<std::mutex> lk(gIdleMu);
                gIdleCv.wait_until(lk, t0 + std::chrono::milliseconds(ms),
                                   [&] { return (loopSleep || gWorkerRan.load() != ran0) && engineThreadsIdle(); });
            } else if (ms) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            else std::this_thread::yield();
        }
        cpuResume(d);
        if (gSleepStatsOn) {
            const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::lock_guard<std::mutex> lk(gSleepMu);
            SleepStat& st = gSleepStat[{from, tCpuMain}];
            st.n++; st.askedMs += ms; st.tookMs += took;
        }
        return done(0, 1);
    }
    if (!std::strcmp(name, "GetCurrentThreadId")) return done(tTid, 0);
    if (!std::strcmp(name, "EnterCriticalSection") && detOn()) {
        const uint32_t a = arg(0);
        std::unique_lock<std::mutex> lk(gMu);
        DetCs& c = gDetCs[a];
        if (c.owner == 0 || c.owner == tTid) { c.owner = tTid; c.rec++; return done(0, 1); }
        lk.unlock();
        if (tNoYield) verifyAbortBlocking();
        lk.lock();
        if (tCpuMain) {
            while (!detSchedule(lk, [&] { return gDetCs[a].owner == 0; }, false)) gCv.wait_for(lk, std::chrono::milliseconds(10));
            DetCs& c2 = gDetCs[a]; c2.owner = tTid; c2.rec = 1;
        } else { DetT& t = gDet[tTid]; t.st = D_CRIT; t.cs = a; detPark(lk); }
        return done(0, 1);
    }
    if (!std::strcmp(name, "LeaveCriticalSection") && detOn()) {
        std::lock_guard<std::mutex> lk(gMu);
        DetCs& c = gDetCs[arg(0)];
        if (c.owner == tTid && c.rec > 0 && --c.rec == 0) c.owner = 0;
        return done(0, 1);
    }
    if (!std::strcmp(name, "EnterCriticalSection")) {
        CritSec& c = cs(arg(0));
        if (!c.mu.try_lock()) { const int d = cpuSuspend(); c.mu.lock(); cpuResume(d); }
        return done(0, 1);
    }
    if (!std::strcmp(name, "LeaveCriticalSection")) { cs(arg(0)).mu.unlock(); return done(0, 1); }
    if (!std::strcmp(name, "InitializeCriticalSection") || !std::strcmp(name, "DeleteCriticalSection")) { cs(arg(0)); return done(0, 1); }
    if (!std::strcmp(name, "InterlockedIncrement")) {
        uint32_t* p = (uint32_t*)m.p(arg(0)); return done(__atomic_add_fetch(p, 1u, __ATOMIC_SEQ_CST), 1);
    }
    if (!std::strcmp(name, "InterlockedDecrement")) {
        uint32_t* p = (uint32_t*)m.p(arg(0)); return done(__atomic_sub_fetch(p, 1u, __ATOMIC_SEQ_CST), 1);
    }
    if (!std::strcmp(name, "InterlockedExchange")) {
        uint32_t* p = (uint32_t*)m.p(arg(0)); return done(__atomic_exchange_n(p, arg(1), __ATOMIC_SEQ_CST), 2);
    }
    if (!std::strcmp(name, "TlsAlloc")) return done(gNextTls++, 0);
    if (!std::strcmp(name, "TlsGetValue")) return done(tTls[arg(0)], 1);
    if (!std::strcmp(name, "TlsSetValue")) { tTls[arg(0)] = arg(1); return done(1, 2); }
    if (!std::strcmp(name, "CloseHandle")) {
        std::lock_guard<std::mutex> lk(gMu);
        if (gObjs.erase(arg(0))) {
            if (gSemStatsOn) { gSemStat[arg(0)].closed++; std::fprintf(stderr, "[sem] close %x at block %08x tid %u t=%ld\n", arg(0), m.pc, tTid, (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() % 1000000); }
            return done(1, 1);
        }
        return false;   // a file handle: x86files answers
    }
    return false;
}

std::vector<std::pair<uint32_t, uint32_t>> threadStacks() { std::lock_guard<std::mutex> lk(gMu); return gThreadStacks; }

} // namespace x86
} // namespace slrr
