#include "traffic.h"
#include "ground.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace slrr {

namespace {

// Two path ends belong to the same junction when they are this close. The
// .trc stores lane endpoints as plain floats and the chainer already joined
// anything within 0.5 m, so what is left are genuine street corners.
// How far apart two lane ends may be and still be the same junction.
// Raising it from 1 m to 3 m takes the road graph from 998 connected
// components to 131, and from 91% of path ends in the largest to 99%; past
// 3 m nothing further joins (5 m gives 130 components), so 3 m is where the
// data stops arguing. At 1 m a third of random street-race pairs had no
// route at all, not because the city is disconnected but because junctions
// whose ends sit two metres apart were not junctions.
const float kJoinTol = 3.0f;

float dist2(const float* a, const float* b) {
    const float dx = a[0]-b[0], dy = a[1]-b[1], dz = a[2]-b[2];
    return dx*dx + dy*dy + dz*dz;
}

} // namespace

TrafficSim& trafficSim() { static TrafficSim s; return s; }

float TrafficSim::randf() {
    // xorshift32: the sim has to be repeatable run to run, so it carries its
    // own generator rather than touching rand().
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return (float)(rng & 0xFFFFFF) / 16777216.f;
}

void TrafficSim::clear() {
    cars.clear();
    halts.clear();
    std::fill(junctionOwner.begin(), junctionOwner.end(), 0);
    stats = Stats{};
}

void TrafficSim::bind(const GroundNet& n) {
    net = &n;
    junctions.clear();
    endJunction.assign(n.paths.size() * 2, -1);
    junctionOwner.clear();

    // Bucket the path ends on a 2 m grid so this is linear rather than
    // quadratic - 5,430 paths is 10,860 ends.
    struct Key { int x, y, z; bool operator<(const Key& o) const {
        return x != o.x ? x < o.x : (y != o.y ? y < o.y : z < o.z); } };
    std::map<Key, std::vector<int>> grid;
    auto cell = [](const float* p) {
        return Key{(int)std::floor(p[0] / 2.f), (int)std::floor(p[1] / 2.f),
                   (int)std::floor(p[2] / 2.f)};
    };
    std::vector<std::array<float,3>> endPos(n.paths.size() * 2);
    for (size_t i = 0; i < n.paths.size(); i++) {
        const RoadPath& rp = n.paths[i];
        if (rp.pts.empty()) continue;
        const GVec& a = rp.pts.front();
        const GVec& b = rp.pts.back();
        endPos[i*2+0] = {a.x, a.y, a.z};
        endPos[i*2+1] = {b.x, b.y, b.z};
        grid[cell(endPos[i*2+0].data())].push_back((int)i*2+0);
        grid[cell(endPos[i*2+1].data())].push_back((int)i*2+1);
    }

    const float tol2 = kJoinTol * kJoinTol;
    for (size_t e = 0; e < endPos.size(); e++) {
        if (endJunction[e] != -1) continue;
        if (n.paths[e/2].pts.empty()) continue;
        Junction j;
        j.pos[0] = endPos[e][0]; j.pos[1] = endPos[e][1]; j.pos[2] = endPos[e][2];
        const Key c = cell(endPos[e].data());
        for (int dx = -1; dx <= 1; dx++)
        for (int dy = -1; dy <= 1; dy++)
        for (int dz = -1; dz <= 1; dz++) {
            auto it = grid.find(Key{c.x+dx, c.y+dy, c.z+dz});
            if (it == grid.end()) continue;
            for (int o : it->second) {
                if (endJunction[o] != -1) continue;
                if (dist2(endPos[e].data(), endPos[o].data()) > tol2) continue;
                endJunction[o] = (int)junctions.size();
                j.ends.push_back(o);
            }
        }
        junctions.push_back(std::move(j));
    }
    junctionOwner.assign(junctions.size(), 0);
}

float TrafficSim::toPathEnd(const TrafficCar& c) const {
    if (!net || c.path < 0 || (size_t)c.path >= net->paths.size()) return 1e9f;
    const RoadPath& rp = net->paths[(size_t)c.path];
    return c.dir > 0 ? (rp.length - c.arc) : c.arc;
}

int TrafficSim::endJunctionAhead(const TrafficCar& c) const {
    if (c.path < 0) return -1;
    const int e = c.path * 2 + (c.dir > 0 ? 1 : 0);
    if (e < 0 || (size_t)e >= endJunction.size()) return -1;
    return endJunction[(size_t)e];
}

