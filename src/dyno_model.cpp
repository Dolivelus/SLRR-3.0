// DynoData.calcDyno, run as the exe runs it. See dyno_model.h.
#include "dyno_model.h"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace slrr {
namespace {

// The machine the translated code runs on. Memory is one flat arena with
// 32-bit addresses: the native object at 0x100000, the stack below
// 0x300000, the heap (the two pairs of tables) above it. x87 arithmetic is
// done in double, which is what the exe's FPU runs at (MSVC sets 53-bit
// precision); stores to DWORD round to float exactly as the original does.
struct M {
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0, esi = 0, edi = 0, ebp = 0, esp = 0;
    bool zf = false, sf = false, of = false, cf = false, pf = false;
    uint8_t ah = 0, fsw = 0;
    double st[8] = {0};
    int top = 0;
    std::vector<uint8_t> mem;
    uint32_t heap = 0x310000u;
    bool fault = false;

    M() : mem(0x400000u, 0) {}

    bool ok(uint32_t a, uint32_t n) { if (a < 0x1000u || (uint64_t)a + n > mem.size()) { fault = true; return false; } return true; }
    uint32_t r32(uint32_t a) { uint32_t v = 0; if (ok(a, 4)) std::memcpy(&v, &mem[a], 4); return v; }
    uint16_t r16(uint32_t a) { uint16_t v = 0; if (ok(a, 2)) std::memcpy(&v, &mem[a], 2); return v; }
    uint8_t  r8(uint32_t a)  { return ok(a, 1) ? mem[a] : 0; }
    void w32(uint32_t a, uint32_t v) { if (ok(a, 4)) std::memcpy(&mem[a], &v, 4); }
    void w16(uint32_t a, uint32_t v) { uint16_t x = (uint16_t)v; if (ok(a, 2)) std::memcpy(&mem[a], &x, 2); }
    void w8(uint32_t a, uint32_t v)  { if (ok(a, 1)) mem[a] = (uint8_t)v; }
    float  rf(uint32_t a) { float v = 0; if (ok(a, 4)) std::memcpy(&v, &mem[a], 4); return v; }
    double rd(uint32_t a) { double v = 0; if (ok(a, 8)) std::memcpy(&v, &mem[a], 8); return v; }
    void wf(uint32_t a, float v)  { if (ok(a, 4)) std::memcpy(&mem[a], &v, 4); }
    void wd(uint32_t a, double v) { if (ok(a, 8)) std::memcpy(&mem[a], &v, 8); }

    void push(uint32_t v) { esp -= 4; w32(esp, v); }
    uint32_t pop() { const uint32_t v = r32(esp); esp += 4; return v; }

    double& ST(int i) { return st[(top + i) & 7]; }
    void fpush(double v) { top = (top - 1) & 7; st[top] = v; }
    void fpop() { top = (top + 1) & 7; }
    // C3 C2 C0 into the status byte as fnstsw puts them in AH.
    void fcom(double a, double b) {
        if (std::isnan(a) || std::isnan(b)) fsw = 0x45;
        else if (a > b) fsw = 0x00;
        else if (a < b) fsw = 0x01;
        else fsw = 0x40;
    }

    static bool parity(uint32_t r) { uint8_t b = (uint8_t)r; b ^= b >> 4; b ^= b >> 2; b ^= b >> 1; return !(b & 1); }
    void flags_logic(uint32_t r, int bits = 32) {
        zf = r == 0; sf = (r >> (bits - 1)) & 1; cf = of = false; pf = parity(r);
    }
    void flags_add(uint32_t a, uint32_t b, uint32_t r, bool incdec = false) {
        zf = r == 0; sf = r >> 31; of = ((~(a ^ b) & (a ^ r)) >> 31) & 1; pf = parity(r);
        if (!incdec) cf = r < a;
    }
    void flags_sub(uint32_t a, uint32_t b, uint32_t r, bool incdec = false) {
        zf = r == 0; sf = r >> 31; of = (((a ^ b) & (a ^ r)) >> 31) & 1; pf = parity(r);
        if (!incdec) cf = a < b;
    }
    void flags_and(uint32_t, uint32_t, uint32_t r) { flags_logic(r); }
    void flags_or(uint32_t, uint32_t, uint32_t r) { flags_logic(r); }
    void flags_xor(uint32_t, uint32_t, uint32_t r) { flags_logic(r); }

    // The CRT helpers the class calls.
    void ftol() { const double v = ST(0); fpop(); eax = (uint32_t)(int32_t)std::trunc(v); }
    void cipow() { const double y = ST(0); fpop(); const double x = ST(0); ST(0) = std::pow(x, y); }
    uint32_t malloc_(uint32_t n) {
        const uint32_t a = (heap + 15u) & ~15u;
        heap = a + (n ? n : 4u);
        if (heap >= mem.size()) { fault = true; return 0; }
        return a;
    }
};

inline double cf(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return (double)f; }
inline double cd(uint64_t bits) { double v; std::memcpy(&v, &bits, 8); return v; }

#include "gen/dyno_lift.inc"

constexpr uint32_t kObj = 0x100000u, kStack = 0x300000u;

// A thiscall on the native object: the return address and its arguments
// on the stack, `this` in ecx, as the native makes the call.
void call(M& m, void (*fn)(M&), const std::vector<uint32_t>& args = {}) {
    for (size_t i = args.size(); i-- > 0;) m.push(args[i]);
    m.ecx = kObj;
    m.push(0xdeadbeefu);
    fn(m);
}
void setF(M& m, uint32_t off, float v) { m.wf(kObj + off, v); }
float getF(M& m, uint32_t off) { return m.rf(kObj + off); }

void readTable(M& m, uint32_t slotOff, std::vector<float>& out) {
    const uint32_t p = m.r32(kObj + slotOff);
    const int n = (int)m.r32(kObj + 0x1d4);
    out.clear();
    if (!p || n <= 0 || n > 100000) return;
    out.resize((size_t)n);
    for (int i = 0; i < n; i++) {
        const float v = m.rf(p + 4u * (uint32_t)i);
        out[(size_t)i] = v > 0.f ? v : 0.f;          // the native clamps at 0
    }
}

} // namespace

