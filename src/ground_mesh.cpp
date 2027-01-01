// The ground as triangles in a grid (see ground_mesh.h).
#include "ground_mesh.h"
#include "x86rt.h"
#include "x86host.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace slrr {
namespace ground {
namespace {

bool inHeap(uint32_t a, uint32_t n) { return a >= 0x10000000u && a + n <= x86::space().heapNext; }

// a guest call from inside a host rewrite: the registers and the x87 stack put back after it
struct RegGuard {
    x86::M& m; x86::Flags f; uint32_t r[8]; double st[8]; int top; uint16_t fsw;
    explicit RegGuard(x86::M& mm) : m(mm), f(static_cast<x86::Flags&>(mm)) {
        r[0] = m.eax; r[1] = m.ebx; r[2] = m.ecx; r[3] = m.edx; r[4] = m.esi; r[5] = m.edi; r[6] = m.ebp; r[7] = m.esp;
        std::memcpy(st, m.st, sizeof st); top = m.top; fsw = m.fsw;
    }
    ~RegGuard() {
        static_cast<x86::Flags&>(m) = f;
        m.eax = r[0]; m.ebx = r[1]; m.ecx = r[2]; m.edx = r[3]; m.esi = r[4]; m.edi = r[5]; m.ebp = r[6]; m.esp = r[7];
        std::memcpy(m.st, st, sizeof st); m.top = top; m.fsw = fsw;
    }
};

struct Tri { float v0[3], e1[3], e2[3], n[3]; };
constexpr float kCell = 2.f;
std::mutex gMu;
std::vector<Tri> gTris;
std::unordered_map<int64_t, std::vector<uint32_t>> gGrid;
std::vector<uint32_t> gBig;                    // triangles over too many cells: tested always
float gCentre[3] = {0, 0, 0};
uint64_t gAt = 0; bool gHave = false;
unsigned gMeshes = 0; double gMs = 0;
uint32_t gWorld = 0; uint64_t gWorldAt = 0;

int64_t key(int ix, int iz) { return ((int64_t)ix << 32) ^ (int64_t)(uint32_t)iz; }

void addMesh(x86::M& m, uint32_t p, const float c[3], float radius, std::vector<Tri>& out) {
    const uint32_t verts = m.r32(p + 0x14), n = m.r32(p + 0x18), tris = m.r32(p + 0x1C);
    if (!n || n > 400000u || !inHeap(tris, 0x20u * n) || !inHeap(verts, 12)) return;
    ++gMeshes;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t t = tris + 0x20u * i;
        const uint32_t a = m.r32(t + 4), b = m.r32(t + 8), d = m.r32(t + 0xC);
        if (a > 2000000u || b > 2000000u || d > 2000000u || !inHeap(verts + 12u * std::max(a, std::max(b, d)), 12)) continue;
        float P[3][3];
        const uint32_t ix[3] = {a, b, d};
        for (int k = 0; k < 3; ++k) for (int j = 0; j < 3; ++j) P[k][j] = m.rf(verts + 12u * ix[k] + 4u * (uint32_t)j);
        // near enough (its bounding box within the radius in x and z)
        float lo[3], hi[3];
        for (int j = 0; j < 3; ++j) { lo[j] = std::min(P[0][j], std::min(P[1][j], P[2][j])); hi[j] = std::max(P[0][j], std::max(P[1][j], P[2][j])); }
        if (!std::isfinite(lo[0]) || !std::isfinite(hi[0])) continue;
        if (hi[0] < c[0] - radius || lo[0] > c[0] + radius || hi[2] < c[2] - radius || lo[2] > c[2] + radius) continue;
        if (hi[1] < c[1] - 30.f || lo[1] > c[1] + 30.f) continue;
        Tri T;
        for (int j = 0; j < 3; ++j) { T.v0[j] = P[0][j]; T.e1[j] = P[1][j] - P[0][j]; T.e2[j] = P[2][j] - P[0][j]; }
        T.n[0] = T.e1[1] * T.e2[2] - T.e1[2] * T.e2[1];
        T.n[1] = T.e1[2] * T.e2[0] - T.e1[0] * T.e2[2];
        T.n[2] = T.e1[0] * T.e2[1] - T.e1[1] * T.e2[0];
        const float l = std::sqrt(T.n[0] * T.n[0] + T.n[1] * T.n[1] + T.n[2] * T.n[2]);
        if (!(l > 1e-8f)) continue;
        for (float& v : T.n) v /= l;
        out.push_back(T);
    }
}

// the scene's nodes as the engine's ray walks them (0x49E710): types 1 (a mesh: its payload's
// triangles) and 2 (a physics body); children from +0x20, the next sibling at +4 while its +4 is set;
// +0x54 & 0x40 a subtree left out; bounds at +0x80 (0 a sphere: centre +0x84, radius +0x90)
void walk(x86::M& m, uint32_t node, const float c[3], float radius, std::vector<Tri>& out, int depth, int& visited) {
    if (depth > 40 || ++visited > 200000 || !inHeap(node, 0xA0)) return;
    const uint32_t type = m.r32(node + 0x4C);
    if (type == 1u) {
        // its payload without asking the resource manager (ResHandle_getPayload 0x419860 may load or
        // touch the resource, which races the engine's unloader: a crash in 0x538xxx): the node
        // classes' payload getter (vtbl+0xC) is "lea eax, [ecx + X]; ret 4", so the payload is node + X
        const uint32_t vt = m.r32(node), fn = vt >= 0x5e7000u && vt < 0x620000u ? m.r32(vt + 0xC) : 0u;
        uint32_t p = 0;
        if (fn >= 0x401000u && fn < 0x5e7000u && m.r8(fn) == 0x8Du && m.r8(fn + 1) == 0x81u && m.r8(fn + 6) == 0xC2u)
            p = node + m.r32(fn + 2);
        if (inHeap(p, 0x20)) addMesh(m, p, c, radius, out);
    } else if (type != 2u && depth > 0) return;
    if (m.r32(node + 0x54) & 0x40u) return;
    uint32_t ch = m.r32(node + 0x20);
    for (int i = 0; i < 100000 && inHeap(ch, 0xA0); ++i) {
        const uint32_t nx = m.r32(ch + 4);
        const uint32_t ty = m.r32(ch + 0x4C);
        bool inReach = true;
        if (m.r32(ch + 0x80) == 0u) {
            const float dx = m.rf(ch + 0x84) - c[0], dz = m.rf(ch + 0x8C) - c[2], r = m.rf(ch + 0x90);
            if (std::isfinite(r) && r > 0.f && r < 1e6f && dx * dx + dz * dz > (radius + r) * (radius + r)) inReach = false;
        }
        if (ty >= 1u && ty <= 2u && inReach) walk(m, ch, c, radius, out, depth + 1, visited);
        if (!inHeap(nx, 0x10) || m.r32(nx + 4) == 0u) break;
        ch = nx;
    }
}

}  // namespace