void TrafficSim::releaseJunction(TrafficCar& c) {
    if (c.holds >= 0 && (size_t)c.holds < junctionOwner.size()
        && junctionOwner[(size_t)c.holds] == c.id)
        junctionOwner[(size_t)c.holds] = 0;
    c.holds = -1;
}

int TrafficSim::pickExit(int fromPath, int fromEnd) {
    // fromEnd is the end the car ARRIVED at. Leaving means taking another end
    // at the same junction and driving away from it.
    const int e = fromPath * 2 + fromEnd;
    if (e < 0 || (size_t)e >= endJunction.size()) return -1;
    const int ji = endJunction[e];
    if (ji < 0) return -1;
    const Junction& j = junctions[(size_t)ji];
    // Prefer anything but a U-turn; fall back to one when the road is a stub,
    // which is what a real driver does at a dead end.
    // A lane is one-way, so a car may only JOIN one at its start - end 0.
    // Leaving by end 1 means driving backwards up it, and that is where the
    // head-on overlaps were coming from: spawning everything dir=+1 is no use
    // if the junction then hands a car the wrong end of the next lane.
    int pick = -1, seen = 0;
    for (int o : j.ends) {
        if (o == e || (o % 2) != 0) continue;
        seen++;
        if (randf() * (float)seen < 1.f) pick = o;   // reservoir sample
    }
    if (pick < 0) {
        // Nothing leaves this junction forwards. Take any exit rather than
        // strand the car, and accept driving against that lane's winding.
        for (int o : j.ends) {
            if (o == e) continue;
            seen++;
            if (randf() * (float)seen < 1.f) pick = o;
        }
    }
    if (pick < 0) pick = e;                          // dead end: turn around
    return pick;
}

void TrafficSim::place(TrafficCar& c) {
    if (!net || c.path < 0 || (size_t)c.path >= net->paths.size()) return;
    const RoadPath& rp = net->paths[(size_t)c.path];
    if (rp.pts.size() < 2) return;
    float s = c.arc;
    if (s < 0) s = 0;
    if (s > rp.length) s = rp.length;
    size_t i = 1;
    while (i + 1 < rp.s.size() && rp.s[i] < s) i++;
    const float s0 = rp.s[i-1], s1 = rp.s[i];
    const float t = (s1 > s0) ? (s - s0) / (s1 - s0) : 0.f;
    const GVec& a = rp.pts[i-1];
    const GVec& b = rp.pts[i];
    float p[3] = {a.x + (b.x-a.x)*t, a.y + (b.y-a.y)*t, a.z + (b.z-a.z)*t};
    float d[3] = {b.x-a.x, b.y-a.y, b.z-a.z};
    const float dl = std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
    if (dl > 1e-5f) { d[0]/=dl; d[1]/=dl; d[2]/=dl; }
    if (c.dir < 0) { d[0] = -d[0]; d[1] = -d[1]; d[2] = -d[2]; }
    // Right of travel, in the ground plane. Keeping both directions on one
    // polyline means the two streams have to be pushed apart by hand, or
    // oncoming cars drive through each other down the centreline.
    const float rx =  d[2], rz = -d[0];
    const float rl = std::sqrt(rx*rx + rz*rz);
    const float ox = rl > 1e-5f ? rx/rl : 0.f;
    const float oz = rl > 1e-5f ? rz/rl : 0.f;
    c.pos[0] = p[0] + ox * c.lane;
    c.pos[1] = p[1];
    c.pos[2] = p[2] + oz * c.lane;
    c.fwd[0] = d[0]; c.fwd[1] = d[1]; c.fwd[2] = d[2];
    c.yaw = std::atan2(d[0], d[2]);
}

// Is this spot free, in the world? Checking only the chosen path's arc is not
// enough: the .trc keeps each lane separately and some run barely a metre
// apart, so two cars on "different lanes" can be spawned inside each other -
// and car following keeps a gap, it never opens one, so they stay that way
// for the whole run. Every persistent overlap in the fleet was a pair like
// that, on paths 2483 and 2484.
static bool spotClear(const std::vector<TrafficCar>& cars,
                      const TrafficCar& probe, float metres) {
    const float r2 = metres * metres;
    for (const TrafficCar& o : cars) {
        if (o.id == probe.id) continue;
        if (std::fabs(o.pos[1] - probe.pos[1]) > 2.0f) continue;
        const float ex = o.pos[0]-probe.pos[0], ez = o.pos[2]-probe.pos[2];
        if (ex*ex + ez*ez < r2) return false;
    }
    return true;
}

