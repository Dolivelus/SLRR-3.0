// Engine functions that are not rewritten yet but have an entry here, so a
// check of a rewrite that calls them replays them (x86verify, nestedCall)
// instead of running them a second time: they queue work for another
// thread (the loader, the script VM). Each just runs the translation. tools/natives.txt lists them
// with names starting "pass"; the progress page does not count them.
#include "calls.h"

namespace slrr {
namespace {
void passEnqueueLodLoad(x86::M& m) { x86::translated(0x537240)(m); }    // ResourceEngine_EnqueueLodLoad
void passTouchResNode(x86::M& m) { x86::translated(0x537d10)(m); }      // ResourceEngine_TouchResNode
void passQueueEvent(x86::M& m) { x86::translated(0x4265c0)(m); }        // Engine_queueEvent_dispatch (to the script thread)
} // namespace

void h_passEnqueueLodLoad(x86::M& m) { x86::nativeEntry(m, 0x537240, passEnqueueLodLoad, "passEnqueueLodLoad"); }
void h_passTouchResNode(x86::M& m) { x86::nativeEntry(m, 0x537d10, passTouchResNode, "passTouchResNode"); }
void h_passQueueEvent(x86::M& m) { x86::nativeEntry(m, 0x4265c0, passQueueEvent, "passQueueEvent"); }

} // namespace slrr
