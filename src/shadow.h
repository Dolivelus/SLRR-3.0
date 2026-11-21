// Sun shadows for the software city pass.
//
// The engine's own shadow modes are a blot under each car (Config.shadows 1,
// "folt") and projected ones; the host had only the blot, and only in the
// garage scenes. This is the projected kind, done the way a rasteriser with a
// depth buffer can afford:
//
//   1. the occluders are drawn depth-only, straight down the sun's direction,
//      into two orthographic maps - a big one of the placed objects (houses,
//      trees, fences, lamp posts) that is rebuilt in the background as the
//      camera moves, and a small one of the cars and people that is redrawn
//      every frame;
//   2. after the frame is drawn, every pixel's world position is recovered
//      from its 1/w, looked up in both maps, and darkened where something
//      stands between it and the sun.
//
// The terrain casts nothing (it is the receiver), and nothing is done at
// night, when there is no sun to cast with.
#pragma once
#include "raster.h"
#include "scene.h"
#include <cmath>
#include <future>
#include <thread>
#include <vector>

namespace slrr {

struct SunShadow {
    struct Map {
        int   n = 0;
        float R = 0.f;                 // half the side, metres
        float c[3] = {0, 0, 0};        // world centre
        std::vector<float> d;          // distance along the light; small = nearer the sun
        bool  valid = false;
    };
    float L[3] = {0, -1, 0}, X[3] = {1, 0, 0}, Z[3] = {0, 0, 1};
    Map stat, dyn;
    std::future<Map> pending;
    bool building = false;
    size_t statTris = 0;

    void setLight(const float dir[3]) {
        const float l = std::sqrt(dir[0]*dir[0] + dir[1]*dir[1] + dir[2]*dir[2]);
        for (int k = 0; k < 3; k++) L[k] = l > 1e-6f ? dir[k] / l : (k == 1 ? -1.f : 0.f);
        // Two axes across the light: X level with the ground, Z the rest.
        float x[3] = {L[2], 0.f, -L[0]};
        float xl = std::sqrt(x[0]*x[0] + x[2]*x[2]);
        if (xl < 1e-4f) { x[0] = 1; x[2] = 0; xl = 1; }
        for (int k = 0; k < 3; k++) X[k] = x[k] / xl;
        Z[0] = L[1]*X[2] - L[2]*X[1];
        Z[1] = L[2]*X[0] - L[0]*X[2];
        Z[2] = L[0]*X[1] - L[1]*X[0];
    }

    static void init(Map& m, int n, float R, const float c[3]) {
        m.n = n; m.R = R;
        for (int k = 0; k < 3; k++) m.c[k] = c[k];
        m.d.assign((size_t)n * n, 1e30f);
        m.valid = true;
    }

    // One triangle, depth only. `tex` non-null: an alpha cutout, sampled.
    static void tri(Map& m, const float u[3], const float v[3], const float d[3],
                    const Image* tex, const float (*uv)[2]) {
        const float minU = std::min(u[0], std::min(u[1], u[2]));
        const float maxU = std::max(u[0], std::max(u[1], u[2]));
        const float minV = std::min(v[0], std::min(v[1], v[2]));
        const float maxV = std::max(v[0], std::max(v[1], v[2]));
        if (maxU < 0.f || maxV < 0.f || minU >= (float)m.n || minV >= (float)m.n) return;
        int x0 = std::max(0, (int)std::floor(minU)), x1 = std::min(m.n - 1, (int)std::floor(maxU));
        int y0 = std::max(0, (int)std::floor(minV)), y1 = std::min(m.n - 1, (int)std::floor(maxV));
        const float area = (u[1]-u[0])*(v[2]-v[0]) - (u[2]-u[0])*(v[1]-v[0]);
        if (std::fabs(area) < 1e-6f || (x1 - x0 < 1 && y1 - y0 < 1)) {
            // Thinner than a texel (a railing, a lamp post seen end on):
            // one texel at its middle, so it still casts something.
            if (tex) return;
            const int cx = (int)((u[0]+u[1]+u[2]) / 3.f), cy = (int)((v[0]+v[1]+v[2]) / 3.f);
            if (cx < 0 || cy < 0 || cx >= m.n || cy >= m.n) return;
            float& t = m.d[(size_t)cy * m.n + cx];
            t = std::min(t, std::min(d[0], std::min(d[1], d[2])));
            return;
        }
        const float ia = 1.f / area;
        for (int y = y0; y <= y1; y++) {
            const float py = y + 0.5f;
            for (int x = x0; x <= x1; x++) {
                const float px = x + 0.5f;
                const float w0 = ((u[1]-px)*(v[2]-py) - (u[2]-px)*(v[1]-py)) * ia;
                const float w1 = ((u[2]-px)*(v[0]-py) - (u[0]-px)*(v[2]-py)) * ia;
                const float w2 = 1.f - w0 - w1;
                if (w0 < -0.02f || w1 < -0.02f || w2 < -0.02f) continue;
                if (tex) {
                    float tu = w0*uv[0][0] + w1*uv[1][0] + w2*uv[2][0];
                    float tv = w0*uv[0][1] + w1*uv[1][1] + w2*uv[2][1];
                    tu -= std::floor(tu); tv -= std::floor(tv);
                    const int ix = std::min((int)tex->width - 1, (int)(tu * tex->width));
                    const int iy = std::min((int)tex->height - 1, (int)(tv * tex->height));
                    if (tex->rgba[((size_t)iy * tex->width + ix) * 4 + 3] < 128) continue;
                }
                const float dep = w0*d[0] + w1*d[1] + w2*d[2];
                float& t = m.d[(size_t)y * m.n + x];
                if (dep < t) t = dep;
            }
        }
    }

