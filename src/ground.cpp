#include "ground.h"
#include <queue>
#include <map>
#include <algorithm>
#include "traffic.h"
#include "ped.h"
#include "node.h"
#include "vm.h"
#include "rpk.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <map>
#include <vector>
#include <algorithm>

namespace slrr {

// The route the map was last asked about (getStartDirection routes it):
// RenderRef.plotRoute draws "the route" without naming one, and every caller
// asks for a start direction between the same two points first.
std::vector<GVec>& groundLastRouteRef() { static std::vector<GVec> r; return r; }


// --------------------------------------------------------------- geometry

void RoadPath::finish() {
    s.assign(pts.size(), 0.f);
    length = 0.f;
    for (size_t i = 1; i < pts.size(); i++) {
        const float dx = pts[i].x - pts[i-1].x;
        const float dy = pts[i].y - pts[i-1].y;
        const float dz = pts[i].z - pts[i-1].z;
        length += std::sqrt(dx*dx + dy*dy + dz*dz);
        s[i] = length;
    }
}

static float dist2(const GVec& a, const GVec& b) {
    const float dx = a.x-b.x, dy = a.y-b.y, dz = a.z-b.z;
    return dx*dx + dy*dy + dz*dz;
}

int GroundNet::nearestCross(const GVec& p, float want) const {
    // The second argument is a TARGET DISTANCE, not a search radius: the
    // crossing returned is the one whose distance from `p` is closest to
    // `want`. Three call sites settle it. City.prepareNightRace does
    //
    //     pS = map.getNearestCross(posStart);        // 1-arg
    //     pF = map.getNearestCross(pS, 150);         // 2-arg
    //     dirS = map.getStartDirection(pS, pF);
    //
    // and under a radius reading pF would come back as pS itself - a drag
    // race from a point to that same point, with no direction to be had.
    // Valocity.enter's demo branch loops
    //
    //     do { finish = map.getNearestCross(posStart, 500 + random()*1000); }
    //     while (map.getStartDirection(posStart, finish) == null);
    //
    // which under a radius reading is deterministic in posStart and so spins
    // forever whenever the first answer is unroutable. Track.changeCamTV
    // passes 0, where both readings give the nearest crossing. So: nearest
    // crossing TO A DISTANCE, and `want` <= 0 degenerates to plain nearest.
    int best = -1;
    float bestErr = 0.f;
    for (size_t i = 0; i < crossings.size(); i++) {
        const float d = std::sqrt(dist2(p, crossings[i]));
        const float err = (want > 0.f) ? std::fabs(d - want) : d;
        if (best < 0 || err < bestErr) { best = (int)i; bestErr = err; }
    }
    return best;
}

Projection GroundNet::project(const GVec& p) const {
    Projection r;
    float bestD2 = 0.f;
    for (size_t pi = 0; pi < paths.size(); pi++) {
        const RoadPath& rp = paths[pi];
        for (size_t i = 1; i < rp.pts.size(); i++) {
            const GVec& a = rp.pts[i-1];
            const GVec& b = rp.pts[i];
            const float ex = b.x-a.x, ey = b.y-a.y, ez = b.z-a.z;
            const float e2 = ex*ex + ey*ey + ez*ez;
            float t = 0.f;
            if (e2 > 0.f)
                t = ((p.x-a.x)*ex + (p.y-a.y)*ey + (p.z-a.z)*ez) / e2;
            if (t < 0.f) t = 0.f;
            if (t > 1.f) t = 1.f;
            GVec q{ a.x + ex*t, a.y + ey*t, a.z + ez*t };
            const float d2 = dist2(p, q);
            if (!r.ok || d2 < bestD2) {
                bestD2 = d2;
                r.ok = true;
                r.path = (int)pi;
                r.point = q;
                const float el = std::sqrt(e2);
                r.tangent = (el > 0.f) ? GVec{ ex/el, ey/el, ez/el } : GVec{};
                r.arc = rp.s[i-1] + el * t;
                r.dist = std::sqrt(d2);
            }
        }
    }
    return r;
}

bool GroundNet::loadText(const std::string& file, std::string* err) {
    std::ifstream in(file);
    if (!in) { if (err) *err = "cannot open " + file; return false; }
    GroundNet tmp;
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        lineNo++;
        // strip a comment and surrounding space
        const size_t h = line.find('#');
        if (h != std::string::npos) line.erase(h);
        std::istringstream ls(line);
        std::string kw;
        if (!(ls >> kw)) continue;                    // blank
        if (kw == "path") {
            tmp.paths.emplace_back();
        } else if (kw == "cross" || kw == "pt") {
            float x, y, z;
            if (!(ls >> x >> y >> z)) {
                if (err) *err = file + ":" + std::to_string(lineNo)
                              + ": expected three numbers after '" + kw + "'";
                return false;
            }
            if (kw == "cross") tmp.crossings.push_back(GVec{x, y, z});
            else {
                if (tmp.paths.empty()) {
                    if (err) *err = file + ":" + std::to_string(lineNo)
                                  + ": 'pt' before any 'path'";
                    return false;
                }
                tmp.paths.back().pts.push_back(GVec{x, y, z});
            }
        } else {
            if (err) *err = file + ":" + std::to_string(lineNo)
                          + ": unknown keyword '" + kw + "'";
            return false;
        }
    }
    for (RoadPath& rp : tmp.paths) rp.finish();
    *this = tmp;                                      // all-or-nothing
    return true;
}

GroundNet& groundNet() {
    static GroundNet g;
    return g;
}

RoadRouter& groundRouter() {
    static RoadRouter r;
    static size_t boundPaths = (size_t)-1;
    const GroundNet& n = groundNet();
    if (!r.bound() || boundPaths != n.paths.size()) {
        r.bind(n);
        boundPaths = n.paths.size();
    }
    return r;
}