uint32_t worldNode(x86::M& m) {
    RegGuard g(m);
    const uint32_t gfx = m.r32(0x6187b0u);
    if (!gfx) return 0;
    const uint32_t vp = x86::call(m, 0x4fdc40u, gfx, {0u});
    if (!vp) return 0;
    const uint32_t cam = x86::call(m, 0x4fdc80u, gfx, {vp});
    if (!cam) return 0;
    uint32_t n = m.r32(cam + 0x658u + 0xCu);
    if (!inHeap(n, 0xA0)) return 0;
    for (int i = 0; i < 32; ++i) {
        const uint32_t up = m.r32(n + 0x14);
        if (!inHeap(up, 0xA0) || up == n) break;
        const uint32_t ty = m.r32(up + 0x4C);
        if (ty < 1u || ty > 2u) break;
        n = up;
    }
    return n;
}

bool refresh(x86::M& m, const float c[3], float radius, uint64_t step, uint64_t maxAge) {
    {
        std::lock_guard<std::mutex> lk(gMu);
        const float dx = c[0] - gCentre[0], dz = c[2] - gCentre[2];
        if (gHave && step - gAt < maxAge && dx * dx + dz * dz < radius * radius / 9.f) return !gTris.empty();
    }
    if (!gWorld || step - gWorldAt > 20000) { gWorld = worldNode(m); gWorldAt = step; }
    if (!gWorld) return false;
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<Tri> tris;
    gMeshes = 0;
    int visited = 0;
    walk(m, gWorld, c, radius, tris, 0, visited);
    std::unordered_map<int64_t, std::vector<uint32_t>> grid;
    std::vector<uint32_t> big;
    for (uint32_t i = 0; i < (uint32_t)tris.size(); ++i) {
        const Tri& T = tris[i];
        float lo[2] = {T.v0[0], T.v0[2]}, hi[2] = {T.v0[0], T.v0[2]};
        for (const float* e : {T.e1, T.e2}) { lo[0] = std::min(lo[0], T.v0[0] + e[0]); hi[0] = std::max(hi[0], T.v0[0] + e[0]); lo[1] = std::min(lo[1], T.v0[2] + e[2]); hi[1] = std::max(hi[1], T.v0[2] + e[2]); }
        const int x0 = (int)std::floor(lo[0] / kCell), x1 = (int)std::floor(hi[0] / kCell), z0 = (int)std::floor(lo[1] / kCell), z1 = (int)std::floor(hi[1] / kCell);
        if ((int64_t)(x1 - x0 + 1) * (z1 - z0 + 1) > 256) { big.push_back(i); continue; }
        for (int x = x0; x <= x1; ++x) for (int z = z0; z <= z1; ++z) grid[key(x, z)].push_back(i);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::lock_guard<std::mutex> lk(gMu);
    gTris.swap(tris); gGrid.swap(grid); gBig.swap(big);
    std::memcpy(gCentre, c, 12); gAt = step; gHave = true; gMs = ms;
    return !gTris.empty();
}

bool ray(const float a[3], const float d[3], float len, float& tOut, float nOut[3]) {
    std::lock_guard<std::mutex> lk(gMu);
    if (gTris.empty()) return false;
    float best = len; int bi = -1;
    auto test = [&](uint32_t i) {
        const Tri& T = gTris[i];
        // Moller-Trumbore, both faces
        const float p[3] = {d[1] * T.e2[2] - d[2] * T.e2[1], d[2] * T.e2[0] - d[0] * T.e2[2], d[0] * T.e2[1] - d[1] * T.e2[0]};
        const float det = T.e1[0] * p[0] + T.e1[1] * p[1] + T.e1[2] * p[2];
        if (std::fabs(det) < 1e-10f) return;
        const float inv = 1.f / det;
        const float s[3] = {a[0] - T.v0[0], a[1] - T.v0[1], a[2] - T.v0[2]};
        const float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * inv;
        if (u < 0.f || u > 1.f) return;
        const float q[3] = {s[1] * T.e1[2] - s[2] * T.e1[1], s[2] * T.e1[0] - s[0] * T.e1[2], s[0] * T.e1[1] - s[1] * T.e1[0]};
        const float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * inv;
        if (v < 0.f || u + v > 1.f) return;
        const float t = (T.e2[0] * q[0] + T.e2[1] * q[1] + T.e2[2] * q[2]) * inv;
        if (t >= 0.f && t < best) { best = t; bi = (int)i; }
    };
    const float b[3] = {a[0] + d[0] * len, a[1] + d[1] * len, a[2] + d[2] * len};
    const int x0 = (int)std::floor(std::min(a[0], b[0]) / kCell), x1 = (int)std::floor(std::max(a[0], b[0]) / kCell);
    const int z0 = (int)std::floor(std::min(a[2], b[2]) / kCell), z1 = (int)std::floor(std::max(a[2], b[2]) / kCell);
    static thread_local std::vector<uint32_t> seen;
    seen.clear();
    for (int x = x0; x <= x1; ++x) for (int z = z0; z <= z1; ++z) {
        auto it = gGrid.find(key(x, z));
        if (it == gGrid.end()) continue;
        for (uint32_t i : it->second) {
            if ((x1 > x0 || z1 > z0) && std::find(seen.begin(), seen.end(), i) != seen.end()) continue;
            if (x1 > x0 || z1 > z0) seen.push_back(i);
            test(i);
        }
    }
    for (uint32_t i : gBig) test(i);
    if (bi < 0) return false;
    tOut = best;
    const Tri& T = gTris[(size_t)bi];
    const float s = (T.n[0] * d[0] + T.n[1] * d[1] + T.n[2] * d[2]) > 0.f ? -1.f : 1.f;
    for (int j = 0; j < 3; ++j) nOut[j] = s * T.n[j];
    return true;
}

void stats(unsigned& tris, unsigned& meshes, double& ms) {
    std::lock_guard<std::mutex> lk(gMu);
    tris = (unsigned)gTris.size(); meshes = gMeshes; ms = gMs;
}

}  // namespace ground
}  // namespace slrr
