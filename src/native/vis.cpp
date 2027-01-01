#include <algorithm>
// The renderer's visibility pass: an angular occlusion sweep over the city's
// blocks (0x5121B0 and the functions it calls on the occlusion buffer at
// [0x65C428]). Hand-written from the translation, register for register where
// a caller can see it.
#include <cmath>
#include <vector>
#include <unordered_map>
#include <cstdio>
#include <cstdlib>
#include "calls.h"
#include <cstring>

namespace slrr {
void h_gh_512010(x86::M& m);

namespace {
using namespace native;

// 0x509110  bool Light::touches(const Volume* v)  (thiscall, ret 4)
// Whether a light reaches an object's bounding volume: v is {kind, centre x,
// y, z, extent} (kind 1: the extent is a vector and its length the radius,
// kind 0: the radius itself, else 0); the light is off when +0x38 or +0x3C is
// set. By its kind +0x48: 1 and 4 (a point light at +0x7C) reach it when the
// squared distance is within (radius + range +0xD4)^2; 2 and 5 (a spot) when
// that holds and the centre is not behind the light by more than the radius
// (the light's direction +0x88); 3 always; others never. Called for every
// light and every object drawn (0x50A5D0), so a city at night calls it
// hundreds of thousands of times a frame. The x87 sequence's precision is
// kept: the point light's y and z differences are stored as floats first.
void lightTouches(M& m) {
    const uint32_t L = m.ecx, esp0 = m.esp, v = m.r32(esp0 + 4);
    m.w32(esp0 - 0x24, m.esi);
    const uint32_t cx = m.r32(v + 4), cy = m.r32(v + 8), cz = m.r32(v + 0xc);
    m.w32(esp0 - 0x18, cx); m.w32(esp0 - 0x14, cy); m.w32(esp0 - 0x10, cz);
    const uint32_t kind = m.r32(v);
    m.edx = cy;
    if (kind == 1) {
        m.esp = esp0 - 0x24;
        m.ecx = v + 0x10; m.esp -= 4; m.icall(0x4369b0);
        const float r = (float)m.ST(0); m.fpop();
        uint32_t b; std::memcpy(&b, &r, 4); m.w32(esp0 + 4, b);
    } else if (kind == 0) { m.ecx = m.r32(v + 0x10); m.w32(esp0 + 4, m.ecx); }
    else { m.ecx = v; m.w32(esp0 + 4, 0); }
    auto ret = [&](uint32_t eax) { m.eax = eax; m.esp = esp0 + 8; };
    if (m.r32(L + 0x38) || m.r32(L + 0x3c)) { ret(0); return; }
    const uint32_t t = m.r32(L + 0x48) - 1;
    m.eax = t;
    const double r = m.rf(esp0 + 4);
    auto f = [&](uint32_t b) { float x; std::memcpy(&x, &b, 4); return (double)x; };
    if (t == 0 || t == 3) {          // a point light
        const float dz = (float)(f(cz) - (double)m.rf(L + 0x84));
        const float dy = (float)(f(cy) - (double)m.rf(L + 0x80));
        uint32_t b; std::memcpy(&b, &dz, 4); m.w32(esp0 - 0x1c, b); std::memcpy(&b, &dy, 4); m.w32(esp0 - 0x20, b);
        const double dx = f(cx) - (double)m.rf(L + 0x7c);
        const double R = r + (double)m.rf(L + 0xd4);
        const double d2 = dx * dx + (double)dy * (double)dy + (double)dz * (double)dz;
        const double R2 = R * R;
        m.fcom(R2, d2);
        ret((m.fsw & 0x100) ? 0 : 1);
        return;
    }
    if (t == 1 || t == 4) {          // a spot
        m.edx = m.r32(L + 0x80);
        m.w32(esp0 - 8, m.edx); m.w32(esp0 - 4, m.r32(L + 0x84));
        const double dx = f(cx) - (double)m.rf(L + 0x7c);
        const double dy = f(cy) - (double)m.rf(L + 0x80);
        const double dz = f(cz) - (double)m.rf(L + 0x84);
        const double R = r + (double)m.rf(L + 0xd4);
        const double s2 = (dx * dx + dz * dz) + dy * dy;
        m.fcom(R * R, s2);
        if (m.fsw & 0x100) { ret(0); return; }
        const double along = (dz * (double)m.rf(L + 0x90) + dy * (double)m.rf(L + 0x8c)) + dx * (double)m.rf(L + 0x88);
        m.fcom(-r, along);
        ret((m.fsw & 0x4100) ? 1 : 0);
        return;
    }
    ret(t == 2 ? 1 : 0);
}

// 0x518BF0  OcclusionBuffer::popVisible(out[3])  (thiscall, ret 4)
// The buffer keeps a binary min-heap of events (array at +0x14, count at +0x18,
// key: the float at +0x1C of each event). Pops events until one is visible and
// copies its three dwords at +0x10 to out; returns al = 1, or al = 0 when the
// heap runs out. An event with byte +0 set is an occluder span ([+8], [+0xC])
// of kind +4 in 0..2, which goes into the buffer (0x5189C0). Otherwise kinds
// 0..2 test the span against the sorted edge list (+0x30, count +0xB70): two
// binary searches; the span is covered when both ends fall in the same even
// gap. Kind 3 counts as covered. The flag byte +0xB74 picks whether covered
// or uncovered events are returned.
// The original compares with fld / fcomp / fnstsw; those leave the x87 stack
// as it was (the check compares its depth and top), so plain float compares
// stand in for them (a compare with a NaN sets C0 and C3: "not greater").
void occPopVisible(M& m) {
    const uint32_t self = m.ecx, esp0 = m.esp, out = m.r32(esp0 + 4);
    const uint32_t callerEbx = m.ebx, callerEbp = m.ebp, callerEsi = m.esi, callerEdi = m.edi;
    // sub esp, 8; push ebx, ebp, esi, edi
    m.w32(esp0 - 0xc, callerEbx); m.w32(esp0 - 0x10, callerEbp); m.w32(esp0 - 0x14, callerEsi); m.w32(esp0 - 0x18, callerEdi);
    auto key = [&](uint32_t e) { return m.rf(e + 0x1c); };
    auto leave = [&](uint32_t eax) {
        m.ebx = callerEbx; m.ebp = callerEbp; m.esi = callerEsi; m.edi = callerEdi;
        m.eax = eax; m.esp = esp0 + 8;
    };
    if (!m.r32(self + 0x18)) { leave(0); return; }
    for (;;) {
        const uint32_t e = m.r32(m.r32(self + 0x14));
        m.w32(esp0 - 0x18 + 0x10, e);   // (its local)
        const uint32_t n = m.r32(self + 0x18) - 1;
        m.w32(self + 0x18, n);
        if (n) {
            int32_t ecx = 1, ebx = 0;
            if ((int32_t)n > 1) {
                for (;;) {
                    const int32_t cnt = (int32_t)m.r32(self + 0x18);
                    const int32_t esi = ebx * 2 + 2;
                    const uint32_t h = m.r32(self + 0x14);
                    bool viaFirst = true;
                    if (esi < cnt) {
                        const uint32_t a = m.r32(h + (uint32_t)ecx * 4), b = m.r32(h + (uint32_t)esi * 4);
                        if (key(a) > key(b)) {   // the second child is the smaller
                            viaFirst = false;
                            if (!(key(m.r32(h + (uint32_t)cnt * 4)) > key(b))) break;
                            m.w32(h + (uint32_t)ebx * 4, b);
                            ebx = esi; ecx = esi * 2 + 1;
                        }
                    }
                    if (viaFirst) {
                        const uint32_t c = m.r32(h + (uint32_t)ecx * 4);
                        if (!(key(m.r32(h + (uint32_t)cnt * 4)) > key(c))) break;
                        m.w32(h + (uint32_t)ebx * 4, c);
                        ebx = ecx; ecx = ecx * 2 + 1;
                    }
                    if (!(ecx < (int32_t)m.r32(self + 0x18))) break;
                }
            }
            const uint32_t h = m.r32(self + 0x14);
            m.w32(h + (uint32_t)ebx * 4, m.r32(h + m.r32(self + 0x18) * 4));
            m.ebx = (uint32_t)ebx;
        }
        const int32_t kind = (int32_t)m.r32(e + 4);
        if (m.r8(e) != 0) {
            if (kind >= 0 && kind <= 2) {
                m.edi = self; m.esp = esp0 - 0x18;
                call(m, 0x5189c0, self, {m.r32(e + 8), m.r32(e + 0xc)});
            }
        } else {
            bool covered = false;
            if (kind >= 0) {
                if (kind <= 2) {
                    const int32_t cnt = (int32_t)m.r32(self + 0xb70);
                    if (cnt) {
                        const int32_t hi0 = cnt - 1;
                        m.w32(esp0 - 0x18 + 0x14, (uint32_t)hi0);   // (its local)
                        auto search = [&](float k) {
                            int32_t lo = 0, hi = hi0;
                            if (hi < 0) return lo;
                            while (lo <= hi) {
                                const int32_t s = (int32_t)((uint32_t)hi + (uint32_t)lo);
                                const int32_t mid = s / 2;
                                if (!(m.rf(self + 0x30 + (uint32_t)mid * 4) >= k)) lo = mid + 1;   // C0: below, or unordered
                                else hi = mid - 1;
                            }
                            return lo;
                        };
                        const int32_t a = search(m.rf(e + 8)), b = search(m.rf(e + 0xc));
                        covered = a != b || (a % 2) != 0;
                    }
                } else if (kind == 3) covered = true;
            }
            if ((m.r8(self + 0xb74) == 0) != covered) {
                m.w32(out, m.r32(e + 0x10)); m.w32(out + 4, m.r32(e + 0x14)); m.w32(out + 8, m.r32(e + 0x18));
                m.ecx = out; m.edx = m.r32(e + 0x14);
                leave((m.r32(e + 0x18) & 0xffffff00u) | 1u);
                return;
            }
        }
        if (!m.r32(self + 0x18)) { leave(0); return; }
    }
}


// 0x512010  void MaterialGroup::prepare()  (thiscall, on the hash's node): the group's bounds
// (0x50A370) and its lights (0x50A5D0), then its lists for the passes; behind this entry the
// decompiled body (gh_512010).
// A city at a long view range has about 1,850 groups with 1,950 objects in them: almost every group
// is one object standing still, and every frame gave it the same bounds and the same lights. So a
// group of one object is left as it is when the object's volume and flags, the lights and what this
// wrote into the group the last time are all unchanged, and nothing was added (+0x6C4, +0x6C8).
// SLRR_GROUP_CACHE=0 or SLRR_EVERY_FRAME=1: always, as the original.
struct Group {
    uint32_t g = 0, o = 0;
    uint64_t suns = 0, lamps = 0, picked = 0;
    uint32_t vol[12];       // the object's +0x70..+0x88 and +0x8c, and +0xB0, +0xB4
    uint32_t out[20];
};
Group gGroup[16384];
uint64_t gGroupSkips = 0, gGroupRuns = 0;
void groupVol(M& m, uint32_t o, uint32_t* v) { std::memcpy(v, m.mem + o + 0x70, 40); v[10] = m.r32(o + 0xb0); v[11] = m.r32(o + 0xb4); }
void groupOut(M& m, uint32_t g, uint32_t* v) {
    std::memcpy(v, m.mem + g + 0x5ac, 28);               // bounds
    std::memcpy(v + 7, m.mem + g + 0x5cc, 32);           // light counts and masks
    v[15] = m.r32(g + 0x6d8); v[16] = m.r32(g + 0x6e0); v[17] = m.r32(g + 0x6e8); v[18] = m.r32(g + 0x6f4);
    v[19] = m.r32(g + 4) | m.r32(g + 0x1e8) << 8 | m.r32(g + 0x3cc) << 16;
}
// The lamps (cars', the street's). A city at night has 2,100 to 2,400 of them, and the street's reach
// 500 m, so nearly every one reaches nearly every group: the original tested each on each through a
// call (4 million a frame, three quarters of the engine's time) and kept lists of hundreds, to use
// the first four of a sort (+0x6E4) and how many there were (+0x5D0, +0x5D4, +0x5E8). Here they are
// counted four at a time, and 0x50A5D0 gets a list of only those it would use.
typedef float V4 __attribute__((vector_size(16)));
typedef int32_t I4 __attribute__((vector_size(16)));
struct Lamp { uint32_t l, place, id; float x, y, z, r; };
struct LampKind {
    std::vector<Lamp> v;
    std::vector<V4> x, y, z, r;
    void clear() { v.clear(); }
    void pack() {
        const size_t n = (v.size() + 3) / 4;
        x.resize(n); y.resize(n); z.resize(n); r.resize(n);
        for (size_t i = 0; i < n * 4; ++i) {
            const bool in = i < v.size();
            x[i / 4][i % 4] = in ? v[i].x : 1e15f; y[i / 4][i % 4] = in ? v[i].y : 0.f;
            z[i / 4][i % 4] = in ? v[i].z : 0.f;   r[i / 4][i % 4] = in ? v[i].r : 0.f;
        }
    }
};
LampKind gLamps[6];                 // by kind (+0x48): 1, 4 lamps, 2, 5 spots
std::vector<uint32_t> gSuns;        // places in the list
size_t gLampCount = 0;
uint64_t gLampState = 0;            // all of them: the same as in the last frame, nothing to count
// 0x509110's own test, for a ball
bool lampReaches(M& m, const Lamp& l, int kind, float cx, float cy, float cz, float rad) {
    const double r = rad, R = r + (double)l.r;
    if (kind == 1 || kind == 4) {
        const double dz = (float)((double)cz - (double)l.z), dy = (float)((double)cy - (double)l.y), dx = (double)cx - (double)l.x;
        return !(R * R < dx * dx + dy * dy + dz * dz);
    }
    const double dx = (double)cx - (double)l.x, dy = (double)cy - (double)l.y, dz = (double)cz - (double)l.z;
    if (R * R < (dx * dx + dz * dz) + dy * dy) return false;
    const double along = (dz * (double)m.rf(l.l + 0x90) + dy * (double)m.rf(l.l + 0x8c)) + dx * (double)m.rf(l.l + 0x88);
    return !(-r > along);
}
// what a group gets of them: how many of 4 and 5, how many of 1 and 2, and the first four of each kind
struct Picked { uint32_t b = 0, c = 0, n = 0; const Lamp* p[16]; uint64_t sig = 0, lit = 0; };
// The four lamps nearest to the group instead of the first four of the engine's list (which are
// wherever in the city they were loaded first: a street lit by lamps 300 m off, and not by its own).
// The street's lamps are all alike, so the nearest are the brightest, and where one takes another's
// place both are as bright. SLRR_NEAREST_LAMPS=0: the first four, as the original.
bool nearest() { static const bool on = !(std::getenv("SLRR_NEAREST_LAMPS") && std::atoi(std::getenv("SLRR_NEAREST_LAMPS")) == 0); return on; }
void pickLamps(M& m, uint32_t kind, const uint32_t* bounds, Picked& out) {
    float b[6]; std::memcpy(b, bounds, 24);
    const double k = m.rf(0x5e7334);
    float cx = 0, cy = 0, cz = 0, rad = 0;       // as 0x50A5D0 makes its ball
    if (kind != 2) {
        cx = (float)((double)b[0] * k); cy = (float)((double)b[1] * k); cz = (float)((double)b[2] * k);
        const double r = kind == 1 ? std::sqrt((double)b[3] * b[3] + (double)b[4] * b[4] + (double)b[5] * b[5]) : kind == 0 ? (double)b[3] : (double)m.rf(0x5e73cc);
        rad = (float)(r * k);
    }
    out.b = out.c = out.n = 0; out.sig = out.lit = 1469598103934665603ull;
    for (int kd : {4, 5, 1, 2}) {
        const LampKind& L = gLamps[kd];
        uint32_t cnt = 0, got = 0;
        const bool near = nearest();
        float d2s[4]; const Lamp* ps[4];                     // the nearest so far, nearest first
        float worst = 3e38f;                                 // what a lamp has to beat
        auto take = [&](const Lamp& l) {
            ++cnt;
            const float dx = cx - l.x, dy = cy - l.y, dz = cz - l.z, d = near ? dx * dx + dy * dy + dz * dz : 0.f;
            if (got == 4 && !(near && d < d2s[3])) return;
            uint32_t at = got < 4 ? got++ : 3;
            while (at && d < d2s[at - 1]) { d2s[at] = d2s[at - 1]; ps[at] = ps[at - 1]; --at; }
            d2s[at] = d; ps[at] = &l;
            if (got == 4) worst = near ? d2s[3] : -1.f;
        };
        if (kd == 2 || kd == 5) { for (const Lamp& l : L.v) if (lampReaches(m, l, kd, cx, cy, cz, rad)) take(l); }
        else {
            const V4 X = {cx, cx, cx, cx}, Y = {cy, cy, cy, cy}, Z = {cz, cz, cz, cz}, R = {rad, rad, rad, rad};
            const V4 e = {1e-5f, 1e-5f, 1e-5f, 1e-5f};
            I4 sum = {0, 0, 0, 0};
            for (size_t i = 0; i < L.x.size(); ++i) {
                const V4 dx = X - L.x[i], dy = Y - L.y[i], dz = Z - L.z[i], rr = R + L.r[i];
                const V4 d2 = dx * dx + dy * dy + dz * dz, r2 = rr * rr, diff = r2 - d2, eps = (r2 + d2) * e;
                const I4 yes = diff > eps, no = diff < -eps;
                const I4 unsure = ~(yes | no);
                uint64_t u[2]; std::memcpy(u, &unsure, 16);
                uint64_t y2[2];
                const V4 W = {worst, worst, worst, worst};
                const I4 closer = yes & (d2 < W);
                std::memcpy(y2, &closer, 16);
                if (u[0] | u[1] | y2[0] | y2[1]) {      // one by one, by the exact test
                    for (size_t j = i * 4; j < i * 4 + 4 && j < L.v.size(); ++j) if (lampReaches(m, L.v[j], kd, cx, cy, cz, rad)) take(L.v[j]);
                } else sum -= yes;
            }
            cnt += (uint32_t)(sum[0] + sum[1] + sum[2] + sum[3]);
        }
        (kd == 4 || kd == 5 ? out.b : out.c) += cnt;
        std::sort(ps, ps + got, [](const Lamp* a, const Lamp* b) { return a->place < b->place; });
        for (uint32_t i = 0; i < got; ++i) {
            const Lamp& l = *ps[i];
            out.p[out.n++] = &l;
            out.sig = (out.sig ^ (l.id * 8u + (uint32_t)kd)) * 1099511628211ull;
            if (kd == 1 || kd == 4) { uint32_t w[3]; std::memcpy(w, &l.x, 12); for (uint32_t v : w) out.lit = (out.lit ^ v) * 1099511628211ull; }
        }
        if (got) out.sig ^= (uint64_t)got << (kd * 8);
    }
    out.sig = ((out.sig ^ out.b) * 1099511628211ull ^ out.c) * 1099511628211ull;
}
constexpr uint32_t kShortMax = 64;
// the lights as the groups see them, read once each time the groups are gone through ([0x65C4AC]);
// the answer: the suns
uint64_t lightState(M& m) {
    static uint32_t at = 0, list = 0; static uint64_t h = 0;
    if (m.r32(0x65c4ac) == at && m.r32(0x65c394) == list) return h;
    at = m.r32(0x65c4ac); list = m.r32(0x65c394);
    h = gLampState = 1469598103934665603ull;
    auto mix = [](uint64_t& s, uint32_t v) { s = (s ^ v) * 1099511628211ull; s ^= s >> 31; };
    for (LampKind& k : gLamps) k.clear();
    gSuns.clear(); gLampCount = 0;
    mix(h, list); mix(h, m.r32(0x6188bc));
    const uint32_t n = m.r32(list + 4), a = m.r32(list);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t l = m.r32(a + 4 * i), kind = m.r32(l + 0x48), id = m.r32(l + 0xd8);
        if (id == 0xffffffffu || m.r32(l + 0x3c)) continue;        // (not looked at)
        if (kind == 3) { mix(h, id); gSuns.push_back(i); continue; }   // the sun: on everything
        if (m.r32(l + 0x38) || (kind != 1 && kind != 2 && kind != 4 && kind != 5)) continue;   // (never touches)
        ++gLampCount;
        gLamps[kind].v.push_back({l, i, id, m.rf(l + 0x7c), m.rf(l + 0x80), m.rf(l + 0x84), m.rf(l + 0xd4)});
        mix(gLampState, id); mix(gLampState, kind); mix(gLampState, m.r32(l + 0xd4));
        for (uint32_t k = 0x7c; k < (kind == 1 || kind == 4 ? 0x88u : 0x94u); k += 4) mix(gLampState, m.r32(l + k));
    }
    gLamps[1].pack(); gLamps[4].pack();
    mix(gLampState, (uint32_t)gLampCount);
    return h;
}
// gh_512010 with only the lamps it will use in the list
void groupRun(M& m, uint32_t g, Picked& p) {
    const uint32_t list = m.r32(0x65c394), ecx = m.ecx, esp = m.esp;
    p.sig = 0; p.b = p.c = p.n = 0;
    if (!gLampCount || !(m.r32(g + 4) + m.r32(g + 0x1e8) + m.r32(g + 0x3cc))) { h_gh_512010(m); return; }
    call(m, 0x50a370, g);                    // (the bounds first; the original works them out again)
    uint32_t b[6]; std::memcpy(b, m.mem + g + 0x5b0, 24);
    pickLamps(m, m.r32(g + 0x5ac), b, p);
    m.ecx = ecx; m.esp = esp;
    // (a group with +0x6D0 needs them all: 0x50ADE0 goes through every one that touches)
    if (gLampCount + gSuns.size() <= 16 || gSuns.size() + 16 > kShortMax || !m.r32(0x6188bc) || m.r32(g + 0x6d0)) { h_gh_512010(m); return; }
    const uint32_t shortList = (esp - 0x400) & ~15u;     // {array, count, ...}, then the array: on the stack, below the call
    uint32_t places[kShortMax], n = 0;
    for (uint32_t i : gSuns) places[n++] = i;
    for (uint32_t i = 0; i < p.n; ++i) places[n++] = p.p[i]->place;
    std::sort(places, places + n);
    const uint32_t arr = m.r32(list);
    for (uint32_t i = 0; i < n; ++i) m.w32(shortList + 16 + 4 * i, m.r32(arr + 4 * places[i]));
    m.w32(shortList, shortList + 16); m.w32(shortList + 4, n);
    if (nearest()) {
        // the map's surfaces have their light in their vertices: done again when the lamps they are lit
        // by are others (not for every lamp that comes in somewhere, nor for a car's headlights)
        static std::unordered_map<uint32_t, uint64_t> lit;
        uint64_t& was = lit[g];
        if (was != p.lit) { was = p.lit; m.w32(g + 0x6c4, 1); }
        m.w32(g + 0x5e0, p.c);
    } else if (m.r32(g + 0x5e0) < p.c) m.w32(g + 0x6c4, 1);   // (more lamps than the last time: lit again; the short list would not say so)
    m.w32(0x65c394, shortList);
    m.esp = shortList - 16;
    h_gh_512010(m);
    m.esp = esp + 4;
    m.w32(0x65c394, list);
    m.w32(g + 0x5e8, p.b); m.w32(g + 0x5d0, p.b); m.w32(g + 0x5d4, p.c); m.w32(g + 0x5e0, p.c);
}
void groupPrepare(M& m) {
#ifndef X86_WLOG
    static const bool on = !std::getenv("SLRR_EVERY_FRAME") && !(std::getenv("SLRR_GROUP_CACHE") && std::atoi(std::getenv("SLRR_GROUP_CACHE")) == 0);
    static const bool log = std::getenv("SLRR_COLLECT_STATS") != nullptr;
    const uint32_t g = m.r32(m.ecx), n1 = m.r32(g + 4), n2 = m.r32(g + 0x1e8), n3 = m.r32(g + 0x3cc);
    if (!on) { h_gh_512010(m); return; }
    const uint64_t suns = lightState(m);
    if (n1 > 1 || n2 > 1 || n3 > 1 || n1 + n2 + n3 != 1) { Picked p; groupRun(m, g, p); return; }
    const uint32_t o = m.r32(m.r32(g + (n1 ? 0 : n2 ? 0x1e4 : 0x3c8)));
    Group& e = gGroup[((g >> 3) * 2654435761u) >> 18];
    uint32_t vol[12], out[20];
    groupVol(m, o, vol);
    // (a group with +0x6D4 goes into the list at 0x65C3D0 every frame: done here while it has room)
    const uint32_t listed = m.r32(g + 0x6d4), at = m.r32(0x65c3d4);
    const bool clean = !(m.r32(g + 0x6c4) | m.r32(g + 0x6c8) | m.r32(g + 0x6d0)) && !(listed && at == m.r32(0x65c3d8));
    if (clean && e.g == g && e.o == o && !std::memcmp(e.vol, vol, sizeof vol)) {
        groupOut(m, g, out);
        bool same = !std::memcmp(e.out, out, sizeof out) && e.suns == suns;
        if (same && e.lamps != gLampState) {           // a lamp moved, came or went: does this group see it?
            Picked p; if (gLampCount) pickLamps(m, out[0], out + 1, p);
            same = p.sig == e.picked;
            if (same) e.lamps = gLampState;
        }
        if (same) {
            if (listed) { m.w32(m.r32(0x65c3d0) + 4 * at, m.r32(g + 0x5c8)); m.w32(0x65c3d4, at + 1); }
            ++gGroupSkips; m.esp += 4; return;
        }
    }
    ++gGroupRuns;
    Picked p;
    groupRun(m, g, p);
    if (log && gGroupRuns % 200000 == 0) std::fprintf(stderr, "[groups] %llu left as they were, %llu worked out; %zu lamps\n", (unsigned long long)gGroupSkips, (unsigned long long)gGroupRuns, gLampCount);
    if ((m.r32(g + 0x6c4) | m.r32(g + 0x6c8) | m.r32(g + 0x6d0)) || (n3 && m.r32(0x65c294))) { if (e.g == g) e.g = 0; return; }
    e.g = g; e.o = o;
    std::memcpy(e.vol, vol, sizeof vol);
    groupOut(m, g, e.out);
    e.suns = suns; e.lamps = gLampState; e.picked = p.sig;
#else
    h_gh_512010(m);
#endif
}
} // namespace

void h_groupPrepare(x86::M& m) { x86::nativeEntry(m, 0x512010, groupPrepare, "groupPrepare"); }
void h_lightTouches(x86::M& m) { x86::nativeEntry(m, 0x509110, lightTouches, "lightTouches"); }
void h_occPopVisible(x86::M& m) { x86::nativeEntry(m, 0x518bf0, occPopVisible, "occPopVisible"); }

} // namespace slrr