int TrafficSim::spawn(int n, uint32_t carPack, uint32_t carId,
                      float cruiseMin, float cruiseMax) {
    if (!net || net->paths.empty() || n <= 0) return 0;
    const int first = nextId;
    for (int k = 0; k < n; k++) {
        TrafficCar c;
        c.id = nextId++;
        c.carPack = carPack; c.carId = carId;
        for (int tries = 0; tries < 24; tries++) {
            const int p = (int)(randf() * (float)net->paths.size());
            if ((size_t)p >= net->paths.size()) continue;
            if (net->paths[(size_t)p].length < 12.f) continue;
            c.path = p;
            break;
        }
        if (c.path < 0) { nextId--; break; }
        // Spread them out. Dropping cars at random arcs put two on the same
        // stretch 0.2 m apart - the sim then held that gap for ever, because
        // car following only keeps a gap, it never opens one.
        bool placed = false;
        for (int tries = 0; tries < 16 && !placed; tries++) {
            c.arc = randf() * net->paths[(size_t)c.path].length;
            // A lane is ONE-WAY. Both directions on one polyline would be
            // a road; these are lanes, so the opposing stream is the adjacent
            // path, which winds the other way of its own accord.
            c.dir = 1;
            place(c);
            placed = spotClear(cars, c, 12.f);
        }
        if (!placed) { nextId--; continue; }
        c.cruise = cruiseMin + randf() * (cruiseMax - cruiseMin);
        c.speed = c.cruise;
        place(c);
        cars.push_back(c);
    }
    return first;
}

int TrafficSim::spawnNear(const float centre[3], float radius, int n,
                          uint32_t carPack, uint32_t carId,
                          float cruiseMin, float cruiseMax) {
    if (!net || net->paths.empty() || n <= 0) return 0;
    // Which paths come within radius. Testing every vertex would be exact but
    // the chained paths are long; every fourth point catches everything that
    // matters at city scale.
    std::vector<int> near;
    const float r2 = radius * radius;
    for (size_t i = 0; i < net->paths.size(); i++) {
        const RoadPath& rp = net->paths[i];
        if (rp.pts.size() < 2 || rp.length < 12.f) continue;
        for (size_t k = 0; k < rp.pts.size(); k += 4) {
            const float dx = rp.pts[k].x - centre[0];
            const float dz = rp.pts[k].z - centre[2];
            if (dx*dx + dz*dz <= r2) { near.push_back((int)i); break; }
        }
    }
    if (near.empty()) return 0;

    const int first = nextId;
    for (int k = 0; k < n; k++) {
        TrafficCar c;
        c.id = nextId++;
        c.carPack = carPack; c.carId = carId;
        bool placed = false;
        for (int tries = 0; tries < 24 && !placed; tries++) {
            c.path = near[(size_t)(randf() * (float)near.size()) % near.size()];
            c.arc = randf() * net->paths[(size_t)c.path].length;
            c.dir = 1;                       // a lane is one-way
            place(c);
            placed = spotClear(cars, c, 12.f);
        }
        if (!placed) { nextId--; continue; }
        c.cruise = cruiseMin + randf() * (cruiseMax - cruiseMin);
        c.speed = c.cruise;
        place(c);
        cars.push_back(c);
    }
    return first;
}

// Keeps the fleet round a moving centre: a car that has fallen further
// behind than `keep` is put back on a road between `minDist` and `radius`
// of it. The engine does the same - its traffic only exists near the player.
int TrafficSim::follow(const float centre[3], float keep, float radius, float minDist) {
    if (!net || net->paths.empty()) return 0;
    std::vector<int> near;
    int moved = 0;
    for (TrafficCar& c : cars) {
        if (!c.alive) continue;
        const float dx = c.pos[0] - centre[0], dz = c.pos[2] - centre[2];
        if (dx*dx + dz*dz <= keep * keep) continue;
        if (near.empty()) {
            const float r2 = radius * radius;
            for (size_t i = 0; i < net->paths.size(); i++) {
                const RoadPath& rp = net->paths[i];
                if (rp.pts.size() < 2 || rp.length < 12.f) continue;
                for (size_t k = 0; k < rp.pts.size(); k += 4) {
                    const float ex = rp.pts[k].x - centre[0], ez = rp.pts[k].z - centre[2];
                    if (ex*ex + ez*ez <= r2) { near.push_back((int)i); break; }
                }
            }
            if (near.empty()) return 0;
        }
        TrafficCar t = c;
        for (int tries = 0; tries < 16; tries++) {
            t.path = near[(size_t)(randf() * (float)near.size()) % near.size()];
            t.arc = randf() * net->paths[(size_t)t.path].length;
            t.dir = 1;
            place(t);
            const float ex = t.pos[0] - centre[0], ez = t.pos[2] - centre[2];
            const float d2 = ex*ex + ez*ez;
            if (d2 < minDist * minDist || d2 > radius * radius) continue;
            if (!spotClear(cars, t, 12.f)) continue;
            releaseJunction(c);
            t.holds = -1; t.waiting = false; t.speed = t.cruise;
            c = t; moved++;
            break;
        }
    }
    return moved;
}

