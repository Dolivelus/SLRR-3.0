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
struct Tally { uint64_t calls = 0, bad = 0; };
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
} // namespace

bool verifyOn(const char* name) {
    static const char* v = std::getenv("SLRR_VERIFY");
#ifndef X86_WLOG
    // stores are only recorded in a build configured with SLRR_VERIFY_BUILD=ON
    static bool said = false;
    if (v && !said) { said = true; std::fprintf(stderr, "[verify] SLRR_VERIFY needs a build configured with -DSLRR_VERIFY_BUILD=ON\n"); }
    return false;
#else
    return v && listed(v, name);
#endif
}

bool verifyCall(M& m, uint32_t addr, Fn native, const char* name) {
    Fn tr = translated(addr);
    if (!tr || tr == native) { native(m); return true; }
    std::vector<WriteRec>* const outer = m.wlog;   // (nested rewrites: not verified inside another)
    if (outer) { native(m); return true; }

    const M start = m;
    // 1. the translation
    std::vector<WriteRec> logT;
    m.wlog = &logT;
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
    native(m);
    m.wlog = nullptr;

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
    if (shown) {
        t.bad++;
        if (t.bad <= 20) std::fprintf(stderr, "[verify] %s (%08x) differs (%d):%s\n", name, addr, shown, diff.c_str());
    }
    if ((t.calls & (t.calls - 1)) == 0 && (t.calls == 1 || t.calls >= 256))
        std::fprintf(stderr, "[verify] %s: %llu calls, %llu differ\n", name, (unsigned long long)t.calls, (unsigned long long)t.bad);
    return shown == 0;
}

} // namespace x86
} // namespace slrr
