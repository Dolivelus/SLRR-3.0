// The machine that statically translated engine code runs on (tools/lift.py).
//
// The engine's own code is translated instruction by instruction into C++
// that operates on this state: the eight 32-bit registers, the flags, the x87
// stack and a flat 32-bit address space. Data structures keep the engine's
// layout because they live in that address space at the engine's addresses:
// the image's sections are mapped at their virtual addresses, the heap and
// the stack above them.
//
// x87 arithmetic is done in double, which is what the game's FPU runs at
// (MSVC sets 53-bit precision, control word 0x27F); a store to a DWORD rounds
// to float exactly as the original does.
//
// Flags are lazy: an arithmetic instruction records its operands and kind,
// and a conditional jump evaluates only the condition it tests.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include <string>

namespace slrr { namespace x86 {
// Another engine thread is waiting for the one CPU (x86threads.cpp): the
// thread running checks this at every block, as a single core's scheduler
// would preempt it, and hands the CPU over once its time slice is used.
extern volatile int gCpuWanted;
void cpuPreempt();
} }
#define X86_PREEMPT() (__builtin_expect(::slrr::x86::gCpuWanted != 0, 0) ? ::slrr::x86::cpuPreempt() : (void)0)
#ifdef X86_TRACE_PC
#define X86_PC(a) (m.pc = (a), m.ring[m.ringi++ & 63] = (a) | ((uint64_t)m.esp << 32), X86_PREEMPT())
#else
#define X86_PC(a) X86_PREEMPT()
#endif

namespace slrr {
namespace x86 {

enum FlagOp : uint8_t { F_LOGIC, F_ADD, F_SUB, F_INC, F_DEC, F_SHL, F_SHR, F_SAR, F_NEG, F_RAW, F_ADC, F_SBB, F_MUL };

struct M;
using Fn = void (*)(M&);

// One store, for undoing it (x86verify.cpp: running a native rewrite and the
// translation of the same function from the same state and comparing).
struct WriteRec { uint32_t addr; uint32_t size; uint64_t old; };

struct M {
    uint8_t* mem = nullptr;            // base of the 4 GB address space
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0, esi = 0, edi = 0, ebp = 0, esp = 0;
    // lazy flags: result of the last flag-setting operation
    uint32_t fa = 0, fb = 0, fr = 0;
    uint8_t fop = F_LOGIC, fsz = 32;
    bool cfk = false;                  // CF kept across inc/dec, and for F_RAW
    uint8_t rawf = 0;                  // F_RAW: CF bit0 PF bit2 ZF bit6 SF bit7 (sahf), OF bit11>>4
    bool df = false;
    // x87
    double st[8] = {0};
    int top = 0;
    uint16_t fsw = 0;                  // condition bits C0 0x100, C2 0x400, C3 0x4000
    uint16_t fcw = 0x27f;
    uint64_t steps = 0;
    uint32_t pc = 0;                   // last block entered (X86_TRACE_PC builds)
    uint64_t ring[64] = {0}; uint32_t ringi = 0;
    uint32_t site = 0;                 // last indirect call site (diagnostics)
    uint32_t fsbase = 0;               // the thread information block (fs:)
    std::vector<WriteRec>* wlog = nullptr;   // set: every store is recorded (verification)

