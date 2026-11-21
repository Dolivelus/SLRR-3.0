// The object library: what a map's placement records point at.
//
// A placement in a map section's RSD text is
//
//     gametype 0x00020186
//     params <x>,<y>,<z>,<yaw>,<pitch>,<roll>
//
// and the id resolves, through the map pack's own dependency table, to an
// entry of kind 8 in objects.rpk. Those entries carry an embedded cfg:
//
//     "ICFG"  u32 size  <type-name>\0  <cfg text>
//
// 264 of the 272 kind-8 entries in this install are ICFG, and in every one
// of them size equals the body length minus the 8-byte header. The type name
// is "object" for all but one, which is "trlight".
//
// The cfg text names the object's render parts and where each sits in the
// object's own frame:
//
//     bounds <minx miny minz maxx maxy maxz>
//     body   <...>                      collision, a box or a phys mesh
//     render 0x00000118 <x y z yaw pitch roll>
//     lod    <lo> <hi>                  applies to the render line above it
//     flags  <n>
//     material <...>   light <...>   colors <...>   damage <n>   eof
//
// A render id resolves to a kind-14 render resource (in whichever pack the
// object came from), whose own record names "mesh 0x..." and an ordered
// list of "texture 0x..." -- the same shape the map sections use.
//
// Rotations are RADIANS, and compose as R = Ry(yaw) * Rx(pitch) * Rz(roll),
// which is what Ypr.mul and Vector3(Ypr) were measured to do in the running
// engine and what the decompiled Ypr_toMatrix does.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <string>
#include <vector>

namespace slrr {

struct RpkPack;
class ResourceDB;

struct ObjRenderPart {
    uint32_t renderId = 0;
    float    pos[3] = {0, 0, 0};
    float    rot[3] = {0, 0, 0};     // yaw, pitch, roll, in radians
    int      lodLo = -1, lodHi = -1; // -1 when the part carries no lod line
    uint32_t flags = 0;
    // `rendertypes N id0 id1 ...` is a LOTTERY, not a list. N is the number
    // of slots, and a slot may be 0 - which is why the arrays are padded:
    //
    //     03x6_ajto   rendertypes 2  0x132 0                  -> 1 in 2
    //     06x4_pub    rendertypes 4  0x132 0 0x136 0          -> 2 in 4
    //     06x4_pub    rendertypes 12 <6 ids> <6 zeros>        -> 6 in 12
    //     "           rendertypes 18 <6 ids> <12 zeros>       -> 1 in 3
    //     "           rendertypes 30 <6 ids> <24 zeros>       -> 1 in 5
    //     krthaz02    rendertypes 4  <4 ids>                  -> always
    //
    // Each placement draws one slot; an empty slot means that placement gets
    // nothing from this render line. That is how a shop sign lands on some
    // buildings and not others, and how the four krthaz02 facades are always
    // one of four. Across objects.rpk: 172 lines, 54 fully filled, 101
    // exactly half, the rest a third or a fifth.
    std::vector<uint32_t> variants;
    // `colors N 0x......` beside it is the same shape for a tint.
    std::vector<uint32_t> colours;
    // Resolved from the render resource.
    std::string meshPath;            // as the record spells it
    std::string meshResolved;        // as found on disk, or empty
    std::vector<std::string> texturePaths;
};

struct ObjectDef {
    uint32_t    id = 0;              // the gametype id, as written
    std::string name;                // the objects.rpk entry name
    std::string type;                // "object", "trlight"
    bool        hasBounds = false;
    float       bounds[6] = {0, 0, 0, 0, 0, 0};
    std::vector<ObjRenderPart> parts;
    // The pack the definition was found in. A part's `rendertypes` ids live
    // in THIS pack's namespace, not the map's: resolving them against the
    // map pack instead leaves 114 of city's variant ids unresolved and the
    // buildings they name undrawn.
    const RpkPack* ownerPack = nullptr;
    bool ok() const { return !parts.empty(); }
};

// Resolves one gametype id, referenced from `from`, into its definition.
bool readObjectDef(const ResourceDB& db, const RpkPack& from, uint32_t gametypeId,
                   const std::string& root, ObjectDef& out);

// Keeps the highest LOD: an object lists a stand-in (lod 0 1) and the full
// mesh (lod 2 2), and parts with no lod line are always kept.
void keepTopLod(ObjectDef& def);

// Builds R = Ry(yaw) * Rx(pitch) * Rz(roll) as a row-major 3x3.
void yprMatrix(const float ypr[3], float m[9]);

// p' = m * p + t
void transformPoint(const float m[9], const float t[3], const float p[3], float out[3]);

} // namespace slrr