    // Triangles [first, first+count) of a batch (count in triangles).
    size_t add(Map& m, const SceneBatch& b, size_t first, size_t count) const {
        if (b.blend) return 0;
        const Image* tex = (b.alphaTest && b.tex && !b.tex->rgba.empty()) ? b.tex : nullptr;
        const float s = (float)m.n * 0.5f / m.R;
        size_t done = 0;
        for (size_t t = first; t < first + count && t * 3 + 2 < b.idx.size(); t++) {
            float u[3], v[3], d[3], uv[3][2];
            bool ok = true;
            for (int k = 0; k < 3; k++) {
                const uint32_t ix = b.idx[t * 3 + k];
                if (ix >= b.verts.size()) { ok = false; break; }
                const RVertex& rv = b.verts[ix];
                const float q[3] = {rv.pos[0] - m.c[0], rv.pos[1] - m.c[1], rv.pos[2] - m.c[2]};
                u[k] = (q[0]*X[0] + q[1]*X[1] + q[2]*X[2]) * s + m.n * 0.5f;
                v[k] = (q[0]*Z[0] + q[1]*Z[1] + q[2]*Z[2]) * s + m.n * 0.5f;
                d[k] = q[0]*L[0] + q[1]*L[1] + q[2]*L[2];
                uv[k][0] = rv.uv[0]; uv[k][1] = rv.uv[1];
            }
            if (!ok) continue;
            tri(m, u, v, d, tex, uv);
            done++;
        }
        return done;
    }

    // The placed objects round a point. Runs on its own thread: the static
    // batches do not change once the city is built.
    Map buildStatic(const std::vector<SceneBatch>* batches, const float c[3], int n, float R) const {
        Map m;
        init(m, n, R, c);
        for (const SceneBatch& b : *batches) {
            if (b.objects.empty() || b.blend) continue;
            for (const SceneBatch::ObjRange& o : b.objects) {
                const float dx = o.c[0] - c[0], dz = o.c[2] - c[2];
                const float lim = R * 1.2f + o.r;
                if (dx*dx + dz*dz > lim * lim) continue;
                // Something the size of the district is ground, not an object.
                if (o.r > 400.f) continue;
                add(m, b, o.first, o.count);
            }
        }
        return m;
    }

    void update(const std::vector<SceneBatch>& batches, const float eye[3]) {
        if (building && pending.valid()
            && pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            stat = pending.get();
            building = false;
        }
        const float dx = eye[0] - stat.c[0], dz = eye[2] - stat.c[2];
        if (!building && (!stat.valid || dx*dx + dz*dz > 45.f * 45.f)) {
            building = true;
            // The light's frame, by value: the worker owns its copy.
            struct Axes { float L[3], X[3], Z[3]; } ax;
            for (int k = 0; k < 3; k++) { ax.L[k] = L[k]; ax.X[k] = X[k]; ax.Z[k] = Z[k]; }
            const std::vector<SceneBatch>* bp = &batches;
            const float cx = eye[0], cy = eye[1], cz = eye[2];
            pending = std::async(std::launch::async, [ax, bp, cx, cy, cz] {
                SunShadow w;
                for (int k = 0; k < 3; k++) { w.L[k] = ax.L[k]; w.X[k] = ax.X[k]; w.Z[k] = ax.Z[k]; }
                const float c[3] = {cx, cy, cz};
                return w.buildStatic(bp, c, 3072, 125.f);
            });
        }
    }
    void finish() { if (building && pending.valid()) { pending.wait(); stat = pending.get(); building = false; } }

