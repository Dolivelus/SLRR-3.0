// Engine functions that are not rewritten yet but have an entry here, so a
// check of a rewrite that calls them replays them (x86verify, nestedCall)
// instead of running them a second time: they queue work for another
// thread (the loader, the script VM). Each just runs the translation. tools/natives.txt lists them
// with names starting "pass"; the progress page does not count them.
#include "calls.h"
#include <cstdio>
#include <cstdlib>

namespace slrr {
namespace {
void passEnqueueLodLoad(x86::M& m) { x86::translated(0x537240)(m); }    // ResourceEngine_EnqueueLodLoad
void passTouchResNode(x86::M& m) { x86::translated(0x537d10)(m); }      // ResourceEngine_TouchResNode
void passQueueEvent(x86::M& m) { x86::translated(0x4265c0)(m); }        // Engine_queueEvent_dispatch (to the script thread)
// Engine_LoadGameInit(parent, type, params, name), what GameRef.create runs. With SLRR_CREATE_LOG set
// it logs each create and its result: a null result for a type whose id resolves to nothing
// (the type handle is 0) is silent in the original, and a script then calls a method on null.
void passLoadGameInit(x86::M& m) {
    static const bool on = std::getenv("SLRR_CREATE_LOG") != nullptr;
    if (!on) { x86::translated(0x53a5e0)(m); return; }
    const uint32_t parent = m.r32(m.esp + 4), type = m.r32(m.esp + 8), name = m.r32(m.esp + 16);
    const uint32_t pid = parent ? m.r32(parent + 8) : 0, tid = type ? m.r32(type + 8) : 0, th = type ? m.r32(type + 12) : 0;
    char nm[32] = {0};
    for (int i = 0; name && i < 31; ++i) { nm[i] = (char)m.r8(name + i); if (!nm[i]) break; }
    x86::translated(0x53a5e0)(m);
    const uint32_t r = m.eax, ecx = m.ecx, edx = m.edx;
    char pack[64] = "?";
    if (tid) {
        native::call(m, 0x5383f0, m.r32(0x618d48), {tid});   // ResourceEngine_GetPackSlot: the pack's name at +0xC
        for (int i = 0; m.eax && i < 63; ++i) { pack[i] = (char)m.r8(m.eax + 0xc + i); if (!pack[i]) break; }
    }
    std::fprintf(stderr, "[create] %s parent %08x type %08x (%s entry 0x%x) handle %08x -> %08x%s\n", nm, pid, tid, pack,
                 tid & 0xffff, th, r, r ? "" : "  FAILED");
    m.eax = r; m.ecx = ecx; m.edx = edx;
}
} // namespace

void h_passEnqueueLodLoad(x86::M& m) { x86::nativeEntry(m, 0x537240, passEnqueueLodLoad, "passEnqueueLodLoad"); }
void h_passTouchResNode(x86::M& m) { x86::nativeEntry(m, 0x537d10, passTouchResNode, "passTouchResNode"); }
void h_passQueueEvent(x86::M& m) { x86::nativeEntry(m, 0x4265c0, passQueueEvent, "passQueueEvent"); }
void h_passLoadGameInit(x86::M& m) { x86::nativeEntry(m, 0x53a5e0, passLoadGameInit, "passLoadGameInit"); }

} // namespace slrr
