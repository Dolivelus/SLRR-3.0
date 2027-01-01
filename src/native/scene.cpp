// The renderer's walk over the scene tree that sorts objects into its draw
// queues.
#include "../workers.h"
#include "calls.h"
#include "../cityprops.h"
#include "../d3d9gl.h"
#include <unordered_map>
#include <cstdlib>
#include <cstdio>
#include <algorithm>
#include <map>
#include <set>
#include <functional>
#include <cmath>
#include <cstring>
#include <vector>
#include <memory>
#include <string>

namespace slrr {
void cameraScene(uint32_t gfxCamera);   // (camera.cpp)
void h_gh_543d30(x86::M& m);

namespace x86 { const std::string& gameRoot(); }
namespace {
using namespace native;

bool c0(double a, double b) { return a < b || std::isnan(a) || std::isnan(b); }
bool c3(double a, double b) { return a == b || std::isnan(a) || std::isnan(b); }

// an object's record for this renderer: the object keeps one per renderer
// (+0xD0 count, +0xD4 array), each starting with its renderer
uint32_t findRecord(M& m, uint32_t r, uint32_t o) {
    const uint32_t n = m.r32(o + 0xd0), arr = m.r32(o + 0xd4);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t e = m.r32(arr + 4 * i);
        if (m.r32(e) == r) return e;
    }
    return 0;
}
// a new record from the renderer's pool (+0x668), appended to the object's
uint32_t newRecord(M& m, uint32_t r, uint32_t o) {
    call(m, 0x5159f0, r + 0x668);
    const uint32_t rec = m.eax;
    if (rec) call(m, 0x515850, rec, {r, o});
    m.w32(rec + 0x1c, m.r32(rec + 0x1c) | 1);
    ccall(m, 0x54f580, {m.r32(o + 0xd4), m.r32(o + 0xd0) * 4 + 4});   // Engine_realloc
    m.w32(o + 0xd4, m.eax);
    m.w32(m.eax + 4 * m.r32(o + 0xd0), rec);
    m.w32(o + 0xd0, m.r32(o + 0xd0) + 1);
    m.w32(rec + 0x1c, m.r32(rec + 0x1c) & 0x0fffffffu);
    m.w32(rec + 0x18, 0);
    return rec;
}
void markQueued(M& m, uint32_t rec) { m.w32(rec + 0x1c, (m.r32(rec + 0x1c) & ~3u) | 4); }
// the sort key: how far below full detail the object is (0x5F08F0 - its
// detail +0x70), or the constant at 0x65C2D0 for an object with no volume
uint32_t sortKey(M& m, uint32_t o) {
    if (m.r32(o + 0x80) == 2) return m.r32(0x65c2d0);
    const float k = (float)((double)m.rf(0x5f08f0) - (double)m.rf(o + 0x70));
    uint32_t b; std::memcpy(&b, &k, 4); return b;
}
float asFloat(uint32_t b) { float f; std::memcpy(&f, &b, 4); return f; }

// The visible list. In the city the walk visits 10-40 thousand objects a frame, and all but one or
// two thousand of them come to nothing: drawn by the host, containers, under the detail cut, or
// loaded already and drawn from their record. The original skips a branch only when everything in it
// is loaded and shown (record bit 1), and one object behind a house is enough to spoil that.
// So a branch of 2 to 1000 visits keeps the objects in it that still want a look (queued for the
// occlusion test or the loader, or not loaded yet), and only those are visited; the whole branch is
// walked again every 7th frame - the sweep (0x537ED0) calls an object old after 8 without a touch.
// An object that comes into range is up to 6 frames late by that.
//   - a branch is walked again at once when it was released (0x511E60) or the frustum cut it
//     (0x511180 went into it) since;
//   - the lists hold object pointers: a destroyed object (0x53F140, 0x543D30) leaves a serial
//     in gGone, and a list older than the serial of anything in it is not used.
// SLRR_VISIBLE_LIST=0 or SLRR_EVERY_FRAME=1: the whole walk every frame, as the original.
//   - walking a branch whole is done by LightWalk, without engine code: it does what a visit does to
//     objects that need nothing, and names those that need something for the engine's own visit
//     (rendererCollect). The branches due in a frame are walked by several threads at once, before
//     the engine's walk starts (workers.h; SLRR_WORKERS=0: by the one).
struct Want { uint32_t o, parent; };
struct Walked {
    uint32_t frame = 0, visits = 0;
    uint64_t serial = 0;
    bool big = false, whole = false;       // too large for a branch; everything in it shown
    std::vector<Want> want;                // a look every frame
    std::vector<uint32_t> once, touch;     // the engine's own visit now; 0x537D10
};
struct Branch { uint32_t o = 0, r = 0, full = 0, visits = 0, seen = 0, big = 0; bool whole = false; uint64_t serial = 0; std::vector<Want> want; Walked pre; };
constexpr uint32_t kBranches = 16384, kGone = 65536;
Branch gBranch[kBranches];
uint64_t gGone[kGone], gSerial = 1;
std::vector<Want> gWant;         // what the walk in progress found
// SLRR_COLLECT_STATS: objects queued twice in one frame for the same renderer (must be none)
uint64_t gTwice = 0;
void countQueued(M& m, uint32_t r, uint32_t o) {
    static std::set<std::pair<uint32_t, uint32_t>> seen; static uint32_t at = 0;
    const uint32_t f = m.r32(0x6200a4);
    if (f != at) { at = f; seen.clear(); }
    if (!seen.insert({r, o}).second && ++gTwice <= 20) std::fprintf(stderr, "[collect] frame %u: %08x (type %u, id %08x) queued twice\n", f, o, m.r32(o + 0x4c), m.r32(o + 0x50));
}
uint64_t gListed = 0, gListFull = 0, gListBad = 0, gAhead = 0, gLight = 0;   // (SLRR_COLLECT_STATS)
inline uint32_t hashOf(uint32_t o) { return (o >> 2) * 2654435761u; }
inline Branch& branchOf(uint32_t o) { return gBranch[hashOf(o) >> 18]; }
inline uint64_t& goneOf(uint32_t o) { return gGone[hashOf(o) >> 16]; }
inline void dropBranch(uint32_t r, uint32_t o) { Branch& b = branchOf(o); if (b.o == o && b.r == r && !b.big) b.o = 0; }
bool everyFrame();
bool listsOn() {
    static const bool on = !everyFrame() && !(std::getenv("SLRR_VISIBLE_LIST") && std::atoi(std::getenv("SLRR_VISIBLE_LIST")) == 0);
    return on;
}
constexpr uint32_t kFull = 7, kMost = 1000, kLeast = 2;
std::vector<uint32_t> gDue[16];      // the branches that fall due in a frame, by frame & 15
void want(M& m, uint32_t o) { gWant.push_back({o, m.r32(o + 0x14)}); }
bool branchGood(M& m, const Branch& b) {
    if (goneOf(b.o) >= b.serial) return false;
    for (const Want& w : b.want) if (goneOf(w.o) >= b.serial || m.r32(w.o + 0x14) != w.parent) return false;
    return true;
}

// 0x511E60  void Renderer::release(Object* o)  (thiscall, ret 4)
//
// An object under the detail cut, and everything below it: its record for
// this renderer (if it has one) is taken off the object's list (the last
// one moved into its place; the list freed when it was the only one, the
// object's detail +0x6C and its second setter cleared, the frame stamped)
// and given back (0x513FB0) after the record is marked released (+0x1C:
// bits 0 and 2 off, bit 1 on). Either way the object gets detail 0
// (0x513CC0 with off = 1), a non-mesh its first setter's 1.0, its level of
// detail prepared (0x5447D0 with 0xE0000000, 0, 10.0) and, when that left
// it loaded and its part (virtual +0xC(1.0)) is there, its children the
// same. Every frame, for every object under the cut: Valo City sends a few
// thousand here, and through them their subtrees.
// 0x54BED0 LogStream::write(const char*): the release build compiled the logs out (it only takes
// and gives back the stream's semaphore). With SLRR_SCRIPT_LOG=1 the scripts' System.log (the
// "Script log" stream at 0x62DEF8) goes to the host's log as [script] lines; the VirtualMachine
// stream (0x62F018) too with SLRR_SCRIPT_LOG=2.
void logStreamWrite(M& m) {
    const uint32_t esp0 = m.esp, self = m.ecx, text = m.r32(esp0 + 4);
    static const int want = [] { const char* e = std::getenv("SLRR_SCRIPT_LOG"); return e ? std::atoi(e) : 0; }();
    if (want && text && (self == 0x62def8u || (want >= 2 && self == 0x62f018u))) {
        static std::string line;
        for (uint32_t a = text, n = 0; n < 4096; ++a, ++n) {
            const char ch = (char)m.r8(a);
            if (!ch) break;
            if (ch == '\n' || ch == '\r') {
                if (!line.empty()) std::fprintf(stderr, "[script] %s\n", line.c_str());
                line.clear();
            } else line += ch;
        }
    }
    m.eax = 0; m.esp = esp0 + 8;
}

// The children of an object under the cut, already released: every 16th frame is enough. The walk
// hands the same few thousand objects here every frame and 99.6% of the visits below them find
// nothing to give back; what is left sets detail 0 again. (It does not keep resources in use: those
// below a released object age out in the sweep, 0x537ED0, visited or not.) An object with a record was collected since, so
// its children are visited. SLRR_EVERY_FRAME=1: every frame, as the original.
#ifdef X86_WLOG
bool everyFrame() { return true; }   // (a build that checks against the translation)
#else
bool everyFrame() { static const bool on = std::getenv("SLRR_EVERY_FRAME") != nullptr; return on; }
#endif
bool releasedLately(M& m, uint32_t r, uint32_t o) {
    struct E { uint32_t o, r, frame; };
    static E seen[16384];
    E& e = seen[(o >> 4) & 16383];
    const uint32_t f = m.r32(0x6200a4);
    if (e.o == o && e.r == r) {
        if (f - e.frame < 16) return true;
        e.frame = f;
    } else e = E{o, r, f - ((o >> 6) & 15)};   // (spread over the frames)
    return false;
}

void rendererRelease(M& m) {
    static int depth = 0;   // (engine code is one thread's at a time, and only the renderer's comes here)
    const uint32_t r = m.ecx, esp0 = m.esp, o = m.r32(esp0 + 4);
    const uint32_t cEbx = m.ebx, cEbp = m.ebp, cEsi = m.esi, cEdi = m.edi;
    m.w32(esp0 - 4, cEbx); m.w32(esp0 - 8, cEbp); m.w32(esp0 - 0xc, cEsi); m.w32(esp0 - 0x10, cEdi);
    const uint32_t B = esp0 - 0x10;
    m.ebx = r; m.esi = o;
    // its record, if it has one
    uint32_t rec = 0;
    {
        const uint32_t n = m.r32(o + 0xd0);
        if (n) {
            const uint32_t arr = m.r32(o + 0xd4);
            for (uint32_t i = 0; i < n; i++) { const uint32_t e = m.r32(arr + 4 * i); if (m.r32(e) == r) { rec = e; break; } }
        }
    }
    m.esp = B;
    call(m, 0x513cc0, r, {o, 1});
    if (rec) {
        dropBranch(r, o);
        m.edi = rec;
        m.w32(rec + 0x1c, (m.r32(rec + 0x1c) & ~5u) | 2);
        const uint32_t n = m.r32(o + 0xd0);
        if (n) {
            const uint32_t arr = m.r32(o + 0xd4);
            m.w32(esp0 + 4, arr);
            uint32_t i = 0;
            while (i < n && m.r32(m.r32(arr + 4 * i)) != r) i++;
            if (i < n) {
                m.ebp = m.r32(arr + 4 * i);
                if (n > 1) {
                    m.w32(arr + 4 * i, m.r32(arr + 4 * n - 4));
                    m.esp = B;
                    ccall(m, 0x54f580, {m.r32(o + 0xd4), (m.r32(o + 0xd0) << 5) - 0x20});   // Engine_realloc (the size as the original works it out)
                    m.w32(o + 0xd4, m.eax);
                } else {
                    m.esp = B;
                    ccall(m, 0x54f5b0, {arr});                  // Engine_free
                    m.w32(o + 0xd4, 0); m.w32(o + 0x6c, 0);
                    m.esp = B;
                    vcall(m, o, 0x18, &M::edx, {0});
                    m.w32(o + 0x78, m.r32(0x6200a4));
                }
                m.w32(o + 0xd0, m.r32(o + 0xd0) - 1);
            }
        }
        m.esp = B;
        call(m, 0x513fb0, r, {rec});
    }
    if (m.r32(o + 0x4c) != 1) { m.esp = B; vcall(m, o, 0x14, &M::edx, {0x3f800000u}); }
    m.esp = B;
    call(m, 0x5447d0, o, {0xe0000000u, 0, 0x41200000u});
    if (!(m.eax & 0x80000000u) && !(depth == 0 && !everyFrame() && !rec && releasedLately(m, r, o))) {
        m.esp = B;
        vcall(m, o, 0xc, &M::eax, {0x3f800000u});
        if (m.eax) {
            const uint32_t head = m.r32(o + 0x20);
            uint32_t c = m.r32(head + 4) ? head : 0;
            m.esi = head;
            ++depth;
            while (c) {
                m.edi = c;
                m.esp = B;
                call(m, 0x511e60, r, {c});
                c = m.r32(c + 4);
                if (!c || !m.r32(c + 4)) break;
            }
            --depth;
        }
    }
    m.ebx = cEbx; m.ebp = cEbp; m.esi = cEsi; m.edi = cEdi;
    m.eax = 0; m.esp = esp0 + 8;
}

// 0x511940  int Renderer::collect(Object* o)  (thiscall, ret 4)
//
// Containers (+0x4C == 2) are skipped. The object's detail is updated
// (0x513CC0); one below the cut-off (0x65C33C) is handed to 0x511E60.
// Otherwise its record for this renderer is found or made, and:
//   - a mesh (type 1) whose current part (virtual +0xC(1.0)) is loaded goes
//     into the mesh queue (heap at 0x65C388, ordered by 0x515910);
//   - type 3 goes into the queue at 0x65C3E0, ordered by sort key;
//     both are binary heaps of 16-byte entries {key, -, object, record}
//     and the record is marked queued (+0x1C low bits 4);
//   - a mesh with nothing loaded either goes to 0x511E60 (+0x54 bit 6) or,
//     when it refreshes (+0x54 bit 8) and has no handle yet (record +0x1C
//     bit 31), gets a 0x20-byte handle object (vtable 0x5F3048) registered
//     with the renderer's tables at +0x6D40.
// Everything not queued is placed (0x419860) and its children collected
// in turn; the answer is 1 when all of them were (and for a record already
// handled), else 0, the record then marked queued.
// The objects come in nearly the same order every frame, each a cache miss or several: the objects
// of the last frame's walk are fetched a few ahead of this one's (only the cache sees that list).
// A new frame is a new engine frame number ([0x6200A4]).
struct VisitOrder {
    std::vector<uint32_t> prev, cur;
    uint32_t frame = 0xffffffffu;
    size_t at = 0;
    void visit(M& m, uint32_t o) {
        const uint32_t f = m.r32(0x6200a4);
        if (f != frame) { frame = f; prev.swap(cur); cur.clear(); at = 0; }
        if (at + 8 < prev.size()) {
            const uint8_t* p = m.mem + prev[at + 8];
            __builtin_prefetch(p + 0x4c); __builtin_prefetch(p + 0x8c); __builtin_prefetch(p + 0xcc);
        }
        ++at;
        if (cur.size() < (1u << 20)) cur.push_back(o);
    }
};
VisitOrder gCollectOrder;
// SLRR_COLLECT_STATS=1: what the collect walk visits, per frame (averaged over 300 frames): by the
// node's type (+0x4C), how many fall under the detail cut, how many are queued for drawing
bool gTreePathOn() { static const bool on = std::getenv("SLRR_COLLECT_STATS") && std::atoi(std::getenv("SLRR_COLLECT_STATS")) >= 2; return on; }
struct CollectStats {
    uint32_t frame = 0xffffffffu, frames = 0;
    uint64_t visits[8] = {0}, cut[8] = {0}, queued[8] = {0}, renderers = 0;
    std::vector<uint32_t> seenR;
};
CollectStats gCS;
const bool gCSOn = std::getenv("SLRR_COLLECT_STATS") != nullptr;
// ... and how each visit of 0x511940 ended (SLRR_COLLECT_STATS)
enum { W_HOST, W_TYPE2, W_CUT, W_LIGHT_HANDLED, W_LIGHT_QUEUED, W_MESH_HANDLED, W_MESH_QUEUED, W_UNLOADED, W_NOPLACE, W_LEAF, W_INNER_ALL, W_INNER_PART, W_N };
uint64_t gWay[W_N] = {0};
inline void way(int w) { if (gCSOn) ++gWay[w]; }
// ... and by subtree: the scene walk (0x511180, recursive) keeps the path of nodes it is in; a
// visit counts for the node two below the walk's root (SLRR_COLLECT_STATS=2)
std::vector<uint32_t> gTreePath;
std::map<uint32_t, uint64_t> gBySubtree, gTreeVisits;
extern std::vector<uint32_t> gSkip;

// SLRR_PROPS_DUMP=FRAME (with SLRR_COLLECT_STATS=2): at that frame, what the largest subtrees of
// the walk hold - per node its type, resource id and pack, vtable, flags, volume and children -
// for the native city renderer (docs/city-renderer-plan.md, stage 1)
std::string packName(M& m, uint32_t id) {
    if ((id >> 16) == 0 || (id >> 16) == 0xffff) return "-";
    const uint32_t esp0 = m.esp, eax = m.eax, ecx = m.ecx, edx = m.edx;
    m.esp -= 0x40;
    call(m, 0x5383f0, m.r32(0x618d48), {id});
    std::string s;
    for (int i = 0; m.eax && i < 63; ++i) { const char c = (char)m.r8(m.eax + 0xc + i); if (!c) break; s += c; }
    m.esp = esp0; m.eax = eax; m.ecx = ecx; m.edx = edx;
    return s.empty() ? "?" : s;
}
struct PropsDump {
    std::map<std::string, uint64_t> hist;
    int lines = 0;
    void node(M& m, uint32_t n, int depth, bool print) {
        if (!n || depth > 12) return;
        const uint32_t type = m.r32(n + 0x4c), id = m.r32(n + 0x50), vt = m.r32(n);
        uint32_t kids = 0;
        const uint32_t head = m.r32(n + 0x20);
        for (uint32_t c = (head && m.r32(head + 4)) ? head : 0; c; ) { kids++; c = m.r32(c + 4); if (!c || !m.r32(c + 4)) break; }
        char key[96]; std::snprintf(key, sizeof key, "depth %d type %u vt %08x kids %s", depth, type, vt, kids == 0 ? "0" : kids == 1 ? "1" : kids < 10 ? "2-9" : "10+");
        hist[key]++;
        if (print && lines < 400) {
            lines++;
            std::fprintf(stderr, "[props] %*s%08x type %u id %08x (%s) vt %08x fl54 %08x kind %u c %.1f %.1f %.1f r %.2f kids %u det %.4f\n", depth * 2, "", n, type, id,
                         packName(m, id).c_str(), vt, m.r32(n + 0x54), m.r32(n + 0x80), m.rf(n + 0x84), m.rf(n + 0x88), m.rf(n + 0x8c), m.rf(n + 0x90), kids, m.rf(n + 0x6c));
            if (lines <= 12) {
                std::fprintf(stderr, "[props] %*s  raw:", depth * 2, "");
                for (uint32_t k = 0; k < 0xe0; k += 4) std::fprintf(stderr, "%s%08x", k % 32 ? " " : "\n[props]      ", m.r32(n + k));
                std::fprintf(stderr, "\n");
            }
        }
        int printed = 0;
        for (uint32_t c = (head && m.r32(head + 4)) ? head : 0; c; ) {
            node(m, c, depth + 1, print && printed++ < (depth < 2 ? 6 : 3));
            c = m.r32(c + 4); if (!c || !m.r32(c + 4)) break;
        }
    }
};
void propsDump(M& m, const std::vector<uint32_t>& roots) {
    PropsDump d;
    for (uint32_t r : roots) { std::fprintf(stderr, "[props] subtree %08x\n", r); d.node(m, r, 0, true); }
    std::fprintf(stderr, "[props] node kinds in these subtrees:\n");
    for (auto& kv : d.hist) std::fprintf(stderr, "[props]   %8llu  %s\n", (unsigned long long)kv.second, kv.first.c_str());
}

void subtreeDump(M& m) {
    std::vector<std::pair<uint64_t, uint32_t>> v;
    for (auto& kv : gBySubtree) v.push_back({kv.second, kv.first});
    std::sort(v.rbegin(), v.rend());
    static const int skipN = std::getenv("SLRR_SKIP_BIG_SUBTREES") ? std::atoi(std::getenv("SLRR_SKIP_BIG_SUBTREES")) : 0;
    if (skipN && gSkip.empty() && !v.empty() && v[0].first / 300 > 5000) {
        for (int i = 0; i < skipN && i < (int)v.size(); ++i) gSkip.push_back(v[i].second);
        std::fprintf(stderr, "[collect] skipping the %d largest subtrees from now\n", (int)gSkip.size());
    }
    uint64_t tot = 0; for (auto& e : v) tot += e.first;
    std::fprintf(stderr, "[collect] %zu subtrees, by visits a frame (node, type +0x4C, +0x50, vtable, walk visits):\n", v.size());
    for (size_t i = 0; i < v.size() && i < 14; ++i) {
        const uint32_t n = v[i].second;
        std::fprintf(stderr, "[collect]   %8.0f %5.1f%%  node %08x type %u id %08x vt %08x walk %.0f\n", v[i].first / 300.0, 100.0 * v[i].first / (tot ? tot : 1),
                     n, m.r32(n + 0x4c), m.r32(n + 0x50), m.r32(n), gTreeVisits[n] / 300.0);
    }
    static const long dumpAt = std::getenv("SLRR_PROPS_DUMP") ? std::atol(std::getenv("SLRR_PROPS_DUMP")) : 0;
    static bool dumped = false;
    if (dumpAt && !dumped && (long)m.r32(0x6200a4) >= dumpAt) {
        dumped = true;
        std::vector<uint32_t> roots;
        for (size_t i = 0; i < v.size() && i < 4; ++i) roots.push_back(v[i].second);
        propsDump(m, roots);
    }
    gBySubtree.clear(); gTreeVisits.clear();
}
void collectStat(M& m, uint32_t r, uint32_t o, int what) {   // what: 0 visit, 1 cut, 2 queued
    const uint32_t f = m.r32(0x6200a4);
    if (f != gCS.frame) {
        gCS.frame = f;
        if (++gCS.frames % 300 == 0) {
            if (gTreePathOn()) subtreeDump(m);
            std::fprintf(stderr, "[collect] per frame: renderers %.1f;", gCS.renderers / 300.0);
            for (int t = 0; t < 8; ++t) if (gCS.visits[t])
                std::fprintf(stderr, " type %d: %.0f visited, %.0f under the detail cut, %.0f queued;", t, gCS.visits[t] / 300.0, gCS.cut[t] / 300.0, gCS.queued[t] / 300.0);
            std::fprintf(stderr, "\n[collect] ways: host %.0f, type2 %.0f, cut %.0f, t3 handled %.0f, mesh handled %.0f, unloaded %.0f, noplace %.0f, leaf %.0f, inner all %.0f, inner part %.0f\n",
                         gWay[W_HOST] / 300.0, gWay[W_TYPE2] / 300.0, gWay[W_CUT] / 300.0, gWay[W_LIGHT_HANDLED] / 300.0, gWay[W_MESH_HANDLED] / 300.0, gWay[W_UNLOADED] / 300.0,
                         gWay[W_NOPLACE] / 300.0, gWay[W_LEAF] / 300.0, gWay[W_INNER_ALL] / 300.0, gWay[W_INNER_PART] / 300.0);
            std::fprintf(stderr, "[collect] branches: %.0f from their list, %.0f walked whole (%.0f ahead, by %d threads and this one), %.0f objects in them; %.0f lists dropped for an object moved or gone, %llu queued twice so far\n", gListed / 300.0, gListFull / 300.0, gAhead / 300.0, workerCount(), gLight / 300.0, gListBad / 300.0, (unsigned long long)gTwice);
            gListed = gListFull = gListBad = gAhead = gLight = 0;
            for (uint64_t& w : gWay) w = 0;
            gCS = CollectStats{}; gCS.frame = f;
        }
        gCS.seenR.clear();
    }
    const uint32_t t = std::min<uint32_t>(m.r32(o + 0x4c), 7);
    if (what == 0) {
        gCS.visits[t]++;
        if (!gTreePath.empty()) gBySubtree[gTreePath.size() > 2 ? gTreePath[2] : gTreePath.back()]++;
        if (std::find(gCS.seenR.begin(), gCS.seenR.end(), r) == gCS.seenR.end()) { gCS.seenR.push_back(r); gCS.renderers++; }
    } else if (what == 1) gCS.cut[t]++;
    else gCS.queued[t]++;
}
// 0x511180 (translated) behind a pass entry when SLRR_COLLECT_STATS=2: the path of the walk
// SLRR_SKIP_BIG_SUBTREES=N (with SLRR_COLLECT_STATS=2): from the 300th frame, the walk skips the
// N largest subtrees as counted so far (an experiment: what the frame costs without them)
std::vector<uint32_t> gSkip;
// SLRR_CITY=1: the map's placements are drawn by the host (cityprops.cpp) once their pack has been
// read, and the walk skips them then. A placement is a node of the map's tree with render parts:
// vtable 0x5F375C, type 1, flag 0x100 at +0x54 (the tree's own nodes carry 0x9, a light or sound
// leaf 0x29). Its pack is the high half of its resource id; the answer is kept per pack.
struct CityPack { int st = -1; std::string name; std::vector<int8_t> how; };   // -1 not asked, 0 not a map, 1 waiting, 2 drawn by the host
CityPack gCityPack[0x10000];
// SLRR_CITY_NEAR=FRAME,R: in that frame, the engine's placements within R of the eye in plan, with
// their parts, and the host's instances there (cityprops::dumpNear)
float gNear[3] = {0, 0, -1};   // (x, z, R) from the frame of SLRR_CITY_NEAR on, for 3 frames
uint32_t gNearFrame = 0;
void cityNear(M& m, uint32_t n, uint32_t id) {
    static std::set<uint32_t> seen;
    const float* q = gNear;
    if (q[2] <= 0 || seen.count(n) || m.r32(0x6200a4) > gNearFrame + 3) return;
    const float x = m.rf(n + 0x84), z = m.rf(n + 0x8c);
    if ((x - q[0]) * (x - q[0]) + (z - q[1]) * (z - q[1]) >= q[2] * q[2]) return;
    seen.insert(n);
    std::fprintf(stderr, "[citycmp] engine %08x id %08x c %.1f %.1f %.1f r %.2f\n", n, id, x, m.rf(n + 0x88), z, m.rf(n + 0x90));
    std::function<void(uint32_t, int)> kids = [&](uint32_t p, int depth) {
        const uint32_t head = m.r32(p + 0x20);
        for (uint32_t c = (head && m.r32(head + 4)) ? head : 0; c && depth < 4; ) {
            std::fprintf(stderr, "[citycmp]   %*stype %u id %08x vt %08x fl54 %08x c %.1f %.1f %.1f r %.2f  +0x94..:", depth * 2, "", m.r32(c + 0x4c), m.r32(c + 0x50), m.r32(c), m.r32(c + 0x54),
                         m.rf(c + 0x84), m.rf(c + 0x88), m.rf(c + 0x8c), m.rf(c + 0x90));
            for (uint32_t k = 0x94; k < 0xe0; k += 4) std::fprintf(stderr, " %g", m.rf(c + k));
            std::fprintf(stderr, "\n");
            kids(c, depth + 1);
            c = m.r32(c + 4); if (!c || !m.r32(c + 4)) break;
        }
    };
    kids(n, 1);
}
// The frame's first camera is the world's; the later ones (the minimap draws the same city at a
// hundredth of the size, with the same renderer) keep the engine's props
bool gWorldWalk = false;      // inside the frame's first GfxCamera_SetupFrame (it walks the scene)
bool gWorldArmed = false;     // its DrawScene is still to come
void walkAhead(M& m, uint32_t r);
bool cityPlacement(M& m, uint32_t n) {
    if (!gWorldWalk) return false;
    if (m.r32(n) != 0x5f375c || m.r32(n + 0x4c) != 1 || !(m.r32(n + 0x54) & 0x100)) return false;
    const uint32_t id = m.r32(n + 0x50), pk = id >> 16;
    cityNear(m, n, id);
    if (pk == 0 || pk == 0xffff) return false;
    CityPack& c = gCityPack[pk];
    if (c.st == -1) {
        c.name = packName(m, id);
        std::string lo = c.name; for (char& ch : lo) ch = (char)std::tolower((unsigned char)ch);
        c.st = lo.compare(0, 5, "maps\\") == 0 ? 1 : 0;
        if (c.st) std::fprintf(stderr, "[city] placements of %s met in the walk\n", c.name.c_str());
    }
    if (c.st == 1 && cityprops::want(x86::gameRoot(), c.name)) {
        c.st = 2;
        std::fprintf(stderr, "[city] %s's placements drawn by the host from now on\n", c.name.c_str());
    }
    if (c.st != 2 || cityprops::overlay()) return false;
    // The host's nodes are known by id (cityprops.cpp: every placement in them is a static mesh
    // object the host draws); the engine skips those whole and keeps every other node whole
    // (street lamps, 2, are the host's by day only: at night their lights and glows are on)
    if (c.how.empty()) c.how.assign(0x10000, -1);
    int8_t& how = c.how[id & 0xffff];
    if (how >= 0) return how == 1 || (how == 2 && cityprops::day());
    int byNode = cityprops::drawsNode(c.name, id);
    if (byNode < 0) return false;          // (not ready: decide later)
    static size_t nHow[4] = {0, 0, 0, 0};
    ++nHow[byNode];
    if (byNode == 3) {
        static size_t shown = 0;
        if (++shown <= 12) {
            int kids = 0; const uint32_t head = m.r32(n + 0x20);
            for (uint32_t k = (head && m.r32(head + 4)) ? head : 0; k && kids < 999; ) { ++kids; k = m.r32(k + 4); if (!k || !m.r32(k + 4)) break; }
            std::fprintf(stderr, "[city] node %08x (fl54 %08x) at %.1f %.1f %.1f r %.1f holds no placement; %d children\n", id, m.r32(n + 0x54), m.rf(n + 0x84), m.rf(n + 0x88), m.rf(n + 0x8c), m.rf(n + 0x90), kids);
        }
        byNode = 0;
    }
    how = (int8_t)byNode;
    static size_t decided = 0;
    ++decided;
    if (byNode == 1 || byNode == 2) cityprops::handedOver(c.name, id);
    if (decided % 4000 == 0)
        std::fprintf(stderr, "[city] placement nodes decided: %zu kept by the engine (%zu holding no placement), %zu drawn by the host, %zu by the host by day\n", nHow[0] + nHow[3], nHow[3], nHow[1], nHow[2]);
    return byNode == 1 || (byNode == 2 && cityprops::day());
}
// the destructors of the scene's mesh and render objects (vtables 0x5F375C and 0x5F37F4), translated
void passMeshNodeDtor(M& m) { goneOf(m.ecx) = ++gSerial; x86::translated(0x53f140)(m); }
void passRenderNodeDtor(M& m) { goneOf(m.ecx) = ++gSerial; h_gh_543d30(m); }   // (the native one behind it)
void passSceneWalk(M& m) {
    const bool city = cityprops::enabled();
    const uint32_t n = m.r32(m.esp + 4);
    dropBranch(m.ecx, n);
    gWant.clear();
    if (listsOn() && gWorldWalk) { static uint32_t at = 0; const uint32_t f = m.r32(0x6200a4); if (f != at) { at = f; walkAhead(m, m.ecx); } }
    if (!gTreePathOn() && !city) { x86::translated(0x511180)(m); return; }
    static const int skipN = std::getenv("SLRR_SKIP_BIG_SUBTREES") ? std::atoi(std::getenv("SLRR_SKIP_BIG_SUBTREES")) : 0;
    if (skipN && gTreePath.size() == 2 && std::find(gSkip.begin(), gSkip.end(), n) != gSkip.end()) {
        m.eax = 0; m.esp += 12; return;   // (thiscall, ret 8)
    }
    if (city && cityPlacement(m, n)) { m.eax = 0; m.esp += 12; return; }
    gTreePath.push_back(n);
    if (gTreePathOn() && gTreePath.size() <= 3) gTreeVisits[gTreePath.size() > 2 ? gTreePath[2] : n]++;
    x86::translated(0x511180)(m);
    gTreePath.pop_back();
}
// 0x50E9E0 GfxCamera_SetupFrame (translated) behind a pass entry: the frame's first one is the
// world's camera, whose walk leaves the map's placements to the host
void passSetupFrame(M& m) {
    { static uint32_t seen = ~0u; if (seen != m.r32(0x6200a4)) { seen = m.r32(0x6200a4); cameraScene(m.ecx); } }   // the frame's first camera is the world's
    if (!cityprops::enabled()) { x86::translated(0x50e9e0)(m); return; }
    static uint32_t lastFrame = ~0u;
    const uint32_t frame = m.r32(0x6200a4);
    const bool world = frame != lastFrame;
    lastFrame = frame;
    gWorldWalk = world;
    x86::translated(0x50e9e0)(m);
    gWorldWalk = false;
    if (world) gWorldArmed = true;
}
// 0x50EBA0 GfxCamera_DrawScene (translated) behind a pass entry: with SLRR_CITY=1 the host's props
// follow the engine's scene, with the camera's own detail formula (Renderer::updateDetail)
void passDrawScene(M& m) {
    const uint32_t r = m.ecx;
    if (!cityprops::enabled() || !r) { x86::translated(0x50eba0)(m); return; }
    d3d9gl::CityDetail d;
    for (int k = 0; k < 3; ++k) d.eye[k] = m.rf(r + 0x248 + 4 * k);
    const float k = m.rf(0x6188c4);
    d.scale = k != 0.f ? m.rf(r + 0x398) * m.rf(r + 0x3a8) / k : 1.f;
    d.base = m.rf(r + 0x3a4); d.maxDetail = m.rf(0x5f08f0);
    d.nearSq = k != 0.f ? m.rf(0x5f09d4) / (k * k) : 0.f;
    d.cut = m.rf(0x65c33c);
    static float nearAt[2] = {0, -1};
    static bool nearOnce = (std::getenv("SLRR_CITY_NEAR") && std::sscanf(std::getenv("SLRR_CITY_NEAR"), "%f,%f", &nearAt[0], &nearAt[1]) == 2, true);
    (void)nearOnce;
    if (nearAt[1] > 0 && (float)m.r32(0x6200a4) >= nearAt[0]) {
        nearAt[1] = -nearAt[1];
        gNear[0] = d.eye[0]; gNear[1] = d.eye[2]; gNear[2] = -nearAt[1]; gNearFrame = m.r32(0x6200a4);
        std::fprintf(stderr, "[citycmp] frame %u eye %.1f %.1f %.1f\n", m.r32(0x6200a4), d.eye[0], d.eye[1], d.eye[2]);
        cityprops::dumpNear(d.eye, gNear[2]);
    }
    if (!gWorldArmed) { x86::translated(0x50eba0)(m); return; }   // (the minimap's camera)
    gWorldArmed = false;
    d3d9gl::drawCity(d, false);    // drawn before the scene's first blended or screen-space draw ...
    x86::translated(0x50eba0)(m);
    const uint32_t eax = m.eax;
    d3d9gl::drawCity(d, true);     // ... or after the scene, if it had none
    m.eax = eax;
}
// rendererCollect below a branch's top without engine code, on any thread: reads and writes only the
// objects, in the engine's memory. What needs more goes into the lists of Walked.
struct LightWalk {
    M& m;
    const uint32_t r, frame;
    Walked& out;
    bool city, day;
    double ex, ey, ez, k, nearQ, s1, s2, base, maxD;
    float cut;
    bool levels1;
    LightWalk(M& mm, uint32_t rr, Walked& w) : m(mm), r(rr), frame(mm.r32(0x6200a4)), out(w) {
        city = cityprops::enabled() && !cityprops::overlay(); day = cityprops::day();
        ex = m.rf(r + 0x248); ey = m.rf(r + 0x24c); ez = m.rf(r + 0x250);
        k = m.rf(0x6188c4); nearQ = m.rf(0x5f09d4); s1 = m.rf(r + 0x398); s2 = m.rf(r + 0x3a8); base = m.rf(r + 0x3a4); maxD = m.rf(0x5f08f0);
        cut = m.rf(0x65c33c); levels1 = m.r32(0x619dc4) != 0;
        out.frame = frame; out.visits = 0; out.big = out.whole = false;
        out.want.clear(); out.once.clear(); out.touch.clear();
    }
    // 0x513CC0: the detail from the distance
    float detail(uint32_t o) const {
        const uint32_t kind = m.r32(o + 0x80);
        if (kind == 2) return (float)(base + maxD);
        double rad = 0;
        if (kind == 1) { const double x = m.rf(o + 0x90), y = m.rf(o + 0x94), z = m.rf(o + 0x98); rad = std::sqrt(x * x + y * y + z * z); }
        else if (kind == 0) rad = m.rf(o + 0x90);
        const double a = ez - (double)m.rf(o + 0x8c), b = ey - (double)m.rf(o + 0x88), c = ex - (double)m.rf(o + 0x84);
        const double q = (c * c + b * b + a * a) * (k * k);
        double v = maxD;
        if (q >= nearQ) { v = std::sqrt(rad * rad * s1 * s1 * s2 * s2 / q); if (v > maxD) v = maxD; }
        return (float)(v + base);
    }
    // the two setters (0x53EFF0 and 0x53F040, 0x543610 and 0x543CC0)
    void offer(uint32_t o, float d, bool mesh) const {
        double v = (double)d * (double)m.rf(o + 0xbc) + (double)m.rf(o + 0xb8);
        if (mesh) { if (d == 0.f) m.w32(o + 0x6c, 0); }
        else { if (v < 0.0) v = 0.0; else if (v > maxD) v = maxD; }
        if (m.r32(o + 0x78) < frame || v > (double)m.rf(o + 0x6c)) m.wf(o + 0x6c, (float)v);
        m.w32(o + 0x78, frame);
        if (m.r32(o + 0x7c) < frame || v > (double)m.rf(o + 0x70)) m.wf(o + 0x70, (float)v);
        if (mesh) m.w32(o + 0x7c, frame);
    }
    int want(uint32_t o) { out.want.push_back({o, m.r32(o + 0x14)}); return 0; }
    int once(uint32_t o) { out.once.push_back(o); return 0; }
    // 1: everything from here down is shown
    int visit(uint32_t o) {
        if (++out.visits > kMost) { out.big = true; return 0; }
        const uint32_t vt = m.r32(o), type = m.r32(o + 0x4c), fl = m.r32(o + 0x54);
        if (vt - 0x5f375cu > 0x98) return want(o);
        if (type == 2) return 0;
        const bool mesh = type == 1;
        if (!mesh && type != 3) return want(o);
        if (mesh) {
            const uint32_t id = m.r32(o + 0x50), pk = id >> 16;
            if (pk == 0xffff) return want(o);                       // (a car, or a part of one: it moves about)
            if (city && vt == 0x5f375c && (fl & 0x100) && pk) {     // the host's to draw?
                const CityPack& c = gCityPack[pk];
                if (c.st == -1) return once(o);
                if (c.st == 2) {
                    const int how = c.how.empty() ? -1 : c.how[id & 0xffff];
                    if (how < 0) return once(o);
                    if (how == 1 || (how == 2 && day)) return 0;
                }
            }
        }
        offer(o, detail(o), mesh);
        const uint32_t rec = findRecord(m, r, o);
        if (m.rf(o + 0x6c) < cut) return rec ? once(o) : 0;         // (released already)
        const uint32_t rf = rec ? m.r32(rec + 0x1c) : 0;
        if (!mesh) return (rf & 0xb0000000u) ? 1 : want(o);
        if (m.r32(o + 0x108)) return (rf & 0x40000000u) ? 1 : want(o);     // (its part, +0xD8, has a mesh: +0x30)
        if (fl & 0x40) return want(o);
        if (!rec || ((fl & 0x100) && !(rf & 0x80000000u))) return once(o);
        // 0x419860, 0x5447D0: in place, unless something has to be loaded
        const uint32_t st = m.r32(o + 0x64);
        const float cur = m.rf(o + 0x6c), have = m.rf(o + 0x68);
        if (!(st & 1)) return want(o);
        if (have < std::min(cur, (float)maxD) && !(st & 0x10000000u) && !(fl & 0x2000000u)) return once(o);
        if ((fl & 0x100) && !(fl & 0x4000000u)) {                   // 0x537790, 0x53F090
            if ((fl & 0x400) || (m.r32(o + 0xe4) & 0x4000) || !(m.rf(o + 0x14c) <= cur) || !(m.rf(o + 0x150) >= cur)) return once(o);
        } else if (fl & 0x400 && fl & 0x100) return once(o);
        if (levels1 && have != cur) return once(o);
        if (m.r32(o + 0x74) != frame) { if (st & 0x10) m.w32(o + 0x74, frame); else out.touch.push_back(o); }
        m.w32(rec + 0x1c, (rf & ~6u) | 1); m.w32(rec + 0x14, fl);
        if (children(o)) return 1;
        m.w32(rec + 0x1c, (rf & ~7u) | 4);
        return 0;
    }
    bool children(uint32_t o) {
        const uint32_t head = m.r32(o + 0x20);
        uint32_t c = m.r32(head + 4) ? head : 0;
        bool all = true;
        while (c && !out.big) {
            if (!visit(c)) all = false;
            c = m.r32(c + 4);
            if (!c || !m.r32(c + 4)) break;
        }
        return all && !out.big;
    }
    void run(uint32_t o) { out.whole = children(o) && out.want.empty() && out.once.empty(); }
};
// The branches due in this frame that were in sight in the last, on all the threads
void walkAhead(M& m, uint32_t r) {
    const uint32_t frame = m.r32(0x6200a4);
    std::vector<uint32_t>& due = gDue[frame & 15];
    static std::vector<Branch*> todo;
    todo.clear();
    for (uint32_t i : due) {
        Branch& b = gBranch[i];
        if (!b.o || b.r != r || b.full + kFull != frame || b.seen + 1 != frame || b.pre.frame == frame || goneOf(b.o) >= b.serial) continue;
        b.pre.frame = frame;
        todo.push_back(&b);
    }
    due.clear();
    if (todo.empty()) return;
    const uint64_t serial = ++gSerial;
    parallelFor((int)todo.size(), [&](int i) { Branch& b = *todo[i]; b.pre.serial = serial; LightWalk(m, r, b.pre).run(b.o); });
}
void rendererCollect(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp, o = m.r32(esp0 + 4);
    gCollectOrder.visit(m, o);
    if (gCSOn) collectStat(m, r, o, 0);
    const size_t want0 = gWant.size();
    if (cityprops::enabled() && cityPlacement(m, o)) { way(W_HOST); m.eax = 0; m.esp = esp0 + 8; return; }
    const uint32_t B = esp0 - 0x3c;      // esp after sub esp, 0x2c and four pushes
    auto ret = [&](uint32_t v) { m.eax = v; m.esp = esp0 + 8; };
    m.w32(B + 0x18, r);
    if (m.r32(o + 0x4c) == 2) { way(W_TYPE2); ret(0); return; }
    m.esp = B;
    call(m, 0x513cc0, r, {o, 0});
    if (c0(m.rf(o + 0x6c), m.rf(0x65c33c))) { way(W_CUT); if (gCSOn) collectStat(m, r, o, 1); call(m, 0x511e60, r, {o}); ret(0); return; }
    uint32_t rec = findRecord(m, r, o);
    const uint32_t type = m.r32(o + 0x4c);
    bool place = true;
    if (type == 3) {
        if (!rec) rec = newRecord(m, r, o);
        const uint32_t f = m.r32(rec + 0x1c);
        if (f & 0xb0000000u) { way(W_LIGHT_HANDLED); ret(1); return; }
        m.w32(rec + 0x1c, (f & ~3u) | 4);
        if (gCSOn) countQueued(m, r, o);
        want(m, o);
        const uint32_t key = sortKey(m, o);
        m.w32(B + 0x2c, key);
        call(m, 0x515b80, 0x65c3e0);
        uint32_t i = m.eax;
        while (i) {
            const uint32_t base = m.r32(0x65c3e0), p = (uint32_t)(((int32_t)i - 1) / 2), e = base + p * 16;
            if (c0(m.rf(e), asFloat(key)) || c3(m.rf(e), asFloat(key))) break;
            for (int k = 0; k < 16; k += 4) m.w32(base + i * 16 + k, m.r32(e + k));
            i = p;
        }
        if (gCSOn) collectStat(m, r, o, 2);
        const uint32_t at = m.r32(0x65c3e0) + i * 16;
        m.w32(at, key); m.w32(at + 4, m.r32(B + 0x30)); m.w32(at + 8, o); m.w32(at + 0xc, rec);
        ret(0); return;
    }
    if (type == 1) {
        vcall(m, o, 0xc, &M::edx, {0x3f800000u});
        if (m.r32(m.eax + 0x30)) {
            if (!rec) rec = newRecord(m, r, o);
            const uint32_t f = m.r32(rec + 0x1c);
            if (f & 0x40000000u) { way(W_MESH_HANDLED); ret(1); return; }
            m.w32(rec + 0x1c, (f & ~3u) | 4);
            if (gCSOn) countQueued(m, r, o);
            want(m, o);
            m.w32(B + 0x24, o); m.w32(B + 0x28, rec);
            m.w32(B + 0x1c, sortKey(m, o));
            call(m, 0x515b80, 0x65c388);
            uint32_t i = m.eax;
            while (i) {
                const uint32_t p = (uint32_t)(((int32_t)i - 1) / 2);
                call(m, 0x515910, m.r32(0x65c388) + p * 16, {B + 0x1c});   // does the parent come after it?
                if (!m.eax) break;
                const uint32_t base = m.r32(0x65c388);
                for (int k = 0; k < 16; k += 4) m.w32(base + i * 16 + k, m.r32(base + p * 16 + k));
                i = p;
            }
            if (gCSOn) collectStat(m, r, o, 2);
            const uint32_t at = m.r32(0x65c388) + i * 16;
            for (int k = 0; k < 16; k += 4) m.w32(at + k, m.r32(B + 0x1c + k));
            ret(0); return;
        }
        if (m.r32(o + 0x54) & 0x40) { way(W_UNLOADED); want(m, o); call(m, 0x511e60, r, {o}); ret(1); return; }
        if (!rec) rec = newRecord(m, r, o);
        if ((m.r32(o + 0x54) & 0x100) && !(m.r32(rec + 0x1c) & 0x80000000u)) {
            markQueued(m, rec);
            const uint32_t h = B + 0x2c;             // a handle to the object, on the stack
            m.w32(h, 0); m.w32(h + 4, 0); m.w32(h + 8, 0); m.w32(h + 0xc, 0);
            if (o) {
                call(m, 0x4290f0, o + 0x44, {h});
                m.w32(h + 8, m.r32(o + 0x50));
            }
            ccall(m, 0x54f560, {0x20});              // Engine_malloc
            uint32_t obj = m.eax;
            if (obj) {
                call(m, 0x5157e0, obj);
                call(m, 0x428fc0, obj + 0x10);       // Engine_ResHandleSlot_clear
                m.w32(obj, 0x5f3048);
                call(m, 0x429060, obj + 0x10, {m.r32(h + 0xc)});   // ResHandle_Rebind
            } else obj = 0;
            m.w32(rec + 0x1c, (m.r32(rec + 0x1c) & 0x0fffffffu) | 0x80000000u);
            const uint32_t tabs = r + 0x6d40, slot = esp0 + 4;
            m.w32(rec + 0x18, obj);
            m.w32(slot, obj);
            call(m, 0x515930, tabs, {slot});
            const uint32_t id = m.eax;
            m.w32(B + 0x10, obj); m.w32(B + 0x14, id);
            m.w32(B + 0x20, obj); m.w32(B + 0x1c, id);
            call(m, 0x50d350, tabs + 0xc, {B + 0x10, B + 0x1c});
            call(m, 0x50d350, tabs + 0xf8, {B + 0x14, B + 0x1c});
            call(m, 0x515800, m.r32(slot), {tabs, obj});
            call(m, 0x45e520, h);                    // ResHandle_dtor_unlink
        }
    }
    (void)place;
    // place the object and collect its children
    m.w32(rec + 0x1c, (m.r32(rec + 0x1c) & ~6u) | 1);
    m.w32(rec + 0x14, m.r32(o + 0x54));
    call(m, 0x419860, o, {0x80000000u, 0x3f800000u, 0, 0x41200000u});
    if (!m.eax) { way(W_NOPLACE); want(m, o); markQueued(m, rec); ret(0); return; }
    const uint32_t head = m.r32(o + 0x20);
    uint32_t c = m.r32(head + 4) ? head : 0;
    m.w32(esp0 + 4, 0);
    if (!c) { way(W_LEAF); ret(1); return; }
    // the visible list: only what still wants a look, unless the branch is due
    const uint32_t frame = m.r32(0x6200a4);
    Branch& b = branchOf(o);
    bool lists = listsOn() && (gWorldWalk || !cityprops::enabled()) && (m.r32(o + 0x50) >> 16) != 0xffff;
    if (lists && b.o == o && b.big && frame - b.big < 64) lists = false;     // (too large: its own children, each a branch)
    if (lists) {
        // Cars move from branch to branch as they drive, and their parts hang right under the map's
        // nodes: a list keeps each object's parent (+0x14) and is not used once one hangs elsewhere
        // (looked at in both places it would be queued twice and given two draw objects, one never released).
        struct Use { std::vector<Want> w; Walked now; };
        static std::vector<std::unique_ptr<Use>> uses;       // (what is visited may change the branch: by depth)
        static size_t depth = 0;
        if (uses.size() <= depth) uses.push_back(std::make_unique<Use>());
        Use& u = *uses[depth];
        ++depth;
        auto look = [&](const std::vector<Want>& w, uint64_t serial) {
            for (const Want& x : w) if (goneOf(x.o) < serial && m.r32(x.o + 0x14) == x.parent) call(m, 0x511940, r, {x.o});
        };
        const bool known = b.o == o && b.r == r && !b.big;
        bool good = known && frame - b.full < kFull;
        if (good && !branchGood(m, b)) { good = false; if (gCSOn) ++gListBad; }
        if (good) {
            b.seen = frame;
            if (gCSOn) ++gListed;
            if (b.whole) { --depth; ret(1); return; }          // (its record says shown, +0x1C bit 0, since above)
            u.w = b.want;
            look(u.w, b.serial);
            gWant.resize(want0); gWant.insert(gWant.end(), u.w.begin(), u.w.end());   // (for a branch around it)
            --depth;
            markQueued(m, rec);
            ret(0);
            return;
        }
        const bool ahead = known && b.pre.frame == frame && frame - b.full >= kFull && goneOf(o) < b.pre.serial;
        if (ahead) std::swap(u.now, b.pre);
        else { u.now.serial = ++gSerial; LightWalk(m, r, u.now).run(o); }
        if (gCSOn) { ++gListFull; gLight += u.now.visits; gAhead += ahead; }
        if (!u.now.big) {
            for (uint32_t x : u.now.touch) if (goneOf(x) < u.now.serial) call(m, 0x537d10, m.r32(0x618d48), {x});
            look(u.now.want, u.now.serial);
            // what the engine itself had to visit: and what that found to look at every frame
            gWant.resize(want0);
            for (uint32_t x : u.now.once) if (goneOf(x) < u.now.serial) call(m, 0x511940, r, {x});
            gWant.insert(gWant.end(), u.now.want.begin(), u.now.want.end());
            --depth;
            const bool whole = u.now.whole;
            if (u.now.visits >= kLeast) {
                // (a new branch starts part way, so that they do not all fall due in one frame)
                const uint32_t full = known ? frame : frame - hashOf(o) % (kFull - 1);
                b.o = o; b.r = r; b.big = 0; b.full = full; b.seen = frame; b.visits = u.now.visits; b.whole = whole; b.serial = u.now.serial;
                b.want.assign(gWant.begin() + want0, gWant.end());
                std::vector<uint32_t>& due = gDue[(full + kFull) & 15];
                if (due.size() < kBranches) due.push_back((uint32_t)(&b - gBranch));
            } else dropBranch(r, o);
            if (whole) { way(W_INNER_ALL); ret(1); return; }
            way(W_INNER_PART);
            markQueued(m, rec);
            ret(0);
            return;
        }
        --depth;
        b.o = o; b.r = r; b.big = frame ? frame : 1;
    }
    uint32_t total = 0, count = 0;
    for (;;) {
        call(m, 0x511940, r, {c});
        count++;
        m.w32(esp0 + 4, count);
        c = m.r32(c + 4);
        total += m.eax;
        if (!c || !m.r32(c + 4)) break;
    }
    if (count == total) { way(W_INNER_ALL); ret(1); return; }
    way(W_INNER_PART);
    markQueued(m, rec);
    ret(0);
}
// the renderer interface the mesh code draws through ([0x6187B0] + 0x204)
uint32_t drawIf(M& m) { return m.r32(m.r32(0x6187b0) + 0x204); }

// 0x529940  void MeshDraw::prepare()  (thiscall)
//
// Before a mesh piece is drawn: refreshes the mesh's state (virtual +8 of
// its owner +0xC, unless [0x65C65C] is set); gives up when the owner is
// neither skinned (+0x9C with its group's flag +0xE4/+0x10C) nor free of
// pending loads (+0xB0, +0xB4); looks up and binds the piece's material
// (0x52CA30 on [0x65C874] + 0x67C by the owner's +0x98; 0x50B250 bind,
// 0x50B280 unbind at the end); sets the world matrix (identity for a
// skinned mesh, else the owner's +0x30) through the draw interface
// (+0x84); for a mesh with several bones (+0xD0) sets the bone palette
// (+0xC0(+0xD4, +0xD0)) and the piece's (+4 part, +8 piece) vertex range
// (+0xC4); then sets the textures: per stage of a skinned piece (virtual
// +4 count, +0x64 used, +8 texture) or the piece's one (+0x18), +0xB8.
void meshPrepare(M& m) {
    const uint32_t t = m.ecx, esp0 = m.esp;
    m.esp = esp0 - 0x110;                // sub esp, 0x108; push ebx, ebp
    if (!m.r32(0x65c65c)) vcall(m, m.r32(t + 0xc), 8, &M::eax, {esp0 - 0x84});
    uint32_t a = m.r32(t + 0xc);
    {
        static const int traceN = std::getenv("SLRR_PALETTE_TRACE") ? std::atoi(std::getenv("SLRR_PALETTE_TRACE")) : 0;
        static int traced = 0;
        if (traced < traceN && m.r32(a + 0xd0) > 1) {
            ++traced;
            const uint32_t pal = m.r32(a + 0xd4), n = m.r32(a + 0xd0);
            std::fprintf(stderr, "[meshpal] owner %08x vt %08x refresh %08x skin %08x bones %u palette %08x world %g %g %g:", a, m.r32(a), m.r32(m.r32(a) + 8), m.r32(a + 0x9c), n, pal,
                         m.rf(a + 0x30 + 48), m.rf(a + 0x30 + 52), m.rf(a + 0x30 + 56));
            for (uint32_t k = 0; k < n && k < 6; ++k) std::fprintf(stderr, " [%g %g %g]", m.rf(pal + 64 * k + 48), m.rf(pal + 64 * k + 52), m.rf(pal + 64 * k + 56));
            // what 0x528FE0 fills the palette from: the payload's bone nodes (list at +0x12C, ids +0x34),
            // the ids the mesh wants (+0x10C), how many the group asks (+0x104)
            const uint32_t h = m.r32(a + 0xac), grp = m.r32(m.r32(a + 0x94) + 0xe4);
            std::fprintf(stderr, " | handle %08x group wants %u, ver %u", h, m.r32(grp + 0x104), m.r32(a + 0x124));
            if (h) {
                const uint32_t saveEsp = m.esp, sEax = m.eax, sEcx = m.ecx, sEdx = m.edx;
                call(m, 0x419860, h, {0x80000000u, 0x3f800000u, 0, 0x41200000u});
                const uint32_t pl = m.eax;
                m.esp = saveEsp; m.eax = sEax; m.ecx = sEcx; m.edx = sEdx;
                std::fprintf(stderr, " payload %08x", pl);
                if (pl) {
                    std::fprintf(stderr, " ver %u +100.4 %u list:", m.r32(pl + 0x18c), m.r32(m.r32(pl + 100) + 4));
                    int c = 0;
                    for (uint32_t nd = m.r32(pl + 0x12c); nd && m.r32(nd + 4) && c < 12; nd = m.r32(nd + 4), ++c) {
                        char nm[40] = {0};
                        for (int q = 0; q < 39; ++q) { nm[q] = (char)m.r8(nd + 0x14 + q); if (!nm[q]) break; }
                        std::fprintf(stderr, " %d '%s'", (int)m.r32(nd + 0x34), nm);
                    }
                    std::fprintf(stderr, " (+108 %u, flags bc %08x)", m.r32(pl + 0x108), m.r32(pl + 0xbc));
                    const uint32_t ids = m.r32(pl + 0x10c);
                    std::fprintf(stderr, " wants ids:");
                    for (uint32_t k = 0; ids && k < n && k < 6; ++k) std::fprintf(stderr, " %d", (int)m.r32(ids + 4 * k));
                }
            }
            std::fprintf(stderr, "\n");
        }
    }
    m.eax = a;
    const uint32_t grp = m.r32(m.r32(a + 0x94) + 0xe4);
    if (!(m.r32(grp + 0x10c) && m.r32(a + 0x9c)) && (m.r32(a + 0xb0) || m.r32(a + 0xb4))) { m.esp = esp0 + 4; return; }
    const uint32_t L = esp0 - 0x108;
    m.w32(L, m.r32(a + 0x98));
    call(m, 0x52ca30, m.r32(0x65c874) + 0x67c, {L});
    uint32_t mat = 0;
    if (m.eax) { mat = m.r32(m.eax); m.w32(L, mat); if (mat) call(m, 0x50b250, mat); }
    else m.w32(L, 0);
    const uint32_t B = esp0 - 0x118;     // push esi, edi
    m.esp = B;
    a = m.r32(t + 0xc);
    const uint32_t world = B + 0x54;
    if (m.r32(a + 0x9c)) for (uint32_t k = 0; k < 16; k++) m.w32(world + 4 * k, (k % 5) ? 0 : 0x3f800000u);
    else for (uint32_t k = 0; k < 16; k++) m.w32(world + 4 * k, m.r32(a + 0x30 + 4 * k));
    vcall(m, drawIf(m), 0x84, &M::edx, {world});
    const uint32_t s = m.r32(t + 0xc);
    if (m.r32(s + 0xd0) > 1) {
        const uint32_t sk = m.r32(s + 0x9c);
        const uint32_t g = sk ? sk : m.r32(m.r32(s + 0x94) + 0xe4);
        const uint32_t piece = m.r32(m.r32(m.r32(m.r32(g + 0x48) + 4 * m.r32(t + 4)) + 4) + 4 * m.r32(t + 8));
        vcall(m, drawIf(m), 0xc0, &M::edx, {m.r32(s + 0xd4), m.r32(s + 0xd0)});
        const uint32_t ifVt = m.r32(drawIf(m));
        vcall(m, piece, 0x30, &M::eax);
        vcall(m, piece, 0x38, &M::edx, {m.eax});
        pushArgs(m, {m.eax});
        m.ecx = drawIf(m);
        m.esp -= 4; m.icall(m.r32(ifVt + 0xc4));
    }
    m.eax = m.r32(m.r32(m.r32(s + 0x94) + 0xe4) + 0x10c);
    const uint32_t sk = m.eax ? m.r32(s + 0x9c) : 0;
    if (sk) {
        const uint32_t piece = m.r32(m.r32(m.r32(m.r32(sk + 0x48) + 4 * m.r32(t + 4)) + 4) + 4 * m.r32(t + 8));
        vcall(m, piece, 4, &M::edx);
        const uint32_t n = m.eax;
        for (uint32_t i = 0; i < n; i++) {
            vcall(m, piece, 0x64, &M::eax, {i});
            if (!m.eax) continue;
            vcall(m, piece, 8, &M::edx, {i});
            if (!m.r32(m.eax)) continue;
            vcall(m, piece, 8, &M::eax, {i});
            if (!m.r32(m.eax)) continue;
            const uint32_t ifVt = m.r32(drawIf(m));
            vcall(m, piece, 8, &M::eax, {i});
            pushArgs(m, {m.eax});
            m.ecx = drawIf(m);
            m.esp -= 4; m.icall(m.r32(ifVt + 0xb8));
        }
    } else {
        const uint32_t tex = m.r32(t + 0x18);
        if (m.r32(tex)) vcall(m, drawIf(m), 0xb8, &M::eax, {tex});
    }
    if (mat) call(m, 0x50b280, mat);
    m.esp = esp0 + 4;
}
} // namespace

