// The ground/road model behind java.util.resource.GroundRef.
//
// GroundRef is the map: water, fog, traffic, pedestrians, and queries against
// the road network. Of its 28 declared natives only 9 are referenced by any
// shipped script (tools/natrank.py), and those 9 are what this implements.
//
// The road data lives in <map>/ai/<map>.trc -- a binary traffic network, now
// decoded (see loadTrc). The network here is still EMPTY by default. That is not a placeholder: an empty network
// makes every query take the engine's own no-result path, which the
// disassembly shows is `xor eax,eax; ret` - a null return. So the host's
// behaviour with no map loaded matches the engine's behaviour with no roads,
// and the geometry below is exercised by loading a network explicitly.
#pragma once
#include <string>
#include <vector>

namespace slrr {

class VM;

struct GVec { float x = 0, y = 0, z = 0; };

// A road path: a polyline with cumulative arc length, which is the shape the
// engine's own API implies - getRouteLength is the DIFFERENCE of two points'
// distances along a route (decoded at 0x00483750: two route queries, then
// fsub + fabs), and the declared-but-unreferenced findRoute / getRoutePos /
// getRouteDist are the rest of that same parameterisation.
struct RoadPath {
    std::vector<GVec>  pts;
    std::vector<float> s;        // s[i] = arc length from pts[0] to pts[i]
    float length = 0.f;
    void finish();               // recompute s and length from pts
};

struct Projection {
    bool  ok = false;
    int   path = -1;
    GVec  point;                 // closest point on the path
    GVec  tangent;               // unit direction along the path there
    float arc = 0.f;             // arc length of that point
    float dist = 0.f;            // distance from the query point
};

struct GroundNet {
    std::vector<RoadPath> paths;
    std::vector<GVec>     crossings;

    bool empty() const { return paths.empty() && crossings.empty(); }
    void clear() { paths.clear(); crossings.clear(); }

    // -1 when there is no crossing within radius. radius <= 0 means unbounded.
    int  nearestCross(const GVec& p, float radius) const;
    Projection project(const GVec& p) const;

    // Load a network from a simple text format, so the geometry can be tested
    // and so a future map extractor has an obvious target:
    //     cross <x> <y> <z>
    //     path                     (begins a new path)
    //     pt <x> <y> <z>           (appends to the current path)
    // Returns false and leaves the network untouched if the file cannot be
    // read or a line does not parse.
    bool loadText(const std::string& path, std::string* err);

    // Loads a .trc traffic network. The lane record is the unit:
    //
    //     14 f32   endpoint A (3), endpoint B (3), a direction vector (3),
    //              three parameters, then the vector's length TWICE
    //     u8       0x01 terminator
    //
    // Lanes are found by that signature rather than by walking the node
    // grammar, because the node records come in more than one shape and only
    // part of the file parses with the shape that is understood. The lanes
    // themselves are unambiguous: 10,350 of them in city.trc, covering 70%
    // of the file, and plotted over the city they land on its streets.
    //
    // Lanes are then chained into polylines wherever endpoints coincide, so
    // arc length runs along a road rather than resetting at every segment,
    // and junctions (endpoints shared by three or more lanes) become
    // crossings.
    bool loadTrc(const std::string& path, std::string* err);
};

// How far apart two path ends may be and still be the same junction. The
// .trc stores each lane separately and the ends that meet are coincident to
// well under a metre.
extern float kRoadJoinTol;

// A route through the road network.
//
// The engine declares findRoute / getRoutePos / getRouteDist on GroundRef
// and no shipped script calls them, so the host has nothing to reproduce
// here - but the AI needs them: `AI_race <x,y,z> <car>` is a STREET race,
// and a bot that drives the straight line to the finish goes through the
// buildings. The route is the same parameterisation the rest of GroundRef
// implies: a polyline with arc length.
struct RoadRoute {
    bool  ok = false;
    std::vector<GVec> pts;
    float length = 0.f;
};

// Routing over the lane graph. Nodes are PATH ENDS (path*2 + end), because a
// .trc path is a one-way lane and which end you leave by is the decision;
// two ends are joined when they sit at the same junction.
struct RoadRouter {
    const GroundNet* net = nullptr;
    // junction index per path end, and the ends at each junction
    std::vector<int> endJunction;
    std::vector<std::vector<int>> junctionEnds;

    void bind(const GroundNet& n);
    bool bound() const { return net != nullptr; }
    // Shortest drivable route between two world points. Both are projected
    // onto the network first, so neither has to be on a road.
    RoadRoute route(const GVec& from, const GVec& to) const;
};

// What a .trc load found, for reporting.
struct TrcStats {
    size_t lanes = 0;
    size_t paths = 0;
    size_t crossings = 0;
    size_t bytesCovered = 0, bytesTotal = 0;
    float  lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    float  totalLength = 0.f;
};
const TrcStats& lastTrcStats();

GroundNet& groundNet();                   // the one network for this host run

// The one router for this host run, bound to groundNet() on first use and
// rebound whenever the network changes shape. The road queries need it as
// much as the bot does: getStartDirection has to answer "which way do I
// point the car", and the answer is the first leg of the ROUTE, not the
// tangent of whatever lane the start happens to sit on.
RoadRouter& groundRouter();
void installGroundNatives(VM& vm);

// State readback, for the test mode.
void   groundResetState();
bool   groundFogSet();
int    groundFogColour();
float  groundFogNear();
float  groundFogFar();
size_t groundTrafficCount();
size_t groundHaltCount();

// Load the road and walk networks of the map a GroundRef names, if they
// are not the ones loaded (see the end of installGroundNatives).
void groundNetLoadedFrom(const std::string& trc);

// The last route a script routed (getStartDirection), for plotRoute.
std::vector<GVec>& groundLastRouteRef();

} // namespace slrr
