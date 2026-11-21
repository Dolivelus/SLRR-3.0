#include "spline.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace slrr {
namespace {
float dist3(const float a[3], const float b[3]) {
    const float dx = a[0]-b[0], dy = a[1]-b[1], dz = a[2]-b[2];
    return std::sqrt(dx*dx + dy*dy + dz*dz);
}
// Cubic Hermite and its first two derivatives, per component.
void hermite(const float p0[3], const float m0[3],
             const float p1[3], const float m1[3], float t,
             float pos[3], float d1[3], float d2[3]) {
    const float t2 = t * t, t3 = t2 * t;
    const float h00 =  2*t3 - 3*t2 + 1,  h10 =    t3 - 2*t2 + t;
    const float h01 = -2*t3 + 3*t2,      h11 =    t3 -   t2;
    const float g00 =  6*t2 - 6*t,       g10 =  3*t2 - 4*t + 1;
    const float g01 = -6*t2 + 6*t,       g11 =  3*t2 - 2*t;
    const float k00 = 12*t - 6,          k10 =  6*t - 4;
    const float k01 = -12*t + 6,         k11 =  6*t - 2;
    for (int i = 0; i < 3; i++) {
        pos[i] = h00*p0[i] + h10*m0[i] + h01*p1[i] + h11*m1[i];
        d1[i]  = g00*p0[i] + g10*m0[i] + g01*p1[i] + g11*m1[i];
        d2[i]  = k00*p0[i] + k10*m0[i] + k01*p1[i] + k11*m1[i];
    }
}
} // namespace

bool Spline::load(const std::string& file, std::string* err) {
    std::ifstream in(file);
    if (!in) { if (err) *err = "cannot open " + file; return false; }
    path = file;
    nodes.clear();
    pts.clear();
    hasSpeeds = false;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::vector<float> f;
        float v;
        while (ls >> v) f.push_back(v);
        if (f.size() < 9) continue;
        SplineNode n;
        for (int k = 0; k < 3; k++) n.pos[k] = f[(size_t)k];
        for (int k = 0; k < 3; k++) n.tan[k] = f[(size_t)k + 3];
        const float tl = std::sqrt(n.tan[0]*n.tan[0] + n.tan[1]*n.tan[1]
                                 + n.tan[2]*n.tan[2]);
        if (tl > 1e-5f) for (int k = 0; k < 3; k++) n.tan[k] /= tl;
        n.corridor = f[6];
        n.c8       = f[7];
        n.flagA    = (int)f[8];
        if (f.size() >= 12) {
            // km/h, and 10000 is the file's "no limit".
            n.vEnd   = f[9]  >= 9999.f ? -1.f : f[9]  / 3.6f;
            n.vStart = f[10] >= 9999.f ? -1.f : f[10] / 3.6f;
            n.flagB  = (int)f[11];
            if (n.vEnd > 0 || n.vStart > 0) hasSpeeds = true;
        }
        nodes.push_back(n);
    }
    if (nodes.size() < 3) {
        if (err) *err = "fewer than 3 nodes in " + file;
        return false;
    }
    // Drop a duplicated closing node: ROC_GT3's last repeats its first to
    // within a millimetre, which would leave a zero-length segment in the
    // middle of the lap.
    while (nodes.size() > 3 && dist3(nodes.back().pos, nodes.front().pos) < 0.05f)
        nodes.pop_back();

    // Resample the Hermite. Tangent magnitude is the chord length, which is
    // the Catmull-Rom convention and the only scale the file itself offers.
    resample();
    return true;
}

