// The ids of live objects (0x536ED0 ResourceEngine_AllocLocalRid, 0x536F90 its counterpart).
//
// A resource's id is a file's number in its top half and a place in it in the lower; what is made while the
// game runs has 0xFFFF on top, so there are 65,536 such ids. Valo City at a long view distance takes some
// 50,000, a street car 300 to 500 (each part has an object to draw and one to collide): with the traffic at
// full density the counter ran over and handed out ids in use. A car's id then stood for a piece of the
// scenery, and the game read nonsense or stopped.
// The ids of 0xFFFF are given as the engine gives them; when they are all out, more come from 0xFFFE0000
// down to 0xFFF00000, which count as live objects' everywhere (tools/live_ids.txt).
// SLRR_ID_LIMIT=N: as if there were only N of the first kind (a test). SLRR_ID_LOG=1: how many are out.
#include "calls.h"
#include "../x86host.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
namespace slrr {
void h_gh_536ed0(x86::M& m);
void h_gh_536f90(x86::M& m);
namespace {
using x86::M;
std::mutex gMu;                       // (the loader thread makes objects too)
std::deque<uint32_t> gFree;           // given back, the oldest first
uint32_t gNext = 0xfffe0001u, gOut = 0, gMost = 0;

void passLocalId(M& m) {
    static const uint32_t limit = std::getenv("SLRR_ID_LIMIT") ? (uint32_t)std::atoi(std::getenv("SLRR_ID_LIMIT")) : 0xff00u;
    static const bool log = std::getenv("SLRR_ID_LOG") != nullptr;
    const uint32_t r = m.ecx;
    if (m.r32(r + 0xda4) || m.r32(r + 0xdac) < std::min(limit, 0xff00u)) { h_gh_536ed0(m); return; }   // (it takes 128 new ones at a time)
    std::lock_guard<std::mutex> lk(gMu);
    uint32_t id = 0xffff0000u;                                         // what the engine answers when it has none
    if (gFree.size() > 4096 || (gNext < 0xfff10000u && !gFree.empty())) { id = gFree.front(); gFree.pop_front(); }
    else if (gNext >= 0xfff00000u) {
        id = gNext++;
        if (!(gNext & 0xffff)) gNext -= 0x1ffff;                       // the next lower sixteenth, without its 0
    }
    if (!gOut++ && !gMost) std::fprintf(stderr, "[ids] the engine's 65,536 ids for live objects are out: more from a second range\n");
    if (gOut > gMost) { gMost = gOut; if (log && gMost % 2000 == 0) std::fprintf(stderr, "[ids] %u of the second range out\n", gMost); }
    m.eax = id;
    m.esp += 4;
}
// 0x536F90 (engine, id): an id is free again
void passLocalIdBack(M& m) {
    const uint32_t id = m.r32(m.esp + 4);
    if (id < 0xfff00000u || id >= 0xffff0000u) { h_gh_536f90(m); return; }
    std::lock_guard<std::mutex> lk(gMu);
    gFree.push_back(id); --gOut;
    m.esp += 8;
}
} // namespace
void h_passLocalId(x86::M& m) { passLocalId(m); }
void h_passLocalIdBack(x86::M& m) { passLocalIdBack(m); }
} // namespace slrr
