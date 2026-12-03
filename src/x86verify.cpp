// Checking a native rewrite against its translation. See x86verify.h.
#include "x86verify.h"
#include "x86host.h"
#include <algorithm>
#include <cmath>
#include <csetjmp>
#ifdef _WIN32
// No sigsetjmp there; and the crash recovery jumps out of a vectored exception handler
// (enginehost.cpp), where mingw's longjmp would try to unwind through the exception
// dispatch. The builtins only put the registers back.
using sigjmp_buf = void* [5];
#define sigsetjmp(b, s) __builtin_setjmp(b)
#define siglongjmp(b, v) __builtin_longjmp(b, 1)
#endif
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

namespace slrr {
namespace x86 {

namespace {
// stack: calls whose only difference was the dead stack below esp (a compiler temporary the C rewrite
// does not make); counted apart from bad, so that tools/gh_batch.py can decide on them
struct Tally { uint64_t calls = 0, bad = 0, replayed = 0, missed = 0, skipped = 0, effects = 0, stack = 0; };
std::mutex gMu;
std::map<std::string, Tally> gTally;

bool listed(const char* list, const char* name) {
    if (!*list || !std::strcmp(list, "1") || !std::strcmp(list, "all")) return true;
    // "prefix*" entries match every name starting with prefix (gh_* for the decompiled ones)
    for (const char* p = list; *p;) {
        const char* e = std::strchr(p, ',');
        const size_t n = e ? (size_t)(e - p) : std::strlen(p);
        if (n > 1 && p[n - 1] == '*' && !std::strncmp(name, p, n - 1)) return true;
        if (!e) break;
        p = e + 1;
    }
    const size_t n = std::strlen(name);
    for (const char* p = list; (p = std::strstr(p, name)); p += n)
        if ((p == list || p[-1] == ',') && (p[n] == ',' || !p[n])) return true;
    return false;
}

// The stack below where both versions leave esp is their scratch.
bool deadStack(uint32_t a, uint32_t esp) { return a < esp && esp - a <= 0x10000u; }

// nested native calls of one check (x86verify.h, nestedCall)
struct NestRec {
    uint32_t addr, args[4], self, entryEsp, exitEsp, eax, ecx, edx;
    int pushed, exitTop; double st[8]; uint16_t fsw;
    std::vector<std::pair<uint32_t, uint8_t>> bytes;   // what it left in memory
    std::vector<std::pair<uint32_t, uint8_t>> stack;   // and below its stack pointer (garbage later code may read)
};
struct NestState { int phase = 0, depth = 0; std::vector<NestRec> recs; size_t next = 0; uint64_t replayed = 0, missed = 0; };
thread_local NestState* gNest = nullptr;
thread_local char tCurrent[96] = "";
thread_local sigjmp_buf* tRecover = nullptr;
thread_local sigjmp_buf* tAbort = nullptr;
} // namespace
// a checked call is about to block (and let other threads run): abandon the check
thread_local bool tSkip = false;   // the translation's run met an effect: it finishes and stands, no rewrite run
void cpuNoYield(int d);   // x86threads.cpp
// A checked call is about to block (and let other threads run), or to do something outside engine
// memory that cannot be put back (a file read or write, a draw). In the translation's run the check
// stops being one: the translation carries on and its result stands, so nothing happens twice and
// nothing the call took outside memory (a lock, a handle) is lost. In the rewrite's run that is a
// difference anyway: undo it and run the translation.
void verifyAbortBlocking() {
    if (!tAbort) return;
    if (gNest && gNest->phase == 1) {
        if (!tSkip) { tSkip = true; cpuNoYield(-1); }
        return;
    }
    sigjmp_buf* j = tAbort; tAbort = nullptr; siglongjmp(*j, 1);
}
// An effect outside engine memory (a file call, a draw). In the translation's run as above. In the
// rewrite's run it cannot be stopped halfway (a lock it took would stay taken): it goes ahead, and
// counts as a difference, since the translation did not have it.
thread_local bool tEffect2 = false, tSkipEffect = false;
bool verifyEffect() {
#ifndef X86_WLOG
    return false;   // nothing is checked in a build that does not record stores (and the thread-local read
                    // on every D3D call is not free where thread-locals are emulated, as on MinGW)
#endif
    if (!tAbort) return false;
    if (gNest && gNest->phase == 1) { tSkipEffect = true; if (!tSkip) { tSkip = true; cpuNoYield(-1); } return false; }
    tEffect2 = true;
    return true;
}
thread_local std::vector<std::mutex*> tHeld;
// Rewrites that ran natively, unchecked, inside another rewrite's run (deeper than the calls the
// check replays, or a call it could not match): what they did there was never compared.
std::map<uint32_t, uint64_t> gUnchecked;
void countUnchecked(uint32_t addr) { std::lock_guard<std::mutex> lk(gMu); gUnchecked[addr]++; }
#ifdef X86_WLOG
CheckedLock::CheckedLock(std::mutex& m) : mu(m) { mu.lock(); tHeld.push_back(&mu); }
CheckedLock::~CheckedLock() { tHeld.pop_back(); mu.unlock(); }
#else
// only a check build runs rewrites with crash recovery, which needs to know the locks held: a plain
// lock elsewhere (the list is thread-local, and thread-locals are slow calls under MinGW)
CheckedLock::CheckedLock(std::mutex& m) : mu(m) { mu.lock(); }
CheckedLock::~CheckedLock() { mu.unlock(); }
#endif
// The rewrite's run (crash recovery armed) storing past 2M stores: it is not stopping. Handled as
// a crash (a difference); the translation's run is left alone.
void verifyRunaway() {
    if (tRecover) { verifyRecover(); return; }
    // the translation's run: the check stops being one (as for an effect) and the store log goes,
    // or a function clearing a big buffer would take the memory of the machine
    if (tAbort && gNest && gNest->phase == 1 && !tSkip) {
        tSkip = true; cpuNoYield(-1);
        if (M* m = currentMachine()) { if (m->wlog) { m->wlog->clear(); m->wlog->shrink_to_fit(); } m->wlog = nullptr; }
    }
}
void verifyRecover() { if (tRecover) { sigjmp_buf* j = tRecover; tRecover = nullptr; siglongjmp(*j, 1); } }
// A rewrite's run that reads engine memory 2^28 times (a loop that never ends and never stores, so
// the runaway guard on stores does not fire): abandoned like a crash. Outside a rewrite's run the
// count just starts over.
thread_local uint64_t tGuardLoads = 0;
void verifyLoopGuard() {
    tGuardLoads = 0;
    if (tRecover) { std::fprintf(stderr, "[verify] %s: still running after 2^28 loads: abandoned\n", tCurrent); verifyRecover(); }
}
const char* verifyCurrent() { return tCurrent; }

// the functions that read ecx before writing it (methods): only for those does a nested call's
// ecx tell one call from another
static bool isMethod(uint32_t addr) {
    static const uint32_t kMethods[] = {
#include "verify_methods.inc"
    };
    return std::binary_search(std::begin(kMethods), std::end(kMethods), addr);
}

void nestedCall(M& m, uint32_t addr, Fn native, bool hasTranslation) {
    NestState* const s = gNest;
    // The allocator in the rewrite's run, not replayed from the translation's: its own state is
    // outside engine memory, and a revert would leave a block freed or taken that the result
    // does not know about. A difference (handled like a crash).
    if (s && s->phase == 2 && !hasTranslation && s->depth) verifyRecover();
    if (!s || s->depth) {
        // deeper inside the translation's run: still the translation (the reference never runs a rewrite)
        if (s && s->phase == 1 && hasTranslation) { if (const Fn t = translated(addr)) { t(m); return; } }
        if (s && s->phase == 2 && hasTranslation) countUnchecked(addr);
        native(m);
        return;
    }
    if (s->phase == 1) {
        NestRec r;
        r.addr = addr; r.self = m.ecx; r.entryEsp = m.esp;
        for (int k = 0; k < 4; ++k) r.args[k] = m.r32(m.esp + 4 + 4 * k);
        const size_t b = m.wlog ? m.wlog->size() : 0;
        const int top0 = m.top;
        Fn run = native;
        if (hasTranslation) { const Fn t = translated(addr); if (t) run = t; }
        s->depth++; run(m); s->depth--;
        r.exitEsp = m.esp; r.eax = m.eax; r.ecx = m.ecx; r.edx = m.edx;
        r.pushed = (top0 - m.top) & 7; r.exitTop = m.top; std::memcpy(r.st, m.st, sizeof r.st); r.fsw = m.fsw;
        for (size_t i = b; m.wlog && i < m.wlog->size(); ++i) {
            const WriteRec& w = (*m.wlog)[i];
            for (uint32_t k = 0; k < w.size; ++k)
                (deadStack(w.addr + k, r.exitEsp) ? r.stack : r.bytes).push_back({w.addr + k, m.mem[w.addr + k]});
        }
        s->recs.push_back(std::move(r));
        return;
    }
    // the same call: the arguments the callee pops all equal (for one that pops none, cdecl or a
    // method without arguments, the first) and ecx too: a method called on another object (a call
    // Ghidra shows without `this`) is not the same call however its stack looks. A callee that does
    // not read ecx is then run again rather than replayed (Engine_tickTrafficCarSlot passed the
    // traffic car's update whatever ecx held: replayed from the translation, it looked right).
    // ecx counts only for a method (isMethod): a plain function's call finds whatever ecx the caller
    // left, and running it again rather than replaying it ran the allocator twice.
    // A few records may be skipped (calls the rewrite does not make).
    auto same = [&](const NestRec& r) {
        if (r.addr != addr || (r.self != m.ecx && isMethod(addr))) return false;
        const uint32_t n = (r.exitEsp - r.entryEsp - 4) / 4;
        if (n) { for (uint32_t k = 0; k < n && k < 4; ++k) if (r.args[k] != m.r32(m.esp + 4 + 4 * k)) return false; return true; }
        return r.args[0] == m.r32(m.esp + 4);
    };
    size_t hit = s->recs.size();
    for (size_t k = s->next; k < s->recs.size() && k < s->next + 8; ++k) if (same(s->recs[k])) { hit = k; break; }
    if (hit < s->recs.size()) {
        s->next = hit + 1;
        const NestRec& r = s->recs[hit];
        for (const auto& kv : r.bytes) m.w8(kv.first, kv.second);
        if (m.esp == r.entryEsp) for (const auto& kv : r.stack) m.w8(kv.first, kv.second);   // called at the same depth
        m.esp += r.exitEsp - r.entryEsp;
        m.eax = r.eax; m.ecx = r.ecx; m.edx = r.edx;
        if (r.pushed && r.pushed < 4) {          // values it returned on the x87 stack
            m.top = (m.top - r.pushed) & 7;
            for (int k = 0; k < r.pushed; ++k) m.st[(m.top + k) & 7] = r.st[(r.exitTop + k) & 7];
        } else if (r.pushed) m.top = (m.top + 8 - r.pushed) & 7;   // or popped
        m.fsw = r.fsw;
        s->replayed++;
        return;
    }
    s->missed++;
    if (!hasTranslation) verifyRecover();   // the allocator (above)
    countUnchecked(addr);
    s->depth++; native(m); s->depth--;
}

// A list from the environment; "@FILE" reads it from FILE (names separated by commas or white space:
// a parallel check run's share of a batch)
const char* envList(const char* var) {
    const char* v = std::getenv(var);
    if (!v || v[0] != '@') return v;
    static std::map<std::string, std::string> files;
    std::string& out = files[var];
    if (FILE* f = std::fopen(v + 1, "rb")) {
        int c; bool sep = false;
        while ((c = std::fgetc(f)) != EOF) {
            if (c == ',' || c == ' ' || c == '\n' || c == '\r' || c == '\t') sep = !out.empty();
            else { if (sep) out += ','; sep = false; out += (char)c; }
        }
        std::fclose(f);
    }
    if (out.empty()) out = "-";   // an empty or missing list names nothing (a bare empty value means all)
    return out.c_str();
}

// Whether a name is in a list, remembered per name (a rewrite's name is a string literal: its
// address will do), since every call to a rewrite asks and a batch's list is long.
bool listedCached(const char* list, const char* name, int which) {
    thread_local std::unordered_map<const char*, bool> cache[2];
    auto it = cache[which].find(name);
    if (it != cache[which].end()) return it->second;
    return cache[which][name] = listed(list, name);
}

bool nativeOn(const char* name) {
    static const char* v = envList("SLRR_NATIVE");
    return v && listedCached(v, name, 0);
}

// At exit, every checked rewrite's totals (the running reports only come at powers of two):
// tools/gh_batch.py keep reads these. "with effects" counts calls not checked because they did
// something outside engine memory (a draw, a file call): what the rewrite does there is unseen.
void verifyTotals() {
    if (!std::getenv("SLRR_VERIFY")) return;
    std::lock_guard<std::mutex> lk(gMu);
    for (const auto& [n, t] : gTally)
        std::fprintf(stderr, "[verify-total] %s: %llu calls, %llu differ, %llu blocked, %llu with effects, %llu dead stack only\n", n.c_str(),
                     (unsigned long long)t.calls, (unsigned long long)t.bad, (unsigned long long)t.skipped, (unsigned long long)t.effects,
                     (unsigned long long)t.stack);
    for (const auto& [a, n] : gUnchecked)
        std::fprintf(stderr, "[verify-unchecked] %08x: %llu runs inside another rewrite's run\n", a, (unsigned long long)n);
}

bool verifyOn(const char* name) {
    static const char* v = envList("SLRR_VERIFY");
#ifndef X86_WLOG
    // stores are only recorded in a build configured with SLRR_VERIFY_BUILD=ON
    static bool said = false;
    if (v && !said) { said = true; std::fprintf(stderr, "[verify] SLRR_VERIFY needs a build configured with -DSLRR_VERIFY_BUILD=ON\n"); }
    return false;
#else
    // pass-through entries (src/native/passthrough.cpp) only exist to be replayed
    return v && std::strncmp(name, "pass", 4) != 0 && listedCached(v, name, 1);
#endif
}

bool verifyCall(M& m, uint32_t addr, Fn native, const char* name, unsigned flags) {
    Fn tr = translated(addr);
    if (!tr || tr == native) { native(m); return true; }
    std::vector<WriteRec>* const outer = m.wlog;   // (nested rewrites: not verified inside another)
    if (outer) { native(m); return true; }
    // a rewrite already found different 64 times is not checked again: the translation runs (one
    // that crashed on every call wore the crash recovery down until two check runs hung)
    bool known = false;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gTally.find(name);
        if (it != gTally.end() && it->second.bad >= 64) { it->second.skipped++; known = true; }
    }
    if (known) { tr(m); return true; }