// --------------------------------------------------------- script plumbing
//
// The engine reads coordinates out of the argument by NAMED FIELD: the
// disassembly of every one of these natives calls the by-name field getter
// with the literals "x", "y" and "z" (0x006136F4..0x006136FC and neighbours).
// So the argument is duck-typed - anything carrying x/y/z works, not only
// java.lang.Vector3 - and the host reads it the same way.

static bool readVec(Value v, GVec* out) {
    if (v.t != VT::Obj || !v.o || !v.o->cls) return false;
    const char* names[3] = { "x", "y", "z" };
    float* dst[3] = { &out->x, &out->y, &out->z };
    // ALL THREE must be present. Accepting a partial read would quietly treat
    // a java.lang.Ypr - which carries y, p, r - as the vector (0, y, 0), and a
    // plausible-looking wrong coordinate is worse than a declined call. An
    // object that is not vector-shaped is not a vector.
    for (int i = 0; i < 3; i++) {
        auto it = v.o->cls->fieldSlot.find(names[i]);
        if (it == v.o->cls->fieldSlot.end()) return false;
        if ((size_t)it->second >= v.o->fields.size()) return false;
        *dst[i] = v.o->fields[it->second].asF();
    }
    return true;
}

static void setF(Obj* o, const char* n, float f) {
    if (!o || !o->cls) return;
    auto it = o->cls->fieldSlot.find(n);
    if (it == o->cls->fieldSlot.end()) return;
    if ((size_t)it->second < o->fields.size())
        o->fields[it->second] = Value::ofFlt(f);
}

static Obj* makeVec(VM& vm, const GVec& v) {
    Class* c = vm.find("java.lang.Vector3");
    if (!c) return nullptr;
    Obj* o = vm.alloc(c);
    setF(o, "x", v.x); setF(o, "y", v.y); setF(o, "z", v.z);
    return o;
}

// --------------------------------------------------------------- the state

struct GroundState {
    // setFog(int colour, float near, float far). From Drag_Track.java:
    //     map.setFog( 0x00A0B0B0, 0.0, 1000.0 );
    bool  fogSet = false;
    int   fogColour = 0;
    float fogNear = 0.f, fogFar = 0.f;

    struct Traffic { int id; int kind; GVec at; float a, b, c; bool halted; };
    std::vector<Traffic> traffic;
    int nextTrafficId = 1;

    struct Halt { GVec a, b; float radius; bool isCross; };
    std::vector<Halt> halts;

    float pedestrianDensity = 0.f;
    float waterHeight = 0.f;
    bool  waterSet = false;
};

static GroundState& gs() { static GroundState s; return s; }

void groundResetState() { gs() = GroundState(); }

// Read-only accessors for the test mode.
bool  groundFogSet()      { return gs().fogSet; }
int   groundFogColour()   { return gs().fogColour; }
float groundFogNear()     { return gs().fogNear; }
float groundFogFar()      { return gs().fogFar; }
size_t groundTrafficCount() { return gs().traffic.size(); }
size_t groundHaltCount()    { return gs().halts.size(); }

// ------------------------------------------------------------- the natives

void groundEnsureNetworkFor(Value self);

