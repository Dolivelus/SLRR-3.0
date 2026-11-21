#include "ped.h"
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <map>
#include <utility>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace slrr {

namespace {

// A-P, one letter per nibble, high nibble first.
bool decodeBlob(const std::string& s, std::vector<uint8_t>& out) {
    if (s.size() % 2) return false;
    out.clear();
    out.reserve(s.size() / 2);
    for (size_t i = 0; i + 1 < s.size(); i += 2) {
        const int hi = s[i] - 'A', lo = s[i+1] - 'A';
        if (hi < 0 || hi > 15 || lo < 0 || lo > 15) return false;
        out.push_back((uint8_t)(hi * 16 + lo));
    }
    return true;
}

float asF(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }

} // namespace

WalkNet& walkNet() { static WalkNet n; return n; }
PedSim&  pedSim()  { static PedSim s; return s; }

bool WalkNet::load(const std::string& path, std::string* err) {
    std::ifstream in(path);
    if (!in) { if (err) *err = "cannot open " + path; return false; }
    cells.clear();
    byId.clear();
    totalArea = 0.f;
    std::string line;
    size_t maxId = 0;
    struct Raw { int id; float box[6]; std::vector<uint32_t> u; };
    std::vector<Raw> raws;
    while (std::getline(in, line)) {
        const size_t semi = line.find(';');
        if (semi == std::string::npos) continue;
        std::string head = line.substr(0, semi);
        std::string blob = line.substr(semi + 1);
        while (!blob.empty() && (blob.back() == '\r' || blob.back() == '\n'))
            blob.pop_back();
        const size_t sp = head.find_last_of(' ');
        if (sp == std::string::npos) continue;
        Raw r;
        r.id = std::atoi(head.c_str() + sp + 1);
        std::string coords = head.substr(0, sp);
        for (char& ch : coords) if (ch == ',') ch = ' ';
        std::istringstream cs(coords);
        for (int k = 0; k < 6; k++) if (!(cs >> r.box[k])) { r.id = -1; break; }
        if (r.id < 0) continue;
        std::vector<uint8_t> bytes;
        if (!decodeBlob(blob, bytes) || bytes.size() % 4) continue;
        r.u.resize(bytes.size() / 4);
        std::memcpy(r.u.data(), bytes.data(), bytes.size());
        if (r.u.empty() || r.u[0] != bytes.size() - 4) continue;
        maxId = std::max(maxId, (size_t)r.id);
        raws.push_back(std::move(r));
    }
    if (raws.empty()) { if (err) *err = "no cells in " + path; return false; }

    byId.assign(maxId + 1, -1);
    size_t rjShort = 0, rjFewEdges = 0, rjLoop = 0, rjBox = 0, rjCentroid = 0;
    for (const Raw& r : raws) {
        // Decode every record and let the GEOMETRY decide what is a cell,
        // rather than a size cutoff. A box bigger than its own polygon is a
        // BVH node; a polygon that fills its box is a pavement. The two
        // checks below - polygon inside the box, centroid inside the polygon
        // - are what separates them, and they are the same checks the host
        // reports, so nothing is kept that has not been verified.
        if (r.u.size() < 6) { rjShort++; continue; }
        const float ox = asF(r.u[1]), oz = asF(r.u[2]);

        WalkCell c;
        c.id = r.id;
        for (int k = 0; k < 6; k++) c.box[k] = r.box[k];
        // The record's box is not a surface, it is a fixed 5.5 m slab AROUND
        // the walk surface: probing the map geometry under 166 cells spread
        // across the city puts the pavement at box.minY + 2.465 m with a
        // standard deviation of 2 cm, and the slab height is 5.500 m in 155
        // of those 166. So the engine builds it as surface + [-2.5, +3.0] -
        // 2.5 m of room below for kerbs and steps, 3 m of headroom above -
        // and the walk height is the floor plus 2.5. Standing a figure on
        // box.minY instead buried it 2.5 m under the pavement.
        c.y = r.box[1] + 2.5f;
        // Collect the edge records, then CHAIN them. They are not stored in
        // loop order: cell 1's four edges are P1->P2, P3->P1, P4->P3, P2->P4,
        // so taking the start points as written gives P1,P3,P4,P2 - a bow-tie
        // rather than the quadrilateral P1->P2->P4->P3. Walking that polygon
        // put a fifth of the pedestrians outside their own cell.
        struct Edge { float ax, az, bx, bz; int to; };
        std::vector<Edge> es;
        for (size_t k = 1; k + 4 < r.u.size(); ) {
            if (r.u[k] == 21 || r.u[k] == 22) {
                Edge e;
                e.to = (r.u[k] == 21 && r.u[k-1] != 0xFFFFFFFFu) ? (int)r.u[k-1] : -1;
                e.ax = ox + asF(r.u[k+1]); e.az = oz + asF(r.u[k+2]);
                e.bx = ox + asF(r.u[k+3]); e.bz = oz + asF(r.u[k+4]);
                es.push_back(e);
                k += 5;
            } else {
                k++;
            }
        }
        if (es.size() < 3) { rjFewEdges++; continue; }
        {
            std::vector<bool> used(es.size(), false);
            size_t cur = 0;
            used[0] = true;
            c.px.push_back(es[0].ax); c.pz.push_back(es[0].az);
            c.edgeTo.push_back(es[0].to);
            for (size_t step = 1; step < es.size(); step++) {
                const float ex = es[cur].bx, ez = es[cur].bz;
                size_t next = es.size();
                float best = 0.25f;                 // 0.5 m, squared
                for (size_t j = 0; j < es.size(); j++) {
                    if (used[j]) continue;
                    const float dx = es[j].ax - ex, dz = es[j].az - ez;
                    const float d2 = dx*dx + dz*dz;
                    if (d2 < best) { best = d2; next = j; }
                }
                if (next == es.size()) break;        // loop does not close
                used[next] = true;
                cur = next;
                c.px.push_back(es[cur].ax); c.pz.push_back(es[cur].az);
                c.edgeTo.push_back(es[cur].to);
            }
            if (c.px.size() != es.size()) { rjLoop++; continue; }  // not a clean loop
        }
        if (c.px.size() < 3) continue;
        double sx = 0, sz = 0;
        for (size_t k = 0; k < c.px.size(); k++) { sx += c.px[k]; sz += c.pz[k]; }
        c.cx = (float)(sx / (double)c.px.size());
        c.cz = (float)(sz / (double)c.px.size());
        // Shoelace. The density the script sets is per square metre, so the
        // fleet size comes from pavement area, not from a count of cells.
        double a2 = 0;
        for (size_t k = 0, j = c.px.size() - 1; k < c.px.size(); j = k++)
            a2 += (double)c.px[j] * c.pz[k] - (double)c.px[k] * c.pz[j];
        c.area = (float)std::fabs(a2 * 0.5);
        // Reject anything whose polygon does not sit in its own box, or
        // whose centroid falls outside it. That drops the BVH nodes (their
        // edges are world-space fragments, not a loop around the node) and
        // keeps every genuine walkable cell.
        bool ok = true;
        for (size_t k = 0; k < c.px.size() && ok; k++)
            if (c.px[k] < c.box[0] - 2.f || c.px[k] > c.box[3] + 2.f ||
                c.pz[k] < c.box[2] - 2.f || c.pz[k] > c.box[5] + 2.f) ok = false;
        if (!ok) { rjBox++; continue; }
        if (!inside(c, c.cx, c.cz)) { rjCentroid++; continue; }
        totalArea += c.area;
        byId[(size_t)r.id] = (int)cells.size();
        cells.push_back(std::move(c));
    }
    if (getenv("SLRR_WALK_DEBUG"))
        std::fprintf(stderr,
            "  walk: %zu records, kept %zu; rejected short %zu, <3 edges %zu,"
            " open loop %zu, outside box %zu, bad centroid %zu\n",
            raws.size(), cells.size(), rjShort, rjFewEdges, rjLoop, rjBox, rjCentroid);
    if (cells.empty()) { if (err) *err = "no leaf cells decoded"; return false; }
    buildAdjacency();
    return true;
}

