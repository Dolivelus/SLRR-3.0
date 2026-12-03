// Engine functions that walk long linked lists, left translated, with the
// lists' nodes fetched into the cache first. Each list is a chain of loads that
// each wait for the one before (a cache miss a node, thousands of nodes a
// frame); the nodes the last walk met are fetched all at once, which the
// memory system does in parallel, and the translation then finds them there.
// Only the cache sees the remembered nodes: the walk itself is the original's,
// so these are "pass" entries (the translation's own behaviour).
#include "calls.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace slrr {
namespace {

// A list as the resource engine keeps them: a sentinel-ended chain, the next
// node at +0xC (a node is real when its own +0xC is set).
struct Chain {
    std::vector<uint32_t> nodes;
    void warm(const uint8_t* mem, std::initializer_list<uint32_t> offs) const {
        for (uint32_t n : nodes)
            for (uint32_t o : offs) __builtin_prefetch(mem + n + o);
    }
    void learn(x86::M& m, uint32_t headSlot) {
        nodes.clear();
        const uint32_t head = m.r32(headSlot);
        uint32_t n = head && m.r32(head + 0xc) ? head : 0;
        while (n && nodes.size() < (1u << 20)) {
            nodes.push_back(n);
            const uint32_t nx = m.r32(n + 0xc);
            n = nx && m.r32(nx + 0xc) ? nx : 0;
        }
    }
};

// 0x537ED0  ResourceEngine::GCSweep(int all)  (thiscall, ret 4)
// For each resource type 1..21 it walks the type's list at +0x150 (+type *
// 0x90), the resources not used for 8 frames (their frame at +0x74), and
// most frames the list at +0x17C too. The nodes read: +0xC, +0x10, +0x14,
// +0x4C, +0x54, +0x64, +0x74.
// SLRR_WARM_STATS=1: the lists' lengths every 600 calls.
void passWarmGCSweep(x86::M& m) {
    static Chain a[22], b[22];
    static uint32_t last = 0;
    const uint32_t self = m.ecx;
    if (self == last)
        for (int t = 1; t <= 21; ++t) { a[t].warm(m.mem, {0xc, 0x4c, 0x74}); b[t].warm(m.mem, {0xc, 0x4c, 0x74}); }
    x86::translated(0x537ed0)(m);
    // (the lists as the sweep left them, from the cache)
    for (int t = 1; t <= 21; ++t) { a[t].learn(m, self + t * 0x90 + 0x150); b[t].learn(m, self + t * 0x90 + 0x17c); }
    last = self;
    static const bool stats = std::getenv("SLRR_WARM_STATS") != nullptr;
    static unsigned calls = 0;
    if (stats && ++calls % 600 == 0) {
        size_t na = 0, nb = 0;
        for (int t = 1; t <= 21; ++t) { na += a[t].nodes.size(); nb += b[t].nodes.size(); }
        std::fprintf(stderr, "[warm] GC sweep lists: %zu + %zu resources\n", na, nb);
    }
}

} // namespace

void h_passWarmGCSweep(x86::M& m) { x86::nativeEntry(m, 0x537ed0, passWarmGCSweep, "passWarmGCSweep"); }

} // namespace slrr