    // 0 lit .. 1 shadowed, 2x2 filtered.
    static float lookup(const Map& m, const float X[3], const float Z[3], const float L[3],
                        const float p[3], float bias) {
        const float q[3] = {p[0] - m.c[0], p[1] - m.c[1], p[2] - m.c[2]};
        const float s = (float)m.n * 0.5f / m.R;
        const float u = (q[0]*X[0] + q[1]*X[1] + q[2]*X[2]) * s + m.n * 0.5f - 0.5f;
        const float v = (q[0]*Z[0] + q[1]*Z[1] + q[2]*Z[2]) * s + m.n * 0.5f - 0.5f;
        if (u < 0.f || v < 0.f || u >= (float)(m.n - 1) || v >= (float)(m.n - 1)) return 0.f;
        const float d = q[0]*L[0] + q[1]*L[1] + q[2]*L[2] - bias;
        const int ix = (int)u, iy = (int)v;
        const float fx = u - ix, fy = v - iy;
        const float* r0 = &m.d[(size_t)iy * m.n + ix];
        const float* r1 = r0 + m.n;
        const float a = r0[0] < d ? 1.f : 0.f, b = r0[1] < d ? 1.f : 0.f;
        const float c = r1[0] < d ? 1.f : 0.f, e = r1[1] < d ? 1.f : 0.f;
        return (a * (1.f - fx) + b * fx) * (1.f - fy) + (c * (1.f - fx) + e * fx) * fy;
    }

    // Darken the finished frame. `inv` is the inverse of the frame's
    // view-projection; `wRow` its fourth row.
    void apply(Framebuffer& fb, const Mat4& mvp, const Mat4& inv, const float eye[3],
               float strength, int threads) const {
        if (!stat.valid && !dyn.valid) return;
        // Three points on the plane ndc z = 0.5: the plane is one view depth,
        // and positions on it are affine in ndc x, y.
        auto unproject = [&](float x, float y, float out[3]) {
            const float in[4] = {x, y, 0.5f, 1.f};
            float o[4];
            for (int r = 0; r < 4; r++)
                o[r] = inv.m[r*4]*in[0] + inv.m[r*4+1]*in[1] + inv.m[r*4+2]*in[2] + inv.m[r*4+3]*in[3];
            for (int k = 0; k < 3; k++) out[k] = o[k] / o[3];
        };
        float p00[3], p10[3], p01[3];
        unproject(-1.f, 1.f, p00);        // top left
        unproject( 1.f, 1.f, p10);
        unproject(-1.f, -1.f, p01);
        const float w1 = mvp.m[12]*p00[0] + mvp.m[13]*p00[1] + mvp.m[14]*p00[2] + mvp.m[15];
        if (std::fabs(w1) < 1e-6f) return;
        float dxp[3], dyp[3], o[3];
        for (int k = 0; k < 3; k++) {
            dxp[k] = (p10[k] - p00[k]) / (float)fb.w / w1;
            dyp[k] = (p01[k] - p00[k]) / (float)fb.h / w1;
            o[k] = (p00[k] - eye[k]) / w1;
        }
        const float kFar = 75.f, kFade = 55.f;
        auto rows = [&](int y0, int y1) {
            for (int y = y0; y < y1; y++) {
                const float* dp = &fb.depth[(size_t)y * fb.w];
                uint8_t* cp = &fb.colour[(size_t)y * fb.w * 4];
                for (int x = 0; x < fb.w; x++) {
                    const float iw = dp[x];
                    if (iw <= 1.f / kFar) continue;
                    const float w = 1.f / iw;
                    float p[3];
                    for (int k = 0; k < 3; k++)
                        p[k] = eye[k] + (o[k] + dxp[k] * (x + 0.5f) + dyp[k] * (y + 0.5f)) * w;
                    float s = 0.f;
                    if (dyn.valid) s = lookup(dyn, X, Z, L, p, 0.10f);
                    if (s < 1.f && stat.valid) s = std::max(s, lookup(stat, X, Z, L, p, 0.50f));
                    if (s <= 0.f) continue;
                    const float fade = w > kFade ? (kFar - w) / (kFar - kFade) : 1.f;
                    const int k256 = (int)(256.f * (1.f - s * strength * fade));
                    uint8_t* c = cp + x * 4;
                    c[0] = (uint8_t)((c[0] * k256) >> 8);
                    c[1] = (uint8_t)((c[1] * k256) >> 8);
                    c[2] = (uint8_t)((c[2] * k256) >> 8);
                }
            }
        };
        if (threads <= 1) { rows(0, fb.h); return; }
        std::vector<std::thread> pool;
        for (int t = 0; t < threads; t++)
            pool.emplace_back(rows, fb.h * t / threads, fb.h * (t + 1) / threads);
        for (std::thread& t : pool) t.join();
    }
};

// A general 4x4 inverse (row-major). False when singular.
inline bool invertMat4(const Mat4& a, Mat4& out) {
    const float* m = a.m;
    float inv[16];
    inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
    inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
    inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
    inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
    inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
    inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
    inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
    inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];
    const float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (std::fabs(det) < 1e-20f) return false;
    for (int i = 0; i < 16; i++) out.m[i] = inv[i] / det;
    return true;
}

}  // namespace slrr