// Who borders whom, from the POLYGONS rather than from the file.
//
// The walk mesh carries a per-edge link field and it is not decoded: the
// values are in range and look like cell ids, but following them is one-way
// almost everywhere and lands a pedestrian hundreds of metres across the
// map. None of that matters for walking. Two cells are neighbours when they
// share an edge, and the polygons are already in world space, so the
// adjacency is a property of the geometry and needs no format knowledge.
//
// Edges are keyed on their two endpoints rounded to the centimetre and put
// in a canonical order, so the same wall seen from either side hashes the
// same way. A third cell claiming the same edge is ignored rather than
// overwriting, because a walk surface is a manifold and a triple edge is bad
// data, not a junction.
size_t WalkNet::buildAdjacency() {
    struct Key {
        int64_t a, b;
        bool operator<(const Key& o) const {
            return a != o.a ? a < o.a : b < o.b;
        }
    };
    auto quant = [](float x, float z) -> int64_t {
        const int64_t qx = (int64_t)std::llround(x * 100.0);
        const int64_t qz = (int64_t)std::llround(z * 100.0);
        return (qx << 32) ^ (qz & 0xFFFFFFFFll);
    };
    std::map<Key, std::pair<int,int>> seen;      // edge -> (cell, edgeIndex)
    for (size_t ci = 0; ci < cells.size(); ci++) {
        WalkCell& c = cells[ci];
        c.edgeNbr.assign(c.px.size(), -1);
    }
    size_t linked = 0;
    for (size_t ci = 0; ci < cells.size(); ci++) {
        WalkCell& c = cells[ci];
        const size_t n = c.px.size();
        for (size_t e = 0; e < n; e++) {
            const size_t e2 = (e + 1) % n;
            int64_t k1 = quant(c.px[e],  c.pz[e]);
            int64_t k2 = quant(c.px[e2], c.pz[e2]);
            if (k1 == k2) continue;                  // degenerate
            Key k{ std::min(k1, k2), std::max(k1, k2) };
            auto it = seen.find(k);
            if (it == seen.end()) { seen.emplace(k, std::make_pair((int)ci, (int)e)); continue; }
            const int oc = it->second.first, oe = it->second.second;
            if (oc == (int)ci) continue;
            if (cells[(size_t)oc].edgeNbr[(size_t)oe] >= 0) continue;   // already paired
            c.edgeNbr[e] = oc;
            cells[(size_t)oc].edgeNbr[(size_t)oe] = (int)ci;
            linked += 2;
        }
    }

    // About one edge in twelve pairs up this way; the rest are genuine
    // boundaries of the walkable surface. A probe that steps out through an
    // unmatched edge and asks which cell it landed in was tried here and
    // found nothing at any step from 0.3 m to 8 m, so the remaining cells do
    // not merely fail to share vertices - they do not abut at all. Bridging
    // them would be inventing ground, and it is left undone until there is
    // something in the data that says where a crossing belongs.
    return linked;
}

