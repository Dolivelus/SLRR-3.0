#include "raster.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <functional>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace slrr {

Mat4 operator*(const Mat4& a, const Mat4& b) {
    Mat4 r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a.m[i * 4 + k] * b.m[k * 4 + j];
            r.m[i * 4 + j] = s;
        }
    return r;
}

Mat4 perspective(float fovYdeg, float aspect, float zNear, float zFar) {
    const float f = 1.0f / std::tan(fovYdeg * 3.14159265358979f / 360.0f);
    Mat4 r;
    std::memset(r.m, 0, sizeof r.m);
    r.m[0] = f / aspect;
    r.m[5] = f;
    r.m[10] = (zFar + zNear) / (zNear - zFar);
    r.m[11] = (2 * zFar * zNear) / (zNear - zFar);
    r.m[14] = -1.0f;
    return r;
}

namespace {
void sub3(const float a[3], const float b[3], float o[3]) {
    for (int i = 0; i < 3; i++) o[i] = a[i] - b[i];
}
void cross3(const float a[3], const float b[3], float o[3]) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
float dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
void norm3(float v[3]) {
    const float l = std::sqrt(dot3(v, v));
    if (l > 1e-20f) { v[0] /= l; v[1] /= l; v[2] /= l; }
}
} // namespace

Mat4 lookAt(const float eye[3], const float at[3], const float up[3]) {
    float f[3], s[3], u[3];
    sub3(at, eye, f);
    norm3(f);
    cross3(f, up, s);
    norm3(s);
    cross3(s, f, u);
    Mat4 r;
    r.m[0] = s[0];  r.m[1] = s[1];  r.m[2] = s[2];  r.m[3] = -dot3(s, eye);
    r.m[4] = u[0];  r.m[5] = u[1];  r.m[6] = u[2];  r.m[7] = -dot3(u, eye);
    r.m[8] = -f[0]; r.m[9] = -f[1]; r.m[10] = -f[2]; r.m[11] = dot3(f, eye);
    r.m[12] = 0;    r.m[13] = 0;    r.m[14] = 0;     r.m[15] = 1;
    return r;
}

void Framebuffer::resize(int width, int height) {
    w = width;
    h = height;
    colour.assign((size_t)w * h * 4, 0);
    depth.assign((size_t)w * h, 0.0f);      // 1/w; 0 is infinitely far
}

void Framebuffer::clear(uint8_t r, uint8_t g, uint8_t b) {
    for (size_t i = 0; i < (size_t)w * h; i++) {
        colour[i * 4 + 0] = r;
        colour[i * 4 + 1] = g;
        colour[i * 4 + 2] = b;
        colour[i * 4 + 3] = 255;
    }
    std::fill(depth.begin(), depth.end(), 0.0f);
}

Image Framebuffer::toImage() const {
    Image img;
    img.width = (uint32_t)w;
    img.height = (uint32_t)h;
    img.rgba = colour;
    return img;
}

namespace {

// A vertex after transform, carrying clip-space position and the attributes
// that get interpolated.
struct Clip {
    float p[4];                 // clip space
    float uv[2];
    float uv2[2];
    float col[4];               // 0..1
    float lw;                   // layer-2 weight: the raw vertex colour
    float shade;
    float lamp[3];              // additive point-light contribution
    float wp[3];                // world position, for per-pixel spots
    float wn[3];                // world normal
};

Clip lerpClip(const Clip& a, const Clip& b, float t) {
    Clip r;
    for (int i = 0; i < 4; i++) r.p[i] = a.p[i] + (b.p[i] - a.p[i]) * t;
    for (int i = 0; i < 2; i++) r.uv[i] = a.uv[i] + (b.uv[i] - a.uv[i]) * t;
    for (int i = 0; i < 2; i++) r.uv2[i] = a.uv2[i] + (b.uv2[i] - a.uv2[i]) * t;
    for (int i = 0; i < 4; i++) r.col[i] = a.col[i] + (b.col[i] - a.col[i]) * t;
    r.lw = a.lw + (b.lw - a.lw) * t;
    r.shade = a.shade + (b.shade - a.shade) * t;
    for (int i = 0; i < 3; i++) r.lamp[i] = a.lamp[i] + (b.lamp[i] - a.lamp[i]) * t;
    for (int i = 0; i < 3; i++) r.wp[i] = a.wp[i] + (b.wp[i] - a.wp[i]) * t;
    for (int i = 0; i < 3; i++) r.wn[i] = a.wn[i] + (b.wn[i] - a.wn[i]) * t;
    return r;
}

// Clipping. The near plane is the one a depth-buffered rasteriser cannot
// skip: without it a vertex behind the eye divides by a negative w and the
// triangle is projected inside out. But near alone is not enough. A large
// triangle that passes under the camera (a lawn, a road slab) is cut where
// w is almost nothing, and the cut vertices then project millions of pixels
// off the screen; the edge functions and every interpolated attribute lose
// their precision in single floats, and the triangle comes out as smeared
// bands with strips of whatever is behind it showing through. So the sides
// are clipped as well, to a guard band a few screens wide, which keeps every
// projected coordinate small.
constexpr int kMaxClip = 10;
int clipPoly(const Clip in[3], Clip out[kMaxClip]) {
    constexpr float kW = 0.02f, kG = 6.0f;
    auto dist = [&](const Clip& c, int plane) {
        switch (plane) {
            case 0:  return c.p[3] - kW;
            case 1:  return kG * c.p[3] - c.p[0];
            case 2:  return kG * c.p[3] + c.p[0];
            case 3:  return kG * c.p[3] - c.p[1];
            default: return kG * c.p[3] + c.p[1];
        }
    };
    bool allIn = true;
    for (int i = 0; i < 3 && allIn; i++)
        for (int pl = 0; pl < 5; pl++)
            if (dist(in[i], pl) < 0.f) { allIn = false; break; }
    if (allIn) { out[0] = in[0]; out[1] = in[1]; out[2] = in[2]; return 3; }
    Clip a[kMaxClip], b[kMaxClip];
    int n = 3;
    for (int i = 0; i < 3; i++) a[i] = in[i];
    for (int pl = 0; pl < 5 && n >= 3; pl++) {
        int m = 0;
        for (int i = 0; i < n; i++) {
            const Clip& cur = a[i];
            const Clip& nxt = a[(i + 1) % n];
            const float dc = dist(cur, pl), dn = dist(nxt, pl);
            if (dc >= 0.f && m < kMaxClip) b[m++] = cur;
            if ((dc >= 0.f) != (dn >= 0.f) && m < kMaxClip)
                b[m++] = lerpClip(cur, nxt, dc / (dc - dn));
        }
        n = m;
        for (int i = 0; i < n; i++) a[i] = b[i];
    }
    if (n < 3) return 0;
    for (int i = 0; i < n; i++) out[i] = a[i];
    return n;
}

inline void texelAt(const Image& t, int x, int y, float out[4]) {
    x %= (int)t.width;  if (x < 0) x += (int)t.width;
    y %= (int)t.height; if (y < 0) y += (int)t.height;
    const uint8_t* p = &t.rgba[((size_t)y * t.width + x) * 4];
    out[0] = p[0] / 255.0f; out[1] = p[1] / 255.0f;
    out[2] = p[2] / 255.0f; out[3] = p[3] / 255.0f;
}

// Repeat wrap, BILINEAR. Minification is already handled by the mip chain and
// the per-triangle LOD, so what is left for the filter is magnification - and
// there the nearest sample shows: the skydome stretches a 1024-square
// starfield across the whole view, and every star came out a hard block
// several pixels across instead of a point.
inline void sampleTex(const Image& t, float u, float v, float out[4]) {
    const float fx = u * (float)t.width - 0.5f;
    const float fy = v * (float)t.height - 0.5f;
    const int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
    const float ax = fx - (float)x0, ay = fy - (float)y0;
    float c00[4], c10[4], c01[4], c11[4];
    texelAt(t, x0,     y0,     c00);
    texelAt(t, x0 + 1, y0,     c10);
    texelAt(t, x0,     y0 + 1, c01);
    texelAt(t, x0 + 1, y0 + 1, c11);
    for (int k = 0; k < 4; k++) {
        const float top = c00[k] + (c10[k] - c00[k]) * ax;
        const float bot = c01[k] + (c11[k] - c01[k]) * ax;
        out[k] = top + (bot - top) * ay;
    }
}

} // namespace

