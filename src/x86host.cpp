// The address space and host calls for translated engine code. See x86host.h.
#include "x86host.h"
#include "x86verify.h"
#include <algorithm>
#include <deque>
#include <atomic>
#include <chrono>
#include <unordered_map>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>
#include <map>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace slrr {
namespace x86 {

namespace {
std::mutex gMu;
std::set<uint32_t> gReported;
std::map<uint32_t, uint32_t> gStubArgs;

uint32_t le32(const std::vector<uint8_t>& d, size_t o) { uint32_t v; std::memcpy(&v, &d[o], 4); return v; }
uint16_t le16(const std::vector<uint8_t>& d, size_t o) { uint16_t v; std::memcpy(&v, &d[o], 2); return v; }

uint8_t* reserve4g() {
#ifdef X86_FIXED_BASE
    // where the translated code expects it (x86rt.h)
    void* want = (void*)(uintptr_t)X86_FIXED_BASE;
#ifdef _WIN32
    void* p = VirtualAlloc(want, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
#else
    void* p = mmap(want, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);   // (a hint: checked below)
    if (p == MAP_FAILED) p = nullptr;
#endif
    if (p != want) {
        std::fprintf(stderr, "[x86] could not reserve the engine's 4 GB at %p (got %p)\n", want, p);
        return nullptr;
    }
    return (uint8_t*)p;
#endif
#ifdef _WIN32
    void* p = VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
    return (uint8_t*)p;
#else
    void* p = mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? nullptr : (uint8_t*)p;
#endif
}
bool commit(uint8_t* base, uint32_t at, uint32_t n) {
    const uint32_t a = at & ~0xfffu;
    const uint64_t e = ((uint64_t)at + n + 0xfff) & ~0xfffull;
#ifdef _WIN32
    return VirtualAlloc(base + a, (size_t)(e - a), MEM_COMMIT, PAGE_READWRITE) != nullptr;
#else
    return mprotect(base + a, (size_t)(e - a), PROT_READ | PROT_WRITE) == 0;
#endif
}
} // namespace

Space& space() { static Space s; return s; }
uint8_t* gSpaceBase = nullptr;

bool Space::init(const std::string& exePath) {
    if (ready) return true;
    std::ifstream f(exePath, std::ios::binary);
    if (!f) { error = "cannot open " + exePath; return false; }
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (d.size() < 0x400) { error = "not a PE"; return false; }
    {
        // The engine's code was translated from one Slrr_GI.exe (2,473,984 bytes): another build of
        // it would run this code against data laid out for different code. Said, not refused (a
        // copy with a patched byte or two in its data may still run).
        uint64_t h = 0xcbf29ce484222325ull;
        for (uint8_t b : d) h = (h ^ b) * 0x100000001b3ull;
        if (d.size() != 2473984u || h != 0x175616f2da3eb642ull)
            std::fprintf(stderr, "[engine] WARNING: %s is not the Slrr_GI.exe this program was made from (%zu bytes, hash %016llx): expect trouble\n",
                         exePath.c_str(), d.size(), (unsigned long long)h);
    }
    const uint32_t pe = le32(d, 0x3c);
    const uint16_t nsec = le16(d, pe + 6), opt = le16(d, pe + 20);
    const uint32_t imgBase = le32(d, pe + 24 + 28), imgSize = le32(d, pe + 24 + 56);
    base = reserve4g();
    gSpaceBase = base;
    if (!base) { error = "cannot reserve the 4 GB address space"; return false; }
    // image, heap (committed as it grows) and the stacks
    if (!commit(base, imgBase, imgSize) || !commit(base, 0x0f000000u, 0x00f00000u) || !commit(base, heapNext, 0x01000000u)) {
        error = "cannot commit"; return false;
    }
    std::memcpy(base + imgBase, d.data(), 0x1000);
    for (int i = 0; i < nsec; ++i) {
        const size_t o = pe + 24 + opt + 40 * i;
        const uint32_t vs = le32(d, o + 8), va = le32(d, o + 12), rs = le32(d, o + 16), ra = le32(d, o + 20);
        const uint32_t n = rs < vs || vs == 0 ? rs : vs;
        if (ra + n <= d.size()) std::memcpy(base + imgBase + va, d.data() + ra, n);
    }
    ready = true;
    return true;
}

bool Space::commitRange(uint32_t at, uint32_t n) { return commit(base, at, n); }

uint32_t Space::alloc(uint32_t n, uint32_t align) {
    std::lock_guard<std::mutex> lk(gMu);
    const uint32_t a = (heapNext + align - 1) & ~(align - 1);
    const uint32_t e = a + (n ? n : 4);
    static uint32_t committed = 0x11000000u;
    if (e > committed) {
        const uint32_t want = (e + 0xffffff) & ~0xffffffu;
        commit(base, committed, want - committed);
        committed = want;
    }
    heapNext = e;
    std::memset(base + a, 0, e - a);
    return a;
}

// Size classes: powers of two from 16 bytes to 64 KB, then 4 KB steps.
// Each block has a 16-byte header (capacity, a tag, in use) so free can
// check what it is given: the engine frees only its own blocks, but a
// pointer from the host's never-freed space must not be taken in.
namespace {
const uint32_t kHeapTag = 0x48454150u;   // "HEAP"
std::map<uint32_t, std::vector<uint32_t>> gFreeBlocks;   // capacity -> blocks
std::deque<std::pair<uint32_t, uint32_t>> gQuarantine;     // freed, not yet reusable: (block, capacity)
uint64_t gQuarantineBytes = 0;
uint32_t heapClass(uint32_t n) {
    if (n <= 16) return 16;
    if (n <= 65536) { uint32_t c = 32; while (c < n) c <<= 1; return c; }
    return (n + 4095) & ~4095u;
}
}
uint32_t Space::heapAlloc(uint32_t n, bool zero) {
    uint32_t cap = heapClass(n ? n : 1);
    uint32_t blk = 0;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gFreeBlocks.find(cap);
        if (it != gFreeBlocks.end() && !it->second.empty()) { blk = it->second.back(); it->second.pop_back(); }
        else if (cap > 65536) {
            // a large block: the smallest free one that fits and wastes less
            // than half again its size (large sizes are too varied for exact
            // classes to be reused)
            for (auto f = gFreeBlocks.lower_bound(cap); f != gFreeBlocks.end() && f->first <= cap + cap / 2; ++f)
                if (!f->second.empty()) { blk = f->second.back(); f->second.pop_back(); cap = f->first; break; }
        }
        heapInUse += cap;
    }
    if (blk) {
        if (zero) std::memset(base + blk, 0, cap);
    } else {
        blk = alloc(cap + 16) + 16;
    }
    std::memcpy(base + blk - 16, &cap, 4);
    std::memcpy(base + blk - 12, &kHeapTag, 4);
    const uint32_t used = 1; std::memcpy(base + blk - 8, &used, 4);
    return blk;
}
uint32_t Space::heapSize(uint32_t p) {
    if (p < 0x10000010u || p >= heapNext) return 0;
    uint32_t cap, tag;
    std::memcpy(&cap, base + p - 16, 4); std::memcpy(&tag, base + p - 12, 4);
    return tag == kHeapTag ? cap : 0;
}
void Space::heapFree(uint32_t p) {
    const uint32_t cap = heapSize(p);
    if (!cap) return;
    std::lock_guard<std::mutex> lk(gMu);
    uint32_t used; std::memcpy(&used, base + p - 8, 4);
    if (!used) return;   // freed twice: the second is ignored
    used = 0; std::memcpy(base + p - 8, &used, 4);
    heapInUse -= cap;
    // A freed block is not handed out again at once: the engine reads some objects after freeing
    // them (resource nodes when a detail change unloads many at once), which the MSVC heap it was
    // written for forgave - the memory stayed as it was for a while. Blocks wait in a queue until
    // SLRR_HEAP_QUARANTINE_MB more have been freed
    // after them (off by default: deterministic runs keep the addresses their baselines have).
    // SLRR_HEAP_NOREUSE=1: never reused (a test).
    static const bool noReuse = std::getenv("SLRR_HEAP_NOREUSE") != nullptr;
    if (noReuse) return;
    static const uint64_t limit = (uint64_t)(std::getenv("SLRR_HEAP_QUARANTINE_MB") ? std::atoi(std::getenv("SLRR_HEAP_QUARANTINE_MB")) : 0) << 20;
    if (!limit) { gFreeBlocks[cap].push_back(p); return; }
    gQuarantine.push_back({p, cap});
    gQuarantineBytes += cap;
    while (gQuarantineBytes > limit && !gQuarantine.empty()) {
        const auto [q, c] = gQuarantine.front();
        gQuarantine.pop_front();
        gQuarantineBytes -= c;
        gFreeBlocks[c].push_back(q);
    }
}
uint32_t Space::heapRealloc(uint32_t p, uint32_t n) {
    if (!p) return heapAlloc(n);
    const uint32_t cap = heapSize(p);
    if (cap && n <= cap) return p;
    const uint32_t q = heapAlloc(n);
    const uint32_t keep = cap ? std::min(cap, n) : n;
    std::memmove(base + q, base + p, keep);
    heapFree(p);
    return q;
}

namespace { thread_local M* tCurM = nullptr; std::mutex gAllMu; std::vector<M*> gAll; }
M* currentMachine() { return tCurM; }
std::vector<M*> allMachines() { std::lock_guard<std::mutex> lk(gAllMu); return gAll; }

void initMachine(M& m, uint32_t stackTop) {
    tCurM = &m;
    { std::lock_guard<std::mutex> lk(gAllMu); gAll.push_back(&m); }
    m.mem = space().base;
    if (!m.fsbase) {
        // thread information block: an empty SEH chain (-1), its own address
        // at 0x18, the stack bounds
        m.fsbase = space().alloc(0x1000);
        m.w32(m.fsbase, 0xffffffffu);
        m.w32(m.fsbase + 4, stackTop);
        m.w32(m.fsbase + 8, stackTop - (1u << 20));
        m.w32(m.fsbase + 0x18, m.fsbase);
    }
    m.esp = stackTop;
    m.fcw = 0x27f;
}

uint32_t call(M& m, uint32_t fn, uint32_t thisp, std::initializer_list<uint32_t> args, bool cdecl_) {
    std::vector<uint32_t> v(args);
    for (size_t i = v.size(); i-- > 0;) m.push(v[i]);
    m.ecx = thisp;
    Fn f = lookup(fn);
    if (!f) m.bad("call to an untranslated function", fn);
    m.esp -= 4;                      // the return address the callee's ret pops
    m.w32(m.esp, 0);
    f(m);
    if (cdecl_) m.esp += 4u * (uint32_t)v.size();
    return m.eax;
}

void stub(M& m, uint32_t addr) {
    {
        std::lock_guard<std::mutex> lk(gMu);
        if (gReported.insert(addr).second)
            std::fprintf(stderr, "[x86] call to untranslated 0x%08x (stubbed)\n", addr);
    }
    uint32_t n = 0;
    auto it = gStubArgs.find(addr);
    if (it != gStubArgs.end()) n = it->second;
    m.eax = 0;
    m.esp += 4 + n;
}
void setStubArgBytes(uint32_t addr, uint32_t bytes) { gStubArgs[addr] = bytes; }

// Win32 calls the translated code makes. stdcall: the callee pops its
// arguments; esp points at the fake return address.
bool fileImport(M& m, const char* name);
bool threadImport(M& m, const char* name);
bool winImport(M& m, const char* name);
bool comImport(M& m, const char* name);
bool comThunk(M& m, uint32_t target);
// Each Win32 call went down the handlers in turn, each a chain of name compares: a heap call or a
// TLS read some 200 of them, and a lock in x86files on the way (about a microsecond a call, thousands
// of calls a frame). Which handler answers depends on the name alone (but CloseHandle: a wait handle
// or a file), and an import slot always has the same name: the first call through a slot finds its
// handler, the next go straight to it.
namespace {
enum : uint8_t { R_NONE, R_THREAD, R_WIN, R_COM, R_FILE, R_TABLE, R_CHAIN };
constexpr uint32_t kIatLo = 0x5e7000u, kIatSlots = 0x1000u / 4;
std::atomic<uint8_t> gRoute[kIatSlots];
std::atomic<uint16_t> gRouteTab[kIatSlots];
// SLRR_IMPORTPROF=1: calls and time per import, written at exit (and the calls per frame on the
// [perf] line, always)
std::atomic<uint64_t> gImpCalls{0};
struct ImpProf { std::atomic<uint64_t> n{0}, ns{0}; const char* name = nullptr; };
ImpProf gImpProf[kIatSlots];
const bool gImpProfOn = std::getenv("SLRR_IMPORTPROF") != nullptr;
const bool gRouteOn = !std::getenv("SLRR_IMPORT_ROUTE") || std::atoi(std::getenv("SLRR_IMPORT_ROUTE")) != 0;   // =0: every call down the whole chain, as before
void importSlow(M& m, uint32_t slot, const char* name, uint8_t route, uint16_t tab_);
} // namespace
uint64_t importCalls() { return gImpCalls.load(std::memory_order_relaxed); }
void importProfDump() {
    if (!gImpProfOn) return;
    std::vector<const ImpProf*> v;
    for (const ImpProf& p : gImpProf) if (p.n) v.push_back(&p);
    std::sort(v.begin(), v.end(), [](const ImpProf* a, const ImpProf* b) { return a->ns > b->ns; });
    std::fprintf(stderr, "[imports] by time (calls, ms, ns a call):\n");
    for (const ImpProf* p : v)
        std::fprintf(stderr, "[imports] %-28s %10llu %9.1f %7.0f\n", p->name ? p->name : "?", (unsigned long long)p->n.load(),
                     p->ns / 1e6, (double)p->ns / (double)p->n);
}
void import(M& m, uint32_t slot, const char* name) {
    cpuMaybeYield();
    gImpCalls.fetch_add(1, std::memory_order_relaxed);
    const uint32_t i = (slot - kIatLo) / 4;
    const bool cached = gRouteOn && slot >= kIatLo && i < kIatSlots;
    const uint8_t route = cached ? gRoute[i].load(std::memory_order_relaxed) : (uint8_t)R_NONE;
    if (!gImpProfOn) { importSlow(m, slot, name, route, cached ? gRouteTab[i].load(std::memory_order_relaxed) : 0); return; }
    const auto t0 = std::chrono::steady_clock::now();
    importSlow(m, slot, name, route, cached ? gRouteTab[i].load(std::memory_order_relaxed) : 0);
    if (slot >= kIatLo && i < kIatSlots) {
        gImpProf[i].name = name;
        gImpProf[i].n.fetch_add(1, std::memory_order_relaxed);
        gImpProf[i].ns.fetch_add((uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), std::memory_order_relaxed);
    }
}
namespace {
void learn(uint32_t slot, uint8_t r, uint16_t tab = 0) {
    const uint32_t i = (slot - kIatLo) / 4;
    if (slot < kIatLo || i >= kIatSlots) return;
    gRouteTab[i].store(tab, std::memory_order_relaxed);
    gRoute[i].store(r, std::memory_order_relaxed);
}
void importSlow(M& m, uint32_t slot, const char* name, uint8_t route, uint16_t tab_) {
    switch (route) {
    case R_THREAD: if (threadImport(m, name)) return; break;
    case R_WIN: if (winImport(m, name)) return; break;
    case R_COM: if (comImport(m, name)) return; break;
    case R_FILE: if (fileImport(m, name)) return; break;
    default: break;
    }
    // the first call through the slot (or one that did not answer as the first did: the whole chain)
    const bool fixed = std::strcmp(name, "CloseHandle") != 0;
    const bool first = route == R_NONE;
    if (route != R_THREAD && threadImport(m, name)) { if (first) learn(slot, fixed ? R_THREAD : R_CHAIN); return; }
    if (route != R_WIN && winImport(m, name)) { if (first) learn(slot, fixed ? R_WIN : R_CHAIN); return; }
    if (route != R_COM && comImport(m, name)) { if (first) learn(slot, fixed ? R_COM : R_CHAIN); return; }
    if (route != R_FILE && fileImport(m, name)) { if (first) learn(slot, fixed ? R_FILE : R_CHAIN); return; }
    struct Imp { const char* n; int args; uint32_t ret; };
    static const Imp tab[] = {
        {"ReleaseSemaphore", 3, 1}, {"WaitForSingleObject", 2, 0}, {"SetEvent", 1, 1}, {"ResetEvent", 1, 1},
        {"EnterCriticalSection", 1, 0}, {"LeaveCriticalSection", 1, 0}, {"InitializeCriticalSection", 1, 0},
        {"DeleteCriticalSection", 1, 0}, {"Sleep", 1, 0},
        {"InterlockedIncrement", 1, 1}, {"InterlockedDecrement", 1, 0}, {"GetCurrentThreadId", 0, 1},
        {"HeapAlloc", 3, 0}, {"HeapFree", 3, 1}, {"HeapReAlloc", 4, 0}, {"HeapSize", 3, 0},
        {"OutputDebugStringA", 1, 0}, {"GetLastError", 0, 0}, {"SetLastError", 1, 0},
        // synchronisation objects: handles that never block (the translated
        // code runs on one thread at a time)
        {"CreateSemaphoreA", 4, 0x2001}, {"CreateEventA", 4, 0x2002}, {"CreateMutexA", 3, 0x2003},
        {"ReleaseMutex", 1, 1}, {"WaitForMultipleObjects", 4, 0}, {"MsgWaitForMultipleObjects", 5, 0},
        {"CreateThread", 6, 0x2100}, {"SetThreadPriority", 2, 1}, {"GetThreadPriority", 1, 0},
        {"GetCurrentThread", 0, 0xfffffffe}, {"GetCurrentProcess", 0, 0xffffffff}, {"GetCurrentProcessId", 0, 1},
        {"SetPriorityClass", 2, 1}, {"InterlockedExchange", 2, 0}, {"timeBeginPeriod", 1, 0}, {"timeEndPeriod", 1, 0},
        {"GetVersion", 0, 0x0a280105}, {"GetProcessHeap", 0, 0x3000}, {"HeapCreate", 3, 0x3000}, {"HeapDestroy", 1, 1},
        {"GlobalMemoryStatus", 1, 0}, {"GetSystemInfo", 1, 0}, {"GetSystemTime", 1, 0}, {"IsBadReadPtr", 2, 0},
        {"IsBadWritePtr", 2, 0}, {"IsBadCodePtr", 1, 0}, {"IsProcessorFeaturePresent", 1, 0},
        {"TlsAlloc", 0, 1}, {"GetModuleHandleA", 1, 0x400000}, {"GetACP", 0, 1252}, {"GetOEMCP", 0, 437},
        {"VirtualFree", 3, 1}, {"LocalFree", 1, 0}, {"GlobalFree", 1, 0}, {"FreeLibrary", 1, 1},
        {"CoInitialize", 1, 0}, {"CoInitializeEx", 2, 0}, {"CoUninitialize", 0, 0}, {"ShowCursor", 1, 0},
        {"GetAsyncKeyState", 1, 0}, {"GetFileType", 1, 1}, {"SetHandleCount", 1, 1},
        {"FormatMessageA", 7, 0}, {"MessageBoxA", 4, 1}, {"OutputDebugStringA", 1, 0},
    };
    const size_t nTab = sizeof tab / sizeof tab[0];
    size_t k = route == R_TABLE && tab_ < nTab && !std::strcmp(tab[tab_].n, name) ? tab_ : 0;
    for (; k < nTab; ++k) {
        const Imp& t = tab[k];
        if (std::strcmp(t.n, name) != 0) continue;
        if (first) learn(slot, fixed ? R_TABLE : R_CHAIN, (uint16_t)k);
        const uint32_t a0 = m.r32(m.esp + 4);
        m.eax = t.ret;
        if (!std::strcmp(name, "QueryPerformanceCounter")) { m.w32(a0, 0); m.w32(a0 + 4, 0); }
        else if (!std::strcmp(name, "QueryPerformanceFrequency")) { m.w32(a0, 1000000); m.w32(a0 + 4, 0); }
        else if (!std::strcmp(name, "InterlockedIncrement")) { m.w32(a0, m.r32(a0) + 1); m.eax = m.r32(a0); }
        else if (!std::strcmp(name, "InterlockedDecrement")) { m.w32(a0, m.r32(a0) - 1); m.eax = m.r32(a0); }
        else if (!std::strcmp(name, "InterlockedExchange")) { m.eax = m.r32(a0); m.w32(a0, m.r32(m.esp + 8)); }
        else if (!std::strcmp(name, "CreateThread")) {
            // the engine's worker threads (the loader) are not started; the
            // host drives the work they would do. Remember what was asked.
            std::fprintf(stderr, "[x86] CreateThread %08x(%08x) not started\n", m.r32(m.esp + 12), m.r32(m.esp + 16));
        }
        else if (!std::strcmp(name, "FormatMessageA")) {
            // the engine logs Win32 failures with the system's text: give it
            // one, in a buffer it can LocalFree when it asked for allocation
            const uint32_t flags = a0, code = m.r32(m.esp + 12), out = m.r32(m.esp + 20), size = m.r32(m.esp + 24);
            char txt[64];
            std::snprintf(txt, sizeof txt, "Win32 error %u.\r\n", code);
            const uint32_t n = (uint32_t)std::strlen(txt);
            uint32_t dst = out;
            if (flags & 0x100) { dst = space().alloc(n + 1); if (out) m.w32(out, dst); }
            else if (size < n + 1) dst = 0;
            if (dst) { std::memcpy(m.p(dst), txt, n + 1); m.eax = n; } else m.eax = 0;
        }
        else if (!std::strcmp(name, "GlobalMemoryStatus")) { m.w32(a0 + 8, 1u << 30); m.w32(a0 + 12, 1u << 30); }
        else if (!std::strcmp(name, "GetSystemInfo")) { std::memset(m.p(a0), 0, 36); m.w32(a0 + 4, 4096); m.w32(a0 + 20, 1); m.w32(a0 + 28, 65536); }
        else if (!std::strcmp(name, "GetSystemTime")) { std::memset(m.p(a0), 0, 16); m.w16(a0, 2006); m.w16(a0 + 2, 1); m.w16(a0 + 6, 1); }
        else if (!std::strcmp(name, "HeapAlloc")) {
            const uint32_t n = m.r32(m.esp + 12); m.eax = space().heapAlloc(n);
        } else if (!std::strcmp(name, "HeapReAlloc")) {
            const uint32_t p = m.r32(m.esp + 12), n = m.r32(m.esp + 16); m.eax = space().heapRealloc(p, n);
        } else if (!std::strcmp(name, "HeapFree")) {
            space().heapFree(m.r32(m.esp + 12));
        } else if (!std::strcmp(name, "HeapSize")) {
            const uint32_t c = space().heapSize(m.r32(m.esp + 12)); m.eax = c ? c : 0xffffffffu;
        }
        m.esp += 4 + 4u * (uint32_t)t.args;
        return;
    }
    std::fprintf(stderr, "[x86] IMPORT %s (slot %08x) not handled\n", name, slot);
    if (std::getenv("X86_ICALL_FATAL")) std::exit(4);
    m.eax = 0; m.esp += 4;
}
} // namespace

namespace { IcallObserver gIcallObs = nullptr; std::mutex gTraceMu; std::map<uint32_t, uint64_t> gTraceHits; }
void traceHit(M& m, uint32_t at) {
    std::lock_guard<std::mutex> lk(gTraceMu);
    const uint64_t n = ++gTraceHits[at];
    if (n == 1) std::fprintf(stderr, "[cover] %08x\n", at);   // the first time: a coverage build's log lists what ran
    static const bool regs = std::getenv("X86_TRACE_REGS") != nullptr;
    if (regs && n <= 50) {
        std::fprintf(stderr, "  hit %08x #%llu eax %08x ecx %08x edx %08x ebx %08x esi %08x edi %08x esp %08x | stack", at, (unsigned long long)n, m.eax, m.ecx, m.edx, m.ebx, m.esi, m.edi, m.esp);
        for (int k = 0; k < 16; ++k) std::fprintf(stderr, " %08x", m.r32(m.esp + 4 * k));
        std::fprintf(stderr, "\n");
    }
}
void traceDump() { for (auto& kv : gTraceHits) std::fprintf(stderr, "  trace %08x: %llu\n", kv.first, (unsigned long long)kv.second); }
void setIcallObserver(IcallObserver f) { gIcallObs = f; }
// lookup() is a switch over 6,000 addresses: a binary search. Indirect calls
// go to few places (virtual methods), so a small direct-mapped cache in front
// of it answers nearly all of them. (Engine code runs on one CPU at a time.)
namespace { struct IcallSlot { uint32_t addr; Fn fn; }; IcallSlot gIcallCache[4096]; }
// SLRR_CALLSITES=FILE: per indirect call site, the bytes the callee popped
// besides its return address (what Ghidra cannot see at a call through a
// pointer; tools/ghidra uses it for call-site signatures). Native code
// clears m.site before its calls, so only the translation's sites count.
namespace {
struct SiteRec { int lo = 1 << 30, hi = -(1 << 30); uint64_t n = 0; uint32_t target = 0; int fp = 0; };
std::mutex gSiteMu;
std::unordered_map<uint32_t, SiteRec>* gSites = nullptr;
const bool gSiteOn = std::getenv("SLRR_CALLSITES") != nullptr;
}
void callSitesDump() {
    const char* p = std::getenv("SLRR_CALLSITES");
    if (!p || !gSites) return;
    std::lock_guard<std::mutex> lk(gSiteMu);
    if (FILE* f = std::fopen(p, "w")) {
        for (const auto& kv : *gSites) std::fprintf(f, "%08x %d %d %llu %08x %d\n", kv.first, kv.second.lo, kv.second.hi, (unsigned long long)kv.second.n, kv.second.target, kv.second.fp);
        std::fclose(f);
    }
}
// The recording is kept out of line: inlined, its locals and lock gave every
// indirect call a large frame and a stack check.
namespace {
#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void icallRecorded(M& m, uint32_t target) {
    const uint32_t s = m.site, sp = m.esp;
    const int top0 = m.top;
    m.site = 0;
    m.icallImpl(target);
    const int popped = (int)(m.esp - sp) - 4;
    const int pushed = (top0 - m.top) & 7;          // 1: the callee returned a float on the x87 stack
    std::lock_guard<std::mutex> lk(gSiteMu);
    if (!gSites) gSites = new std::unordered_map<uint32_t, SiteRec>;
    SiteRec& r = (*gSites)[s];
    r.lo = std::min(r.lo, popped); r.hi = std::max(r.hi, popped); r.n++; r.target = target;
    r.fp = std::max(r.fp, pushed);
}
}
void M::icall(uint32_t target) {
    if (gSiteOn && site) return icallRecorded(*this, target);
    // the common case, a target already in the cache: straight to it
    const IcallSlot& slot = gIcallCache[(target >> 4) & 4095];
    if (!gIcallObs && slot.addr == target && slot.fn) return slot.fn(*this);
    icallImpl(target);
}
void M::icallImpl(uint32_t target) {
    if (gIcallObs) gIcallObs(*this, target);
    IcallSlot& slot_ = gIcallCache[(target >> 4) & 4095];
    if (slot_.addr == target && slot_.fn) { slot_.fn(*this); return; }
    if (comThunk(*this, target)) return;
    Fn f = lookup(target);
    if (f) { slot_.addr = target; slot_.fn = f; }
    if (!f) {
        uint32_t slot = 0;
        if (const char* nm = importByValue(target, slot)) { import(*this, slot, nm); return; }
        if (std::getenv("X86_ICALL_FATAL")) { std::fprintf(stderr, "[x86] ICALL %08x from %08x\n", target, site); std::exit(3); }
        stub(*this, target); return;
    }
    f(*this);
}