void installGroundNatives(VM& vm) {
    const char* P = "java.util.resource.GroundRef.";
    auto key = [P](const char* rest) { return std::string(P) + rest; };

    // --- fog. Presentation state: stored so a renderer backend has somewhere
    // to read it, the same arrangement as SfxTable.
    vm.registerNative(key("setFog(IFF)V"),
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() >= 3) {
                gs().fogSet = true;
                gs().fogColour = a[0].asI();
                gs().fogNear = a[1].asF();
                gs().fogFar  = a[2].asF();
            }
            return Value::nil();
        });

    // --- road queries. Every one returns the engine's no-result value when
    // the network is empty: null for the object returns, which is what
    // `xor eax,eax; ret` at 0x00483E4F does.

    // getNearestCross(Vector3) and getNearestCross(Vector3, float): the second
    // argument bounds the search. Returns a NEW Vector3 - the disassembly
    // constructs one at 0x00613700 and writes x/y/z into it.
    auto nearest = [](VM& v, Value, std::vector<Value>& a) {
        GVec p;
        if (a.empty() || !readVec(a[0], &p)) {
            if (getenv("SLRR_ROAD_TRACE")) { std::printf("[road] nearestCross from no position\n"); std::fflush(stdout); }
            return Value::nil();
        }
        const float radius = (a.size() >= 2) ? a[1].asF() : 0.f;
        const int i = groundNet().nearestCross(p, radius);
        if (getenv("SLRR_ROAD_TRACE")) {
            std::printf("[road] nearestCross (%.0f,%.0f) want %.0f -> %s\n",
                        p.x, p.z, radius, i < 0 ? "none" : "ok");
            std::fflush(stdout);
        }
        if (i < 0) return Value::nil();
        Obj* o = makeVec(v, groundNet().crossings[(size_t)i]);
        return o ? Value::ofObj(o) : Value::nil();
    };
    vm.registerNative(key("getNearestCross(Ljava.lang.Vector3;)Ljava.lang.Vector3;"),
                      nearest);
    vm.registerNative(key("getNearestCross(Ljava.lang.Vector3;F)Ljava.lang.Vector3;"),
                      nearest);

    // getStartDirection(from, to): which way to point a car standing at
    // `from` so that it faces the way to `to`, and NULL when there is no way
    // to get there. Both halves matter:
    //
    //   * City.startRace builds the whole grid out of this one vector - the
    //     two starting slots are `from +- 1.75 m` across it and the chase
    //     camera sits 7 m along it - so it has to be the direction of the
    //     ROUTE, not the tangent of whichever lane `from` happens to sit on.
    //     Those differ by 180 degrees half the time, which would launch both
    //     cars backwards down the street.
    //   * Valocity.enter's demo branch loops `do { pick a crossing } while
    //     (getStartDirection(posStart, finish) == null)`, so null is the
    //     engine's "that finish is not reachable" answer and is what makes
    //     the loop terminate on a routable pick.
    //
    // So: route it, and take the heading of the first leg.
    vm.registerNative(
        key("getStartDirection(Ljava.lang.Vector3;Ljava.lang.Vector3;)Ljava.lang.Vector3;"),
        [](VM& v, Value, std::vector<Value>& a) {
            GVec from, to;
            if (a.size() < 2 || !readVec(a[0], &from) || !readVec(a[1], &to))
                return Value::nil();
            const RoadRoute r = groundRouter().route(from, to);
            if (r.ok) groundLastRouteRef() = r.pts;
            if (getenv("SLRR_ROAD_TRACE")) {
                const float dx = to.x-from.x, dz = to.z-from.z;
                std::printf("[road] startDir (%.0f,%.0f)->(%.0f,%.0f) %.0f m : %s\n",
                            from.x, from.z, to.x, to.z,
                            std::sqrt(dx*dx+dz*dz), r.ok ? "routed" : "NO ROUTE");
                std::fflush(stdout);
            }
            if (!r.ok || r.pts.size() < 2) return Value::nil();
            // The heading over the first 8 m of the route: one lane end can
            // be a metre or two off its neighbour, so a single segment is
            // noisy, and a whole route bends.
            GVec d {};
            const GVec& p0 = r.pts.front();
            for (size_t i = 1; i < r.pts.size(); i++) {
                d.x = r.pts[i].x - p0.x;
                d.y = r.pts[i].y - p0.y;
                d.z = r.pts[i].z - p0.z;
                if (d.x*d.x + d.z*d.z >= 8.f * 8.f) break;
            }
            const float len = std::sqrt(d.x*d.x + d.y*d.y + d.z*d.z);
            if (len < 1e-4f) return Value::nil();
            d.x /= len; d.y /= len; d.z /= len;
            if (getenv("SLRR_ROAD_TRACE")) std::printf("[road]   start direction %.2f %.2f %.2f\n", d.x, d.y, d.z);
            Obj* o = makeVec(v, d);
            return o ? Value::ofObj(o) : Value::nil();
        });

    // getRouteLength(from, to): decoded at 0x00483750 as the ABSOLUTE
    // DIFFERENCE of the two points' distances along a route - two route
    // queries, then `fsub` followed by `fabs`. Not a graph shortest path.
    vm.registerNative(
        key("getRouteLength(Ljava.lang.Vector3;Ljava.lang.Vector3;)F"),
        [](VM&, Value, std::vector<Value>& a) {
            GVec from, to;
            if (a.size() < 2 || !readVec(a[0], &from) || !readVec(a[1], &to))
                return Value::ofFlt(0.f);
            const Projection pf = groundNet().project(from);
            const Projection pt = groundNet().project(to);
            if (!pf.ok || !pt.ok) return Value::ofFlt(0.f);
            return Value::ofFlt(std::fabs(pt.arc - pf.arc));
        });

    // alignToRoad(Vector3) -> Vector3[]. The disassembly at 0x00483E60
    // constructs TWO java.lang.Vector3 (0x0061372C and 0x0061374C) and builds
    // an array, so the result is two elements: where on the road, and which
    // way it runs.
    vm.registerNative(key("alignToRoad(Ljava.lang.Vector3;)[Ljava.lang.Vector3;"),
        [](VM& v, Value, std::vector<Value>& a) {
            GVec p;
            if (a.empty() || !readVec(a[0], &p)) return Value::nil();
            const Projection pr = groundNet().project(p);
            if (!pr.ok) return Value::nil();
            Arr* arr = v.allocArr("java.lang.Vector3", 2);
            if (!arr) return Value::nil();
            Obj* pos = makeVec(v, pr.point);
            Obj* dir = makeVec(v, pr.tangent);
            if (!pos || !dir) return Value::nil();
            arr->v[0] = Value::ofObj(pos);
            arr->v[1] = Value::ofObj(dir);
            return Value::ofArr(arr);
        });

    // --- traffic. The engine runs the AI; what is reproducible here is the
    // bookkeeping: identities handed out, removals, and the halt regions. A
    // script that adds traffic, keeps the returned id and later deletes or
    // halts it behaves correctly against this.
    // --- traffic.
    //
    // The engine drives these itself; the script's whole half of the contract
    // is "put N of this car on the roads and give me a handle". So the
    // bookkeeping below is kept (ids handed out, removals, halt regions) and
    // the cars are now actually simulated on the network - see traffic.cpp.
    //
    // The arguments: Valocity.enter calls addTraffic(car, 80, 2, 5, 2) and
    // addTraffic(car, 30, 2, 10, 2), always with the same 2 ... 2 around a
    // middle value of 5 or 10. Declared (GameRef, int, float, float, float).
    // The count is unambiguous. The middle float is taken as the cruise
    // speed in m/s - 5 and 10 are 18 and 36 km/h, which is what city traffic
    // in this game moves at - and the two 2s as a spread around it. If that
    // reading is wrong it is wrong only in how fast the cars go.
    auto carRefOf = [](const Value& v, uint32_t* pack, uint32_t* id) {
        *pack = 0; *id = 0;
        if (v.t == VT::Rid) { *pack = v.ridPack; *id = v.ridId; return; }
        if (v.t == VT::Obj && v.o) {
            if (const NodeState* n = nodeOf(v)) { *pack = n->ridPack; *id = n->ridId; }
        }
    };
    vm.registerNative(key("addTrafficN(Ljava.util.resource.GameRef;IFFF)I"),
        [carRefOf](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 2) return Value::ofInt(0);
            if (getenv("SLRR_TRAFFIC_ARGS")) {
                uint32_t dp = 0, di = 0;
                carRefOf(a[0], &dp, &di);
                std::fprintf(stderr, "addTrafficN rid %04x:%04x n=%d args:",
                             dp, di, a[1].asI());
                for (const Value& v : a)
                    std::fprintf(stderr, "  t=%d i=%d f=%g", (int)v.t, v.i, v.f);
                std::fprintf(stderr, "\n");
            }
            uint32_t cp = 0, ci = 0;
            carRefOf(a[0], &cp, &ci);
            const int n = a[1].asI();
            const float spread = a.size() >= 3 ? a[2].asF() : 2.f;
            const float cruise = a.size() >= 4 ? a[3].asF() : 8.f;
            const int first = trafficSim().spawn(n, cp, ci,
                                                 std::max(1.f, cruise - spread),
                                                 cruise + spread);
            for (int k = 0; k < n; k++) {
                GroundState::Traffic t{};
                t.id = first + k;
                t.kind = n;
                gs().traffic.push_back(t);
            }
            gs().nextTrafficId = trafficSim().nextId;
            return Value::ofInt(first);
        });
    vm.registerNative(key("addTrafficCar(Ljava.util.resource.GameRef;Ljava.lang.Vector3;)I"),
        [carRefOf](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 2) return Value::ofInt(0);
            uint32_t cp = 0, ci = 0;
            carRefOf(a[0], &cp, &ci);
            GVec at;
            if (!readVec(a[1], &at)) return Value::ofInt(0);
            const int id = trafficSim().spawnAt(at, cp, ci, 8.f);
            if (id) {
                GroundState::Traffic t{};
                t.id = id; t.at = at;
                gs().traffic.push_back(t);
                gs().nextTrafficId = trafficSim().nextId;
            }
            return Value::ofInt(id);
        });
    vm.registerNative(
        key("addTrafficP(Ljava.util.resource.GameRef;Ljava.lang.Vector3;IFFF)I"),
        [carRefOf](VM&, Value, std::vector<Value>& a) {
            GroundState::Traffic t{};
            if (a.size() >= 2) readVec(a[1], &t.at);
            t.kind = (a.size() >= 3) ? a[2].asI() : 0;
            t.a = (a.size() >= 4) ? a[3].asF() : 0.f;
            t.b = (a.size() >= 5) ? a[4].asF() : 0.f;
            t.c = (a.size() >= 6) ? a[5].asF() : 0.f;
            uint32_t cp = 0, ci = 0;
            if (!a.empty()) carRefOf(a[0], &cp, &ci);
            const int id = trafficSim().spawnAt(t.at, cp, ci,
                                                t.b > 0.f ? t.b : 8.f);
            t.id = id ? id : gs().nextTrafficId++;
            gs().traffic.push_back(t);
            gs().nextTrafficId = std::max(gs().nextTrafficId, trafficSim().nextId);
            return Value::ofInt(t.id);
        });
    // --- pedestrians. The demo registers six types and then a density; the
    // engine places and walks them, so that is what ped.cpp does, on the
    // polygons decoded out of city.walk.
    vm.registerNative(key("addPedestrianType(Ljava.util.resource.GameRef;)V"),
        [carRefOf](VM&, Value, std::vector<Value>& a) {
            uint32_t cp = 0, ci = 0;
            if (!a.empty()) carRefOf(a[0], &cp, &ci);
            pedSim().types.emplace_back(cp, ci);
            return Value::nil();
        });
    vm.registerNative(key("remPedestrianType(Ljava.util.resource.GameRef;)V"),
        [carRefOf](VM&, Value, std::vector<Value>& a) {
            uint32_t cp = 0, ci = 0;
            if (!a.empty()) carRefOf(a[0], &cp, &ci);
            for (size_t i = 0; i < pedSim().types.size(); i++)
                if (pedSim().types[i].first == cp && pedSim().types[i].second == ci) {
                    pedSim().types.erase(pedSim().types.begin() + (long)i);
                    break;
                }
            return Value::nil();
        });
    vm.registerNative(key("setPedestrianDensityN(F)V"),
        [](VM&, Value, std::vector<Value>& a) {
            PedSim& ps = pedSim();
            ps.density = a.empty() ? 0.f : a[0].asF();
            // People per SQUARE METRE: Valocity.enter asks for 0.003, which
            // over the city's pavements is a few hundred - a populated street
            // rather than three people in the whole of Valo City, which is
            // what reading it as people-per-cell gives.
            if (ps.net && !ps.net->cells.empty() && ps.peds.empty() && ps.density > 0.f) {
                const int n = (int)(ps.density * ps.net->totalArea);
                ps.spawn(n > 0 ? n : 0);
            }
            return Value::nil();
        });
    vm.registerNative(key("pedestrianDistance(Ljava.lang.Vector3;I)F"),
        [](VM&, Value, std::vector<Value>& a) {
            GVec p;
            if (a.empty() || !readVec(a[0], &p)) return Value::ofFlt(-1.f);
            float best = -1.f;
            for (const Pedestrian& q : pedSim().peds) {
                const float dx = q.pos[0]-p.x, dz = q.pos[2]-p.z;
                const float d = std::sqrt(dx*dx + dz*dz);
                if (best < 0.f || d < best) best = d;
            }
            return Value::ofFlt(best);
        });

    vm.registerNative(key("remTrafficCar(I)V"),
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty()) return Value::nil();
            const int id = a[0].asI();
            trafficSim().remove(id);
            for (size_t i = 0; i < gs().traffic.size(); i++)
                if (gs().traffic[i].id == id) {
                    gs().traffic.erase(gs().traffic.begin() + (long)i);
                    break;
                }
            return Value::nil();
        });
    vm.registerNative(key("setTrafficCarBehaviour(II)V"),
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() >= 2)
                if (TrafficCar* c = trafficSim().find(a[0].asI()))
                    c->behaviour = a[1].asI();
            return Value::nil();
        });
    vm.registerNative(key("notifyTrafficCar(II)I"),
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty()) return Value::ofInt(0);
            return Value::ofInt(trafficSim().find(a[0].asI()) ? 1 : 0);
        });
    vm.registerNative(key("delTraffic()V"),
        [](VM&, Value, std::vector<Value>&) {
            gs().traffic.clear();
            trafficSim().clear();
            return Value::nil();
        });
    vm.registerNative(key("haltTrafficCross(Ljava.lang.Vector3;F)V"),
        [](VM&, Value, std::vector<Value>& a) {
            GroundState::Halt h{};
            h.isCross = true;
            if (!a.empty()) readVec(a[0], &h.a);
            h.radius = (a.size() >= 2) ? a[1].asF() : 0.f;
            gs().halts.push_back(h);
            TrafficSim::Halt th;
            th.isCross = true;
            th.a[0] = h.a.x; th.a[1] = h.a.y; th.a[2] = h.a.z;
            th.radius = h.radius;
            trafficSim().halts.push_back(th);
            return Value::nil();
        });
    vm.registerNative(
        key("haltTrafficPath(Ljava.lang.Vector3;Ljava.lang.Vector3;)V"),
        [](VM&, Value, std::vector<Value>& a) {
            GroundState::Halt h{};
            h.isCross = false;
            if (!a.empty()) readVec(a[0], &h.a);
            if (a.size() >= 2) readVec(a[1], &h.b);
            gs().halts.push_back(h);
            TrafficSim::Halt th;
            th.isCross = false;
            th.a[0] = h.a.x; th.a[1] = h.a.y; th.a[2] = h.a.z;
            th.b[0] = h.b.x; th.b[1] = h.b.y; th.b[2] = h.b.z;
            trafficSim().halts.push_back(th);
            return Value::nil();
        });

    // Every road query above answers from groundNet(). The engine builds a
    // map's network when the map is loaded; the host's test modes load
    // maps/city/ai/city.trc themselves, but the game booted from its menu
    // never did, so QUICKRACE and DEMO asked an empty network for a
    // junction, got null, and looped on it for ever (RaceSetup.enter and
    // Valocity.enter both pick start and finish in a do..while). So each
    // GroundRef native first makes sure the network it reads is the one of
    // the map that GroundRef names: maps/<map>/ai/<map>.trc and .walk.
    std::vector<std::pair<std::string, NativeFn>> mine;
    for (const auto& kv : vm.nativeMap())
        if (kv.first.compare(0, std::strlen(P), P) == 0) mine.push_back({kv.first, kv.second});
    for (auto& kv : mine) {
        NativeFn inner = kv.second;
        vm.registerNative(kv.first, [inner](VM& v, Value self, std::vector<Value>& a) {
            groundEnsureNetworkFor(self);
            return inner(v, self, a);
        });
    }
}