    // ---- memory ----
    uint8_t* p(uint32_t a) const { return mem + a; }
    void logStore(uint32_t a, uint32_t n) {
        if (__builtin_expect(wlog != nullptr, 0)) { WriteRec r{a, n, 0}; std::memcpy(&r.old, mem + a, n); wlog->push_back(r); }
    }
    // Plain loads and stores, which the compiler may reorder. Engine threads
    // never run at the same time (the one-CPU lock in x86threads.cpp, whose
    // hand-overs are full barriers), so x86's ordering guarantees between
    // threads are not needed. X86_TSO makes every access an acquire load or
    // release store (ordinary moves on an x86 host, but not reordered) for
    // running the threads truly in parallel.
#if (defined(__x86_64__) || defined(__i386__)) && defined(X86_TSO)
    template <class T> T memLd(uint32_t a) const { return __atomic_load_n((const T*)(mem + a), __ATOMIC_ACQUIRE); }
    template <class T> void memSt(uint32_t a, T v) { logStore(a, sizeof v); __atomic_store_n((T*)(mem + a), v, __ATOMIC_RELEASE); }
#else
    template <class T> T memLd(uint32_t a) const { T v; std::memcpy(&v, mem + a, sizeof v); return v; }
    template <class T> void memSt(uint32_t a, T v) { logStore(a, sizeof v); std::memcpy(mem + a, &v, sizeof v); }
#endif
    uint32_t r32(uint32_t a) const { return memLd<uint32_t>(a); }
    uint16_t r16(uint32_t a) const { return memLd<uint16_t>(a); }
    uint8_t  r8(uint32_t a) const { return memLd<uint8_t>(a); }
    void w32(uint32_t a, uint32_t v) { memSt<uint32_t>(a, v); }
    void w16(uint32_t a, uint32_t v) { memSt<uint16_t>(a, (uint16_t)v); }
    void w8(uint32_t a, uint32_t v) { memSt<uint8_t>(a, (uint8_t)v); }
    float rf(uint32_t a) const { const uint32_t u = memLd<uint32_t>(a); float v; std::memcpy(&v, &u, 4); return v; }
    double rd(uint32_t a) const { const uint64_t u = memLd<uint64_t>(a); double v; std::memcpy(&v, &u, 8); return v; }
    void wf(uint32_t a, double v) { const float x = (float)v; uint32_t u; std::memcpy(&u, &x, 4); memSt<uint32_t>(a, u); }
    void wd(uint32_t a, double v) { uint64_t u; std::memcpy(&u, &v, 8); memSt<uint64_t>(a, u); }
    long double r80(uint32_t a) const;
    void w80(uint32_t a, double v);

    void push(uint32_t v) { esp -= 4; w32(esp, v); }
    uint32_t pop() { uint32_t v = r32(esp); esp += 4; return v; }

    // byte registers
    static uint32_t lo8(uint32_t r) { return r & 0xff; }
    static uint32_t hi8(uint32_t r) { return (r >> 8) & 0xff; }
    static void setlo8(uint32_t& r, uint32_t v) { r = (r & 0xffffff00u) | (v & 0xff); }
    static void sethi8(uint32_t& r, uint32_t v) { r = (r & 0xffff00ffu) | ((v & 0xff) << 8); }
    static void setlo16(uint32_t& r, uint32_t v) { r = (r & 0xffff0000u) | (v & 0xffff); }