int TrafficSim::spawnAt(const GVec& at, uint32_t carPack, uint32_t carId,
                        float cruise) {
    if (!net) return 0;
    const Projection pr = net->project(at);
    if (!pr.ok) return 0;
    TrafficCar c;
    c.id = nextId++;
    c.carPack = carPack; c.carId = carId;
    c.path = pr.path;
    c.arc = pr.arc;
    c.dir = 1;
    c.cruise = cruise;
    c.speed = cruise;
    place(c);
    cars.push_back(c);
    return c.id;
}

bool TrafficSim::remove(int id) {
    for (size_t i = 0; i < cars.size(); i++)
        if (cars[i].id == id) { cars.erase(cars.begin() + (long)i); return true; }
    return false;
}

TrafficCar* TrafficSim::find(int id) {
    for (TrafficCar& c : cars) if (c.id == id) return &c;
    return nullptr;
}

size_t TrafficSim::aliveCount() const {
    size_t n = 0;
    for (const TrafficCar& c : cars) if (c.alive) n++;
    return n;
}

bool TrafficSim::halted(const TrafficCar& c) const {
    for (const Halt& h : halts) {
        if (h.isCross) {
            const float dx = c.pos[0]-h.a[0], dz = c.pos[2]-h.a[2];
            if (dx*dx + dz*dz <= h.radius*h.radius) return true;
        } else {
            const float ax = h.a[0], az = h.a[2], bx = h.b[0], bz = h.b[2];
            const float vx = bx-ax, vz = bz-az;
            const float L2 = vx*vx + vz*vz;
            float t = L2 > 1e-5f ? ((c.pos[0]-ax)*vx + (c.pos[2]-az)*vz) / L2 : 0.f;
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            const float dx = c.pos[0] - (ax + vx*t), dz = c.pos[2] - (az + vz*t);
            if (dx*dx + dz*dz <= 64.f) return true;
        }
    }
    return false;
}

void TrafficSim::buildGrid() {
    grid.clear();
    for (size_t i = 0; i < cars.size(); i++) {
        const TrafficCar& c = cars[i];
        if (!c.alive) continue;
        grid[{(int)std::floor(c.pos[0]/16.f), (int)std::floor(c.pos[2]/16.f)}]
            .push_back((int)i);
    }
}

float TrafficSim::gapAhead(const TrafficCar& c) const {
    // What is in front of this car, measured in the WORLD rather than along
    // its own path. Matching on path and direction alone was the cheap
    // version, and it missed the case that actually collides: the .trc keeps
    // each lane as its own polyline, and some run barely a metre apart, so
    // two cars with different path numbers can be in the same strip of road.
    // Every remaining overlap after the one-way fix was exactly that - paths
    // 2483 and 2484, side by side, cars 0.9 m apart.
    //
    // A car counts as ahead when it sits within half a lane laterally and in
    // front longitudinally, both measured on this car's heading.
    float best = 1e9f;
    const int gx = (int)std::floor(c.pos[0]/16.f);
    const int gz = (int)std::floor(c.pos[2]/16.f);
    for (int dx = -1; dx <= 1; dx++)
    for (int dz = -1; dz <= 1; dz++) {
        auto it = grid.find({gx+dx, gz+dz});
        if (it == grid.end()) continue;
        for (int oi : it->second) {
            const TrafficCar& o = cars[(size_t)oi];
            if (o.id == c.id) continue;
            if (std::fabs(o.pos[1] - c.pos[1]) > 2.0f) continue;   // other deck
            // Only cars going the SAME way are followed. Lanes here can be a
            // metre apart, so an oncoming car is often "ahead" by this test -
            // and braking for it is wrong: it passes. Treating oncoming
            // traffic as an obstacle stopped cars dead in the road and the
            // pile-ups behind them made the overlaps six times worse.
            if (o.fwd[0]*c.fwd[0] + o.fwd[2]*c.fwd[2] <= 0.f) continue;
            const float ex = o.pos[0]-c.pos[0], ez = o.pos[2]-c.pos[2];
            const float along = ex*c.fwd[0] + ez*c.fwd[2];
            if (along <= 0.f) continue;                            // behind
            const float across = std::fabs(ex*c.fwd[2] - ez*c.fwd[0]);
            if (across > 1.9f) continue;                           // another lane
            if (along < best) best = along;
        }
    }
    // The cars the host drives (the player, a race's rival). Whatever way
    // they point: one stopped across the lane, or spun round to face the
    // traffic, is still in the road, and a traffic car that does not brake
    // for it pushes it backwards down the street at its own cruising speed.
    for (const auto& o : obstacles) {
        if (std::fabs(o[1] - c.pos[1]) > 2.0f) continue;
        const float ex = o[0]-c.pos[0], ez = o[2]-c.pos[2];
        const float along = ex*c.fwd[0] + ez*c.fwd[2];
        if (along <= 0.f) continue;
        const float across = std::fabs(ex*c.fwd[2] - ez*c.fwd[0]);
        if (across > 2.2f) continue;
        if (along < best) best = along;
    }
    return best;
}