static std::string gNetFile;
void groundNetLoadedFrom(const std::string& trc) { gNetFile = trc; }

void groundEnsureNetworkFor(Value self) {
    NodeState* n = nodeOf(self);
    if (!n || !n->ownerPack) return;
    const RpkPack* pk = static_cast<const RpkPack*>(n->ownerPack);
    std::string base = pk->path;
    for (char& c : base) if (c == '\\') c = '/';
    const size_t sl = base.find_last_of('/');
    if (sl != std::string::npos) base = base.substr(sl + 1);
    if (base.size() > 4) {
        std::string ext = base.substr(base.size() - 4);
        for (char& c : ext) c = (char)std::tolower((unsigned char)c);
        if (ext == ".rpk") base.resize(base.size() - 4);
    }
    if (base.empty()) return;
    const std::string trc = resolveCaseInsensitive(inputRoot(), "maps/" + base + "/ai/" + base + ".trc");
    if (trc.empty()) return;                      // not a map with roads
    if (trc == gNetFile && !groundNet().paths.empty()) return;
    std::string err;
    if (!groundNet().loadTrc(trc, &err)) {
        std::printf("[road] %s: %s\n", trc.c_str(), err.c_str());
        gNetFile = trc;                           // do not retry every call
        return;
    }
    gNetFile = trc;
    trafficSim().clear();
    trafficSim().bind(groundNet());
    const std::string walk = resolveCaseInsensitive(inputRoot(), "maps/" + base + "/ai/" + base + ".walk");
    if (!walk.empty()) {
        std::string werr;
        walkNet().load(walk, &werr);
        pedSim().clear();
        pedSim().bind(walkNet());
    }
    std::printf("[road] %s: %zu paths, %zu crossings (for %s)\n", trc.c_str(),
                groundNet().paths.size(), groundNet().crossings.size(), base.c_str());
}

} // namespace slrr

