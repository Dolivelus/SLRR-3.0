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
#include "x86rt.h"

namespace slrr {
namespace x86 {

// SLRR_VERIFY is set (any value; a comma list of names limits it to those).
bool verifyOn(const char* name);

// Run `native` and the translation of `addr` from m's current state (entered
// as a call: the return address on the stack), compare, and leave m as the
// native version left it. Returns true when they agree.
bool verifyCall(M& m, uint32_t addr, Fn native, const char* name);

// A native rewrite's entry: verified when asked, else called directly.
// (only a build that records stores can check; any other calls the rewrite directly)
inline void nativeEntry(M& m, uint32_t addr, Fn native, const char* name) {
#ifdef X86_WLOG
    if (verifyOn(name)) { verifyCall(m, addr, native, name); return; }
#else
    (void)addr; (void)name;
#endif
    native(m);
}

} // namespace x86
} // namespace slrr