bool dynoModelRun(const DynoFields& f, float steps, DynoResult& out) {
    M m;
    m.esp = kStack;
    // The native object, constructed (0x4B6600) and given its defaults
    // (0x4B6670).
    call(m, dy_init);
    // The fields, in the order and the scaling the native applies.
    setF(m, 0x14, f.cylinders);
    setF(m, 0x04, f.bore * 0.5f);
    setF(m, 0x00, f.stroke * 0.5f);
    setF(m, 0x10, f.Vmin);
    setF(m, 0x44, f.in_min);  setF(m, 0x4c, f.in_max);
    setF(m, 0x48, f.out_min); setF(m, 0x50, f.out_max);
    setF(m, 0x94, f.time_in_open);  setF(m, 0x98, f.time_in_close);
    setF(m, 0x9c, f.time_out_open); setF(m, 0xa0, f.time_out_close);
    setF(m, 0xa4, getF(m, 0x94));
    setF(m, 0xb8, getF(m, 0x9c));
    setF(m, 0xa8, (float)((double)getF(m, 0x98) - (double)getF(m, 0x94)));
    setF(m, 0xbc, (float)((double)getF(m, 0xa0) - (double)getF(m, 0x9c)));
    setF(m, 0x1c, f.time_burn);
    setF(m, 0x58, f.RPM_limit);
    setF(m, 0xcc, f.time_spark_min);  setF(m, 0xd0, f.time_spark_inc);
    setF(m, 0xd4, f.time_spark_RPM0); setF(m, 0xd8, f.time_spark_RPM1);
    setF(m, 0xdc, f.rpm_turbo_mul); setF(m, 0xe0, f.rpm_turbo_opt);
    setF(m, 0xe8, f.rpm_turbo_range);
    m.w32(kObj + 0xe4, 0);
    setF(m, 0xec, f.P_turbo_max);
    setF(m, 0xf0, f.haveTurboWaste ? f.P_turbo_waste : getF(m, 0xec));
    setF(m, 0x3c, f.mixture_H);
    setF(m, 0xf4, f.mixture_ratio);
    setF(m, 0xfc, f.max_air_consumption);
    setF(m, 0xf8, f.max_fuel_consumption);
    m.w32(kObj + 0x34, 0x43929333u);                      // 293.15 K
    if (f.haveIntercooling) setF(m, 0x34, (float)((double)f.intercooling * (double)getF(m, 0x34)));
    call(m, dy_gas);
    call(m, dy_geometry);
    if (f.maxRPM > 0.f) setF(m, 0x8c, f.maxRPM);
    else out.maxRpmFromModel = true;
    out.maxRPM = getF(m, 0x8c);
    double step = (double)getF(m, 0x8c) / (double)steps;
    if (!(step > 1.0)) step = 1.0;
    out.step = (float)step;
    m.w32(kObj + 0x1d8, 0);
    call(m, dy_tables, {(uint32_t)(int32_t)std::trunc((double)(float)step)});
    if (m.fault) return false;
    readTable(m, 0x1dc, out.torque);
    readTable(m, 0x1e4, out.hp);
    out.displacement = getF(m, 0x64);
    out.compression  = getF(m, 0x74);
    out.maxTorque    = getF(m, 0x1ac);
    out.rpmMaxTorque = getF(m, 0x1c0);
    out.maxHP        = getF(m, 0x1b0);
    out.rpmMaxHP     = getF(m, 0x1c4);

    // Nitrous: the mixture's heat and the charge cooling scaled, the gas
    // and geometry redone, and a second torque table built in slot 1.
    m.w32(kObj + 0x34, 0x43929333u);
    if (f.nitro_H - 1.f > 1e-4f || f.nitro_cooling - 1.f > 1e-4f) {
        const float savedMax = getF(m, 0x8c);
        setF(m, 0x3c, (float)((double)f.nitro_H * (double)getF(m, 0x3c)));
        setF(m, 0x34, (float)((double)f.nitro_cooling * (double)getF(m, 0x34)));
        call(m, dy_gas);
        call(m, dy_geometry);
        setF(m, 0x8c, savedMax);
        const double step2 = (double)savedMax / (double)steps;
        m.w32(kObj + 0x1d8, 1);
        call(m, dy_tables, {(uint32_t)(int32_t)std::trunc(step2)});
        if (m.fault) return false;
        readTable(m, 0x1e0, out.torque2);
    }
    return !m.fault;
}

} // namespace slrr