// --------------------------------------------------------------------- .trc

namespace slrr {

namespace {
TrcStats g_trc;

struct LaneRec {
    float a[3], b[3];
    // The record's two direction vectors are the curve's Hermite tangents
    // at A and at B (derivatives over t = 0..1, so about as long as the
    // lane). A straight lane has them equal and along B - A; a junction
    // connector does not - it leaves A heading one way and arrives at B
    // heading another, and drawn as the chord A-B it cuts the corner across
    // the pavement.
    float ta[3], tb[3];
};

bool finiteAll(const float* v, int n) {
    for (int i = 0; i < n; i++)
        if (!std::isfinite(v[i])) return false;
    return true;
}
} // namespace

static size_t g_curvedLanes = 0;
const TrcStats& lastTrcStats() { return g_trc; }

bool GroundNet::loadTrc(const std::string& path, std::string* err) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { if (err) *err = "cannot open " + path; return false; }
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (n < 64) { std::fclose(f); if (err) *err = path + ": too short"; return false; }
    std::vector<unsigned char> d((size_t)n);
    const size_t got = std::fread(d.data(), 1, (size_t)n, f);
    std::fclose(f);
    if (got != (size_t)n) { if (err) *err = path + ": short read"; return false; }

    // Scan for lane records. The signature is deliberately strict: a 0x01
    // terminator, two endpoints inside a sane world box and a sane distance
    // apart, and the last two floats equal and equal to the length of the
    // direction vector in floats 6..8. A random 57-byte window does not
    // satisfy that.
    std::vector<LaneRec> lanes;
    size_t at = 0;
    while (at + 57 <= d.size()) {
        if (d[at + 56] != 1) { at++; continue; }
        float v[14];
        std::memcpy(v, &d[at], 56);
        if (!finiteAll(v, 14)) { at++; continue; }
        bool inBox = true;
        for (int k = 0; k < 2; k++) {
            const float x = v[k * 3], y = v[k * 3 + 1], z = v[k * 3 + 2];
            if (!(x > -20000 && x < 20000 && y > -500 && y < 2000 && z > -20000 && z < 20000))
                inBox = false;
        }
        if (!inBox) { at++; continue; }
        const float dx = v[3] - v[0], dy = v[4] - v[1], dz = v[5] - v[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(dist > 1.0f && dist < 400.0f)) { at++; continue; }
        const float vl = std::sqrt(v[6] * v[6] + v[7] * v[7] + v[8] * v[8]);
        if (!(v[12] == v[13] && v[12] > 0 && std::fabs(vl - v[12]) < 0.01f * v[12] + 0.01f)) {
            at++;
            continue;
        }
        LaneRec r;
        std::memcpy(r.a, v, 12);
        std::memcpy(r.b, v + 3, 12);
        std::memcpy(r.ta, v + 6, 12);
        std::memcpy(r.tb, v + 9, 12);
        lanes.push_back(r);
        at += 57;
    }
    if (lanes.empty()) { if (err) *err = path + ": no lane records found"; return false; }

