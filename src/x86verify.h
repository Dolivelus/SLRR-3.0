// Checking a native rewrite of an engine function against its translation.
//
// The port to real x64 source goes function by function: a translated
// function (src/gen, f_XXXXXX) is rewritten as native C++ (src/native,
// h_<name>) and lift.py --native routes the calls to the rewrite while still
// translating the original. With SLRR_VERIFY set, every call of a rewrite runs
// both from the same state, records every store each one makes (M::wlog),
// undoes the translation's, and compares memory and registers. The game goes
// on with the rewrite's result; differences go to the log.
//
// What it cannot see: side effects through Win32/COM calls (they happen
// twice), and stores the translation makes through raw pointers (fild/fistp
// of 64-bit values). Rewrites are therefore verified on code that computes.
#pragma once
#include <mutex>
#include "x86rt.h"

namespace slrr {
namespace x86 {

// SLRR_VERIFY is set (any value; a comma list of names limits it to those).
bool verifyOn(const char* name);
bool nativeOn(const char* name);
void verifyTotals();   // at exit (engineExitDump): every checked rewrite's totals
// An effect outside engine memory (x86files.cpp, x86com.cpp). True: a rewrite under check is
// making it and the translation did not: the caller skips it (a difference anyway).
bool verifyEffect();
// A host lock a crash under check must not leave held (the check jumps back out of the crash).
struct CheckedLock {
    std::mutex& mu;
    explicit CheckedLock(std::mutex& m);
    ~CheckedLock();
};   // SLRR_NATIVE (a check build)

// Run `native` and the translation of `addr` from m's current state (entered
// as a call: the return address on the stack), compare, and leave m as the
// native version left it. Returns true when they agree.
bool verifyCall(M& m, uint32_t addr, Fn native, const char* name, unsigned flags = 0);
// verifyCall flags: what a rewrite does not promise to match
enum : unsigned {
    kNoEax = 1,     // returns nothing: eax is whatever the original's last instruction left
    kEcx = 4,       // callers read ecx after the call (tools/retlive.py): it must match
    kEdx = 8,       // the same for edx
    kStack = 2,     // the stack just below esp must hold what the original leaves there too
                    // (decompiled rewrites: some later code reads it uninitialised)
};

// A native rewrite called while another is being checked: during the
// translation's run its stores and result are recorded; when the rewrite
// makes the same call (same function, same first argument, in order) the
// record is replayed instead of running it again. So callees that queue
// loads or allocate are seen once, as in the game.
// During the translation's run the callee's translation runs (the reference
// never depends on a rewrite), unless `hasTranslation` is false (the
// allocator hooks).
void nestedCall(M& m, uint32_t addr, Fn native, bool hasTranslation = true);

// the check running on this thread, for crash reports ("" when none)
const char* verifyCurrent();
// from a crash signal: when a rewrite was being checked, abandon it (counted
// as a difference, the translation's result kept) instead of dying
void verifyRecover();

// A native rewrite's entry: verified when asked, else called directly.
inline void nativeEntryF(M& m, uint32_t addr, Fn native, const char* name, unsigned flags) {
#ifdef X86_WLOG
    // a build that checks: decompiled rewrites not being checked stay translated
    // (SLRR_NATIVE=LIST runs those natively, unchecked: for bisecting what the check cannot see)
    if (!verifyOn(name) && !(nativeOn(name) && !m.wlog)) { if (const Fn t = translated(addr)) { t(m); return; } }
    if (!verifyOn(name) && nativeOn(name) && !m.wlog) { native(m); return; }
    if (m.wlog) { nestedCall(m, addr, native); return; }
    if (verifyOn(name)) { verifyCall(m, addr, native, name, flags); return; }
#else
    (void)addr; (void)name; (void)flags;
#endif
    native(m);
}
// (only a build that records stores can check; any other calls the rewrite directly)
inline void nativeEntry(M& m, uint32_t addr, Fn native, const char* name) {
#ifdef X86_WLOG
    if (m.wlog) { nestedCall(m, addr, native); return; }
    if (verifyOn(name)) { verifyCall(m, addr, native, name); return; }
#else
    (void)addr; (void)name;
#endif
    native(m);
}

} // namespace x86
} // namespace slrr