void M::bad(const char* what, uint32_t at) {
    std::fprintf(stderr, "[x86] fatal: %s at 0x%08x\n", what, at);
    std::abort();
}

long double M::r80(uint32_t a) const {
    uint64_t mant; uint16_t se;
    std::memcpy(&mant, mem + a, 8); std::memcpy(&se, mem + a + 8, 2);
    const int e = (se & 0x7fff);
    if (e == 0 && mant == 0) return (se & 0x8000) ? -0.0 : 0.0;
    long double v = std::ldexp((long double)mant, e - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}
void M::w80(uint32_t a, double v) {
    uint64_t mant = 0; uint16_t se = 0;
    if (v != 0) {
        int e; double fr = std::frexp(std::fabs(v), &e);
        mant = (uint64_t)std::ldexp(fr, 64);
        se = (uint16_t)((e - 1 + 16383) & 0x7fff);
        if (v < 0) se |= 0x8000;
    }
    std::memcpy(mem + a, &mant, 8); std::memcpy(mem + a + 8, &se, 2);
}
void M::fxam() {
    const double v = ST(0);
    fsw &= ~0x4700;
    if (std::signbit(v)) fsw |= 0x200;
    if (std::isnan(v)) fsw |= 0x100;
    else if (std::isinf(v)) fsw |= 0x500;
    else if (v == 0) fsw |= 0x4000;
    else fsw |= 0x400;
}

} // namespace x86

