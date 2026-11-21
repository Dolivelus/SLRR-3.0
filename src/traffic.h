// The traffic simulation behind GroundRef's addTraffic* natives.
//
// In the shipped game this is entirely engine-side: a script says "put 80 of
// this car on the roads" and the engine drives them. java.game.Valocity.enter
// is the whole of the caller's half:
//
//     if (hour >= 4 && hour < 22)
//         map.addTraffic(new GameRef(<car>), 80, 2, 5, 2);
//         map.addTraffic(new GameRef(<car>), 20, 2, 5, 2);
//         ...
//
// So everything below the call has to be written rather than decoded. What
// is NOT invented is the road it drives on: GroundNet's chained paths and
// junctions come straight out of city.trc.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <array>
#include <vector>

namespace slrr {

struct GVec;
struct GroundNet;

// Where a car is on the network. `dir` is +1 along the path's own winding and
// -1 against it, which is how both carriageways come out of a single chained
// polyline - the .trc has one path per road, not one per direction.
struct TrafficCar {
    int      id = 0;
    uint32_t carPack = 0, carId = 0;   // which car resource to draw
    int      path = -1;
    float    arc = 0.f;                // metres along that path
    int      dir = 1;
    float    speed = 0.f;              // m/s, current
    float    cruise = 0.f;             // m/s, what it wants
    // Metres right of the path centreline. ZERO, because a .trc path IS a
    // lane: the overlaps were all between cars on ADJACENT path numbers
    // (3696 and 3698, 1822 and 1823), which are the two carriageways of one
    // street stored separately. Offsetting each by 1.6 m drove them into one
    // another. The lane's own geometry already puts the cars where they go.
    float    lane = 0.f;
    int      behaviour = 0;            // setTrafficCarBehaviour
    bool     alive = true;
    int      holds = -1;               // junction this car has claimed, or -1
    bool     waiting = false;          // held at a junction mouth
    // Filled by step(), in world space.
    float    pos[3] = {0, 0, 0};
    float    fwd[3] = {0, 0, 1};
    float    yaw = 0.f;
};

// A place where paths meet: every (path, end) whose endpoint sits within the
// join tolerance of the same point.
struct Junction {
    float pos[3] = {0, 0, 0};
    // Encoded as path*2 + (end ? 1 : 0), so a path can join itself at both
    // ends (a ring road) without a special case.
    std::vector<int> ends;
};

struct TrafficSim {
    const GroundNet* net = nullptr;
    std::vector<Junction>   junctions;
    // For each path end (path*2+end), the junction it belongs to, or -1.
    std::vector<int>        endJunction;
    // Which car id owns each junction, or 0. One car crosses at a time: the
    // paths meet at a point and nothing in the .trc says who has priority, so
    // first-come is the honest model and it is what stops two streams driving
    // through each other at every intersection.
    std::vector<int>        junctionOwner;
    std::vector<TrafficCar> cars;
    int    nextId = 1;
    uint32_t rng = 0x5eed1234u;

    // Halt regions, from haltTrafficCross / haltTrafficPath. A car inside one
    // stops; this is how a race or a cutscene clears the road.
    struct Halt { bool isCross = false; float a[3]{}, b[3]{}; float radius = 0.f; };
    std::vector<Halt> halts;

    // Cars bucketed on a 16 m grid, rebuilt each step. Car following has to
    // look at the WORLD, not at one path: the .trc stores lanes separately
    // and some of them run barely a metre apart, so two cars in "different
    // lanes" can be in the same piece of road.
    std::map<std::pair<int,int>, std::vector<int>> grid;

    void   bind(const GroundNet& n);          // builds the junction graph
    void   clear();
    // Spawns `n` cars of one resource, spread over the network. Returns the
    // id of the first; ids are consecutive.
    int    spawn(int n, uint32_t carPack, uint32_t carId,
                 float cruiseMin, float cruiseMax);
    // Like spawn, but only on paths within `radius` of `centre`. The engine
    // keeps its traffic near the player; 300 cars scattered over 375 km of
    // road put none of them in frame.
    int    spawnNear(const float centre[3], float radius, int n,
                     uint32_t carPack, uint32_t carId,
                     float cruiseMin, float cruiseMax);
    // Spawns one car near `at`. Returns its id, or 0 if there is no road.
    int    spawnAt(const GVec& at, uint32_t carPack, uint32_t carId, float cruise);
    int    follow(const float centre[3], float keep, float radius, float minDist);
    bool   remove(int id);
    TrafficCar* find(int id);
    void   step(float dt);
    // Counts world-space footprint overlaps. Call after step().
    void   measureOverlaps(float carLen, float carWide);

    size_t aliveCount() const;
    // Diagnostics for --traffic: how the fleet is doing.
    struct Stats {
        size_t cars = 0, moving = 0, stopped = 0, junctionsTaken = 0;
        float  meanSpeed = 0.f, minGap = 0.f, totalDistance = 0.f;
        size_t strandedNoExit = 0, waitingAtJunction = 0;
        // Pairs of cars whose footprints overlap in world space. Arc gaps
        // only catch cars sharing a path and a direction; this catches the
        // ones that matter visually - opposing streams, and two roads
        // crossing at a point no junction node describes.
        size_t overlaps = 0;
        float  worstOverlap = 0.f;
    };
    Stats  stats;

private:
    float  randf();
    int    pickExit(int fromPath, int fromEnd);
    void   place(TrafficCar& c);
    float  gapAhead(const TrafficCar& c) const;
public:
    // Cars outside the simulation that traffic must not drive into: set by
    // the host every frame (the player, a race's rival).
    std::vector<std::array<float,3>> obstacles;
private:
    void   buildGrid();
    bool   halted(const TrafficCar& c) const;
    float  toPathEnd(const TrafficCar& c) const;
    int    endJunctionAhead(const TrafficCar& c) const;
    void   releaseJunction(TrafficCar& c);
};

TrafficSim& trafficSim();

} // namespace slrr