    // Chain lanes into polylines on coincident endpoints. A point shared by
    // more than two lane ends is a junction and stops the chain there.
    auto key = [](const float* p) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.2f,%.2f,%.2f", p[0], p[1], p[2]);
        return std::string(buf);
    };
    std::map<std::string, std::vector<std::pair<size_t,int>>> ends;   // key -> (lane, 0=a 1=b)
    for (size_t i = 0; i < lanes.size(); i++) {
        ends[key(lanes[i].a)].push_back({i, 0});
        ends[key(lanes[i].b)].push_back({i, 1});
    }

    clear();
    for (const auto& kv : ends)
        if (kv.second.size() >= 3) {
            const LaneRec& r = lanes[kv.second[0].first];
            const float* p = kv.second[0].second ? r.b : r.a;
            crossings.push_back({p[0], p[1], p[2]});
        }

    std::vector<char> used(lanes.size(), 0);
    auto degree = [&](const float* p) { return ends[key(p)].size(); };
    auto nextFrom = [&](const float* p, size_t skip) -> long {
        auto it = ends.find(key(p));
        if (it == ends.end() || it->second.size() != 2) return -1;
        for (const auto& e : it->second)
            if (e.first != skip && !used[e.first]) return (long)e.first;
        return -1;
    };

    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    float total = 0;
    for (size_t i = 0; i < lanes.size(); i++) {
        if (used[i]) continue;
        // Walk back to an end of this chain first, so the polyline is whole.
        size_t start = i;
        int endSide = 0;
        for (int guard = 0; guard < 100000; guard++) {
            const float* p = endSide ? lanes[start].b : lanes[start].a;
            if (degree(p) != 2) break;
            const long nx = nextFrom(p, start);
            if (nx < 0 || (size_t)nx == i) break;
            const float* na = lanes[(size_t)nx].a;
            endSide = (std::fabs(na[0] - p[0]) < 0.01f && std::fabs(na[1] - p[1]) < 0.01f
                       && std::fabs(na[2] - p[2]) < 0.01f) ? 1 : 0;
            start = (size_t)nx;
            if (start == i) break;
        }

        RoadPath rp;
        size_t cur = start;
        int side = endSide ? 1 : 0;
        for (int guard = 0; guard < 100000; guard++) {
            if (used[cur]) break;
            used[cur] = 1;
            const float* fromP = side ? lanes[cur].b : lanes[cur].a;
            const float* toP   = side ? lanes[cur].a : lanes[cur].b;
            if (rp.pts.empty()) rp.pts.push_back({fromP[0], fromP[1], fromP[2]});
            {
                // The curve between, when it is one. Driven backwards the
                // tangents swap ends and change sign.
                const LaneRec& L = lanes[cur];
                float t0[3], t1[3];
                for (int k = 0; k < 3; k++) {
                    t0[k] = side ? -L.tb[k] : L.ta[k];
                    t1[k] = side ? -L.ta[k] : L.tb[k];
                }
                const float ch[3] = {toP[0]-fromP[0], toP[1]-fromP[1], toP[2]-fromP[2]};
                const float cl = std::sqrt(ch[0]*ch[0] + ch[1]*ch[1] + ch[2]*ch[2]);
                // How far the curve leaves its chord: the Hermite midpoint
                // is the chord's plus (t0 - t1) / 8.
                const float bx = (t0[0]-t1[0]) * 0.125f, bz = (t0[2]-t1[2]) * 0.125f;
                const float bulge = std::sqrt(bx*bx + bz*bz);
                if (bulge > 0.15f && cl > 1.f) {
                    const int n = std::max(2, (int)std::ceil(cl / 2.5f));
                    for (int q = 1; q < n; q++) {
                        const float t = (float)q / n, t2 = t*t, t3 = t2*t;
                        const float h00 = 2*t3 - 3*t2 + 1, h10 = t3 - 2*t2 + t;
                        const float h01 = -2*t3 + 3*t2,    h11 = t3 - t2;
                        rp.pts.push_back({h00*fromP[0] + h10*t0[0] + h01*toP[0] + h11*t1[0],
                                          h00*fromP[1] + h10*t0[1] + h01*toP[1] + h11*t1[1],
                                          h00*fromP[2] + h10*t0[2] + h01*toP[2] + h11*t1[2]});
                    }
                    g_curvedLanes++;
                }
            }
            rp.pts.push_back({toP[0], toP[1], toP[2]});
            if (degree(toP) != 2) break;
            const long nx = nextFrom(toP, cur);
            if (nx < 0) break;
            const float* na = lanes[(size_t)nx].a;
            side = (std::fabs(na[0] - toP[0]) < 0.01f && std::fabs(na[1] - toP[1]) < 0.01f
                    && std::fabs(na[2] - toP[2]) < 0.01f) ? 0 : 1;
            cur = (size_t)nx;
        }
        if (rp.pts.size() < 2) continue;
        rp.finish();
        total += rp.length;
        for (const GVec& p : rp.pts) {
            const float c[3] = {p.x, p.y, p.z};
            for (int k = 0; k < 3; k++) {
                if (c[k] < lo[k]) lo[k] = c[k];
                if (c[k] > hi[k]) hi[k] = c[k];
            }
        }
        paths.push_back(std::move(rp));
    }

    g_trc = TrcStats();
    g_trc.lanes = lanes.size();
    if (getenv("SLRR_ROAD_TRACE")) std::printf("[road] %zu of %zu lanes are curves\n", g_curvedLanes, lanes.size());
    g_trc.paths = paths.size();
    g_trc.crossings = crossings.size();
    g_trc.bytesCovered = lanes.size() * 57;
    g_trc.bytesTotal = d.size();
    g_trc.totalLength = total;
    for (int k = 0; k < 3; k++) { g_trc.lo[k] = lo[k]; g_trc.hi[k] = hi[k]; }
    return true;
}

} // namespace slrr