bool WalkNet::inside(const WalkCell& c, float x, float z) const {
    // Ray crossing. The polygons are convex in the data, but this does not
    // assume it.
    bool in = false;
    const size_t n = c.px.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        if (((c.pz[i] > z) != (c.pz[j] > z)) &&
            (x < (c.px[j] - c.px[i]) * (z - c.pz[i]) / (c.pz[j] - c.pz[i]) + c.px[i]))
            in = !in;
    }
    return in;
}

void PedSim::bind(const WalkNet& n) { net = &n; }

void PedSim::clear() { peds.clear(); stats = Stats{}; }

float PedSim::randf() {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return (float)(rng & 0xFFFFFF) / 16777216.f;
}

// A point inside the cell: the centroid pulled a random way towards a vertex,
// which stays inside for a convex polygon and is cheap.
void PedSim::pickTarget(Pedestrian& p) {
    if (!net || p.cell < 0) return;
    const WalkCell& c = net->cells[(size_t)p.cell];
    p.tgt[1] = c.y;
    // Not every cell is convex, so a point between the centroid and a vertex
    // is not guaranteed to be inside - about a fifth of the pedestrians were
    // walking out through a reflex corner. Test it, and fall back to the
    // centroid, which is inside for all 929 decoded cells.
    for (int tries = 0; tries < 8; tries++) {
        const size_t v = (size_t)(randf() * (float)c.px.size()) % c.px.size();
        const float t = 0.10f + randf() * 0.5f;
        const float x = c.cx + (c.px[v] - c.cx) * t;
        const float z = c.cz + (c.pz[v] - c.cz) * t;
        if (net->inside(c, x, z)) { p.tgt[0] = x; p.tgt[2] = z; return; }
    }
    p.tgt[0] = c.cx;
    p.tgt[2] = c.cz;
}

