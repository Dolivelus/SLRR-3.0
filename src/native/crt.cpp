// The C runtime the engine links (Visual C++ 6, 0x5BFC6E and 0x5D6000-0x5E1100): string,
// memory and 64-bit helpers, rewritten from what they do. Results and stores as the
// original's: the comparisons return -1, 0 or 1 (not a difference of bytes), Memcpy copies
// forward a dword at a time and then the bytes left (as its rep movsd / rep movsb do, overlap
// included), memcpy copies as memmove. None of their callers reads ecx or edx after the call
// (tools/ghidra/retlive.txt), so only eax and memory have to match.
#include "../x86verify.h"
#include <cmath>

namespace slrr {

namespace {
using x86::M;

uint32_t arg(M& m, int i) { return m.r32(m.esp + 4 + 4 * i); }

// 0x5E1050  size_t strlen(const char*)  (cdecl)
void crtStrlen(M& m) {
    const uint32_t s = arg(m, 0);
    uint32_t n = 0;
    while (m.r8(s + n)) ++n;
    m.eax = n;
    m.esp += 4;
}

// 0x5DA0E0  char* strchr(const char*, int)  (cdecl): the terminator counts when c is 0
void crtStrchr(M& m) {
    uint32_t s = arg(m, 0);
    const uint8_t c = (uint8_t)arg(m, 1);
    for (;; ++s) {
        const uint8_t b = m.r8(s);
        if (b == c) { m.eax = s; break; }
        if (!b) { m.eax = 0; break; }
    }
    m.esp += 4;
}

// 0x5D8390  char* strrchr(const char*, int)  (cdecl)
void crtStrrchr(M& m) {
    uint32_t s = arg(m, 0), found = 0;
    const uint8_t c = (uint8_t)arg(m, 1);
    for (;; ++s) {
        const uint8_t b = m.r8(s);
        if (b == c) found = s;
        if (!b) break;
    }
    m.eax = found;
    m.esp += 4;
}

// 0x5D6600  char* strncpy(char* dst, const char* src, size_t n)  (cdecl): pads with zeros
void crtStrncpy(M& m) {
    const uint32_t d = arg(m, 0), s = arg(m, 1), n = arg(m, 2);
    uint32_t i = 0;
    for (; i < n; ++i) { const uint8_t b = m.r8(s + i); m.w8(d + i, b); if (!b) { ++i; break; } }
    for (; i < n; ++i) m.w8(d + i, 0);
    m.eax = d;
    m.esp += 4;
}

// 0x5D6530  int strncmp(const char* a, const char* b, size_t n)  (cdecl): -1, 0 or 1,
// unsigned bytes, compared up to and including a's terminator
void crtStrncmp(M& m) {
    const uint32_t a = arg(m, 0), b = arg(m, 1), n = arg(m, 2);
    int r = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t x = m.r8(a + i), y = m.r8(b + i);
        if (x != y) { r = x < y ? -1 : 1; break; }
        if (!x) break;
    }
    m.eax = (uint32_t)r;
    m.esp += 4;
}

// 0x5D6780  void* memcpy(void* dst, const void* src, size_t n)  (cdecl): overlapping
// ranges are copied as memmove does
void crtMemcpy(M& m) {
    const uint32_t d = arg(m, 0), s = arg(m, 1), n = arg(m, 2);
    if (d > s && d < s + n) { for (uint32_t i = n; i-- > 0;) m.w8(d + i, m.r8(s + i)); }
    else {
        uint32_t i = 0;
        for (; i + 4 <= n; i += 4) m.w32(d + i, m.r32(s + i));
        for (; i < n; ++i) m.w8(d + i, m.r8(s + i));
    }
    m.eax = d;
    m.esp += 4;
}

// 0x5BFC6E  void* Memcpy(void* self, void* dst, const void* src, size_t n)  (stdcall, ret 16):
// rep movsd then rep movsb, forward
void crtMemcpyFwd(M& m) {
    const uint32_t d = arg(m, 1), s = arg(m, 2), n = arg(m, 3);
    uint32_t i = 0;
    for (; i + 4 <= (n & ~3u); i += 4) m.w32(d + i, m.r32(s + i));
    for (; i < n; ++i) m.w8(d + i, m.r8(s + i));
    m.eax = d;
    m.esp += 4 + 16;
}

// 0x5D9BD0  __aulldiv(uint64 a, uint64 b)  (stdcall, ret 16): the quotient in edx:eax
void crtAulldiv(M& m) {
    const uint64_t a = (uint64_t)arg(m, 0) | ((uint64_t)arg(m, 1) << 32), b = (uint64_t)arg(m, 2) | ((uint64_t)arg(m, 3) << 32);
    const uint64_t q = b ? a / b : 0;
    m.eax = (uint32_t)q; m.edx = (uint32_t)(q >> 32);
    m.esp += 4 + 16;
}

// 0x5D9B50  __aullrem(uint64 a, uint64 b)  (stdcall, ret 16): the remainder in edx:eax
void crtAullrem(M& m) {
    const uint64_t a = (uint64_t)arg(m, 0) | ((uint64_t)arg(m, 1) << 32), b = (uint64_t)arg(m, 2) | ((uint64_t)arg(m, 3) << 32);
    const uint64_t r = b ? a % b : 0;
    m.eax = (uint32_t)r; m.edx = (uint32_t)(r >> 32);
    m.esp += 4 + 16;
}

// 0x5DD2BB  double __frnd(double)  (cdecl; result on the x87 stack): frndint in the
// control word's rounding mode
void crtFrnd(M& m) {
    const double x = m.rd(m.esp + 4);
    double r;
    switch ((m.fcw >> 10) & 3) {
    case 0: r = std::nearbyint(x); break;   // to nearest even (the default)
    case 1: r = std::floor(x); break;
    case 2: r = std::ceil(x); break;
    default: r = std::trunc(x); break;
    }
    m.fpush(r);
    m.esp += 4;
}

// 0x5D7190  int _stricmp(const char* a, const char* b)  (cdecl): with no locale set (the
// game never sets one) ASCII letters fold to lower case; -1, 0 or 1
void crtStricmp(M& m) {
    if (m.r32(0x79d6a8 + 8) != 0) { if (const x86::Fn t = x86::translated(0x5d7190)) { t(m); return; } }
    const uint32_t a = arg(m, 0), b = arg(m, 1);
    int r = 0;
    for (uint32_t i = 0;; ++i) {
        uint8_t x = m.r8(a + i), y = m.r8(b + i);
        if (x != y) {
            if ((uint8_t)(x - 'A') < 26) x += 0x20;
            if ((uint8_t)(y - 'A') < 26) y += 0x20;
            if (x != y) { r = x < y ? -1 : 1; break; }
        }
        if (!x) break;
    }
    m.eax = (uint32_t)r;
    m.esp += 4;
}
} // namespace

