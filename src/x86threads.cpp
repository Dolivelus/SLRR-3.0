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
#include <vector>

namespace slrr {
namespace x86 {

volatile int gCpuWanted = 0;
extern M* volatile gCpuOwner;

// ---- one CPU ----
// The engine was written for, and is only stable on, one processor: its
// loader thread and main thread share resource lists with no locking beyond
// what a single core's time slicing made safe (the old fix for SLRR's random
// crashes was to pin it to one core). Here every thread that runs engine
// code holds this ticket lock while it does; it is handed over (in arrival
// order) wherever a thread blocks or sleeps, and at Win32 calls once a thread
// has had it for a time slice while another waits. SLRR_ENGINE_SMP=1 turns
// it off.
namespace {
std::mutex gCpuMu;
std::condition_variable gCpuCv;
uint64_t gCpuNext = 0, gCpuServing = 0;
thread_local int tCpuHeld = 0;
thread_local std::chrono::steady_clock::time_point tCpuSince;
bool cpuOn() { static const bool on = !std::getenv("SLRR_ENGINE_SMP"); return on; }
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
void cpuAcquire() {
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
}
M* volatile gCpuOwner = nullptr;
M* cpuOwner() { return gCpuOwner; }
void cpuRelease() {
    if (!cpuOn() || !tCpuHeld || --tCpuHeld) return;
    gCpuOwner = nullptr;
    std::lock_guard<std::mutex> lk(gCpuMu);
    ++gCpuServing;
    gCpuCv.notify_all();
}
// give it up entirely (however deeply held) for a blocking call; returns the depth to restore
void verifyAbortBlocking();   // x86verify.cpp
int cpuSuspend() {
    if (!cpuOn() || !tCpuHeld) return 0;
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
std::atomic<bool> gCpuLoading{false};
void cpuSetLoading(bool on) { gCpuLoading = on; }
// while a native rewrite is checked against its translation (x86verify) the
// thread keeps the CPU: another thread running between the two runs would
// see, or change, state the check is about to undo

void cpuMaybeYield() {
    if (!cpuOn() || !tCpuHeld || !gCpuWanted || tNoYield) return;
    const auto slice = tCpuMain ? std::chrono::microseconds(4000) : std::chrono::microseconds(gCpuLoading ? 8000 : 1000);
    if (std::chrono::steady_clock::now() - tCpuSince < slice) return;
    cpuResume(cpuSuspend());
}
// From every translated block while another thread waits: look at the
// clock only every 64th time (a block is a few nanoseconds; the clock is not).
void cpuPreempt() {
    static thread_local unsigned n = 0;
    if (++n & 63) return;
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
void semStatsDump() {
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

// Can the calling thread take o now? (called with gMu held)
bool ready(Obj& o) {
    switch (o.kind) {
    case K_SEM: return o.count > 0;
    case K_EVENT: case K_THREAD: return o.set;
    case K_MUTEX: return o.rec == 0 || o.owner == tTid;
    }
    return false;
}
void take(Obj& o) {
    switch (o.kind) {
    case K_SEM: o.count--; break;
    case K_EVENT: if (!o.manual) o.set = false; break;
    case K_MUTEX: o.owner = tTid; o.rec++; break;
    case K_THREAD: break;
    }
}

// Engine threads other than the main one, and how many of them are blocked (in a wait or a Sleep):
// a scripted run can hold its clock while the loader thread still works (SLRR_SCRIPT_IDLE).
std::atomic<int> gEngineThreads{0}, gBlockedThreads{0};
struct Blocked { Blocked() { if (!tCpuMain) gBlockedThreads++; } ~Blocked() { if (!tCpuMain) gBlockedThreads--; } };

uint32_t wait(const std::vector<uint32_t>& hs, bool all, uint32_t ms) {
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

struct ThreadStart { uint32_t fn, param, handle; };
} // namespace
bool engineThreadsIdle() { return gBlockedThreads.load() >= gEngineThreads.load(); }
namespace {
void threadBody(ThreadStart st) {
    tTid = gNextTid++;
    gEngineThreads++;
    M m;
    const uint32_t stack = space().alloc(1u << 20, 4096);
    initMachine(m, stack + (1u << 20) - 64);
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
    gCv.notify_all();
}
} // namespace

bool threadImport(M& m, const char* name) {
    auto arg = [&](int i) { return m.r32(m.esp + 4 + 4 * i); };
    auto done = [&](uint32_t ret, int nargs) { m.eax = ret; m.esp += 4 + 4 * nargs; return true; };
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
        ThreadStart st{arg(2), arg(3), h};
        if (arg(5)) m.w32(arg(5), h);
        std::thread(threadBody, st).detach();
        return done(h, 6);
    }
    if (!std::strcmp(name, "ExitThread")) {
        // unwinding a translated thread is not supported; park it
        while (tCpuHeld) cpuRelease();
        for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
    }
    if (!std::strcmp(name, "Sleep")) {
        const uint32_t ms = arg(0);
        const int d = cpuSuspend();
        { Blocked b; if (ms) std::this_thread::sleep_for(std::chrono::milliseconds(ms)); else std::this_thread::yield(); }
        cpuResume(d);
        return done(0, 1);
    }
    if (!std::strcmp(name, "GetCurrentThreadId")) return done(tTid, 0);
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

} // namespace x86
} // namespace slrr