int PedSim::spawn(int n) {
    if (!net || net->cells.empty() || n <= 0) return 0;
    const int first = nextId;
    for (int k = 0; k < n; k++) {
        Pedestrian p;
        p.id = nextId++;
        p.cell = (int)(randf() * (float)net->cells.size()) % (int)net->cells.size();
        const WalkCell& c = net->cells[(size_t)p.cell];
        p.pos[0] = c.cx; p.pos[1] = c.y; p.pos[2] = c.cz;
        p.speed = 1.0f + randf() * 0.7f;
        if (!types.empty()) {
            const size_t t = (size_t)p.id % types.size();
            p.typePack = types[t].first; p.typeId = types[t].second;
        }
        pickTarget(p);
        peds.push_back(p);
    }
    return first;
}

int PedSim::spawnNear(const float centre[3], float radius, int n) {
    if (!net || net->cells.empty() || n <= 0) return 0;
    std::vector<int> near;
    const float r2 = radius * radius;
    for (size_t i = 0; i < net->cells.size(); i++) {
        const float dx = net->cells[i].cx - centre[0];
        const float dz = net->cells[i].cz - centre[2];
        if (dx*dx + dz*dz <= r2) near.push_back((int)i);
    }
    if (near.empty()) return 0;
    const int first = nextId;
    for (int k = 0; k < n; k++) {
        Pedestrian p;
        p.id = nextId++;
        p.cell = near[(size_t)(randf() * (float)near.size()) % near.size()];
        const WalkCell& c = net->cells[(size_t)p.cell];
        // Spread them over the cell rather than stacking on its centroid.
        p.pos[0] = c.cx; p.pos[1] = c.y; p.pos[2] = c.cz;
        for (int tries = 0; tries < 8; tries++) {
            const size_t v = (size_t)(randf() * (float)c.px.size()) % c.px.size();
            const float t = randf() * 0.7f;
            const float x = c.cx + (c.px[v] - c.cx) * t;
            const float z = c.cz + (c.pz[v] - c.cz) * t;
            if (net->inside(c, x, z)) { p.pos[0] = x; p.pos[2] = z; break; }
        }
        p.speed = 1.0f + randf() * 0.7f;
        if (!types.empty()) {
            const size_t ti = (size_t)p.id % types.size();
            p.typePack = types[ti].first; p.typeId = types[ti].second;
        }
        pickTarget(p);
        peds.push_back(p);
    }
    return first;
}

// The crowd follows the player the same way the traffic does.
int PedSim::follow(const float centre[3], float keep, float radius, float minDist) {
    if (!net || net->cells.empty()) return 0;
    std::vector<int> near;
    int moved = 0;
    for (Pedestrian& p : peds) {
        if (!p.alive) continue;
        const float dx = p.pos[0] - centre[0], dz = p.pos[2] - centre[2];
        if (dx*dx + dz*dz <= keep * keep) continue;
        if (near.empty()) {
            for (size_t i = 0; i < net->cells.size(); i++) {
                const float ex = net->cells[i].cx - centre[0], ez = net->cells[i].cz - centre[2];
                const float d2 = ex*ex + ez*ez;
                if (d2 <= radius * radius && d2 >= minDist * minDist) near.push_back((int)i);
            }
            if (near.empty()) return 0;
        }
        p.cell = near[(size_t)(randf() * (float)near.size()) % near.size()];
        const WalkCell& c = net->cells[(size_t)p.cell];
        p.pos[0] = c.cx; p.pos[1] = c.y; p.pos[2] = c.cz;
        pickTarget(p);
        moved++;
    }
    return moved;
}