    cpuNoYield(1);
    std::snprintf(tCurrent, sizeof tCurrent, "%s (%08x), translation", name, addr);
    const M start = m;
    NestState nest;
    NestState* const nestOuter = gNest;
    gNest = &nest;
    std::vector<WriteRec> logT, logN;
    // a call that would block cannot be checked: undo what was done and run the translation
    sigjmp_buf abortJb;
    if (sigsetjmp(abortJb, 1) != 0) {
        std::vector<WriteRec>& log = nest.phase == 1 ? logT : logN;
        for (auto it = log.rbegin(); it != log.rend(); ++it) std::memcpy(m.mem + it->addr, &it->old, it->size);
        m = start; m.wlog = nullptr;
        gNest = nestOuter; tCurrent[0] = 0; tRecover = nullptr;
        cpuNoYield(-1);
        { std::lock_guard<std::mutex> lk(gMu); gTally[name].skipped++; }
        tr(m);
        return true;
    }
    tAbort = &abortJb;
    // 1. the translation
    m.wlog = &logT;
    nest.phase = 1;
    tSkip = false; tSkipEffect = false;
    tr(m);
    m.wlog = nullptr;
    if (tSkip) {   // it blocked or met an effect (verifyAbortBlocking, verifyEffect): its result stands
        tSkip = false; tAbort = nullptr;
        gNest = nestOuter; tCurrent[0] = 0;
        std::lock_guard<std::mutex> lk(gMu);
        if (tSkipEffect) gTally[name].effects++; else gTally[name].skipped++;
        return true;
    }
    const M afterT = m;
    // SLRR_VERIFY_FULL (debugging): all of memory after the translation, to find what the store log misses
    static const bool full = std::getenv("SLRR_VERIFY_FULL") != nullptr;
    std::vector<uint8_t> fullT;
    const uint32_t imgLo = 0x400000, imgHi = 0x700000, heapLo = 0x10000000, heapHi = space().heapNext, stLo = afterT.esp - 0x20000, stHi = afterT.esp + 0x20000;
    if (full) {
        fullT.insert(fullT.end(), m.mem + imgLo, m.mem + imgHi);
        fullT.insert(fullT.end(), m.mem + heapLo, m.mem + heapHi);
        fullT.insert(fullT.end(), m.mem + stLo, m.mem + stHi);
    }
    std::unordered_map<uint32_t, uint8_t> postT;       // byte -> value the translation left
    for (const WriteRec& r : logT) for (uint32_t i = 0; i < r.size; ++i) postT[r.addr + i] = m.mem[r.addr + i];
    for (auto it = logT.rbegin(); it != logT.rend(); ++it) std::memcpy(m.mem + it->addr, &it->old, it->size);

