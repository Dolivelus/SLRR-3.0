// Checking a native rewrite against its translation. See x86verify.h.
#include "x86verify.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>

namespace slrr {
namespace x86 {

namespace {
struct Tally { uint64_t calls = 0, bad = 0, replayed = 0, missed = 0; };
std::mutex gMu;
std::map<std::string, Tally> gTally;

bool listed(const char* list, const char* name) {
    if (!*list || !std::strcmp(list, "1") || !std::strcmp(list, "all")) return true;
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
    std::vector<std::pair<uint32_t, uint8_t>> bytes;   // what it left in memory (not its stack)
};
struct NestState { int phase = 0, depth = 0; std::vector<NestRec> recs; size_t next = 0; uint64_t replayed = 0, missed = 0; };
thread_local NestState* gNest = nullptr;
} // namespace
void cpuNoYield(int d);   // x86threads.cpp

void nestedCall(M& m, uint32_t addr, Fn native) {
    NestState* const s = gNest;
    if (!s || s->depth) { native(m); return; }
    if (s->phase == 1) {
        NestRec r;
        r.addr = addr; r.self = m.ecx; r.entryEsp = m.esp;
        for (int k = 0; k < 4; ++k) r.args[k] = m.r32(m.esp + 4 + 4 * k);
        const size_t b = m.wlog->size();
        const int top0 = m.top;
        s->depth++; native(m); s->depth--;
        r.exitEsp = m.esp; r.eax = m.eax; r.ecx = m.ecx; r.edx = m.edx;
        r.pushed = (top0 - m.top) & 7; r.exitTop = m.top; std::memcpy(r.st, m.st, sizeof r.st); r.fsw = m.fsw;
        for (size_t i = b; i < m.wlog->size(); ++i) {
            const WriteRec& w = (*m.wlog)[i];
            for (uint32_t k = 0; k < w.size; ++k)
                if (!deadStack(w.addr + k, r.exitEsp)) r.bytes.push_back({w.addr + k, m.mem[w.addr + k]});
        }
        s->recs.push_back(std::move(r));
        return;
    }
    // the same call: the arguments the callee pops all equal; for one that
    // pops none (cdecl, or a method without arguments) the first argument
    // or `this`. A few records may be skipped (calls the rewrite does not make).
    auto same = [&](const NestRec& r) {
        if (r.addr != addr) return false;
        const uint32_t n = (r.exitEsp - r.entryEsp - 4) / 4;
        if (n) { for (uint32_t k = 0; k < n && k < 4; ++k) if (r.args[k] != m.r32(m.esp + 4 + 4 * k)) return false; return true; }
        return r.args[0] == m.r32(m.esp + 4) || r.self == m.ecx;
    };
    size_t hit = s->recs.size();
    for (size_t k = s->next; k < s->recs.size() && k < s->next + 8; ++k) if (same(s->recs[k])) { hit = k; break; }
    if (hit < s->recs.size()) {
        s->next = hit + 1;
        const NestRec& r = s->recs[hit];
        for (const auto& kv : r.bytes) m.w8(kv.first, kv.second);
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
    s->depth++; native(m); s->depth--;
}

bool verifyOn(const char* name) {
    static const char* v = std::getenv("SLRR_VERIFY");
#ifndef X86_WLOG
    // stores are only recorded in a build configured with SLRR_VERIFY_BUILD=ON
    static bool said = false;
    if (v && !said) { said = true; std::fprintf(stderr, "[verify] SLRR_VERIFY needs a build configured with -DSLRR_VERIFY_BUILD=ON\n"); }
    return false;
#else
    // pass-through entries (src/native/passthrough.cpp) only exist to be replayed
    return v && std::strncmp(name, "pass", 4) != 0 && listed(v, name);
#endif
}

bool verifyCall(M& m, uint32_t addr, Fn native, const char* name) {
    Fn tr = translated(addr);
    if (!tr || tr == native) { native(m); return true; }
    std::vector<WriteRec>* const outer = m.wlog;   // (nested rewrites: not verified inside another)
    if (outer) { native(m); return true; }

    cpuNoYield(1);
    const M start = m;
    NestState nest;
    NestState* const nestOuter = gNest;
    gNest = &nest;
    // 1. the translation
    std::vector<WriteRec> logT;
    m.wlog = &logT;
    nest.phase = 1;
    tr(m);
    m.wlog = nullptr;
    const M afterT = m;
    std::unordered_map<uint32_t, uint8_t> postT;       // byte -> value the translation left
    for (const WriteRec& r : logT) for (uint32_t i = 0; i < r.size; ++i) postT[r.addr + i] = m.mem[r.addr + i];
    for (auto it = logT.rbegin(); it != logT.rend(); ++it) std::memcpy(m.mem + it->addr, &it->old, it->size);

    // 2. the rewrite, from the same state
    m = start;
    std::vector<WriteRec> logN;
    m.wlog = &logN;
    nest.phase = 2;
    native(m);
    m.wlog = nullptr;
    gNest = nestOuter;
    cpuNoYield(-1);

    // 3. compare
    std::string diff;
    int shown = 0;
    auto note = [&](const char* what, uint32_t a, uint32_t want, uint32_t got) {
        if (shown++ < 8) { char b[96]; std::snprintf(b, sizeof b, " %s %08x want %08x got %08x;", what, a, want, got); diff += b; }
    };
    const uint32_t esp = afterT.esp;
    if (m.esp != afterT.esp) note("esp", 0, afterT.esp, m.esp);
    if (m.eax != afterT.eax) note("eax", 0, afterT.eax, m.eax);
    if (m.ebx != afterT.ebx) note("ebx", 0, afterT.ebx, m.ebx);
    if (m.esi != afterT.esi) note("esi", 0, afterT.esi, m.esi);
    if (m.edi != afterT.edi) note("edi", 0, afterT.edi, m.edi);
    if (m.ebp != afterT.ebp) note("ebp", 0, afterT.ebp, m.ebp);
    if (m.top != afterT.top) note("x87 top", 0, (uint32_t)afterT.top, (uint32_t)m.top);
    else if (m.top != start.top && m.st[m.top & 7] != afterT.st[afterT.top & 7]) {
        float a = (float)afterT.st[afterT.top & 7], b = (float)m.st[m.top & 7]; uint32_t ua, ub; std::memcpy(&ua, &a, 4); std::memcpy(&ub, &b, 4);
        note("st0", 0, ua, ub);
    }
    for (const auto& kv : postT)
        if (!deadStack(kv.first, esp) && m.mem[kv.first] != kv.second) note("byte", kv.first, kv.second, m.mem[kv.first]);
    for (const WriteRec& r : logN)
        for (uint32_t i = 0; i < r.size; ++i) {
            const uint32_t a = r.addr + i;
            if (postT.count(a) || deadStack(a, esp)) continue;
            // the translation left this byte alone: it must still hold what it held before
            uint8_t orig = 0;
            for (const WriteRec& q : logN) if (q.addr <= a && a < q.addr + q.size) { std::memcpy(&orig, (const uint8_t*)&q.old + (a - q.addr), 1); break; }
            if (m.mem[a] != orig) note("stray", a, orig, m.mem[a]);
        }

    std::lock_guard<std::mutex> lk(gMu);
    Tally& t = gTally[name];
    t.calls++;
    t.replayed += nest.replayed; t.missed += nest.missed;
    if (shown) {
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