// Two cars overlap when their footprints intersect. A full oriented-box test
// is more than this needs: comparing the separation along and across the
// heading against the half-extents counts collisions honestly.
void TrafficSim::measureOverlaps(float carLen, float carWide) {
    stats.overlaps = 0;
    stats.worstOverlap = 0.f;
    const float cell = carLen;
    std::map<std::pair<int,int>, std::vector<const TrafficCar*>> grid;
    for (const TrafficCar& c : cars) {
        if (!c.alive) continue;
        grid[{(int)std::floor(c.pos[0]/cell), (int)std::floor(c.pos[2]/cell)}]
            .push_back(&c);
    }
    for (const auto& kv : grid) {
        for (int dx = 0; dx <= 1; dx++)
        for (int dz = (dx ? -1 : 0); dz <= 1; dz++) {
            auto it = grid.find({kv.first.first + dx, kv.first.second + dz});
            if (it == grid.end()) continue;
            for (const TrafficCar* a : kv.second)
                for (const TrafficCar* b : it->second) {
                    if (a >= b) continue;
                    // Different levels are not a collision. The city has a
                    // bridge to the north island and several underpasses, and
                    // in plan view those roads cross; a car two metres above
                    // another is on the deck, not inside it.
                    if (std::fabs(a->pos[1] - b->pos[1]) > 2.0f) continue;
                    const float dxp = a->pos[0]-b->pos[0];
                    const float dzp = a->pos[2]-b->pos[2];
                    const float d = std::sqrt(dxp*dxp + dzp*dzp);
                    const float along = std::fabs(dxp*a->fwd[0] + dzp*a->fwd[2]);
                    const float across = std::sqrt(std::max(0.f, d*d - along*along));
                    if (along < carLen && across < carWide) {
                        stats.overlaps++;
                        stats.worstOverlap = std::max(stats.worstOverlap,
                            std::min(carLen - along, carWide - across));
                        if (getenv("SLRR_OVERLAP_DEBUG") && stats.overlaps < 8)
                            std::fprintf(stderr,
                                "  overlap: #%d path %d dir %+d arc %.1f v=%.1f"
                                " | #%d path %d dir %+d arc %.1f v=%.1f"
                                " | along %.2f across %.2f dy %.2f\n",
                                a->id, a->path, a->dir, a->arc, a->speed,
                                b->id, b->path, b->dir, b->arc, b->speed,
                                along, across, a->pos[1]-b->pos[1]);
                    }
                }
        }
    }
}