// How much one spot gives a surface at `wp` facing `wn`. The beam-texture
// form (attV/attH) is per-pixel only and is not folded in here.
static float spotFactor(const PointLight& pl, const float wp[3],
                        const float wn[3]) {
    const float L[3] = { wp[0] - pl.pos[0], wp[1] - pl.pos[1],
                         wp[2] - pl.pos[2] };
    const float z = dot3(L, pl.dir);
    if (z <= 0.05f) return 0.f;
    const float d2 = L[0]*L[0] + L[1]*L[1] + L[2]*L[2];
    if (d2 > pl.range * pl.range) return 0.f;
    const float d = std::sqrt(d2);
    const float den = pl.atten[0] + pl.atten[1] * d + pl.atten[2] * d2;
    if (den <= 0.f) return 0.f;
    float f = pl.strength / den;
    const float inv = 1.0f / d;
    const float toL[3] = { -L[0]*inv, -L[1]*inv, -L[2]*inv };
    f *= std::max(0.0f, dot3(wn, toL));
    if (f <= 0.f) return 0.f;
    const float ca = -(toL[0]*pl.dir[0] + toL[1]*pl.dir[1] + toL[2]*pl.dir[2]);
    if (ca <= pl.cosOuter) return 0.f;
    if (ca < pl.cosInner) {
        const float dd = pl.cosInner - pl.cosOuter;
        f *= dd > 1e-6f ? (ca - pl.cosOuter) / dd : 1.f;
    }
    return f;
}

// One triangle that has survived setup: transformed, lit at its corners,
// clipped against the near plane, projected, and with its mip level chosen.
//
// Splitting drawTriangles here is what lets a frame use more than one core.
// The two halves cost about the same and parallelise differently: setup is
// per triangle and touches nothing shared, so it splits by triangle; the
// fill writes colour and depth, so it splits by horizontal band and each
// band keeps the original submission order, which is what blending needs.
struct ReadyTri {
    Clip  v[3];
    float sx[3], sy[3], sw[3];
    float inv = 0.f;                 // 1 / signed area
    int   minx = 0, maxx = 0, miny = 0, maxy = 0;
    const Image* tex  = nullptr;
    const Image* tex2 = nullptr;
    const Image* texI = nullptr;
    const Material* mat   = nullptr;
    const Light*    light = nullptr;
    // Which of the light's spots can reach this triangle at all. Spots are
    // evaluated PER PIXEL - a headlight pool falls across road triangles far
    // too big for per-vertex - and with four of them on two cars that was a
    // fifth of the frame, most of it spent on surfaces nowhere near a beam.
    // One cone test per triangle at setup replaces thousands per pixel.
    uint32_t spotMask = 0;
};


// A persistent set of worker threads.
//
// Both stages of a frame used to start their threads from scratch and join
// them again - 2 x N spawns per frame. At two cores that is noise. At
// twenty-eight it cost about 3 ms a frame and made 28 threads SLOWER than 8,
// which is a strange thing for a renderer to be. The threads now live across
// frames and are handed work instead.
//
// run(n, fn) calls fn(0) .. fn(n-1), one per worker, with the calling thread
// taking one of them, and returns once all have finished. Each fn pulls its
// own work from an atomic counter, which is what both stage workers already
// did.
class WorkerPool {
public:
    ~WorkerPool() {
        {
            std::unique_lock<std::mutex> lk(m_);
            quit_ = true;
            gen_++;
        }
        cvStart_.notify_all();
        for (std::thread& t : th_) if (t.joinable()) t.join();
    }

    void run(int n, const std::function<void(int)>& fn) {
        if (n <= 1) { fn(0); return; }
        ensure(n - 1);                      // the caller is worker 0
        {
            std::unique_lock<std::mutex> lk(m_);
            job_ = &fn;
            jobN_ = n;
            next_.store(1, std::memory_order_relaxed);
            active_ = (int)th_.size();
            gen_++;
        }
        cvStart_.notify_all();

        fn(0);
        for (;;) {
            const int i = next_.fetch_add(1, std::memory_order_relaxed);
            if (i >= n) break;
            fn(i);
        }

        std::unique_lock<std::mutex> lk(m_);
        cvDone_.wait(lk, [&] { return active_ == 0; });
        job_ = nullptr;
    }

private:
    void ensure(int want) {
        if ((int)th_.size() >= want) return;
        for (int i = (int)th_.size(); i < want; i++)
            th_.emplace_back([this] { worker(); });
    }