void Spline::resample() {
    pts.clear();
    const size_t n = nodes.size();
    const size_t segs = closed ? n : (n - 1);
    float arc = 0.f;
    for (size_t i = 0; i < segs; i++) {
        const SplineNode& A = nodes[i];
        const SplineNode& B = nodes[(i + 1) % n];
        const float chord = dist3(A.pos, B.pos);
        float m0[3], m1[3];
        for (int k = 0; k < 3; k++) { m0[k] = A.tan[k] * chord; m1[k] = B.tan[k] * chord; }
        const int sub = std::max(4, (int)(chord / step));
        nodes[i].arc = arc;
        float prev[3];
        for (int j = 0; j < sub; j++) {
            const float t = (float)j / (float)sub;
            float p[3], d1[3], d2[3];
            hermite(A.pos, m0, B.pos, m1, t, p, d1, d2);
            if (j > 0) arc += dist3(prev, p);
            for (int k = 0; k < 3; k++) prev[k] = p[k];

            SplinePoint sp;
            for (int k = 0; k < 3; k++) sp.pos[k] = p[k];
            const float sp1 = std::sqrt(d1[0]*d1[0] + d1[1]*d1[1] + d1[2]*d1[2]);
            for (int k = 0; k < 3; k++) sp.tan[k] = sp1 > 1e-6f ? d1[k] / sp1 : A.tan[k];
            sp.arc = arc;
            sp.node = (int)i;
            // Planar signed curvature, |x' z'' - z' x''| / |v|^3.
            const float sp1xz = std::sqrt(d1[0]*d1[0] + d1[2]*d1[2]);
            sp.curvature = sp1xz > 1e-4f
                ? -(d1[0]*d2[2] - d1[2]*d2[0]) / (sp1xz*sp1xz*sp1xz)
                : 0.f;
            sp.corridor = A.corridor + t * (B.corridor - A.corridor);
            // The speed columns are a ramp across the node's own segment:
            // vStart entering it, vEnd leaving it.
            if (!hasSpeeds)            sp.speed = -1.f;
            else if (A.vStart < 0 && A.vEnd < 0) sp.speed = -1.f;
            else if (A.vStart < 0)     sp.speed = A.vEnd;
            else if (A.vEnd   < 0)     sp.speed = A.vStart;
            else                       sp.speed = A.vStart + t * (A.vEnd - A.vStart);
            pts.push_back(sp);
        }
        float pEnd[3], dd1[3], dd2[3];
        hermite(A.pos, m0, B.pos, m1, 1.f, pEnd, dd1, dd2);
        arc += dist3(prev, pEnd);
        if (!closed && i + 1 == segs) {
            // An open route needs its final point, or the last few metres
            // before the finish are not on the line at all.
            SplinePoint sp = pts.empty() ? SplinePoint() : pts.back();
            for (int k = 0; k < 3; k++) sp.pos[k] = pEnd[k];
            sp.arc = arc;
            sp.node = (int)i;
            sp.corridor = B.corridor;
            sp.speed = B.vEnd;
            pts.push_back(sp);
        }
    }
    length = arc;
    if (pts.size() < 4) return;
    // Smooth the curvature over about ten metres. A Hermite through nodes
    // that sit a few metres apart with divergent tangents throws a spike
    // the real line does not have - one of them asked for 18 km/h in the
    // middle of a 200 km/h sweeper - and a driver is not a point following
    // a formula, it is a car whose path smooths a kink out anyway.
    {
        const size_t np = pts.size();
        const int half = std::max(1, (int)(5.f / step));
        std::vector<float> sm(np, 0.f);
        for (size_t i = 0; i < np; i++) {
            float acc = 0.f; int cnt = 0;
            for (int d = -half; d <= half; d++) {
                acc += pts[(i + np + (size_t)(d + (int)np)) % np].curvature;
                cnt++;
            }
            sm[i] = acc / (float)cnt;
        }
        // Clamp to a radius a car can actually use. At ROC_GT3's node 38
        // the line arrives heading one way and leaves 104 degrees around
        // over a 28 m chord, and EVERY cubic through those endpoints puts
        // nearly all of that turn into the first few metres - 2 m of
        // radius, which asks a race car for 20 km/h in the middle of a
        // straight. The engine's own curve between nodes is not decoded;
        // this is a reconstruction, so where the reconstruction says
        // something no racing line contains, it is the reconstruction that
        // is wrong. 10 m is a hairpin.
        // A RACE LINE is clamped at a 10 m radius because its tight spots
        // are reconstruction artefacts. A ROUTE's are real: the lane graph
        // genuinely doubles back on itself where a one-way street meets
        // its return, and a bot that plans for 10 m through a 4 m U-turn
        // arrives twice as fast as it can turn and runs eleven metres wide.
        const float kMax = closed ? (1.f / 10.f) : (1.f / 3.5f);
        for (size_t i = 0; i < np; i++)
            pts[i].curvature = std::max(-kMax, std::min(kMax, sm[i]));
    }
}

// From a plain polyline. Tangents are the average of the chords either
// side, which is the only thing a route from the road graph offers; the
// Hermite then rounds the corners the lane chaining leaves square.
bool Spline::build(const std::vector<std::array<float,3>>& in, float corridor) {
    nodes.clear();
    pts.clear();
    hasSpeeds = false;
    closed = false;
    path = "<route>";
    if (in.size() < 2) return false;
    for (size_t i = 0; i < in.size(); i++) {
        SplineNode nd;
        for (int k = 0; k < 3; k++) nd.pos[k] = in[i][k];
        nd.corridor = corridor;
        const std::array<float,3>& a = in[i > 0 ? i - 1 : 0];
        const std::array<float,3>& b = in[i + 1 < in.size() ? i + 1 : i];
        float t[3] = {b[0]-a[0], b[1]-a[1], b[2]-a[2]};
        const float l = std::sqrt(t[0]*t[0] + t[1]*t[1] + t[2]*t[2]);
        if (l > 1e-5f) for (int k = 0; k < 3; k++) nd.tan[k] = t[k] / l;
        nodes.push_back(nd);
    }
    resample();
    return pts.size() >= 4;
}