    // ---- flags ----
    void setf(uint8_t op, uint32_t a, uint32_t b, uint32_t r, uint8_t sz = 32) {
        if (op == F_INC || op == F_DEC) cfk = cf();
        fop = op; fa = a; fb = b; fr = r; fsz = sz;
    }
    // adc/sbb: the carry out is computed by the caller
    void setfc(uint8_t op, uint32_t a, uint32_t b, uint32_t r, bool carry, uint8_t sz = 32) {
        fop = op; fa = a; fb = b; fr = r; fsz = sz; cfk = carry;
    }
    uint32_t mask() const { return fsz == 32 ? 0xffffffffu : ((1u << fsz) - 1); }
    uint32_t sbit() const { return 1u << (fsz - 1); }
    bool zf() const { if (fop == F_RAW) return rawf & 0x40; return (fr & mask()) == 0; }
    bool sf() const { if (fop == F_RAW) return rawf & 0x80; return (fr & sbit()) != 0; }
    bool pf() const {
        if (fop == F_RAW) return rawf & 0x04;
        uint8_t b = (uint8_t)fr; b ^= b >> 4; b ^= b >> 2; b ^= b >> 1; return !(b & 1);
    }
    bool cf() const {
        const uint32_t m = mask();
        switch (fop) {
        case F_ADD: return (fr & m) < (fa & m);
        case F_SUB: return (fa & m) < (fb & m);
        case F_ADC: case F_SBB: return cfk;
        case F_INC: case F_DEC: return cfk;
        case F_SHL: return fb ? ((fa >> (fsz - fb)) & 1) : cfk;
        case F_SHR: return fb ? ((fa >> (fb - 1)) & 1) : cfk;
        case F_SAR: return fb ? ((uint32_t)(((int32_t)(fa << (32 - fsz))) >> (32 - fsz + fb - 1)) & 1) : cfk;
        case F_NEG: return (fa & m) != 0;
        case F_RAW: return rawf & 0x01;
        case F_MUL: return fb != 0;
        default: return false;
        }
    }
    bool of() const {
        const uint32_t s = sbit();
        switch (fop) {
        case F_ADD: case F_INC: case F_ADC: return (~(fa ^ fb) & (fa ^ fr) & s) != 0;
        case F_SUB: case F_DEC: case F_SBB: return ((fa ^ fb) & (fa ^ fr) & s) != 0;
        case F_NEG: return (fa & mask()) == s;
        case F_SHL: return fb == 1 ? (((fr & s) != 0) != cf()) : false;
        case F_SHR: return fb == 1 ? ((fa & s) != 0) : false;
        case F_RAW: return (rawf & 0x08) != 0;
        case F_MUL: return fb != 0;
        default: return false;
        }
    }
    // conditions
    bool c_e() const { return zf(); }
    bool c_b() const { return cf(); }
    bool c_be() const { return cf() || zf(); }
    bool c_l() const { return sf() != of(); }
    bool c_le() const { return zf() || sf() != of(); }
    bool c_s() const { return sf(); }
    bool c_o() const { return of(); }
    bool c_p() const { return pf(); }
    uint32_t eflags() const { return (cf() ? 1u : 0u) | 2u | (pf() ? 4u : 0u) | (zf() ? 0x40u : 0u) | (sf() ? 0x80u : 0u) | 0x200u | (df ? 0x400u : 0u) | (of() ? 0x800u : 0u); }
    void seteflags(uint32_t f) { rawf = (uint8_t)((f & 0xc5) | ((f & 0x800) ? 0x08 : 0)); fop = F_RAW; df = (f & 0x400) != 0; }
    // sahf: AH -> SF ZF AF PF CF
    void sahf() { rawf = (uint8_t)((eax >> 8) & 0xd5); fop = F_RAW; }
    void lahf() { uint32_t f = (cf() ? 1 : 0) | 2 | (pf() ? 4 : 0) | (zf() ? 0x40 : 0) | (sf() ? 0x80 : 0); sethi8(eax, f); }

    // ---- x87 ----
    double& ST(int i) { return st[(top + i) & 7]; }
    void fpush(double v) { top = (top - 1) & 7; st[top] = v; }
    void fpop() { top = (top + 1) & 7; }
    void fcom(double a, double b) {
        fsw &= ~0x4500;
        if (std::isnan(a) || std::isnan(b)) fsw |= 0x4500;
        else if (a < b) fsw |= 0x100;
        else if (a == b) fsw |= 0x4000;
    }
    uint16_t fstsw() const { return (uint16_t)((fsw & 0x4700) | ((top & 7) << 11)); }
    void fcomi(double a, double b) {
        fop = F_RAW;
        if (std::isnan(a) || std::isnan(b)) rawf = 0x45;
        else if (a < b) rawf = 0x01;
        else if (a == b) rawf = 0x40;
        else rawf = 0;
    }
    double rnd(double v) const {
        switch ((fcw >> 10) & 3) {
        case 0: return std::nearbyint(v);       // the host's default mode is nearest
        case 1: return std::floor(v);
        case 2: return std::ceil(v);
        default: return std::trunc(v);
        }
    }
    int32_t fist32(double v) const {
        double r = rnd(v);
        if (!(r >= -2147483648.0 && r <= 2147483647.0)) return (int32_t)0x80000000;
        return (int32_t)r;
    }
    int64_t fist64(double v) const {
        double r = rnd(v);
        if (!(r >= -9.2233720368547758e18 && r < 9.2233720368547758e18)) return (int64_t)0x8000000000000000ull;
        return (int64_t)r;
    }
    int16_t fist16(double v) const {
        double r = rnd(v);
        if (!(r >= -32768.0 && r <= 32767.0)) return (int16_t)0x8000;
        return (int16_t)r;
    }
    void fprem() { double a = ST(0), b = ST(1); ST(0) = std::fmod(a, b); fsw &= ~0x400; }
    void fxam();

