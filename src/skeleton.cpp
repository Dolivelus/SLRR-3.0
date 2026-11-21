// Skeletons and skeletal animation. See skeleton.h for the formats.
#include "skeleton.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>

namespace slrr {

Xf xfMul(const Xf& a, const Xf& b) {
    Xf o;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            o.r[i*3+j] = a.r[i*3+0]*b.r[0*3+j] + a.r[i*3+1]*b.r[1*3+j] + a.r[i*3+2]*b.r[2*3+j];
    for (int j = 0; j < 3; j++)
        o.t[j] = a.t[0]*b.r[0*3+j] + a.t[1]*b.r[1*3+j] + a.t[2]*b.r[2*3+j] + b.t[j];
    return o;
}

// Rigid only: the inverse rotation is the transpose. The .skl rows are
// orthonormal to six places, which is all a skin needs.
Xf xfInverse(const Xf& a) {
    Xf o;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) o.r[i*3+j] = a.r[j*3+i];
    for (int j = 0; j < 3; j++)
        o.t[j] = -(a.t[0]*o.r[0*3+j] + a.t[1]*o.r[1*3+j] + a.t[2]*o.r[2*3+j]);
    return o;
}

void xfVector(const Xf& a, const float in[3], float out[3]) {
    float o[3];
    for (int j = 0; j < 3; j++) o[j] = in[0]*a.r[0*3+j] + in[1]*a.r[1*3+j] + in[2]*a.r[2*3+j];
    out[0] = o[0]; out[1] = o[1]; out[2] = o[2];
}

void xfPoint(const Xf& a, const float in[3], float out[3]) {
    xfVector(a, in, out);
    for (int j = 0; j < 3; j++) out[j] += a.t[j];
}

static std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

static std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) a++;
    while (b > a && std::isspace((unsigned char)s[b-1])) b--;
    return s.substr(a, b - a);
}

static bool floats3(const std::string& line, float out[3]) {
    std::string s = line;
    for (char& c : s) if (c == ',') c = ' ';
    std::istringstream is(s);
    return (bool)(is >> out[0] >> out[1] >> out[2]);
}

int Skeleton::find(const std::string& name) const {
    const std::string n = lower(trim(name));
    for (size_t i = 0; i < bones.size(); i++)
        if (lower(bones[i].name) == n) return (int)i;
    return -1;
}

bool loadSkeleton(const std::string& path, Skeleton& out, std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = "cannot open " + path; return false; }
    std::vector<std::string> L;
    for (std::string s; std::getline(f, s);) {
        s = trim(s);
        if (!s.empty()) L.push_back(s);
    }
    out = Skeleton();
    for (size_t i = 0; i + 6 <= L.size(); i += 9) {   // name, parent, 3 rows, t, 3 limits
        Bone b;
        b.name = L[i];
        b.parent = std::atoi(L[i+1].c_str());
        float row[3];
        for (int k = 0; k < 3; k++) {
            if (!floats3(L[i+2+k], row)) { if (err) *err = "bad rotation row"; return false; }
            for (int j = 0; j < 3; j++) b.local.r[k*3+j] = row[j];
        }
        float t[3];
        if (!floats3(L[i+5], t)) { if (err) *err = "bad translation"; return false; }
        for (int j = 0; j < 3; j++) b.local.t[j] = t[j] * 0.01f;
        b.length = std::sqrt(b.local.t[0]*b.local.t[0] + b.local.t[1]*b.local.t[1]
                             + b.local.t[2]*b.local.t[2]);
        out.bones.push_back(b);
    }
    const int n = (int)out.bones.size();
    if (n == 0) { if (err) *err = "no bones"; return false; }
    for (Bone& b : out.bones) if (b.parent < -1 || b.parent >= n) b.parent = -1;
    // Parents first. A cycle (none in the shipped files) breaks at the bone
    // that closes it.
    std::vector<int> state((size_t)n, 0);
    std::vector<int> stack;
    for (int i = 0; i < n; i++) {
        int c = i;
        stack.clear();
        while (c >= 0 && state[(size_t)c] == 0) { state[(size_t)c] = 1; stack.push_back(c); c = out.bones[(size_t)c].parent; }
        for (size_t k = stack.size(); k-- > 0;) { out.order.push_back(stack[k]); state[(size_t)stack[k]] = 2; }
    }
    out.bindWorld.resize((size_t)n);
    out.bindInverse.resize((size_t)n);
    for (int i : out.order) {
        const Bone& b = out.bones[(size_t)i];
        out.bindWorld[(size_t)i] = b.parent < 0 ? b.local : xfMul(b.local, out.bindWorld[(size_t)b.parent]);
        out.bindInverse[(size_t)i] = xfInverse(out.bindWorld[(size_t)i]);
    }
    return true;
}