void TrafficSim::step(float dt) {
    if (!net || dt <= 0.f) return;
    const size_t keepOverlaps = stats.overlaps;
    const float keepWorst = stats.worstOverlap;
    stats = Stats{};
    stats.overlaps = keepOverlaps;
    stats.worstOverlap = keepWorst;
    const float kAccel = 3.5f;        // m/s^2
    const float kBrake = 7.0f;
    const float kMinGap = 7.0f;       // metres, bumper target
    float sumSpeed = 0.f;
    float minGap = 1e9f;
    buildGrid();

    for (TrafficCar& c : cars) {
        if (!c.alive || c.path < 0) continue;
        float want = c.cruise;
        if (c.behaviour == 1) want = 0.f;            // parked / held
        if (halted(c)) want = 0.f;

        // Car following, with a headway that scales with speed. A fixed band
        // let a car close from 7 m to touching, because 7 m/s^2 of braking
        // from 14 m/s needs 14 m of road.
        const float gap = gapAhead(c);
        if (gap < 1e8f) {
            minGap = std::min(minGap, gap);
            const float safe = kMinGap + c.speed * 1.6f;
            if (gap < safe) want = std::min(want, c.speed * (gap / safe) * 0.8f);
            if (gap < kMinGap) want = 0.f;
        }

        // Junction arbitration. Approaching the end of its path a car claims
        // the junction; anything else arriving waits at the mouth. Without
        // this the streams simply drive through one another, because the
        // .trc's paths meet at a point and carry no priority of their own.
        c.waiting = false;
        const float toEnd = toPathEnd(c);
        const int ja = endJunctionAhead(c);
        if (ja >= 0 && (size_t)ja < junctionOwner.size()
            && junctions[(size_t)ja].ends.size() > 2) {
            const float kClaim = 14.f;
            if (toEnd < kClaim) {
                if (junctionOwner[(size_t)ja] == 0) {
                    junctionOwner[(size_t)ja] = c.id;
                    c.holds = ja;
                } else if (junctionOwner[(size_t)ja] != c.id) {
                    const float stopAt = 5.f;
                    if (toEnd < stopAt) want = 0.f;
                    else want = std::min(want, (toEnd - stopAt) * 0.5f);
                    c.waiting = true;
                    stats.waitingAtJunction++;
                }
            }
        } else if (c.holds >= 0 && toEnd > 20.f) {
            releaseJunction(c);
        }

        if (c.speed < want) c.speed = std::min(want, c.speed + kAccel * dt);
        else                c.speed = std::max(want, c.speed - kBrake * dt);
        if (c.speed < 0.f) c.speed = 0.f;

        c.arc += (float)c.dir * c.speed * dt;
        stats.totalDistance += c.speed * dt;

        const RoadPath& rp = net->paths[(size_t)c.path];
        int hitEnd = -1;
        if (c.arc > rp.length) hitEnd = 1;
        else if (c.arc < 0.f)  hitEnd = 0;
        if (hitEnd >= 0) {
            const float over = (hitEnd == 1) ? (c.arc - rp.length) : -c.arc;
            const int exit = pickExit(c.path, hitEnd);
            if (exit < 0) {
                // No junction here at all - the road simply ends. Turn round
                // rather than stranding the car off the network.
                releaseJunction(c);
                stats.strandedNoExit++;
                c.dir = -c.dir;
                c.arc = (hitEnd == 1) ? rp.length - over : over;
            } else {
                const int np = exit / 2, ne = exit % 2;
                const RoadPath& nrp = net->paths[(size_t)np];
                // Leaving by end 0 means driving forwards along that path;
                // leaving by end 1 means driving backwards along it.
                const int ndir = (ne == 0) ? 1 : -1;
                float narc = (ne == 0) ? over : nrp.length - over;
                if (narc < 0) narc = 0;
                if (narc > nrp.length) narc = nrp.length;

                // Is the mouth of that road clear? Dropping onto an occupied
                // spot is how cars ended up 3 m apart centre to centre - that
                // is inside each other, since a car is about 4 m long.
                // Deliberately an ARC test on the target lane, not a world
                // one: a world radius here blocks on crossing traffic too,
                // and a car held at a junction mouth IS the obstacle, so the
                // queue it creates is worse than the collision it avoids.
                bool blocked = false;
                for (const TrafficCar& o : cars) {
                    if (o.id == c.id || o.path != np || o.dir != ndir) continue;
                    if (std::fabs(o.arc - narc) < 9.f) { blocked = true; break; }
                }
                if (blocked) {
                    c.arc = (hitEnd == 1) ? rp.length : 0.f;
                    c.speed = 0.f;
                    c.waiting = true;
                    stats.waitingAtJunction++;
                } else {
                    stats.junctionsTaken++;
                    releaseJunction(c);      // crossed it; the claim is spent
                    c.path = np;
                    c.arc = narc;
                    c.dir = ndir;
                }
            }
        }
        place(c);
        sumSpeed += c.speed;
        if (c.speed > 0.5f) stats.moving++; else stats.stopped++;
    }
    stats.cars = cars.size();
    stats.meanSpeed = cars.empty() ? 0.f : sumSpeed / (float)cars.size();
    stats.minGap = (minGap > 1e8f) ? 0.f : minGap;
}

} // namespace slrr