    void worker() {
        uint64_t seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(m_);
                cvStart_.wait(lk, [&] { return quit_ || gen_ != seen; });
                if (quit_) return;
                seen = gen_;
            }
            const std::function<void(int)>* f = job_;
            const int n = jobN_;
            if (f) {
                for (;;) {
                    const int i = next_.fetch_add(1, std::memory_order_relaxed);
                    if (i >= n) break;
                    (*f)(i);
                }
            }
            {
                std::unique_lock<std::mutex> lk(m_);
                if (--active_ <= 0) { active_ = 0; cvDone_.notify_one(); }
            }
        }
    }

    std::vector<std::thread> th_;
    std::mutex m_;
    std::condition_variable cvStart_, cvDone_;
    const std::function<void(int)>* job_ = nullptr;
    int jobN_ = 0;
    std::atomic<int> next_{0};
    int active_ = 0;
    uint64_t gen_ = 0;
    bool quit_ = false;
};

static WorkerPool& pool() { static WorkerPool p; return p; }

// Stage one. Appends every triangle of one batch that is worth filling.
static void setupBatch(const Framebuffer& fb, const Mat4& mvp,
                       const RVertex* verts, size_t vertexCount,
                       const uint32_t* indices, size_t indexCount,
                       const Material& mat, const Light& light,
                       std::vector<ReadyTri>& out, RasterStats* stats) {
    if (fb.w <= 0 || fb.h <= 0) return;
    float ldir[3] = {-light.dir[0], -light.dir[1], -light.dir[2]};
    norm3(ldir);
    const bool lit = (light.strength > 0.0f);

    for (size_t t = 0; t + 2 < indexCount; t += 3) {
        const uint32_t i0 = indices[t], i1 = indices[t + 1], i2 = indices[t + 2];
        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) continue;
        if (stats) stats->triangles++;

        Clip in[3];
        const RVertex* src[3] = {&verts[i0], &verts[i1], &verts[i2]};
        for (int k = 0; k < 3; k++) {
            const RVertex& v = *src[k];
            for (int r = 0; r < 4; r++)
                in[k].p[r] = mvp.m[r * 4 + 0] * v.pos[0] + mvp.m[r * 4 + 1] * v.pos[1]
                           + mvp.m[r * 4 + 2] * v.pos[2] + mvp.m[r * 4 + 3];
            in[k].uv[0] = v.uv[0];
            in[k].uv[1] = v.uv[1];
            in[k].uv2[0] = v.uv2[0];
            in[k].uv2[1] = v.uv2[1];
            in[k].lw = v.rgba[0] / 255.0f;
            if (mat.useVertexColour) {
                for (int c = 0; c < 4; c++) in[k].col[c] = v.rgba[c] / 255.0f;
            } else {
                in[k].col[0] = in[k].col[1] = in[k].col[2] = in[k].col[3] = 1.0f;
            }
            float n[3] = {v.nrm[0], v.nrm[1], v.nrm[2]};
            norm3(n);
            for (int r2 = 0; r2 < 3; r2++) {
                in[k].wp[r2] = v.pos[r2];
                in[k].wn[r2] = n[r2];
            }
            if (lit) {
                const float d = std::max(0.0f, dot3(n, ldir));
                in[k].shade = light.ambient + light.strength * d;
            } else {
                in[k].shade = 1.0f;
            }
            in[k].lamp[0] = in[k].lamp[1] = in[k].lamp[2] = 0.f;
            for (size_t q = 0; q < light.pointCount; q++) {
                const PointLight& pl = light.points[q];
                float to[3] = {pl.pos[0] - v.pos[0], pl.pos[1] - v.pos[1],
                               pl.pos[2] - v.pos[2]};
                const float d2 = to[0]*to[0] + to[1]*to[1] + to[2]*to[2];
                if (d2 > pl.range * pl.range) continue;
                const float d = std::sqrt(d2);
                const float den = pl.atten[0] + pl.atten[1] * d + pl.atten[2] * d2;
                if (den <= 0.f) continue;
                float f = pl.strength / den;
                // A surface facing away from a lamp is not lit by it.
                if (d > 1e-4f) {
                    const float inv = 1.0f / d;
                    for (int r2 = 0; r2 < 3; r2++) to[r2] *= inv;
                    f *= std::max(0.0f, dot3(n, to));
                    if (pl.spot) {
                        // `to` runs surface -> light, so the angle against
                        // the cone is measured along the opposite vector.
                        const float ca = -(to[0] * pl.dir[0] + to[1] * pl.dir[1]
                                         + to[2] * pl.dir[2]);
                        if (ca <= pl.cosOuter) { f = 0.f; }
                        else if (ca < pl.cosInner) {
                            const float den2 = pl.cosInner - pl.cosOuter;
                            float k = den2 > 1e-6f ? (ca - pl.cosOuter) / den2 : 1.f;
                            if (pl.falloff != 1.f) k = std::pow(k, pl.falloff);
                            f *= k;
                        }
                    }
                }
                for (int r2 = 0; r2 < 3; r2++) in[k].lamp[r2] += pl.colour[r2] * f;
            }
        }

        // Which spots could possibly touch this triangle.
        uint32_t spotMask = 0;
        if (light.spotCount) {
            float c3[3] = {0, 0, 0};
            for (int k = 0; k < 3; k++)
                for (int r2 = 0; r2 < 3; r2++) c3[r2] += in[k].wp[r2] / 3.f;
            float rad3 = 0.f;
            for (int k = 0; k < 3; k++) {
                float dd = 0.f;
                for (int r2 = 0; r2 < 3; r2++) {
                    const float e = in[k].wp[r2] - c3[r2];
                    dd += e * e;
                }
                rad3 = std::max(rad3, dd);
            }
            rad3 = std::sqrt(rad3);
            const size_t ns = light.spotCount > 32 ? 32 : light.spotCount;
            for (size_t q = 0; q < ns; q++) {
                const PointLight& pl = light.spots[q];
                const float L[3] = { c3[0] - pl.pos[0], c3[1] - pl.pos[1],
                                     c3[2] - pl.pos[2] };
                const float dl = std::sqrt(L[0]*L[0] + L[1]*L[1] + L[2]*L[2]);
                if (dl > pl.range + rad3) continue;
                if (dl > rad3 + 1e-3f) {
                    const float ca = (L[0]*pl.dir[0] + L[1]*pl.dir[1]
                                    + L[2]*pl.dir[2]) / dl;
                    // Widen the cone by the triangle's own angular size.
                    if (ca < pl.cosOuter - rad3 / dl) continue;
                }
                spotMask |= (uint32_t)1u << q;
            }
            if (!spotMask && stats) { /* nothing to note; kept for clarity */ }
        }

        Clip poly[kMaxClip];
        const int n = clipPoly(in, poly);
        if (n < 3) { if (stats) stats->clipped++; continue; }

        // Fan the clipped polygon.
        for (int f = 1; f + 1 < n; f++) {
            const Clip* tri[3] = {&poly[0], &poly[f], &poly[f + 1]};
            float sx[3], sy[3], sw[3];
            bool bad = false;
            for (int k = 0; k < 3; k++) {
                const float w = tri[k]->p[3];
                if (w <= 0) { bad = true; break; }
                sw[k] = 1.0f / w;
                sx[k] = (tri[k]->p[0] * sw[k] * 0.5f + 0.5f) * (float)fb.w;
                sy[k] = (1.0f - (tri[k]->p[1] * sw[k] * 0.5f + 0.5f)) * (float)fb.h;
            }
            if (bad) continue;

            const float area = (sx[1] - sx[0]) * (sy[2] - sy[0])
                             - (sx[2] - sx[0]) * (sy[1] - sy[0]);
            if (area == 0.0f) continue;

            // Pick a mip level for this triangle: compare the texels it
            // covers with the pixels it covers. Per triangle rather than per
            // pixel, which is coarse at grazing angles and exact enough for
            // the flat, evenly-scaled geometry a map is made of.
            const Image* tex2 = (mat.levels2 && mat.levelCount2)
                                    ? &mat.levels2[0].image : nullptr;
            const Image* texI = (mat.levelsIllum && mat.levelCountIllum && mat.illumScale > 0)
                                    ? &mat.levelsIllum[0].image : nullptr;
            const Image* tex = mat.texture;
            if (mat.levels && mat.levelCount) {
                tex = &mat.levels[0].image;
                const float du1 = tri[1]->uv[0] - tri[0]->uv[0];
                const float dv1 = tri[1]->uv[1] - tri[0]->uv[1];
                const float du2 = tri[2]->uv[0] - tri[0]->uv[0];
                const float dv2 = tri[2]->uv[1] - tri[0]->uv[1];
                const float uvArea = std::fabs(du1 * dv2 - du2 * dv1)
                                   * (float)tex->width * (float)tex->height;
                const float px = std::fabs(area);
                // Matching diagnostic to the GL backend's: pin both paths to
                // level 0 and whatever difference remains is not mip choice.
                static const bool kNoMip = getenv("SLRR_GL_NOMIP") != nullptr;
                if (!kNoMip && px > 1e-6f && uvArea > 1e-6f) {
                    const float lod = 0.5f * std::log2(uvArea / px);
                    int l = (int)(lod + 0.5f);
                    if (l < 0) l = 0;
                    if (l >= (int)mat.levelCount) l = (int)mat.levelCount - 1;
                    tex = &mat.levels[(size_t)l].image;
                    if (tex2) {
                        int l2 = l;
                        if (l2 >= (int)mat.levelCount2) l2 = (int)mat.levelCount2 - 1;
                        tex2 = &mat.levels2[(size_t)l2].image;
                    }
                    if (texI) {
                        int li = l;
                        if (li >= (int)mat.levelCountIllum) li = (int)mat.levelCountIllum - 1;
                        texI = &mat.levelsIllum[(size_t)li].image;
                    }
                }
            }
            if (!mat.twoSided && area > 0.0f) { if (stats) stats->culled++; continue; }

            int minx = (int)std::floor(std::min({sx[0], sx[1], sx[2]}));
            int maxx = (int)std::ceil (std::max({sx[0], sx[1], sx[2]}));
            int miny = (int)std::floor(std::min({sy[0], sy[1], sy[2]}));
            int maxy = (int)std::ceil (std::max({sy[0], sy[1], sy[2]}));
            minx = std::max(minx, 0); miny = std::max(miny, 0);
            maxx = std::min(maxx, fb.w - 1); maxy = std::min(maxy, fb.h - 1);
            if (minx > maxx || miny > maxy) continue;
            if (stats) stats->drawn++;
            ReadyTri rt;
            for (int k = 0; k < 3; k++) {
                rt.v[k] = *tri[k];
                rt.sx[k] = sx[k]; rt.sy[k] = sy[k]; rt.sw[k] = sw[k];
            }
            rt.inv = 1.0f / area;
            rt.minx = minx; rt.maxx = maxx; rt.miny = miny; rt.maxy = maxy;
            rt.tex = tex; rt.tex2 = tex2; rt.texI = texI;
            rt.mat = &mat; rt.light = &light;
            rt.spotMask = spotMask;
            // Spots stay PER PIXEL. Folding them into the vertices for
            // small triangles was tried and is slower: a sub-pixel triangle
            // costs one evaluation per pixel and three per vertex, and the
            // city is mostly sub-pixel triangles. The per-triangle cone mask
            // above is the win that was available - the headlight record is
            // a 58 degree cone with a 250 m range and 1/(1 + 0.03d) falloff,
            // so it really does reach most of what is on screen.
            out.push_back(rt);
        }
    }
}