    // 2. the rewrite, from the same state
    m = start;
    m.wlog = &logN;
    nest.phase = 2;
    std::snprintf(tCurrent, sizeof tCurrent, "%s (%08x), rewrite", name, addr);
    bool crashed = false;
    tEffect2 = false;
    {
        sigjmp_buf jb;
        const size_t held = tHeld.size();
        if (sigsetjmp(jb, 1) == 0) { tRecover = &jb; tGuardLoads = 0; native(m); }
        else {
            crashed = true;
            while (tHeld.size() > held) { tHeld.back()->unlock(); tHeld.pop_back(); }   // locks the crash left held
        }
        tRecover = nullptr;
    }
    m.wlog = nullptr;
    gNest = nestOuter;
    tCurrent[0] = 0;
    tAbort = nullptr;
    cpuNoYield(-1);

    // 3. compare
    std::string diff;
    int shown = 0, stackNotes = 0;
    auto note = [&](const char* what, uint32_t a, uint32_t want, uint32_t got) {
        if (shown++ < 8) { char b[96]; std::snprintf(b, sizeof b, " %s %08x want %08x got %08x;", what, a, want, got); diff += b; }
    };
    const uint32_t esp = afterT.esp;
    if (crashed) note("crashed", 0, 0, 0);
    if (tEffect2) note("an effect outside memory the translation did not have", 0, 0, 1);
    if (m.esp != afterT.esp) note("esp", 0, afterT.esp, m.esp);
    if (m.eax != afterT.eax && !(flags & kNoEax)) note("eax", 0, afterT.eax, m.eax);
    if (m.ebx != afterT.ebx) note("ebx", 0, afterT.ebx, m.ebx);
    if (m.esi != afterT.esi) note("esi", 0, afterT.esi, m.esi);
    if (m.edi != afterT.edi) note("edi", 0, afterT.edi, m.edi);
    if (m.ebp != afterT.ebp) note("ebp", 0, afterT.ebp, m.ebp);
    if ((flags & kEcx) && m.ecx != afterT.ecx) note("ecx", 0, afterT.ecx, m.ecx);
    if ((flags & kEdx) && m.edx != afterT.edx) note("edx", 0, afterT.edx, m.edx);
    static const bool strict = std::getenv("SLRR_VERIFY_STRICT") != nullptr;   // also ecx, edx and the x87 stack
    if (strict) {
        if (m.ecx != afterT.ecx) note("ecx", 0, afterT.ecx, m.ecx);
        if (m.edx != afterT.edx) note("edx", 0, afterT.edx, m.edx);
        if (m.df != afterT.df) note("df", 0, afterT.df, m.df);
        if (m.fcw != afterT.fcw) note("fcw", 0, afterT.fcw, m.fcw);
        if (m.fsw != afterT.fsw) note("fsw", 0, afterT.fsw, m.fsw);
        if (m.fop != afterT.fop || m.fa != afterT.fa || m.fb != afterT.fb || m.fr != afterT.fr || m.fsz != afterT.fsz || m.cfk != afterT.cfk || m.rawf != afterT.rawf)
            note("flags", m.fop | (afterT.fop << 8), afterT.fr, m.fr);
        for (int k = 0; k < 8; ++k) if (m.st[k] != afterT.st[k] && !(std::isnan(m.st[k]) && std::isnan(afterT.st[k]))) {
            float a = (float)afterT.st[k], b = (float)m.st[k]; uint32_t ua, ub; std::memcpy(&ua, &a, 4); std::memcpy(&ub, &b, 4);
            note("st slot", (uint32_t)k, ua, ub);
        }
    }
    if (m.top != afterT.top) note("x87 top", 0, (uint32_t)afterT.top, (uint32_t)m.top);
    else if (m.top != start.top && m.st[m.top & 7] != afterT.st[afterT.top & 7]) {
        float a = (float)afterT.st[afterT.top & 7], b = (float)m.st[m.top & 7]; uint32_t ua, ub; std::memcpy(&ua, &a, 4); std::memcpy(&ub, &b, 4);
        note("st0", 0, ua, ub);
    }
    for (const auto& kv : postT)
        if (!deadStack(kv.first, esp) && m.mem[kv.first] != kv.second) note("byte", kv.first, kv.second, m.mem[kv.first]);
        else if ((flags & kStack) && kv.first < esp && esp - kv.first <= 0x400 && m.mem[kv.first] != kv.second)
            { note("stack below esp", esp - kv.first, kv.second, m.mem[kv.first]); ++stackNotes; }
    for (const WriteRec& r : logN)
        for (uint32_t i = 0; i < r.size; ++i) {
            const uint32_t a = r.addr + i;
            if (postT.count(a) || deadStack(a, esp)) continue;
            // the translation left this byte alone: it must still hold what it held before
            uint8_t orig = 0;
            for (const WriteRec& q : logN) if (q.addr <= a && a < q.addr + q.size) { std::memcpy(&orig, (const uint8_t*)&q.old + (a - q.addr), 1); break; }
            if (m.mem[a] != orig) note("stray", a, orig, m.mem[a]);
        }