// ------------------------------------------------------------------ routing

namespace slrr {

float kRoadJoinTol = 3.0f;   // see kJoinTol in traffic.cpp

void RoadRouter::bind(const GroundNet& n) {
    net = &n;
    endJunction.assign(n.paths.size() * 2, -1);
    junctionEnds.clear();

    // Bucket the ends on a 2 m grid, the same way the traffic simulation
    // builds its junctions - 5,430 paths is 10,860 ends and the quadratic
    // version is not worth writing.
    struct Key { int x, y, z; bool operator<(const Key& o) const {
        return x != o.x ? x < o.x : (y != o.y ? y < o.y : z < o.z); } };
    std::map<Key, std::vector<int>> grid;
    auto cell = [](const GVec& p) {
        return Key{(int)std::floor(p.x / 2.f), (int)std::floor(p.y / 2.f),
                   (int)std::floor(p.z / 2.f)};
    };
    auto endPos = [&](int e) -> GVec {
        const RoadPath& rp = n.paths[(size_t)e / 2];
        return (e & 1) ? rp.pts.back() : rp.pts.front();
    };
    for (size_t i = 0; i < n.paths.size(); i++) {
        if (n.paths[i].pts.empty()) continue;
        grid[cell(n.paths[i].pts.front())].push_back((int)i * 2 + 0);
        grid[cell(n.paths[i].pts.back())].push_back((int)i * 2 + 1);
    }
    const float tol2 = kRoadJoinTol * kRoadJoinTol;
    for (size_t e = 0; e < endJunction.size(); e++) {
        if (endJunction[e] != -1) continue;
        if (n.paths[e / 2].pts.empty()) continue;
        const GVec pe = endPos((int)e);
        std::vector<int> mine;
        const Key c = cell(pe);
        for (int dx = -1; dx <= 1; dx++)
        for (int dy = -1; dy <= 1; dy++)
        for (int dz = -1; dz <= 1; dz++) {
            auto it = grid.find(Key{c.x + dx, c.y + dy, c.z + dz});
            if (it == grid.end()) continue;
            for (int o : it->second) {
                if (endJunction[o] != -1) continue;
                const GVec po = endPos(o);
                const float ddx = po.x - pe.x, ddy = po.y - pe.y, ddz = po.z - pe.z;
                if (ddx*ddx + ddy*ddy + ddz*ddz > tol2) continue;
                endJunction[o] = (int)junctionEnds.size();
                mine.push_back(o);
            }
        }
        junctionEnds.push_back(std::move(mine));
    }
}

RoadRoute RoadRouter::route(const GVec& from, const GVec& to) const {
    RoadRoute out;
    if (!net || net->paths.empty()) return out;
    const Projection pa = net->project(from);
    const Projection pb = net->project(to);
    if (!pa.ok || !pb.ok) return out;
    const int pathA = pa.path, pathB = pb.path;

    // Same lane: no graph search, just the stretch between the two arcs.
    auto slice = [&](int path, float s0, float s1, std::vector<GVec>& dst) {
        const RoadPath& rp = net->paths[(size_t)path];
        const bool fwd = s1 >= s0;
        const float lo = fwd ? s0 : s1, hi = fwd ? s1 : s0;
        std::vector<GVec> seg;
        for (size_t i = 0; i < rp.pts.size(); i++)
            if (rp.s[i] > lo + 0.01f && rp.s[i] < hi - 0.01f) seg.push_back(rp.pts[i]);
        if (!fwd) std::reverse(seg.begin(), seg.end());
        for (const GVec& g : seg) dst.push_back(g);
    };
    if (pathA == pathB) {
        out.pts.push_back(pa.point);
        slice(pathA, pa.arc, pb.arc, out.pts);
        out.pts.push_back(pb.point);
    } else {
        // Dijkstra over path ends. Leaving the start lane costs the arc to
        // that end; crossing a junction into another lane costs that lane's
        // whole length, because a one-way lane is entered at one end and
        // left at the other.
        const size_t nEnds = endJunction.size();
        if (nEnds != net->paths.size() * 2) return out;
        std::vector<float> dist(nEnds, 1e30f);
        std::vector<int>   prev(nEnds, -1);
        std::priority_queue<std::pair<float,int>,
                            std::vector<std::pair<float,int>>,
                            std::greater<std::pair<float,int>>> pq;
        const RoadPath& ra = net->paths[(size_t)pathA];
        dist[(size_t)pathA*2+0] = pa.arc;
        dist[(size_t)pathA*2+1] = ra.length - pa.arc;
        pq.push({dist[(size_t)pathA*2+0], pathA*2+0});
        pq.push({dist[(size_t)pathA*2+1], pathA*2+1});
        const int goal0 = pathB*2+0, goal1 = pathB*2+1;
        while (!pq.empty()) {
            const auto top = pq.top(); pq.pop();
            const int e = top.second;
            if (top.first > dist[(size_t)e] + 1e-3f) continue;
            if (e == goal0 || e == goal1) break;
            const int j = endJunction[(size_t)e];
            if (j < 0) continue;
            for (int o : junctionEnds[(size_t)j]) {
                if (o == e) continue;
                // Enter lane o/2 at end o, leave by its other end.
                const int far = (o ^ 1);
                const float nd = top.first + net->paths[(size_t)o/2].length;
                if (nd >= dist[(size_t)far]) continue;
                dist[(size_t)far] = nd;
                prev[(size_t)far] = e;
                pq.push({nd, far});
            }
        }
        int endB = dist[(size_t)goal0] <= dist[(size_t)goal1] ? goal0 : goal1;
        if (dist[(size_t)endB] > 1e29f) return out;
        // Walk back to the start lane.
        std::vector<int> chain;
        for (int e = endB; e != -1; e = prev[(size_t)e]) {
            chain.push_back(e);
            if (e / 2 == pathA) break;
        }
        std::reverse(chain.begin(), chain.end());
        out.pts.push_back(pa.point);
        for (size_t k = 0; k < chain.size(); k++) {
            const int e = chain[k];
            const int path = e / 2;
            const RoadPath& rp = net->paths[(size_t)path];
            if (path == pathA) {
                slice(path, pa.arc, (e & 1) ? rp.length : 0.f, out.pts);
                out.pts.push_back((e & 1) ? rp.pts.back() : rp.pts.front());
            } else if (path == pathB) {
                // Entered at the far end from `e`, drive to the projection.
                const float s0 = (e & 1) ? 0.f : rp.length;
                slice(path, s0, pb.arc, out.pts);
            } else {
                const float s0 = (e & 1) ? 0.f : rp.length;
                slice(path, s0, (e & 1) ? rp.length : 0.f, out.pts);
                out.pts.push_back((e & 1) ? rp.pts.back() : rp.pts.front());
            }
        }
        out.pts.push_back(pb.point);
    }

    // Thin and smooth. Two lanes joined at a junction can have their ends
    // up to the join tolerance apart ACROSS the road, so the raw chain has
    // a sideways jog at every corner; left in, the curve through it is a
    // tight S and the car runs wide. Points closer than 2 m are dropped and
    // the interior is relaxed toward its neighbours, which takes the jogs
    // out without moving the route off the lanes.
    // Dense enough for the bot's spline. Its node tangents are taken from
    // the neighbours, so a 3 m segment beside an 80 m one gets a tangent
    // set by the long one and the curve bulges off the lane in the short
    // one - which is how a route through a junction used to clip the kerb.
    {
        std::vector<GVec> dense;
        dense.reserve(out.pts.size() * 2);
        for (size_t i = 0; i < out.pts.size(); i++) {
            if (i > 0) {
                const GVec& a = out.pts[i-1]; const GVec& b = out.pts[i];
                const float L = std::sqrt(dist2(a, b));
                const int n = (int)std::floor(L / 4.f);
                for (int q = 1; q < n; q++) {
                    const float t = (float)q / n;
                    dense.push_back({a.x + (b.x-a.x)*t, a.y + (b.y-a.y)*t, a.z + (b.z-a.z)*t});
                }
            }
            dense.push_back(out.pts[i]);
        }
        out.pts.swap(dense);
    }
    if (getenv("SLRR_ROUTE_DUMP"))
        for (const GVec& g : out.pts) std::printf("   [route] %.2f %.2f %.2f\n", g.x, g.y, g.z);
    std::vector<GVec> clean;
    for (const GVec& g : out.pts) {
        if (!clean.empty() && clean.size() + 1 < out.pts.size()) {
            const float dx = g.x - clean.back().x, dy = g.y - clean.back().y,
                        dz = g.z - clean.back().z;
            if (dx*dx + dy*dy + dz*dz < 4.0f) continue;
        }
        clean.push_back(g);
    }
    for (int pass = 0; pass < 2 && clean.size() > 3; pass++) {
        std::vector<GVec> sm = clean;
        for (size_t i = 1; i + 1 < clean.size(); i++) {
            sm[i].x = clean[i].x + 0.25f * (0.5f*(clean[i-1].x+clean[i+1].x) - clean[i].x);
            sm[i].y = clean[i].y + 0.25f * (0.5f*(clean[i-1].y+clean[i+1].y) - clean[i].y);
            sm[i].z = clean[i].z + 0.25f * (0.5f*(clean[i-1].z+clean[i+1].z) - clean[i].z);
        }
        clean.swap(sm);
    }
    out.pts.swap(clean);
    out.length = 0.f;
    for (size_t i = 1; i < out.pts.size(); i++) {
        const float dx = out.pts[i].x - out.pts[i-1].x;
        const float dy = out.pts[i].y - out.pts[i-1].y;
        const float dz = out.pts[i].z - out.pts[i-1].z;
        out.length += std::sqrt(dx*dx + dy*dy + dz*dz);
    }
    out.ok = out.pts.size() >= 2;
    return out;
}

} // namespace slrr