    // ---- string instructions ----
    void rep_movsd() { while (ecx) { w32(edi, r32(esi)); esi += df ? -4 : 4; edi += df ? -4 : 4; ecx--; } }
    void rep_movsb() { while (ecx) { w8(edi, r8(esi)); esi += df ? -1 : 1; edi += df ? -1 : 1; ecx--; } }
    void rep_stosd() { while (ecx) { w32(edi, eax); edi += df ? -4 : 4; ecx--; } }
    void rep_stosb() { while (ecx) { w8(edi, eax); edi += df ? -1 : 1; ecx--; } }
    void rep_stosw() { while (ecx) { w16(edi, eax); edi += df ? -2 : 2; ecx--; } }
    void stosw() { w16(edi, eax); edi += df ? -2 : 2; }
    void rep_movsw() { while (ecx) { w16(edi, r16(esi)); esi += df ? -2 : 2; edi += df ? -2 : 2; ecx--; } }
    void movsw() { w16(edi, r16(esi)); esi += df ? -2 : 2; edi += df ? -2 : 2; }
    void movsd() { w32(edi, r32(esi)); esi += df ? -4 : 4; edi += df ? -4 : 4; }
    void movsb() { w8(edi, r8(esi)); esi += df ? -1 : 1; edi += df ? -1 : 1; }
    void stosd() { w32(edi, eax); edi += df ? -4 : 4; }
    void stosb() { w8(edi, eax); edi += df ? -1 : 1; }
    void repne_scasb() {
        while (ecx) { uint8_t v = r8(edi); edi += df ? -1 : 1; ecx--; setf(F_SUB, eax & 0xff, v, (eax - v) & 0xff, 8); if ((uint8_t)eax == v) break; }
    }
    void repe_cmpsb() {
        while (ecx) { uint8_t a = r8(esi), b = r8(edi); esi += df ? -1 : 1; edi += df ? -1 : 1; ecx--; setf(F_SUB, a, b, (a - b) & 0xff, 8); if (a != b) break; }
    }
    void cmpsb() { uint8_t a = r8(esi), b = r8(edi); esi += df ? -1 : 1; edi += df ? -1 : 1; setf(F_SUB, a, b, (a - b) & 0xff, 8); }
    void cmpsd1() { uint32_t a = r32(esi), b = r32(edi); esi += df ? -4 : 4; edi += df ? -4 : 4; setf(F_SUB, a, b, a - b); }
    void scasb() { uint8_t v = r8(edi); edi += df ? -1 : 1; setf(F_SUB, eax & 0xff, v, (eax - v) & 0xff, 8); }
    void repe_scasb() { while (ecx) { uint8_t v = r8(edi); edi += df ? -1 : 1; ecx--; setf(F_SUB, eax & 0xff, v, (eax - v) & 0xff, 8); if ((uint8_t)eax != v) break; } }
    void scasd() { uint32_t v = r32(edi); edi += df ? -4 : 4; setf(F_SUB, eax, v, eax - v); }
    void repe_cmpsw() { while (ecx) { uint16_t a = r16(esi), b = r16(edi); esi += df ? -2 : 2; edi += df ? -2 : 2; ecx--; setf(F_SUB, a, b, (a - b) & 0xffff, 16); if (a != b) break; } }
    void lodsb() { setlo8(eax, r8(esi)); esi += df ? -1 : 1; }
    void lodsd() { eax = r32(esi); esi += df ? -4 : 4; }
    void repe_cmpsd() {
        while (ecx) { uint32_t a = r32(esi), b = r32(edi); esi += df ? -4 : 4; edi += df ? -4 : 4; ecx--; setf(F_SUB, a, b, a - b); if (a != b) break; }
    }

    // ---- calls ----
    void icall(uint32_t target);       // indirect call through the dispatch table
    void ijump(uint32_t target) { icall(target); }   // indirect tail jump (the return address is already pushed)
    [[noreturn]] void bad(const char* what, uint32_t at);
};

// The translated functions, by address (gen/phys_lift.cpp).
Fn lookup(uint32_t addr);
// The translation of a function, also where a native rewrite replaces it
// (lift.py --native); otherwise the same as lookup.
Fn translated(uint32_t addr);
const char* importByValue(uint32_t v, uint32_t& slot);
const char* fnName(uint32_t addr);

} // namespace x86
} // namespace slrr
