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
// Engine_ApplyConfigGfx: the translation, then what Slrr_GI.exe left out. That exe (the game's,
// patched by someone before this project) has the stores of fifteen Config values replaced by NOPs:
// particle_density among them, so the particle slider did nothing (the density stayed at the 1.0
// the exe starts with; 0 did not stop the particles). The value is read again here and stored where
// StreetLegal_Redline.exe stores it ([0x618948]). The five float reads whose stores were removed
// also left their values on the x87 stack; the stack is put back as it was before the call.
// The object detail ([0x65C424], read here from Config.object_detail) changed while a map is in
// play crashes the engine within moments (reproduced with the translation alone, nothing native: a
// car's parts that drop under the new cut are unloaded while its bone binding still holds them,
// 0x448F20 -> ResourceEngine_TouchResNode on a stale node). So after the first time, a new value
// waits for the next loading screen (applyPendingDetail, from the host's frame).
// 0x537ED0 ResourceEngine_GCSweep(force), thiscall: walks every resource in use (a cache miss each:
// 4.6% of the engine's time in Valo City) to move those not used for 8 frames to a second list, and
// unloads from that one, those 32 frames old, only while a kind of resource is over its budget. With
// every kind under its budget, every 8th frame does. Over it, or on its way back down (the gates at
// +0x106ED8), or forced (a loading screen's flush): every time, as the original.
bool sweepDue(x86::M& m) {
#ifdef X86_WLOG
    return true;
#else
    static const bool every = std::getenv("SLRR_EVERY_FRAME") != nullptr;
    if (every || m.r32(m.esp + 4) || !(m.r32(0x6200a4) & 7)) return true;
    static const uint32_t kinds[4][3] = {{0x65c234, 0x618d54, 0x106ed8}, {0x65bd44, 0x618d4c, 0x106edc},
                                         {0x765f60, 0x618d5c, 0x106ee0}, {0x765f3c, 0x618d64, 0x106ee4}};
    for (const auto& k : kinds) if (m.r32(k[0]) >= m.r32(k[1]) || m.r32(m.ecx + k[2])) return true;
    return false;
#endif
}
// How many object instances (kind 1) may be loaded before the sweep unloads old ones: 1000 in the
// original, set by the config (never freed below: low 0). Valo City needs 20,000 to 47,000 at a long
// view range, so it was over its budget for good: every frame the sweep went through all of them and
// unloaded up to 17, many of which were then loaded again. SLRR_OBJECT_BUDGET=N sets it (0: as the game does).
void objectBudget(x86::M& m) {
    static const uint32_t want = [] { const char* e = std::getenv("SLRR_OBJECT_BUDGET"); 
#if defined(__ANDROID__)
        const int def = 20000;   // (about 2 MB a thousand)
#else
        const int def = 60000;
#endif
        return (uint32_t)(e ? std::atoi(e) : def); }();
#ifndef X86_WLOG
    if (want && m.r32(0x618d5c) != 0 && m.r32(0x618d5c) < want) { m.w32(0x618d5c, want); m.w32(0x618d60, want / 4 * 3); }
#else
    (void)m;
#endif
}
void passGCSweep(x86::M& m) {
    objectBudget(m);
    if (sweepDue(m)) {
        // SLRR_SWEEP_LOG=1: every 300th frame, what each kind of resource holds against its budget
        static const bool log = std::getenv("SLRR_SWEEP_LOG") != nullptr;
        const uint32_t e = m.ecx;
        x86::translated(0x537ed0)(m);
        if (log && m.r32(0x6200a4) % 304 == 0)
            std::fprintf(stderr, "[sweep] frame %u: in use %u, old %u, tried %u | held/high/low: t7 %u/%u/%u g%u, t5 %u/%u/%u g%u, t1 %u/%u/%u g%u, t6 %u/%u/%u g%u\n", m.r32(0x6200a4),
                         m.r32(0x765f10), m.r32(0x765f14), m.r32(0x765f18),
                         m.r32(0x65c234), m.r32(0x618d54), m.r32(0x618d58), m.r32(e + 0x106ed8), m.r32(0x65bd44), m.r32(0x618d4c), m.r32(0x618d50), m.r32(e + 0x106edc),
                         m.r32(0x765f60), m.r32(0x618d5c), m.r32(0x618d60), m.r32(e + 0x106ee0), m.r32(0x765f3c), m.r32(0x618d64), m.r32(0x618d68), m.r32(e + 0x106ee4));
        return;
    }
    m.eax = 0; m.esp += 8;
}
float gDetailPending = -1.f;
bool gConfigApplied = false;
void passApplyConfigGfx(x86::M& m) {
    const int top0 = m.top;
    const float detail0 = m.rf(0x65c424);
    x86::translated(0x427bf0)(m);
    m.top = top0;
    const float detail = m.rf(0x65c424);
    if (gConfigApplied && detail != detail0) {
        m.wf(0x65c424, detail0);
        gDetailPending = detail;
        std::fprintf(stderr, "[config] object detail %.4f from the next loading screen (changing it in play crashes the engine)\n", detail);
    }
    gConfigApplied = true;
    const uint32_t eax = m.eax, ecx = m.ecx, edx = m.edx;
    native::ccall(m, 0x4261f0, {0x60cbf0});   // Config_getFloat("particle_density")
    double d = m.ST(0);
    m.fpop();
    if (!(d >= 0.0)) d = 0.0;   // (NaN or negative: none)
    // (SLRR_PARTICLE_DENSITY=x: that instead, for testing)
    if (const char* e = std::getenv("SLRR_PARTICLE_DENSITY")) d = std::atof(e);
    static double said = -1;
    if (d != said) { std::fprintf(stderr, "[config] particle density %.2f\n", d); said = d; }
    m.wf(0x618948, d);
    m.eax = eax; m.ecx = ecx; m.edx = edx;
}
// 0x41A570 PtrVec_ensureCapacity(n), thiscall: grows a pointer vector. Two Android crash logs
// (Xclipse 920, 2026-12-15) end in it with a "this" of about 0xF7, called over and over from a
// loop walking a list that was freed under it. A vector that low in memory is not one: it is left
// alone (the call returns, ret 4) and said once, instead of the game ending.
void passPtrVecGuard(x86::M& m) {
    if (m.ecx < 0x10000u) {
        static int told = 0;
        if (told++ < 4)
            std::fprintf(stderr, "[guard] PtrVec_ensureCapacity on %08x (called from %08x): not a vector, left alone\n", m.ecx, m.r32(m.esp));
        m.esp += 8;
        return;
    }
    x86::translated(0x41a570)(m);
}
// 0x5513B0 Engine_ErrorLogMsgBox(format, ...), cdecl: formats a message into 256 bytes on its own
// stack, whatever the length, and appends it to error.log (0x558510). A script error's message
// carries the whole call trace (0x4190D0 builds up to 4 KB): past 256 characters it ran over the
// return address and the callers' saved registers, and the game was gone right after writing the
// error down (the new car dealer of a modded install, 2026-12-16: esi and edi held "(line:289)").
// The same two calls with room for the text.
void passErrorLog(x86::M& m) {
    const uint32_t sp = m.esp, format = m.r32(sp + 4);
    const uint32_t text = (sp - 0x4000u) & ~15u;
    m.w8(text, 0);
    m.esp = text - 16;
    native::ccall(m, 0x553d70, {text, format, sp + 8});   // the engine's vsprintf
    m.w8(text + 0x3f00u, 0);
    native::ccall(m, 0x558510, {0x2710u, text});
    m.esp = sp + 4;
}
} // namespace