bool loadAnimClip(const std::string& path, AnimClip& out, std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = "cannot open " + path; return false; }
    std::vector<char> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    out = AnimClip();
    size_t o = 0;
    auto u32 = [&](uint32_t& v) {
        if (o + 4 > d.size()) return false;
        std::memcpy(&v, &d[o], 4); o += 4; return true;
    };
    uint32_t nb = 0;
    if (!u32(nb) || nb == 0 || nb > 512) { if (err) *err = "bad bone count"; return false; }
    float step = 0.1f;
    for (uint32_t b = 0; b < nb; b++) {
        uint32_t nk = 0;
        if (!u32(nk) || nk > 100000 || o + (size_t)nk * 32 > d.size()) {
            if (err) *err = "truncated track"; return false;
        }
        AnimTrack t;
        t.keys.resize((size_t)nk * 8);
        std::memcpy(t.keys.data(), &d[o], (size_t)nk * 32);
        o += (size_t)nk * 32;
        if (nk > 1) step = t.keys[8] - t.keys[0];
        if (nk > 0) out.duration = std::max(out.duration, t.keys[(nk-1)*8]);
        out.tracks.push_back(std::move(t));
    }
    if (!(step > 0.f)) step = 0.1f;
    out.duration += step;
    std::string rest(d.begin() + (long)o, d.end());
    std::istringstream is(rest);
    for (std::string s; out.names.size() < nb && std::getline(is, s, '\n');)
        out.names.push_back(trim(s));
    while (out.names.size() < nb) out.names.push_back(std::string());
    return true;
}

template <class T>
static const T* cached(const std::string& path, bool (*load)(const std::string&, T&, std::string*)) {
    static std::mutex mu;
    static std::map<std::string, std::unique_ptr<T>> cache;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(path);
    if (it != cache.end()) return it->second.get();
    std::unique_ptr<T> v(new T);
    if (!load(path, *v, nullptr)) v.reset();
    return cache.emplace(path, std::move(v)).first->second.get();
}

const Skeleton* skeletonCached(const std::string& path) { return cached<Skeleton>(path, loadSkeleton); }
const AnimClip* animClipCached(const std::string& path) { return cached<AnimClip>(path, loadAnimClip); }

// The key pair around t and the blend between them; the last key blends
// into the first across the loop step.
static void sampleTrack(const AnimTrack& tr, float dur, float t, float q[4], float dir[3]) {
    const size_t n = tr.count();
    const float* k = tr.keys.data();
    if (n == 0) { q[0] = q[1] = q[2] = 0; q[3] = 1; dir[0] = 1; dir[1] = dir[2] = 0; return; }
    size_t j = 0;
    while (j + 1 < n && k[(j+1)*8] <= t) j++;
    const size_t j2 = (j + 1) % n;
    const float t0 = k[j*8];
    const float t1 = j2 > j ? k[j2*8] : dur;
    float a = t1 > t0 ? (t - t0) / (t1 - t0) : 0.f;
    a = std::min(1.f, std::max(0.f, a));
    const float* A = k + j*8;
    const float* B = k + j2*8;
    float sgn = A[1]*B[1] + A[2]*B[2] + A[3]*B[3] + A[4]*B[4] < 0.f ? -1.f : 1.f;
    float len = 0.f;
    for (int i = 0; i < 4; i++) { q[i] = A[1+i] * (1.f - a) + sgn * B[1+i] * a; len += q[i]*q[i]; }
    len = len > 0.f ? 1.f / std::sqrt(len) : 0.f;
    for (int i = 0; i < 4; i++) q[i] *= len;
    for (int i = 0; i < 3; i++) dir[i] = A[5+i] * (1.f - a) + B[5+i] * a;
}