void h_passDrawScene(x86::M& m) { x86::nativeEntry(m, 0x50eba0, passDrawScene, "passDrawScene"); }
void h_passSetupFrame(x86::M& m) { x86::nativeEntry(m, 0x50e9e0, passSetupFrame, "passSetupFrame"); }
void h_passMeshNodeDtor(x86::M& m) { x86::nativeEntry(m, 0x53f140, passMeshNodeDtor, "passMeshNodeDtor"); }
void h_passRenderNodeDtor(x86::M& m) { x86::nativeEntry(m, 0x543d30, passRenderNodeDtor, "passRenderNodeDtor"); }
void h_passSceneWalk(x86::M& m) { x86::nativeEntry(m, 0x511180, passSceneWalk, "passSceneWalk"); }
void h_rendererRelease(x86::M& m) { x86::nativeEntry(m, 0x511e60, rendererRelease, "rendererRelease"); }
void h_logStreamWrite(x86::M& m) { x86::nativeEntry(m, 0x54bed0, logStreamWrite, "logStreamWrite"); }
void h_rendererCollect(x86::M& m) { x86::nativeEntry(m, 0x511940, rendererCollect, "rendererCollect"); }
void h_meshPrepare(x86::M& m) { x86::nativeEntry(m, 0x529940, meshPrepare, "meshPrepare"); }

} // namespace slrr
