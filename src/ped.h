// Pedestrians, and the walkable network under them.
//
// The demo asks for them outright: java.game.Valocity.enter calls
// addPedestrianType six times and then setPedestrianDensityN. As with
// traffic, the engine does the walking and the script only says who and how
// many, so the behaviour is written here - but the ground they walk on is
// real, out of maps/city/ai/city.walk.
//
// ---------------------------------------------------------------- city.walk
//
// 1,799 lines, each
//     x1,y1,z1,x2,y2,z2 <id>;<blob>
// a bounding box, a cell id, and a blob encoded with the letters A-P: each
// PAIR of letters is one byte, first letter the HIGH nibble, and the bytes
// are a little-endian u32 stream. Every one of the 1,799 blobs decodes 4-byte
// aligned with u32[0] equal to the remaining byte count, which is what
// confirms the encoding.
//
// A record is
//     u32    byte count
//     f32[5] origin x, origin z, then three more (a plane, by their size)
//     then edge records, each
//     u32    the neighbouring cell's id, or 0xFFFFFFFF for none
//     u32    21 when it has a neighbour, 22 when it does not
//     f32[4] x1 z1 x2 z2
//
// The edges of a cell form a closed loop - cell 1's four edges are
// P1->P2, P3->P1, P4->P3, P2->P4, a quadrilateral - so each cell is a convex
// walkable polygon and a 21-edge is a portal to the next one.
//
// Coordinates are relative to the record's own origin, and a cell whose
// origin is (0,0) therefore states its polygon in world space. The large
// boxes are BVH nodes over the small ones and carry a further section tagged
// 23, which is not decoded; this walks the leaves, which are the pavements.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slrr {

struct WalkCell {
    int   id = 0;
    float box[6] = {0,0,0,0,0,0};     // min xyz, max xyz
    float y = 0.f;                    // walking height
    // The polygon, in world space, as a closed loop of points.
    std::vector<float> px, pz;
    // For each edge i (px[i],pz[i]) -> (px[i+1],pz[i+1]), the cell it leads
    // to, or -1 for a wall. This is the FILE's field and it is not decoded:
    // the links come out one-way almost everywhere and following them moves
    // a pedestrian hundreds of metres across the map.
    std::vector<int>   edgeTo;
    // The neighbour per edge worked out from the GEOMETRY instead - two
    // cells are neighbours when they share an edge, which needs no format
    // knowledge at all. Index into WalkNet::cells, or -1.
    std::vector<int>   edgeNbr;
    float cx = 0.f, cz = 0.f;         // polygon centroid
    float area = 0.f;                 // m^2, for density-based spawning
};

struct WalkNet {
    std::vector<WalkCell> cells;      // leaves only
    std::vector<int>      byId;       // cell id -> index, or -1
    bool  load(const std::string& path, std::string* err);
    bool  empty() const { return cells.empty(); }
    float totalArea = 0.f;
    int   index(int id) const {
        return (id >= 0 && (size_t)id < byId.size()) ? byId[(size_t)id] : -1;
    }
    // Is the point inside this cell's polygon?
    bool  inside(const WalkCell& c, float x, float z) const;
    // Fill every cell's edgeNbr by matching shared edges. Returns how many
    // directed edges found a neighbour.
    size_t buildAdjacency();
};

struct Pedestrian {
    int   id = 0;
    int   cell = -1;                  // index into WalkNet::cells
    float pos[3] = {0,0,0};
    float tgt[3] = {0,0,0};
    float speed = 1.3f;               // m/s, a walking pace
    float yaw = 0.f;
    float walked = 0.f;               // metres covered: drives the walk cycle
    uint32_t typePack = 0, typeId = 0;
    bool  alive = true;
};

struct PedSim {
    const WalkNet* net = nullptr;
    std::vector<Pedestrian> peds;
    // The models the script registered, in order.
    std::vector<std::pair<uint32_t,uint32_t>> types;
    float density = 0.f;
    int   nextId = 1;
    uint32_t rng = 0xa17c0de5u;

    void bind(const WalkNet& n);
    void clear();
    int  spawn(int n);
    int  spawnNear(const float centre[3], float radius, int n);
    int  follow(const float centre[3], float keep, float radius, float minDist);
    void step(float dt);

    struct Stats {
        size_t peds = 0, walking = 0, offMesh = 0, crossings = 0;
        float  meanSpeed = 0.f;
    };
    Stats stats;

private:
    float randf();
    void  pickTarget(Pedestrian& p);
};

WalkNet& walkNet();
PedSim&  pedSim();

} // namespace slrr