    static const bool keepRegs = std::getenv("SLRR_VERIFY_KEEPREGS") != nullptr;   // experiment: the translation's ecx/edx
    if (keepRegs) { m.ecx = afterT.ecx; m.edx = afterT.edx; if (std::getenv("SLRR_VERIFY_KEEPFLAGS")) static_cast<Flags&>(m) = static_cast<const Flags&>(afterT); }
    // a rewrite that differs: the game goes on with the translation's result
    static const bool alwaysRevert = std::getenv("SLRR_VERIFY_REVERT") != nullptr;   // experiment
    if (shown || alwaysRevert) {
        for (auto it = logN.rbegin(); it != logN.rend(); ++it) std::memcpy(m.mem + it->addr, &it->old, it->size);
        for (const auto& kv : postT) m.mem[kv.first] = kv.second;
        std::vector<WriteRec>* const keep = m.wlog;
        m = afterT;
        m.wlog = keep;
    }
    static const bool deadDiag = std::getenv("SLRR_VERIFY_DEADSTACK") != nullptr;   // debugging: the garbage below esp
    if (deadDiag) {
        int k = 0;
        for (const auto& kv : postT)
            if (deadStack(kv.first, esp) && m.mem[kv.first] != kv.second && k++ < 24)
                std::fprintf(stderr, "[verify-dead] %s: esp-%x translation %02x rewrite %02x\n", name, esp - kv.first, kv.second, m.mem[kv.first]);
        if (k) std::fprintf(stderr, "[verify-dead] %s: %d bytes of dead stack differ\n", name, k);
    }
    if (full && !shown) {
        int k = 0; size_t o = 0;
        auto cmp = [&](uint32_t lo, uint32_t hi) {
            for (uint32_t x = lo; x < hi; ++x, ++o)
                if (m.mem[x] != fullT[o] && !(x < esp && esp - x <= 0x10000) && k++ < 12)
                    std::fprintf(stderr, "[verify-full] %s: unlogged difference at %08x: translation %02x, rewrite %02x\n", name, x, fullT[o], m.mem[x]);
        };
        cmp(imgLo, imgHi); cmp(heapLo, heapHi < space().heapNext ? heapHi : space().heapNext); cmp(stLo, stHi);
        if (k) std::fprintf(stderr, "[verify-full] %s: %d unlogged differences\n", name, k);
    }
    std::lock_guard<std::mutex> lk(gMu);
    Tally& t = gTally[name];
    t.calls++;
    t.replayed += nest.replayed; t.missed += nest.missed;
    if (shown && shown == stackNotes) {
        if (++t.stack <= 4) std::fprintf(stderr, "[verify] %s (%08x) differs on the dead stack only (%d):%s\n", name, addr, shown, diff.c_str());
    } else if (shown) {
        t.bad++;
        if (t.bad <= 20) std::fprintf(stderr, "[verify] %s (%08x) differs (%d):%s\n", name, addr, shown, diff.c_str());
    }
    if ((t.calls & (t.calls - 1)) == 0 && (t.calls == 1 || t.calls >= 256))
        std::fprintf(stderr, "[verify] %s: %llu calls, %llu differ (nested calls replayed %llu, run again %llu)\n", name, (unsigned long long)t.calls,
                     (unsigned long long)t.bad, (unsigned long long)t.replayed, (unsigned long long)t.missed);
    return shown == 0;
}

} // namespace x86
} // namespace slrr
