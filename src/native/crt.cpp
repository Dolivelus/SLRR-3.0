// The C runtime the engine links (Visual C++ 6, 0x5BFC6E and 0x5D6000-0x5E1100): string,
// memory and 64-bit helpers, rewritten from what they do. Results and stores as the
// original's: the comparisons return -1, 0 or 1 (not a difference of bytes), Memcpy copies
// forward a dword at a time and then the bytes left (as its rep movsd / rep movsb do, overlap
// included), memcpy copies as memmove. None of their callers reads ecx or edx after the call
// (tools/ghidra/retlive.txt), so only eax and memory have to match.
#include "../x86verify.h"
#include "calls.h"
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
// 0x5DEFF0  void* memset(void* dst, int c, size_t n)  (cdecl): the byte c, n times; dst back
void crtMemset(M& m) {
    const uint32_t d = arg(m, 0), n = arg(m, 2);
    const uint8_t c = (uint8_t)arg(m, 1);
    if (n) {
        m.w32(m.esp - 4, m.edi);         // push edi, as the original leaves it below the stack
        uint32_t i = 0;
        const uint32_t c4 = c * 0x01010101u;
        for (; i < n && ((d + i) & 3); ++i) m.w8(d + i, c);
        for (; i + 4 <= n; i += 4) m.w32(d + i, c4);
        for (; i < n; ++i) m.w8(d + i, c);
    }
    m.eax = d;
    m.esp += 4;
}

// 0x5E2850  int strcmp(const char* a, const char* b)  (cdecl): -1, 0 or 1, unsigned bytes
void crtStrcmp(M& m) {
    const uint32_t a = arg(m, 0), b = arg(m, 1);
    int r = 0;
    for (uint32_t i = 0;; ++i) {
        const uint8_t x = m.r8(a + i), y = m.r8(b + i);
        if (x != y) { r = x < y ? -1 : 1; break; }
        if (!x) break;
    }
    m.eax = (uint32_t)r;
    m.esp += 4;
}

// 0x5D6FD0  __alloca_probe: eax bytes off the caller's stack (probed a page at a time); returns
// to the caller with esp that much lower, eax its return address, ecx as it was
void crtAllocaProbe(M& m) {
    const uint32_t ret = m.r32(m.esp), size = m.eax;
    m.w32(m.esp - 4, m.ecx);            // push ecx
    const uint32_t sp = m.esp + 4 - size;
    m.w32(sp - 4, ret);                  // push eax; ret
    m.esp = sp;
    m.eax = ret;
}

// 0x5D765D  void qsort(void* base, size_t num, size_t width, int (*comp)(const void*, const void*))
// (cdecl), Visual C++ 6's: the middle element as the pivot (no median of three), partitions of
// eight or fewer by selection, the smaller partition stacked. The same comparisons in the same
// order and the same byte swaps, so equal elements end where the original leaves them.
void crtQsort(M& m) {
    const uint32_t base = arg(m, 0), num = arg(m, 1), width = arg(m, 2), comp = arg(m, 3);
    const uint32_t esp0 = m.esp;
    m.esp = esp0 - 0x108;                // the original's frame: ebp, 0xF8 of locals, ebx esi edi
    auto cmp = [&](uint32_t a, uint32_t b) { native::ccall(m, comp, {a, b}); return (int32_t)m.eax; };
    auto swap = [&](uint32_t a, uint32_t b) {
        if (a == b || !width) return;
        for (uint32_t i = 0; i < width; ++i) { const uint8_t t = m.r8(a + i); m.w8(a + i, m.r8(b + i)); m.w8(b + i, t); }
    };
    if (num >= 2 && width) {
        uint32_t lostk[30], histk[30];
        int sp = 0;
        uint32_t lo = base, hi = base + width * (num - 1);
        for (;;) {
            const uint32_t size = (hi - lo) / width + 1;
            if (size <= 8) {
                // shortsort: the largest to the end, then the rest
                uint32_t h = hi;
                while (h > lo) {
                    uint32_t mx = lo;
                    for (uint32_t p = lo + width; p <= h; p += width) if (cmp(p, mx) > 0) mx = p;
                    swap(mx, h);
                    h -= width;
                }
            } else {
                const uint32_t mid = lo + (size / 2) * width;
                swap(mid, lo);
                uint32_t loguy = lo, higuy = hi + width;
                for (;;) {
                    do { loguy += width; } while (loguy <= hi && cmp(loguy, lo) <= 0);
                    do { higuy -= width; } while (higuy > lo && cmp(higuy, lo) >= 0);
                    if (higuy < loguy) break;
                    swap(loguy, higuy);
                }
                swap(lo, higuy);
                if ((int32_t)(higuy - 1 - lo) >= (int32_t)(hi - loguy)) {
                    if (lo + width < higuy) { lostk[sp] = lo; histk[sp] = higuy - width; ++sp; }
                    if (loguy < hi) { lo = loguy; continue; }
                } else {
                    if (loguy < hi) { lostk[sp] = loguy; histk[sp] = hi; ++sp; }
                    if (lo + width < higuy) { hi = higuy - width; continue; }
                }
            }
            if (--sp < 0) break;
            lo = lostk[sp]; hi = histk[sp];
        }
        // the original keeps its two stack pointers in its own argument slots (base and num):
        // left one entry below each stack's bottom
        const uint32_t ebp = esp0 - 4;
        m.w32(esp0 + 4, ebp - 0x84); m.w32(esp0 + 8, ebp - 0xfc);
    }
    m.esp = esp0 + 4;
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
void h_crtMemset(x86::M& m) { x86::nativeEntryF(m, 0x5deff0, crtMemset, "crtMemset", 0); }
void h_crtStrcmp(x86::M& m) { x86::nativeEntryF(m, 0x5e2850, crtStrcmp, "crtStrcmp", 0); }
void h_crtAllocaProbe(x86::M& m) { x86::nativeEntryF(m, 0x5d6fd0, crtAllocaProbe, "crtAllocaProbe", x86::kEcx); }
void h_crtQsort(x86::M& m) { x86::nativeEntryF(m, 0x5d765d, crtQsort, "crtQsort", x86::kNoEax); }

} // namespace slrr