// ---- hooks (calling convention: the generated code has pushed a fake
// return address; args start at esp+4; emulate the callee's ret) ----
namespace {
// Inside a check of a native rewrite (m.wlog set) the block's filling goes
// through logged stores, so the check undoes and replays it like any other.
uint32_t allocLogged(x86::M& m, uint32_t n) {
    const uint32_t b = x86::space().heapAlloc(n, false), cap = x86::space().heapSize(b);
    for (uint32_t i = 0; i < cap; i += 4) m.w32(b + i, 0);
    return b;
}
void mallocImpl(x86::M& m) {
    const uint32_t n = m.r32(m.esp + 4);
    m.eax = m.wlog ? allocLogged(m, n) : x86::space().heapAlloc(n);
    m.esp += 4;
}
void freeImpl(x86::M& m) { x86::space().heapFree(m.r32(m.esp + 4)); m.esp += 4; }
void reallocImpl(x86::M& m) {
    const uint32_t p = m.r32(m.esp + 4), n = m.r32(m.esp + 8);
    m.esp += 4;
    if (p && !n) { x86::space().heapFree(p); m.eax = 0; return; }
    if (!m.wlog) { m.eax = x86::space().heapRealloc(p, n); return; }
    if (!p) { m.eax = allocLogged(m, n); return; }
    const uint32_t cap = x86::space().heapSize(p);
    if (cap && n <= cap) { m.eax = p; return; }
    const uint32_t q = allocLogged(m, n), keep = cap ? std::min(cap, n) : n;
    for (uint32_t i = 0; i < keep; ++i) m.w8(q + i, m.r8(p + i));
    x86::space().heapFree(p);
    m.eax = q;
}
} // namespace
// Inside a check of a native rewrite (x86verify), the allocator calls of
// the translation's run are replayed in the rewrite's, so both get the same
// blocks and nothing is freed twice.
#ifdef X86_WLOG
#define X86_ALLOC_HOOK(name, key) void h_##name(x86::M& m) { if (m.wlog) x86::nestedCall(m, key, name##Impl, false); else name##Impl(m); }
#else
#define X86_ALLOC_HOOK(name, key) void h_##name(x86::M& m) { name##Impl(m); }
#endif
X86_ALLOC_HOOK(malloc, 0x54f560u)
X86_ALLOC_HOOK(free, 0x54f5b0u)
X86_ALLOC_HOOK(realloc, 0x5d6c9bu)
void h_ftol(x86::M& m) {
    const double v = m.ST(0); m.fpop();
    const int64_t r = (std::isfinite(v) && std::fabs(v) < 9.2e18) ? (int64_t)std::trunc(v) : (int64_t)0x8000000000000000ull;
    m.eax = (uint32_t)r; m.edx = (uint32_t)((uint64_t)r >> 32);
    m.esp += 4;
}
void h_atexit(x86::M& m) { m.eax = 0; m.esp += 4; }
void h_cipow(x86::M& m) { const double y = m.ST(0); m.fpop(); const double x = m.ST(0); m.ST(0) = std::pow(x, y); m.esp += 4; }
void h_rand(x86::M& m) {
    static uint32_t seed = 1;
    seed = seed * 214013u + 2531011u;
    m.eax = (seed >> 16) & 0x7fff;
    m.esp += 4;
}
void h_nop0(x86::M& m) { m.eax = 0; m.esp += 4; }
namespace { thread_local std::map<uint32_t, x86::HostJmp> tJmps; }
x86::HostJmp* x86::jmpSlot(uint32_t engineBuf) { auto* h = &tJmps[engineBuf]; h->set = true; return h; }
// _setjmp3(buf, count, ...): what the original stores (ebp ebx edi esi, esp at
// entry, the return address, the SEH head, try level -1, 'VC20'); returns 0
void h_setjmp3(x86::M& m) {
    const uint32_t b = m.r32(m.esp + 4);
    m.w32(b, m.ebp); m.w32(b + 4, m.ebx); m.w32(b + 8, m.edi); m.w32(b + 12, m.esi);
    m.w32(b + 0x10, m.esp); m.w32(b + 0x14, m.r32(m.esp));
    m.w32(b + 0x18, m.r32(m.fsbase)); m.w32(b + 0x1c, 0xffffffffu);
    m.w32(b + 0x20, 0x56433230u); m.w32(b + 0x24, 0);
    m.eax = 0; m.esp += 4;
}
static void libjpegMessage(x86::M& m, uint32_t jmpbuf) {
    // libjpeg keeps its jmp_buf right after the error manager (0x84 bytes):
    // say which error it was
    const uint32_t err = jmpbuf - 0x84, code = m.r32(err + 0x14), table = m.r32(err + 0x70);
    if (table > 0x400000 && table < 0x7a0000 && code < 200) {
        std::string t;
        for (uint32_t a = m.r32(table + 4 * code); a && m.r8(a) && t.size() < 200; ++a) t += (char)m.r8(a);
        std::fprintf(stderr, "[x86] libjpeg error %u: %s (%d %d)\n", code, t.c_str(), (int)m.r32(err + 0x18), (int)m.r32(err + 0x1c));
    }
}
void h_longjmp(x86::M& m) {
    {
        const uint32_t b = m.r32(m.esp + 4), val = m.r32(m.esp + 8);
        auto it = tJmps.find(b);
        if (it != tJmps.end()) {
            if (std::getenv("X86_LONGJMP_TRACE")) { std::fprintf(stderr, "[x86] longjmp from %08x\n", m.site); libjpegMessage(m, b); }
            m.ebp = m.r32(b); m.ebx = m.r32(b + 4); m.edi = m.r32(b + 8); m.esi = m.r32(b + 12);
            m.esp = m.r32(b + 0x10) + 4;
            m.w32(m.fsbase, m.r32(b + 0x18));
            m.eax = val ? val : 1;
            std::longjmp(it->second.b, 1);
        }
    }
    std::fprintf(stderr, "[x86] fatal: longjmp from site %08x (jmp_buf %08x, return %08x)\n", m.site, m.r32(m.esp + 4), m.r32(m.r32(m.esp + 4) + 0x14));
    libjpegMessage(m, m.r32(m.esp + 4));
    std::fflush(stderr);
    std::_Exit(4);
}
void h_ret0_4(x86::M& m) { m.eax = 0; m.esp += 8; }
void h_ret0_8(x86::M& m) { m.eax = 0; m.esp += 12; }
void h_ret0_12(x86::M& m) { m.eax = 0; m.esp += 16; }
void h_ret0_16(x86::M& m) { m.eax = 0; m.esp += 20; }
void h_prof(x86::M& m) { m.esp += 4; }
void h_asin(x86::M& m) { m.ST(0) = std::asin(m.ST(0)); m.esp += 4; }
void h_acos(x86::M& m) { m.ST(0) = std::acos(m.ST(0)); m.esp += 4; }
void h_proftime(x86::M& m) { m.fpush(0.0); m.esp += 4; }

} // namespace slrr