bool Rig::bind(const Skeleton* s, const AnimClip* c) {
    skel = s; clip = c;
    trackOf.clear();
    naturalSpeed = 0.f;
    if (!s || !c) return false;
    trackOf.assign(s->bones.size(), -1);
    size_t hits = 0;
    for (size_t i = 0; i < s->bones.size(); i++) {
        const std::string n = lower(s->bones[i].name);
        for (size_t k = 0; k < c->names.size(); k++)
            if (lower(c->names[k]) == n) { trackOf[i] = (int)k; hits++; break; }
        // Unnamed clips: by position.
        if (trackOf[i] < 0 && c->names.size() == s->bones.size() && c->names[i].empty())
            trackOf[i] = (int)i;
    }
    // A walk's own speed: the planted foot (the lower one) slides back
    // under the body at the pace the body moves forward. Averaged over the
    // loop. Forward is +z, the way the meshes face.
    int lf = -1, rf = -1;
    for (size_t i = 0; i < s->bones.size(); i++) {
        const std::string n = lower(s->bones[i].name);
        if (n.find("foot") == std::string::npos) continue;
        if (n.find(" l ") != std::string::npos || n.find("left") != std::string::npos) lf = (int)i;
        if (n.find(" r ") != std::string::npos || n.find("right") != std::string::npos) rf = (int)i;
    }
    if (lf >= 0 && rf >= 0 && c->duration > 0.f) {
        const int steps = 96;
        const float dt = c->duration / steps;
        std::vector<Xf> w0, w1;
        double sum = 0.0;
        world(0.f, w0);
        for (int i = 0; i < steps; i++) {
            world((i + 1) * dt, w1);
            const int f = w0[(size_t)lf].t[1] < w0[(size_t)rf].t[1] ? lf : rf;
            sum += -(w1[(size_t)f].t[2] - w0[(size_t)f].t[2]) / dt;
            w0.swap(w1);
        }
        const float v = (float)(sum / steps);
        if (v > 0.05f && v < 10.f) naturalSpeed = v;
    }
    return hits > 0;
}

void Rig::world(float t, std::vector<Xf>& out) const {
    out.clear();
    if (!skel) return;
    const size_t n = skel->bones.size();
    out.resize(n);
    float tt = t;
    if (clip && clip->duration > 0.f) {
        tt = std::fmod(t, clip->duration);
        if (tt < 0.f) tt += clip->duration;
    }
    for (int i : skel->order) {
        const Bone& b = skel->bones[(size_t)i];
        Xf local = b.local;
        const int tr = (size_t)i < trackOf.size() ? trackOf[(size_t)i] : -1;
        if (clip && tr >= 0 && (size_t)tr < clip->tracks.size() && clip->tracks[(size_t)tr].count()) {
            float q[4], d[3];
            sampleTrack(clip->tracks[(size_t)tr], clip->duration, tt, q, d);
            const float x = q[0], y = q[1], z = q[2], w = q[3];
            // The column-vector matrix of q, stored transposed (row-vector).
            const float m[9] = {
                1 - 2*(y*y + z*z), 2*(x*y - z*w),     2*(x*z + y*w),
                2*(x*y + z*w),     1 - 2*(x*x + z*z), 2*(y*z - x*w),
                2*(x*z - y*w),     2*(y*z + x*w),     1 - 2*(x*x + y*y) };
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++) local.r[r*3+c] = m[c*3+r];
            for (int j = 0; j < 3; j++) local.t[j] = d[j] * b.length;
        }
        out[(size_t)i] = b.parent < 0 ? local : xfMul(local, out[(size_t)b.parent]);
    }
}

void Rig::pose(float t, std::vector<Xf>& skin) const {
    world(t, skin);
    for (size_t i = 0; i < skin.size(); i++)
        skin[i] = xfMul(skel->bindInverse[i], skin[i]);
}

void skinVertex(const std::vector<Xf>& skin, const std::vector<uint32_t>& palette,
                const uint8_t bone[4], const float weight[4],
                const float pos[3], const float nrm[3], float outPos[3], float outNrm[3]) {
    float p[3] = {0, 0, 0}, nn[3] = {0, 0, 0}, wsum = 0.f;
    for (int k = 0; k < 4; k++) {
        const float w = weight[k];
        if (!(w > 0.f) || bone[k] >= palette.size()) continue;
        const uint32_t b = palette[bone[k]];
        if (b >= skin.size()) continue;
        float tp[3], tn[3];
        xfPoint(skin[b], pos, tp);
        xfVector(skin[b], nrm, tn);
        for (int j = 0; j < 3; j++) { p[j] += w * tp[j]; nn[j] += w * tn[j]; }
        wsum += w;
    }
    if (wsum <= 1e-6f) {
        for (int j = 0; j < 3; j++) { outPos[j] = pos[j]; outNrm[j] = nrm[j]; }
        return;
    }
    const float inv = 1.f / wsum;
    for (int j = 0; j < 3; j++) { outPos[j] = p[j] * inv; outNrm[j] = nn[j] * inv; }
}

} // namespace slrr
