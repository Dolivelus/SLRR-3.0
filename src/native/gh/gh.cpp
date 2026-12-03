#include <cstdio>
// The runtime of the decompiled rewrites (gh.h).
#include "gh.h"

namespace slrr {
namespace gh {
thread_local M* gm = nullptr;
thread_local uint32_t gEsp0 = 0;
void baseMismatch(uint32_t a, int kind) {
    static int n = 0;
    if (n++ < 20) std::fprintf(stderr, "[gh] %s %08x with %s\n", kind ? "store" : "load", a, !gm ? "no machine" : "a machine on another base");
}
} // namespace gh
} // namespace slrr
