// What decompiled engine functions (src/native/gh/, made by
// tools/ghidra2native.py from Ghidra's C) compile against.
//
// Ghidra's C is kept as it is wherever possible: its pointers become P<T>,
// 32-bit addresses into the engine's memory; *p and p[i] are Ref<T>, a
// place in that memory whose loads and stores go through the machine (so
// the side-by-side check sees them); its float is gfloat, stored as a float
// and computed in double as the x87 did; its undefined4 is U4, raw bits
// that a (float) cast reinterprets. Stack variables live where the
// original keeps them (local_10 at entry esp - 0x10), and calls go through
// the engine's calling conventions, so callees can be translated, native
// or decompiled alike.
#pragma once
#include "../calls.h"
#include <cmath>
#include <limits>
#include <cstring>
#include <type_traits>
#undef NAN          // Ghidra's NAN(x) is a test, not the constant

namespace slrr {
namespace x86 { void import(M& m, uint32_t slot, const char* name); extern uint8_t* gSpaceBase; }   // (x86host.h: a Win32 import by its slot)
#ifdef X86_WLOG
namespace x86 { extern thread_local uint64_t tGuardLoads; void verifyLoopGuard(); }   // (x86verify.cpp)
#endif
namespace gh {
using x86::M;

// Plain globals, not thread-local: only the thread holding the engine's CPU lock runs engine code
// (x86threads.cpp), and the lock's hand-over saves and restores them (ghSave/ghRestore). MinGW and
// Android 8 emulate thread_local with a function call: about 5% of the engine thread, one per entry.
extern M* gm;             // the machine the running function works on
extern uint32_t gEsp0;    // its stack pointer at entry
// where the original makes a call: the stack depth there, arguments pushed
// (tools/ghidra2native.py takes it from Ghidra's /*@ADDRESS:DEPTH*/ marks)
struct Site { int32_t depth; };
inline M& mm() { return *gm; }
inline uint32_t rdm(uint32_t a) { uint32_t v; std::memcpy(&v, x86::gSpaceBase + a, 4); return v; }   // (no thread-local)

struct code {};                      // what a function pointer points at
struct gfloat;
struct U4;
struct U8;
template <class T> struct P;
template <class T> struct Ref;

template <class T> struct IsRef : std::false_type {};
template <class T> struct IsRef<Ref<T>> : std::true_type {};
template <class T> struct IsP : std::false_type {};
template <class T> struct IsP<P<T>> : std::true_type {};

// size of a pointed-to type (void and code count as bytes, as in Ghidra)
template <class T> struct Sz { static constexpr uint32_t v = sizeof(T); };
template <> struct Sz<void> { static constexpr uint32_t v = 1; };
template <> struct Sz<code> { static constexpr uint32_t v = 1; };
// a float in memory is 4 bytes (gfloat keeps it in a double: sizeof would say 8 and p[1] would
// read the element after next)
template <> struct Sz<gfloat> { static constexpr uint32_t v = 4; };

// ---- values -----------------------------------------------------------
struct U4 {                          // undefined4: four bytes of no particular type
    uint32_t v = 0;
    U4() = default;
    template <class I, class = std::enable_if_t<std::is_integral<I>::value || std::is_enum<I>::value>>
    U4(I x) : v((uint32_t)x) {}
    U4(double d) { const float f = (float)d; std::memcpy(&v, &f, 4); }   // a float's bits
    U4(const gfloat& g);
    template <class X> U4(const P<X>& p) : v(p.a) {}
    template <class X> U4(const Ref<X>& r) : U4(r.get()) {}
    operator uint32_t() const { return v; }
};
struct U8 {                          // undefined8
    uint64_t v = 0;
    U8() = default;
    template <class I, class = std::enable_if_t<std::is_integral<I>::value>>
    U8(I x) : v((uint64_t)x) {}
    U8(double d) { std::memcpy(&v, &d, 8); }
    operator uint64_t() const { return v; }
    explicit operator double() const { double d; std::memcpy(&d, &v, 8); return d; }
};
struct gfloat {                      // float: kept in double, rounded to float when stored
    double v = 0;
    gfloat() = default;
    gfloat(double d) : v((float)d) {}
    template <class I, class = std::enable_if_t<std::is_integral<I>::value>>
    gfloat(I i) : v((float)i) {}
    gfloat(const U4& u) { float f; std::memcpy(&f, &u.v, 4); v = f; }   // undefined bits read as a float
    template <class X> gfloat(const Ref<X>& r);
    template <class X> gfloat(const P<X>& p);           // a pointer's bits read as a float
    operator double() const { return v; }
};
inline U4::U4(const gfloat& g) { const float f = (float)g.v; std::memcpy(&v, &f, 4); }

// how each type sits in memory
template <class T> struct Mem { using type = T; };
template <> struct Mem<gfloat> { using type = float; };
template <> struct Mem<U4> { using type = uint32_t; };
template <> struct Mem<U8> { using type = uint64_t; };
template <class X> struct Mem<P<X>> { using type = uint32_t; };
template <> struct Mem<bool> { using type = uint8_t; };

template <class T> T fromMem(typename Mem<T>::type raw);
template <class T> typename Mem<T>::type toMem(const T& v);

template <class T> inline T load(uint32_t a) {
#ifdef X86_WLOG
    // a check build: a rewrite looping forever without storing is caught (verifyLoopGuard)
    if (++x86::tGuardLoads > (1ull << 28)) x86::verifyLoopGuard();
#endif
    typename Mem<T>::type raw;
    std::memcpy(&raw, x86::gSpaceBase + a, sizeof raw);
    return fromMem<T>(raw);
}
template <class T> inline void store(uint32_t a, const T& v) {
    const typename Mem<T>::type raw = toMem<T>(v);
#ifdef X86_WLOG
    mm().logStore(a, sizeof raw);
#endif
    std::memcpy(x86::gSpaceBase + a, &raw, sizeof raw);
}

// ---- a place in memory ----------------------------------------------------
template <class T> struct Ref {
    uint32_t a;
    T get() const { return load<T>(a); }
    void set(const T& v) const { store<T>(a, v); }
    operator T() const { return get(); }
    template <class X, class = std::enable_if_t<!std::is_same<X, T>::value && std::is_arithmetic<X>::value>>
    operator X() const { return (X)get(); }
    template <class X> explicit operator P<X>() const { return P<X>(get()); }
    Ref& operator=(const Ref& o) { set(o.get()); return *this; }
    template <class X> Ref& operator=(const X& x) { set((T)x); return *this; }
    P<T> operator&() const { return P<T>(a); }
    template <class X> Ref& operator+=(const X& x) { set((T)(get() + x)); return *this; }
    template <class X> Ref& operator-=(const X& x) { set((T)(get() - x)); return *this; }
    template <class X> Ref& operator*=(const X& x) { set((T)(get() * x)); return *this; }
    template <class X> Ref& operator/=(const X& x) { set((T)(get() / x)); return *this; }
    template <class X> Ref& operator%=(const X& x) { set((T)(get() % x)); return *this; }
    template <class X> Ref& operator&=(const X& x) { set((T)(get() & x)); return *this; }
    template <class X> Ref& operator|=(const X& x) { set((T)(get() | x)); return *this; }
    template <class X> Ref& operator^=(const X& x) { set((T)(get() ^ x)); return *this; }
    template <class X> Ref& operator<<=(const X& x) { set((T)(get() << x)); return *this; }
    template <class X> Ref& operator>>=(const X& x) { set((T)(get() >> x)); return *this; }
    Ref& operator++() { set((T)(get() + 1)); return *this; }
    Ref& operator--() { set((T)(get() - 1)); return *this; }
    T operator++(int) { T o = get(); set((T)(o + 1)); return o; }
    T operator--(int) { T o = get(); set((T)(o - 1)); return o; }
    // a pointer kept in memory: use it in place
    auto operator*() const { return *get(); }
    template <class I> auto operator[](I i) const { return get()[i]; }
    template <class... A> auto operator()(A... args) const;   // calling the code here (Ref<code>)
};
// undefined4 used as a pointer (Ghidra's **this of a void *: "Load size is inaccurate"): the 4 bytes there
inline Ref<U4> operator*(const U4& u) { return Ref<U4>{u.v}; }
template <class X> gfloat::gfloat(const Ref<X>& r) : gfloat(r.get()) {}
template <class X> gfloat::gfloat(const P<X>& p) : gfloat(U4(p.a)) {}

// operators on a Ref act on its value
#define GH_BIN(op)                                                                                       \
    template <class T, class X>                                                                          \
    auto operator op(const Ref<T>& r, const X& x)->decltype(std::declval<T>() op x) { return r.get() op x; } \
    template <class T, class X, class = std::enable_if_t<!IsRef<X>::value>>                             \
    auto operator op(const X& x, const Ref<T>& r)->decltype(x op std::declval<T>()) { return x op r.get(); }
// + as the others, but P + Ref left to P's own operator+ (the Ref its index), which clang otherwise
// finds as good as this one
template <class T, class X>
auto operator+(const Ref<T>& r, const X& x)->decltype(std::declval<T>() + x) { return r.get() + x; }
template <class T, class X, class = std::enable_if_t<!IsRef<X>::value && !IsP<X>::value>>
auto operator+(const X& x, const Ref<T>& r)->decltype(x + std::declval<T>()) { return x + r.get(); }
GH_BIN(-) GH_BIN(*) GH_BIN(/) GH_BIN(%) GH_BIN(&) GH_BIN(|) GH_BIN(^) GH_BIN(<<) GH_BIN(>>)
GH_BIN(==) GH_BIN(!=) GH_BIN(<) GH_BIN(>) GH_BIN(<=) GH_BIN(>=) GH_BIN(&&) GH_BIN(||)
#undef GH_BIN
template <class T> auto operator-(const Ref<T>& r) { return -r.get(); }
template <class T> auto operator~(const Ref<T>& r) { return ~r.get(); }
template <class T> auto operator!(const Ref<T>& r) { return !r.get(); }

// ---- a pointer into the engine's memory -----------------------------------
template <class T> struct P {
    uint32_t a = 0;
    P() = default;
    // C converts freely between integers and pointers, and Ghidra's C relies on it
    template <class I, class = std::enable_if_t<std::is_integral<I>::value>>
    P(I x) : a((uint32_t)x) {}
    P(const U4& u) : a(u.v) {}
    template <class X> P(const P<X>& o) : a(o.a) {}
    template <class X> P(const Ref<X>& r) : P(r.get()) {}
    P(const struct CallR& r);
    operator uint32_t() const { return a; }
    explicit operator bool() const { return a != 0; }
    using E = std::conditional_t<std::is_void<T>::value, U4, T>;   // *(void *) reads four bytes
    Ref<E> operator*() const { return Ref<E>{a}; }
    template <class I> Ref<E> operator[](I i) const { return Ref<E>{a + (uint32_t)((int32_t)i * (int32_t)Sz<T>::v)}; }
    template <class I> P operator+(I i) const { return P(a + (uint32_t)((int32_t)i * (int32_t)Sz<T>::v)); }
    template <class I, class = std::enable_if_t<std::is_integral<I>::value>>
    P operator-(I i) const { return P(a - (uint32_t)((int32_t)i * (int32_t)Sz<T>::v)); }
    int32_t operator-(const P& o) const { return ((int32_t)(a - o.a)) / (int32_t)Sz<T>::v; }
    P& operator++() { a += Sz<T>::v; return *this; }
    P& operator--() { a -= Sz<T>::v; return *this; }
    P operator++(int) { P o = *this; a += Sz<T>::v; return o; }
    P operator--(int) { P o = *this; a -= Sz<T>::v; return o; }
    template <class I> P& operator+=(I i) { a += (uint32_t)((int32_t)i * (int32_t)Sz<T>::v); return *this; }
    template <class I> P& operator-=(I i) { a -= (uint32_t)((int32_t)i * (int32_t)Sz<T>::v); return *this; }
    template <class X> bool operator==(const P<X>& o) const { return a == o.a; }
    template <class X> bool operator!=(const P<X>& o) const { return a != o.a; }
    template <class X> bool operator<(const P<X>& o) const { return a < o.a; }
    template <class X> bool operator>(const P<X>& o) const { return a > o.a; }
    template <class X> bool operator<=(const P<X>& o) const { return a <= o.a; }
    template <class X> bool operator>=(const P<X>& o) const { return a >= o.a; }
};

template <class T> T fromMem(typename Mem<T>::type raw) {
    if constexpr (IsP<T>::value) return T(raw);
    else if constexpr (std::is_same<T, gfloat>::value) { gfloat g; g.v = raw; return g; }
    else if constexpr (std::is_same<T, U4>::value) return U4(raw);
    else if constexpr (std::is_same<T, U8>::value) return U8(raw);
    else if constexpr (std::is_same<T, bool>::value) return raw != 0;
    else return raw;
}
template <class T> typename Mem<T>::type toMem(const T& v) {
    if constexpr (IsP<T>::value) return v.a;
    else if constexpr (std::is_same<T, gfloat>::value) return (float)v.v;
    else if constexpr (std::is_same<T, U4>::value || std::is_same<T, U8>::value) return v.v;
    else if constexpr (std::is_same<T, bool>::value) return v ? 1 : 0;
    else return v;
}

// any value as the 32 bits it is passed or used as
inline uint32_t bits(uint32_t x) { return x; }
inline uint32_t bits(int32_t x) { return (uint32_t)x; }
inline uint32_t bits(const U4& x) { return x.v; }
template <class X> inline uint32_t bits(const P<X>& p) { return p.a; }
template <class X> inline uint32_t bits(const Ref<X>& r) { return bits(r.get()); }
inline uint32_t bits(const struct CallR& r);
template <class I, class = std::enable_if_t<std::is_integral<I>::value>> inline uint32_t bits(I x) { return (uint32_t)x; }

// a register's value seen as Ghidra's type (unaff_, in_, extraout_)
template <class T> inline T reg(uint32_t v) {
    if constexpr (IsP<T>::value) return T(v);
    else if constexpr (std::is_same<T, gfloat>::value) return gfloat(U4(v));
    else return (T)v;
}

// ---- Ghidra's helper operations -------------------------------------------
template <class A, class B> inline U4 CONCAT31(A a, B b) { return U4(((uint32_t)bits(a) << 8) | ((uint32_t)bits(b) & 0xff)); }
template <class A, class B> inline U4 CONCAT22(A a, B b) { return U4(((uint32_t)bits(a) << 16) | ((uint32_t)bits(b) & 0xffff)); }
template <class A, class B> inline U4 CONCAT13(A a, B b) { return U4(((uint32_t)bits(a) << 24) | ((uint32_t)bits(b) & 0xffffff)); }
template <class A, class B> inline uint16_t CONCAT11(A a, B b) { return (uint16_t)((((uint32_t)bits(a) & 0xff) << 8) | ((uint32_t)bits(b) & 0xff)); }
template <class A, class B> inline uint32_t CONCAT21(A a, B b) { return (((uint32_t)bits(a) & 0xffff) << 8) | ((uint32_t)bits(b) & 0xff); }
template <class A, class B> inline uint32_t CONCAT12(A a, B b) { return (((uint32_t)bits(a) & 0xff) << 16) | ((uint32_t)bits(b) & 0xffff); }
template <class A, class B> inline U8 CONCAT44(A a, B b) { return U8(((uint64_t)bits(a) << 32) | (uint64_t)bits(b)); }
template <class X> inline uint64_t b64(const X& x) {
    if constexpr (std::is_same<X, U8>::value) return x.v;
    else if constexpr (IsRef<X>::value) return b64(x.get());
    else if constexpr (std::is_integral<X>::value) return (uint64_t)x;
    else if constexpr (std::is_same<X, double>::value) { uint64_t u; std::memcpy(&u, &x, 8); return u; }
    else return (uint64_t)bits(x);
}
template <class X> inline uint8_t SUB41(X x, int n) { return (uint8_t)(bits(x) >> (8 * n)); }
template <class X> inline uint16_t SUB42(X x, int n) { return (uint16_t)(bits(x) >> (8 * n)); }
template <class X> inline uint8_t SUB21(X x, int n) { return (uint8_t)(bits(x) >> (8 * n)); }
template <class X> inline uint32_t SUB84(X x, int n) { return (uint32_t)(b64(x) >> (8 * n)); }
template <class X> inline uint8_t SUB81(X x, int n) { return (uint8_t)(b64(x) >> (8 * n)); }
template <class X> inline uint32_t ZEXT14(X x) { return (uint8_t)bits(x); }
template <class X> inline uint32_t ZEXT24(X x) { return (uint16_t)bits(x); }
template <class X> inline uint64_t ZEXT48(X x) { return (uint64_t)bits(x); }
template <class X> inline int32_t SEXT14(X x) { return (int8_t)bits(x); }
template <class X> inline int32_t SEXT24(X x) { return (int16_t)bits(x); }
template <class X> inline int64_t SEXT48(X x) { return (int64_t)(int32_t)bits(x); }
template <class A, class B> inline bool CARRY4(A a, B b) { return (uint64_t)bits(a) + (uint64_t)bits(b) > 0xffffffffull; }
template <class A, class B> inline bool CARRY1(A a, B b) { return ((uint32_t)(uint8_t)bits(a) + (uint8_t)bits(b)) > 0xff; }
template <class A, class B> inline bool SCARRY4(A a, B b) { int64_t r = (int64_t)(int32_t)bits(a) + (int32_t)bits(b); return r != (int32_t)r; }
template <class A, class B> inline bool SBORROW4(A a, B b) { int64_t r = (int64_t)(int32_t)bits(a) - (int32_t)bits(b); return r != (int32_t)r; }
template <class A, class B> inline bool SBORROW1(A a, B b) { int r = (int)(int8_t)bits(a) - (int8_t)bits(b); return r != (int8_t)r; }
template <class A, class B> inline bool SBORROW2(A a, B b) { int r = (int)(int16_t)bits(a) - (int16_t)bits(b); return r != (int16_t)r; }
template <class X> inline int POPCOUNT(X x) { return __builtin_popcount(bits(x)); }
inline bool NAN(double x) { return std::isnan(x); }
inline double ROUND(double x) { return std::nearbyint(x); }   // fistp: round to nearest, the FPU's mode
inline double ABS(double x) { return std::fabs(x); }
inline double SQRT(double x) { return std::sqrt(x); }
// x87 instructions Ghidra writes as functions
inline double fsin(double x) { return std::sin(x); }
inline double fcos(double x) { return std::cos(x); }
inline double fsqrt(double x) { return std::sqrt(x); }
inline double fabs_(double x) { return std::fabs(x); }
inline double fpatan(double y, double x) { return std::atan2(y, x); }   // atan(ST1 / ST0), quadrant from the signs
inline double fprem(double a, double b) { return std::fmod(a, b); }
inline double fscale(double a, double b) { return std::ldexp(a, (int)std::trunc(b)); }
inline double f2xm1(double x) { return std::exp2(x) - 1.0; }
inline double fyl2x(double x, double y) { return y * std::log2(x); }

// ---- calls ------------------------------------------------------------------
// The result of a call: eax (edx), or the x87 top for functions returning
// floats, taken when the caller uses it as one.
struct CallR {
    uint32_t eax, edx;
    operator uint32_t() const { return eax; }
    operator U4() const { return U4(eax); }
    explicit operator bool() const { return eax != 0; }
    explicit operator double() const { M& m = mm(); const double v = m.ST(0); m.fpop(); return v; }
    explicit operator gfloat() const { return gfloat((double)*this); }
    operator U8() const { return U8(((uint64_t)edx << 32) | eax); }
};

// arguments as the dwords pushed for them
// an argument the original pushes as an 8-byte double: Ghidra's explicit (double) cast in a
// call (a float passed through `...`, promoted to double: Engine_CallNamedMethod's arguments)
struct Dbl { double v; };
struct Args {
    uint32_t w[24]; int n = 0;
    void add(uint32_t x) { if (n < 24) w[n++] = x; }
    void put(const Dbl& d) { uint64_t u; std::memcpy(&u, &d.v, 8); add((uint32_t)u); add((uint32_t)(u >> 32)); }
    void put(const gfloat& g) { const float f = (float)g.v; uint32_t u; std::memcpy(&u, &f, 4); add(u); }
    void put(double d) { put(gfloat(d)); }                    // float arguments (Ghidra's double here is the x87's)
    void put(const U8& u) { add((uint32_t)u.v); add((uint32_t)(u.v >> 32)); }
    void put(int64_t x) { add((uint32_t)x); add((uint32_t)((uint64_t)x >> 32)); }
    void put(uint64_t x) { put((int64_t)x); }
    void put(const CallR& r) { add(r.eax); }
    template <class X> void put(const Ref<X>& r) { put(r.get()); }
    template <class X> void put(const P<X>& p) { add(p.a); }
    void put(const U4& u) { add(u.v); }
    template <class I, class = std::enable_if_t<std::is_integral<I>::value>> void put(I x) { add((uint32_t)x); }
};
inline void putAll(Args&) {}
template <class A, class... R> inline void putAll(Args& g, const A& a, const R&... r) { g.put(a); putAll(g, r...); }

// call engine code at `fn`: arguments pushed right to left, `ecx` set for
// methods; afterwards the stack is where it was (whoever pops)
inline CallR invoke(uint32_t fn, bool setEcx, uint32_t ecx, const Args& g, const Site* site = nullptr) {
    M& m = mm();
    const uint32_t sp = m.esp;
    // at the original's depth: the callee's frame, and what it leaves on the
    // stack, are where the original's are
    if (site && gEsp0) m.esp = gEsp0 + (uint32_t)site->depth + 4u * (uint32_t)g.n;
    for (int i = g.n; i-- > 0;) m.push(g.w[i]);
    if (setEcx) m.ecx = ecx;
    m.site = 0;
    m.esp -= 4;
    m.icall(fn);
    const CallR r{m.eax, m.edx};
    m.esp = sp;
    return r;
}
template <class... A> inline CallR call(uint32_t fn, const A&... a) { Args g; putAll(g, a...); return invoke(fn, false, 0, g); }
template <class... A> inline CallR call(uint32_t fn, const Site& st, const A&... a) { Args g; putAll(g, a...); return invoke(fn, false, 0, g, &st); }
template <class S, class... A> inline CallR callThis(uint32_t fn, const S& self, const A&... a) { Args g; putAll(g, a...); return invoke(fn, true, bits(self), g); }
// a Win32 import, through its slot in the import table, as the translation's call [slot] does
inline CallR invokeImport(uint32_t slot, const char* name, const Args& g, const Site* site = nullptr) {
    M& m = mm();
    const uint32_t sp = m.esp;
    if (site && gEsp0) m.esp = gEsp0 + (uint32_t)site->depth + 4u * (uint32_t)g.n;
    for (int i = g.n; i-- > 0;) m.push(g.w[i]);
    m.site = 0;
    m.esp -= 4;
    x86::import(m, slot, name);
    const CallR r{m.eax, m.edx};
    m.esp = sp;
    return r;
}
template <class... A> inline CallR callImport(uint32_t slot, const char* name, const A&... a) { Args g; putAll(g, a...); return invokeImport(slot, name, g); }
template <class... A> inline CallR callImport(uint32_t slot, const char* name, const Site& st, const A&... a) { Args g; putAll(g, a...); return invokeImport(slot, name, g, &st); }
template <class S, class... A> inline CallR callThis(uint32_t fn, const Site& st, const S& self, const A&... a) { Args g; putAll(g, a...); return invoke(fn, true, bits(self), g, &st); }
template <class T> P<T>::P(const CallR& r) : a(r.eax) {}
inline uint32_t bits(const CallR& r) { return r.eax; }
inline double fpResult() { M& m = mm(); const double v = m.ST(0); m.fpop(); return v; }

// a virtual call: the method at `off` in the vtable of `self`, with `self` as this
struct VCallee {
    uint32_t self, fn;
    bool hasSite; Site site;
    template <class... A> CallR operator()(const A&... a) const { Args g; putAll(g, a...); return invoke(fn, true, self, g, hasSite ? &site : nullptr); }
};
template <class S> inline VCallee vcall(const S& self, uint32_t off) {
    const uint32_t s = bits(self);
    return VCallee{s, rdm(rdm(s) + off), false, Site{0}};
}
template <class S> inline VCallee vcall(const S& self, uint32_t off, const Site& st) {
    const uint32_t s = bits(self);
    return VCallee{s, rdm(rdm(s) + off), true, st};
}
// a call through a function pointer stored at `at` (not a vtable): the convention the translated
// game saw at the call site (tools/ghidra/callsites_sig.txt), a method with `self` in ecx or a
// plain cdecl call
struct PCallee {
    uint32_t fn; bool setEcx; uint32_t ecx; Site site;
    template <class... A> CallR operator()(const A&... a) const { Args g; putAll(g, a...); return invoke(fn, setEcx, ecx, g, &site); }
};
template <class X> inline PCallee pcall(const X& at, const Site& st) { return PCallee{rdm(bits(at)), false, 0, st}; }
template <class X, class S> inline PCallee pcallThis(const X& at, const S& self, const Site& st) {
    return PCallee{rdm(bits(at)), true, bits(self), st};
}
template <class T> template <class... A> auto Ref<T>::operator()(A... args) const { Args g; putAll(g, args...); return invoke(a, false, 0, g); }

// the machine's registers at entry, and the running frame
struct Entry { uint32_t eax, ecx, edx, ebx, esi, edi, ebp, fs; };
struct Frame {
    M* save; uint32_t saveEsp0;
    Frame(M& m, uint32_t esp0) : save(gm), saveEsp0(gEsp0) { gm = &m; gEsp0 = esp0; }
    ~Frame() { gm = save; gEsp0 = saveEsp0; }
};

} // namespace gh
} // namespace slrr