// called by the host while a loading screen is up: the object detail chosen in play takes effect
void applyPendingDetail(x86::M& m) {
    if (gDetailPending < 0) return;
    m.wf(0x65c424, gDetailPending);
    std::fprintf(stderr, "[config] object detail %.4f now\n", gDetailPending);
    gDetailPending = -1.f;
}

void h_passApplyConfigGfx(x86::M& m) { x86::nativeEntry(m, 0x427bf0, passApplyConfigGfx, "passApplyConfigGfx"); }
void h_passPtrVecGuard(x86::M& m) { x86::nativeEntry(m, 0x41a570, passPtrVecGuard, "passPtrVecGuard"); }
void h_passEnqueueLodLoad(x86::M& m) { x86::nativeEntry(m, 0x537240, passEnqueueLodLoad, "passEnqueueLodLoad"); }
void h_passTouchResNode(x86::M& m) { x86::nativeEntry(m, 0x537d10, passTouchResNode, "passTouchResNode"); }
void h_passQueueEvent(x86::M& m) { x86::nativeEntry(m, 0x4265c0, passQueueEvent, "passQueueEvent"); }
void h_passGCSweep(x86::M& m) { x86::nativeEntry(m, 0x537ed0, passGCSweep, "passGCSweep"); }
void h_passErrorLog(x86::M& m) { x86::nativeEntry(m, 0x5513b0, passErrorLog, "passErrorLog"); }
void h_passLoadGameInit(x86::M& m) { x86::nativeEntry(m, 0x53a5e0, passLoadGameInit, "passLoadGameInit"); }

} // namespace slrr