int Spline::indexAt(float s) const {
    if (pts.empty()) return 0;
    if (closed) {
        while (s < 0) s += length;
        while (s >= length) s -= length;
    } else {
        if (s < 0) s = 0;
        if (s > length) s = length;
    }
    int lo = 0, hi = (int)pts.size() - 1;
    while (lo < hi) {
        const int mid = (lo + hi + 1) / 2;
        if (pts[(size_t)mid].arc <= s) lo = mid; else hi = mid - 1;
    }
    return lo;
}

void Spline::sample(float s, float pos[3], float tan[3]) const {
    if (pts.empty()) return;
    const int i = indexAt(s);
    const size_t a = (size_t)i;
    size_t b = (a + 1) % pts.size();
    if (!closed && b == 0) b = a;
    const float segStart = pts[a].arc;
    const float segEnd = (b == 0 ? length : pts[b].arc);
    const float segLen = segEnd - segStart;
    float t = segLen > 1e-4f ? (s - segStart) / segLen : 0.f;
    if (t < 0) t = 0; else if (t > 1) t = 1;
    for (int k = 0; k < 3; k++) {
        pos[k] = pts[a].pos[k] + t * (pts[b].pos[k] - pts[a].pos[k]);
        tan[k] = pts[a].tan[k] + t * (pts[b].tan[k] - pts[a].tan[k]);
    }
    const float nl = std::sqrt(tan[0]*tan[0] + tan[1]*tan[1] + tan[2]*tan[2]);
    if (nl > 1e-6f) for (int k = 0; k < 3; k++) tan[k] /= nl;
}

float Spline::project(const float p[3], float* lateral,
                      float hint, float window) const {
    float bestS = 0.f, bestD2 = 1e30f, bestLat = 0.f;
    const size_t n = pts.size();
    if (n < 2) { if (lateral) *lateral = 0.f; return 0.f; }
    size_t first = 0, count = n;
    if (hint >= 0.f && window > 0.f && window * 2.f < length && closed) {
        const int lo = indexAt(hint - window);
        const int hi = indexAt(hint + window);
        first = (size_t)lo;
        count = (size_t)((hi - lo + (int)n) % (int)n) + 1;
    }
    for (size_t k0 = 0; k0 < count; k0++) {
        const size_t i = (first + k0) % n;
        const size_t j = (i + 1) % n;
        if (!closed && j == 0) continue;      // no closing segment
        const float ax = pts[i].pos[0], az = pts[i].pos[2];
        const float bx = pts[j].pos[0], bz = pts[j].pos[2];
        const float ex = bx - ax, ez = bz - az;
        const float e2 = ex*ex + ez*ez;
        if (e2 < 1e-9f) continue;
        float t = ((p[0] - ax) * ex + (p[2] - az) * ez) / e2;
        if (t < 0) t = 0; else if (t > 1) t = 1;
        const float cx = ax + t * ex, cz = az + t * ez;
        const float dx = p[0] - cx, dz = p[2] - cz;
        const float d2 = dx*dx + dz*dz;
        if (d2 >= bestD2) continue;
        bestD2 = d2;
        const float segLen = (j == 0 ? length : pts[j].arc) - pts[i].arc;
        bestS = pts[i].arc + t * segLen;
        // The signed distance to the CLOSEST POINT, not the perpendicular
        // distance to the segment's infinite line. They differ wherever t
        // was clamped - past the end of an open route, most of all - and
        // taking the perpendicular there reported a car twenty metres past
        // the finish as one metre off the line.
        const float d = std::sqrt(d2);
        const float side = (ez * dx - ex * dz);
        bestLat = side < 0 ? -d : d;
    }
    // Too far from everything the hint covers: the car is lost, so look at
    // the whole line rather than pinning it to a window it has left.
    if (count < n && bestD2 > 60.f * 60.f)
        return project(p, lateral, -1.f, 0.f);
    if (lateral) *lateral = bestLat;
    return bestS;
}

float Spline::speedAt(float s) const {
    if (!hasSpeeds || pts.empty()) return -1.f;
    return pts[(size_t)indexAt(s)].speed;
}

float Spline::curvatureAt(float s) const {
    if (pts.empty()) return 0.f;
    return pts[(size_t)indexAt(s)].curvature;
}

float Spline::corridorAt(float s) const {
    if (pts.empty()) return 10.f;
    return pts[(size_t)indexAt(s)].corridor;
}

} // namespace slrr