// Stage two. Fills the rows in [y0, y1) and nothing else, so two bands never
// touch the same pixel or the same depth slot.
// `idx`, when given, lists which of `ready` touch this band - already worked
// out once by the binning pass, so a band does not walk triangles that are
// nowhere near it. Without it the band scans everything, which is what the
// single-shot whole-frame callers want.
static void fillBand(Framebuffer& fb, const ReadyTri* ready, size_t n,
                     int y0, int y1, RasterStats* stats,
                     const uint32_t* idx = nullptr, size_t idxCount = 0) {
    const size_t count = idx ? idxCount : n;
    for (size_t k = 0; k < count; k++) {
        const size_t ri = idx ? (size_t)idx[k] : k;
        const ReadyTri& rt = ready[ri];
        if (rt.maxy < y0 || rt.miny >= y1) continue;
        // Read ONCE. This used to be a getenv() per triangle per band, which
        // on a 28-core machine came to 32 million calls a frame and was most
        // of the cost of drawing one.
        static const bool kBigTri = getenv("SLRR_BIGTRI") != nullptr;
        if (kBigTri) {
            const long aw = (long)rt.maxx - rt.minx + 1;
            const long ah = (long)rt.maxy - rt.miny + 1;
            if (aw * ah > (long)fb.w * fb.h / 6)
                std::fprintf(stderr,
                    "[bigtri] bbox %d..%d x %d..%d  w0 %.3f %.3f %.3f  "
                    "tex %p  blend %d  twoSided %d\n",
                    rt.minx, rt.maxx, rt.miny, rt.maxy,
                    rt.sw[0], rt.sw[1], rt.sw[2], (const void*)rt.tex,
                    (int)rt.mat->blend, (int)rt.mat->twoSided);
        }
        const Material& mat = *rt.mat;
        const Light& light = *rt.light;
        const Clip* tri[3] = {&rt.v[0], &rt.v[1], &rt.v[2]};
        const float* sx = rt.sx;
        const float* sy = rt.sy;
        const float* sw = rt.sw;
        const float inv = rt.inv;
        const Image* tex  = rt.tex;
        const Image* tex2 = rt.tex2;
        const Image* texI = rt.texI;
        const int minx = rt.minx, maxx = rt.maxx;
        const int miny = std::max(rt.miny, y0);
        const int maxy = std::min(rt.maxy, y1 - 1);
            for (int y = miny; y <= maxy; y++) {
                const float py = (float)y + 0.5f;
                for (int x = minx; x <= maxx; x++) {
                    const float px = (float)x + 0.5f;
                    float w0 = ((sx[1] - sx[0]) * (py - sy[0]) - (px - sx[0]) * (sy[1] - sy[0])) * inv;
                    float w1 = ((px - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (py - sy[0])) * inv;
                    const float w2 = 1.0f - w0 - w1;
                    // w0 weights vertex 2, w1 weights vertex 1, w2 vertex 0.
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;

                    const float iw = w2 * sw[0] + w1 * sw[1] + w0 * sw[2];
                    if (iw <= 0) continue;
                    const size_t at = (size_t)y * fb.w + x;
                    if (iw <= fb.depth[at]) continue;

                    const float rz = 1.0f / iw;
                    const float a0 = w2 * sw[0] * rz, a1 = w1 * sw[1] * rz, a2 = w0 * sw[2] * rz;
                    const float u = tri[0]->uv[0] * a0 + tri[1]->uv[0] * a1 + tri[2]->uv[0] * a2;
                    const float v = tri[0]->uv[1] * a0 + tri[1]->uv[1] * a1 + tri[2]->uv[1] * a2;

                    float c[4] = {1, 1, 1, 1};
                    if (tex && tex->ok()) sampleTex(*tex, u, v, c);
                    // How much opaque diffuse is covering the surface, for
                    // mat.reflectMaskedByAlpha: 1 where opaque diffuse is
                    // what you see, 0 where you are looking at the surface
                    // itself. An untextured material - glass, chrome - has
                    // no diffuse covering it at all, so it reflects whole.
                    float diffuseCover = tex && tex->ok() ? c[3] : 0.f;

                    // The second diffuse layer, mixed over the first.
                    if (mat.layer2Mode != Material::kNoLayer2 && tex2 && tex2->ok()) {
                        const float u2 = tri[0]->uv2[0] * a0 + tri[1]->uv2[0] * a1
                                       + tri[2]->uv2[0] * a2;
                        const float v2 = tri[0]->uv2[1] * a0 + tri[1]->uv2[1] * a1
                                       + tri[2]->uv2[1] * a2;
                        float d2[4];
                        sampleTex(*tex2, u2, v2, d2);
                        float wgt;
                        if (mat.layer2Mode == Material::kByLayer2Alpha) {
                            wgt = d2[3];
                        } else if (mat.layer2Mode == Material::kByLayer1Alpha) {
                            wgt = c[3];
                        } else {
                            wgt = tri[0]->lw * a0 + tri[1]->lw * a1 + tri[2]->lw * a2;
                        }
                        if (mat.layer2Invert) wgt = 1.0f - wgt;
                        if (wgt < 0) wgt = 0;
                        if (wgt > 1) wgt = 1;
                        for (int k = 0; k < 3; k++) c[k] += (d2[k] - c[k]) * wgt;
                        // Where the printed detail took over, the paint is
                        // not what you are looking at, so it is not what
                        // reflects either.
                        diffuseCover = wgt;
                    }
                    if (mat.surfaceInAlpha) {
                        const float am = c[3] < 0 ? 0.f : (c[3] > 1 ? 1.f : c[3]);
                        const float mn = std::min(c[0], std::min(c[1], c[2]));
                        const float mx = std::max(c[0], std::max(c[1], c[2]));
                        // 1 where the RGB is a flat saturated background,
                        // 0 where it carries the decal, with a small ramp
                        // so the window frame does not alias.
                        float bg = std::max((mn - 0.90f) / 0.10f,
                                            (0.10f - mx) / 0.10f);
                        if (bg < 0) bg = 0; else if (bg > 1) bg = 1;
                        for (int k = 0; k < 3; k++)
                            c[k] += (am - c[k]) * bg;
                        c[3] = 1.f;
                    }
                    // Body paint under the detail layer. Done before the
                    // alpha is consumed, because for this material the
                    // alpha IS the mask and the surface is opaque.
                    if (mat.paintMode == Material::kPaintUnderAlpha) {
                        const float am = c[3] < 0 ? 0.f : (c[3] > 1 ? 1.f : c[3]);
                        for (int k = 0; k < 3; k++)
                            c[k] = c[k] * am + mat.paint[k] * (1.f - am);
                        c[3] = 1.f;
                    }
                    const float alpha = c[3] * (tri[0]->col[3] * a0 + tri[1]->col[3] * a1
                                                + tri[2]->col[3] * a2) * mat.constantAlpha;
                    if (mat.alphaTest && alpha < 0.5f) continue;
                    if (mat.blend && alpha <= 0.004f) continue;

                    // Self-illumination is added, not multiplied, so it
                    // survives the daylight dimming that makes night night.
                    float glow[3] = {0, 0, 0};
                    if (texI && texI->ok()) {
                        float gi[4];
                        sampleTex(*texI, u, v, gi);
                        for (int k = 0; k < 3; k++) glow[k] = gi[k] * mat.illumScale;
                    }
                    const float sh = tri[0]->shade * a0 + tri[1]->shade * a1 + tri[2]->shade * a2;

                    // Spots, per pixel, with their beam textures projected.
                    float spotAdd[3] = {0, 0, 0};
                    for (size_t q = 0; q < light.spotCount; q++) {
                        if (q < 32 && !(rt.spotMask & ((uint32_t)1u << q)))
                            continue;
                        const PointLight& pl = light.spots[q];
                        float wp[3], wn[3];
                        for (int r2 = 0; r2 < 3; r2++) {
                            wp[r2] = tri[0]->wp[r2] * a0 + tri[1]->wp[r2] * a1
                                   + tri[2]->wp[r2] * a2;
                            wn[r2] = tri[0]->wn[r2] * a0 + tri[1]->wn[r2] * a1
                                   + tri[2]->wn[r2] * a2;
                        }
                        float L[3] = {wp[0] - pl.pos[0], wp[1] - pl.pos[1],
                                      wp[2] - pl.pos[2]};
                        const float z = dot3(L, pl.dir);
                        if (z <= 0.05f) continue;              // behind the lamp
                        const float d2s = L[0]*L[0] + L[1]*L[1] + L[2]*L[2];
                        if (d2s > pl.range * pl.range) continue;
                        const float ds = std::sqrt(d2s);
                        const float den = pl.atten[0] + pl.atten[1] * ds
                                        + pl.atten[2] * d2s;
                        if (den <= 0.f) continue;
                        float f = pl.strength / den;
                        norm3(wn);
                        const float inv2 = 1.0f / ds;
                        float toL[3] = {-L[0] * inv2, -L[1] * inv2, -L[2] * inv2};
                        f *= std::max(0.0f, dot3(wn, toL));
                        if (f <= 0.f) continue;
                        // Project into the light's own frame.
                        const float ex = dot3(L, pl.right) / (z * pl.tanHalf);
                        const float ey = dot3(L, pl.up)    / (z * pl.tanHalf);
                        if (pl.attV && pl.attV->ok()) {
                            if (ex < -1.f || ex > 1.f || ey < -1.f || ey > 1.f) continue;
                            float s[4];
                            sampleTex(*pl.attV, 0.5f + 0.5f * ex, 0.5f - 0.5f * ey, s);
                            f *= (s[0] + s[1] + s[2]) * (1.0f / 3.0f);
                            if (pl.attH && pl.attH->ok()) {
                                float hsamp[4];
                                sampleTex(*pl.attH, 0.5f + 0.5f * ex, 0.5f, hsamp);
                                f *= (hsamp[0] + hsamp[1] + hsamp[2]) * (1.0f / 3.0f);
                            }
                        } else {
                            const float ca = dot3(toL, pl.dir) * -1.0f;
                            if (ca <= pl.cosOuter) continue;
                            if (ca < pl.cosInner) {
                                const float dd = pl.cosInner - pl.cosOuter;
                                f *= dd > 1e-6f ? (ca - pl.cosOuter) / dd : 1.f;
                            }
                        }
                        for (int r2 = 0; r2 < 3; r2++) spotAdd[r2] += pl.colour[r2] * f;
                    }

                    // Reflection: bounce the view off the surface and read
                    // the environment map in that direction. Added, like the
                    // lamps - a reflection is light arriving, not a tint.
                    float refl[3] = {0, 0, 0};
                    if (mat.envMap && mat.envMap->ok() && mat.reflectAmount > 0.f) {
                        float wp[3], wn[3];
                        for (int r2 = 0; r2 < 3; r2++) {
                            wp[r2] = tri[0]->wp[r2] * a0 + tri[1]->wp[r2] * a1
                                   + tri[2]->wp[r2] * a2;
                            wn[r2] = tri[0]->wn[r2] * a0 + tri[1]->wn[r2] * a1
                                   + tri[2]->wn[r2] * a2;
                        }
                        norm3(wn);
                        float vd[3] = {wp[0] - light.eye[0], wp[1] - light.eye[1],
                                       wp[2] - light.eye[2]};
                        norm3(vd);
                        const float dn = dot3(vd, wn);
                        const float R[3] = {vd[0] - 2.f * dn * wn[0],
                                            vd[1] - 2.f * dn * wn[1],
                                            vd[2] - 2.f * dn * wn[2]};
                        const float az = std::atan2(R[0], R[2]);
                        const float el = std::acos(std::max(-1.f, std::min(1.f, R[1])));
                        const float eu = az * (0.5f / 3.14159265f) + 0.5f;
                        const float ev = el * (1.0f / 3.14159265f);
                        float es[4];
                        sampleTex(*mat.envMap, eu, ev, es);
                        // Grazing angles reflect more, as every surface does.
                        const float fres = 0.25f + 0.75f * std::pow(1.f - std::fabs(dn), 3.f);
                        for (int r2 = 0; r2 < 3; r2++)
                            refl[r2] = es[r2] * mat.reflectAmount * fres;
                        if (mat.reflectMaskedByAlpha) {
                            float m2 = 1.0f - diffuseCover;
                            if (m2 < 0) m2 = 0; else if (m2 > 1) m2 = 1;
                            for (int r2 = 0; r2 < 3; r2++) refl[r2] *= m2;
                        }
                    }

                    uint8_t* o = &fb.colour[at * 4];
                    for (int k = 0; k < 3; k++) {
                        const float vc = tri[0]->col[k] * a0 + tri[1]->col[k] * a1
                                       + tri[2]->col[k] * a2;
                        float lamp = tri[0]->lamp[k] * a0 + tri[1]->lamp[k] * a1
                                   + tri[2]->lamp[k] * a2;
                        lamp += spotAdd[k];
                        // Fixed-function hardware sums ambient and every
                        // light's contribution and CLAMPS the result to 1
                        // before it modulates the texture. Without that
                        // clamp eight street lamps with the shipped
                        // attenuation (1.0, 0.03, 0.0) add up to about 4.7
                        // and every surface burns out to white.
                        float lightSum = sh * mat.tint[k] * mat.tintScale + lamp;
                        if (lightSum > 1.0f) lightSum = 1.0f;
                        const float paintK = mat.paintMode == Material::kPaintMultiply
                                           ? mat.paint[k] : 1.f;
                        float val = (c[k] * paintK * vc * lightSum
                                   + glow[k] + refl[k]) * 255.0f;
                        if (mat.blend) val = val * alpha + (float)o[k] * (1.0f - alpha);
                        o[k] = (uint8_t)(val < 0 ? 0 : val > 255 ? 255 : (int)(val + 0.5f));
                    }
                    o[3] = 255;
                    if (!mat.blend) fb.depth[at] = iw;
                    if (stats) stats->pixels++;
                }
    }
    }
}

static RasterBackend* gBackend = nullptr;
static const Framebuffer* gBackendFb = nullptr;
void setRasterBackend(RasterBackend* be, const Framebuffer* target) {
    gBackend = be; gBackendFb = be ? target : nullptr;
}
RasterBackend* rasterBackendFor(const Framebuffer& fb) {
    return (gBackend && &fb == gBackendFb) ? gBackend : nullptr;
}
void clearDepth(Framebuffer& fb) {
    if (RasterBackend* be = rasterBackendFor(fb)) { be->rbClearDepth(); return; }
    std::fill(fb.depth.begin(), fb.depth.end(), 0.f);
}
void clearColour(Framebuffer& fb, uint8_t r, uint8_t g, uint8_t b) {
    if (RasterBackend* be = rasterBackendFor(fb)) { be->rbClear(r, g, b); return; }
    fb.clear(r, g, b);
}

void drawBatches(Framebuffer& fb, const Mat4& mvp, const DrawItem* items,
                 size_t itemCount, int threads, RasterStats* stats) {
    if (fb.w <= 0 || fb.h <= 0 || !itemCount) return;
    if (RasterBackend* be = rasterBackendFor(fb)) { be->rbDraw(mvp, items, itemCount); return; }
    if (threads < 1) threads = 1;

    // Batches are wildly uneven - one terrain batch against a few hundred
    // small object ones - so handing each thread a fixed slice of the list
    // left most of them idle. Threads take the next item that is free
    // instead, and each writes into that item's OWN output so the batch
    // order survives, which is what the blended pass depends on.
    static std::vector<std::vector<ReadyTri>> perItem;
    if (perItem.size() < itemCount) perItem.resize(itemCount);
    for (size_t i = 0; i < itemCount; i++) perItem[i].clear();

    std::vector<RasterStats> sstats((size_t)threads);
    std::atomic<size_t> nextItem{0};
    auto setupWorker = [&](int k) {
        for (;;) {
            const size_t i = nextItem.fetch_add(1, std::memory_order_relaxed);
            if (i >= itemCount) break;
            const DrawItem& it = items[i];
            if (!it.verts || !it.idx || !it.mat || !it.light) continue;
            setupBatch(fb, mvp, it.verts, it.vertexCount, it.idx, it.indexCount,
                       *it.mat, *it.light, perItem[i], &sstats[(size_t)k]);
        }
    };
    pool().run(threads, setupWorker);

    static std::vector<ReadyTri> all;
    all.clear();
    size_t total = 0;
    for (size_t i = 0; i < itemCount; i++) total += perItem[i].size();
    all.reserve(total);
    for (size_t i = 0; i < itemCount; i++)
        all.insert(all.end(), perItem[i].begin(), perItem[i].end());
    if (all.empty()) {
        if (stats)
            for (const RasterStats& s2 : sstats) {
                stats->triangles += s2.triangles; stats->drawn += s2.drawn;
                stats->clipped += s2.clipped;     stats->culled += s2.culled;
            }
        return;
    }

    // The fill splits by horizontal band instead, because this is where
    // pixels get written: bands are disjoint rows, so no two threads touch
    // the same colour or depth slot and no lock is needed. More bands than
    // threads, taken dynamically, because the sky half of a frame costs
    // nothing like the street half.
    int fthreads = threads;
    if (fthreads > fb.h) fthreads = fb.h;
    int bands = fthreads * 4;
    if (bands > fb.h) bands = fb.h;
    if (bands < 1) bands = 1;
    // Bin each triangle into the bands it actually covers, ONCE.
    //
    // Before this, every band walked the whole triangle list and skipped what
    // it did not overlap - so the work was triangles x bands, and because
    // bands follow the thread count, adding cores added work. On two cores it
    // was invisible. On twenty-eight it made the renderer 1.7x SLOWER than
    // running single-threaded, which is how it was finally noticed.
    //
    // Submission order is preserved inside each band, which is what the
    // blended pass depends on.
    static std::vector<std::vector<uint32_t>> bins;
    if ((int)bins.size() < bands) bins.resize((size_t)bands);
    for (int b = 0; b < bands; b++) bins[(size_t)b].clear();
    for (size_t i = 0; i < all.size(); i++) {
        const ReadyTri& rt = all[i];
        int b0 = rt.miny * bands / fb.h;
        int b1 = rt.maxy * bands / fb.h;
        if (b0 < 0) b0 = 0;
        if (b1 >= bands) b1 = bands - 1;
        for (int b = b0; b <= b1; b++) bins[(size_t)b].push_back((uint32_t)i);
    }

    std::vector<RasterStats> fstats((size_t)std::max(fthreads, 1));
    std::atomic<int> nextBand{0};
    auto fillWorker = [&](int k) {
        for (;;) {
            const int bnd = nextBand.fetch_add(1, std::memory_order_relaxed);
            if (bnd >= bands) break;
            const int y0 = fb.h * bnd / bands;
            const int y1 = fb.h * (bnd + 1) / bands;
            const std::vector<uint32_t>& bin = bins[(size_t)bnd];
            if (y1 > y0 && !bin.empty())
                fillBand(fb, all.data(), all.size(), y0, y1, &fstats[(size_t)k],
                         bin.data(), bin.size());
        }
    };
    pool().run(fthreads, fillWorker);

    if (stats) {
        for (const RasterStats& s2 : sstats) {
            stats->triangles += s2.triangles;
            stats->drawn     += s2.drawn;
            stats->clipped   += s2.clipped;
            stats->culled    += s2.culled;
        }
        for (const RasterStats& s2 : fstats) stats->pixels += s2.pixels;
    }
}

// The single-threaded entry point every still-image path still uses. Setup
// into a scratch list, then fill the whole frame.
void drawTriangles(Framebuffer& fb, const Mat4& mvp,
                   const RVertex* verts, size_t vertexCount,
                   const uint32_t* indices, size_t indexCount,
                   const Material& mat, const Light& light,
                   RasterStats* stats) {
    if (fb.w <= 0 || fb.h <= 0) return;
    if (RasterBackend* be = rasterBackendFor(fb)) {
        DrawItem di;
        di.verts = verts; di.vertexCount = vertexCount;
        di.idx = indices; di.indexCount = indexCount;
        di.mat = &mat; di.light = &light;
        be->rbDraw(mvp, &di, 1);
        return;
    }
    static thread_local std::vector<ReadyTri> scratch;
    scratch.clear();
    setupBatch(fb, mvp, verts, vertexCount, indices, indexCount, mat, light,
               scratch, stats);
    fillBand(fb, scratch.data(), scratch.size(), 0, fb.h, stats);
}



void prepareSpot(PointLight& pl) {
    norm3(pl.dir);
    // Any up that is not parallel to the beam gives a usable basis; the
    // textures are symmetric about the horizontal, so the roll does not
    // matter beyond keeping attH across the road rather than up it.
    const float worldUp[3] = {0, 1, 0};
    float r[3] = {worldUp[1] * pl.dir[2] - worldUp[2] * pl.dir[1],
                  worldUp[2] * pl.dir[0] - worldUp[0] * pl.dir[2],
                  worldUp[0] * pl.dir[1] - worldUp[1] * pl.dir[0]};
    if (r[0]*r[0] + r[1]*r[1] + r[2]*r[2] < 1e-8f) { r[0] = 1; r[1] = 0; r[2] = 0; }
    norm3(r);
    float u[3] = {pl.dir[1] * r[2] - pl.dir[2] * r[1],
                  pl.dir[2] * r[0] - pl.dir[0] * r[2],
                  pl.dir[0] * r[1] - pl.dir[1] * r[0]};
    norm3(u);
    for (int k = 0; k < 3; k++) { pl.right[k] = r[k]; pl.up[k] = u[k]; }
    // phi is the full outer cone; the projection spans its half-angle.
    const float half = std::acos(std::max(-1.0f, std::min(1.0f, pl.cosOuter)));
    pl.tanHalf = std::tan(std::max(0.05f, std::min(1.5f, half)));
}

size_t drawGlows(Framebuffer& fb, const Mat4& mvp, const float eye[3],
                 const Glow* glows, size_t count, float gain) {
    if (fb.w <= 0 || fb.h <= 0 || gain <= 0.f) return 0;
    size_t drawn = 0;
    for (size_t g = 0; g < count; g++) {
        const Glow& G = glows[g];
        float p[4];
        for (int r = 0; r < 4; r++)
            p[r] = mvp.m[r * 4 + 0] * G.pos[0] + mvp.m[r * 4 + 1] * G.pos[1]
                 + mvp.m[r * 4 + 2] * G.pos[2] + mvp.m[r * 4 + 3];
        if (p[3] <= 1e-4f) continue;                       // behind the eye
        const float iw = 1.0f / p[3];
        const float sx = (p[0] * iw * 0.5f + 0.5f) * (float)fb.w;
        const float sy = (0.5f - p[1] * iw * 0.5f) * (float)fb.h;

        const float dx = G.pos[0] - eye[0], dy = G.pos[1] - eye[1],
                    dz = G.pos[2] - eye[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > G.range) continue;
        // Near gives maxSize, far gives minSize.
        const float t = G.range > 0.f ? std::min(1.0f, d / G.range) : 1.0f;
        const float half = 0.5f * (G.maxSize + (G.minSize - G.maxSize) * t)
                         * (float)fb.h / 768.0f;           // authored at 768p
        if (half < 0.5f) continue;

        // Occlusion: one sample at the centre, which is what a hardware
        // occlusion query degenerates to for a point light.
        const int cx = (int)(sx + 0.5f), cy = (int)(sy + 0.5f);
        if (cx < 0 || cy < 0 || cx >= fb.w || cy >= fb.h) continue;
        if (fb.depth[(size_t)cy * fb.w + cx] > iw) continue;

        const int x0 = (int)std::floor(sx - half), x1 = (int)std::ceil(sx + half);
        const int y0 = (int)std::floor(sy - half), y1 = (int)std::ceil(sy + half);
        for (int y = std::max(0, y0); y < std::min(fb.h, y1); y++) {
            for (int x = std::max(0, x0); x < std::min(fb.w, x1); x++) {
                const float fu = (x + 0.5f - (sx - half)) / (2.0f * half);
                const float fv = (y + 0.5f - (sy - half)) / (2.0f * half);
                float s[4] = {1, 1, 1, 1};
                if (G.tex && G.tex->ok()) {
                    const float u = G.uv[0] + (G.uv[2] - G.uv[0]) * fu;
                    const float v = G.uv[1] + (G.uv[3] - G.uv[1]) * fv;
                    sampleTex(*G.tex, u, v, s);
                } else {
                    const float rr = (fu - 0.5f) * (fu - 0.5f)
                                   + (fv - 0.5f) * (fv - 0.5f);
                    const float a = std::max(0.0f, 1.0f - rr * 4.0f);
                    s[0] = s[1] = s[2] = a; s[3] = a;
                }
                // The atlas is a white glow on black: its own luminance is
                // the falloff, so it is added rather than blended.
                const float w = (s[0] + s[1] + s[2]) * (1.0f / 3.0f) * gain;
                if (w <= 0.002f) continue;
                uint8_t* o = &fb.colour[((size_t)y * fb.w + x) * 4];
                for (int k = 0; k < 3; k++) {
                    float val = (float)o[k] + G.colour[k] * w * 255.0f;
                    o[k] = (uint8_t)(val > 255.f ? 255 : (int)(val + 0.5f));
                }
            }
        }
        drawn++;
    }
    return drawn;
}

} // namespace slrr