void h_crtStrlen(x86::M& m) { x86::nativeEntryF(m, 0x5e1050, crtStrlen, "crtStrlen", 0); }
void h_crtStrchr(x86::M& m) { x86::nativeEntryF(m, 0x5da0e0, crtStrchr, "crtStrchr", 0); }
void h_crtStrrchr(x86::M& m) { x86::nativeEntryF(m, 0x5d8390, crtStrrchr, "crtStrrchr", 0); }
void h_crtStrncpy(x86::M& m) { x86::nativeEntryF(m, 0x5d6600, crtStrncpy, "crtStrncpy", 0); }
void h_crtStrncmp(x86::M& m) { x86::nativeEntryF(m, 0x5d6530, crtStrncmp, "crtStrncmp", 0); }
void h_crtMemcpy(x86::M& m) { x86::nativeEntryF(m, 0x5d6780, crtMemcpy, "crtMemcpy", 0); }
void h_crtMemcpyFwd(x86::M& m) { x86::nativeEntryF(m, 0x5bfc6e, crtMemcpyFwd, "crtMemcpyFwd", 0); }
void h_crtAulldiv(x86::M& m) { x86::nativeEntryF(m, 0x5d9bd0, crtAulldiv, "crtAulldiv", 0); }
void h_crtAullrem(x86::M& m) { x86::nativeEntryF(m, 0x5d9b50, crtAullrem, "crtAullrem", 0); }
void h_crtFrnd(x86::M& m) { x86::nativeEntryF(m, 0x5dd2bb, crtFrnd, "crtFrnd", 0); }
void h_crtStricmp(x86::M& m) { x86::nativeEntryF(m, 0x5d7190, crtStricmp, "crtStricmp", 0); }

} // namespace slrr