void PedSim::step(float dt) {
    if (!net || dt <= 0.f) return;
    stats = Stats{};
    float sum = 0.f;
    for (Pedestrian& p : peds) {
        if (!p.alive || p.cell < 0) continue;
        float dx = p.tgt[0] - p.pos[0], dz = p.tgt[2] - p.pos[2];
        float d = std::sqrt(dx*dx + dz*dz);
        if (d < 0.35f) {
            // Arrived. Either wander on inside this cell, or take a portal.
            const WalkCell& c = net->cells[(size_t)p.cell];
            int portal = -1, portalEdge = -1, seen = 0;
            for (size_t e = 0; e < c.edgeTo.size(); e++) {
                // The GEOMETRIC neighbour, not the file's link field.
                const int ni = e < c.edgeNbr.size() ? c.edgeNbr[e] : -1;
                if (ni < 0) continue;              // a wall
                seen++;
                if (randf() * (float)seen < 1.f) { portal = ni; portalEdge = (int)e; }
            }
            // Portals are on, and they come from the polygons. The file's
            // own link field is still undecoded - the values are in range
            // and look like cell ids, but following them is one-way almost
            // everywhere and throws a pedestrian hundreds of metres across
            // the map. Shared-edge adjacency needs none of that: the
            // polygons are in world space, so two cells are neighbours when
            // their outlines meet, and a pedestrian crossing that edge is
            // walking over ground it can see. SLRR_PED_NOPORTALS=1 pins
            // everyone in their spawn polygon again.
            static const bool kPortals = getenv("SLRR_PED_NOPORTALS") == nullptr;
            if (kPortals && portal >= 0 && randf() < 0.5f) {
                // Step THROUGH the portal, not just into the next cell's
                // bookkeeping: the pedestrian is standing in the old polygon,
                // so changing `cell` alone leaves it outside its own cell
                // until it happens to walk there. Put it on the shared edge,
                // nudged towards the new centroid.
                const size_t e = (size_t)portalEdge;
                const size_t e2 = (e + 1) % c.px.size();
                const WalkCell& nc = net->cells[(size_t)portal];
                const float mx = (c.px[e] + c.px[e2]) * 0.5f;
                const float mz = (c.pz[e] + c.pz[e2]) * 0.5f;
                p.pos[0] = mx + (nc.cx - mx) * 0.12f;
                p.pos[2] = mz + (nc.cz - mz) * 0.12f;
                p.cell = portal;
                stats.crossings++;
            }
            pickTarget(p);
            dx = p.tgt[0] - p.pos[0]; dz = p.tgt[2] - p.pos[2];
            d = std::sqrt(dx*dx + dz*dz);
        }
        if (d > 1e-4f) {
            const float s = std::min(p.speed * dt, d);
            p.pos[0] += dx / d * s;
            p.pos[2] += dz / d * s;
            p.walked += s;
            p.yaw = std::atan2(dx, dz);
            sum += p.speed;
            stats.walking++;
        }
        p.pos[1] = net->cells[(size_t)p.cell].y;
        if (!net->inside(net->cells[(size_t)p.cell], p.pos[0], p.pos[2])) {
            stats.offMesh++;
            if (getenv("SLRR_PED_DEBUG") && stats.offMesh < 5) {
                const WalkCell& c = net->cells[(size_t)p.cell];
                std::fprintf(stderr,
                    "  off: ped %d cell %d (%zu pts) pos (%.2f,%.2f) centroid (%.2f,%.2f)"
                    " centroid-inside=%d tgt (%.2f,%.2f)\n",
                    p.id, c.id, c.px.size(), p.pos[0], p.pos[2], c.cx, c.cz,
                    (int)net->inside(c, c.cx, c.cz), p.tgt[0], p.tgt[2]);
            }
        }
    }
    stats.peds = peds.size();
    stats.meanSpeed = peds.empty() ? 0.f : sum / (float)peds.size();
}

} // namespace slrr
