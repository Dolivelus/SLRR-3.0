// Map sections: terrain geometry, collision, and object placement.
//
// A map's .rpk is not only a manifest. Entries of kind 1 are map SECTIONS,
// and each section's binary blocks sit in the file immediately after its
// text record, running up to the next record's offset. That region is a
// sequence of two interleaved things:
//
//   * a spatial node array:  i32 0, i32 count, then count records of
//     71 bytes + a name, whose length byte is at +22 of the record
//   * tagged blocks:         char tag[4], i32 size, payload   (total size+8)
//
// The tags this build uses:
//
//   POLY   render geometry
//          i32 size, i32 1, i32 meshCount, then per mesh:
//            i32 materialIndex  (into the section's .scy material list)
//            i32 vertexCount, i32 triangleCount
//            vertexCount x 56 bytes: pos 3f, normal 3f, colour u8[4]
//                   (baked lighting), illumination u8[4], uv1 2f, uv2, uv3
//            triangleCount x 3 u32 indices
//
//   PHYS   collision geometry
//          i32 size, i32 faceCount, faceCount x 28 bytes
//          (i32 surface, 3 u32 indices, 3f plane normal), then
//          i32 vertexCount, vertexCount x 3f
//
// Positions in map geometry are METRES, unlike the centimetres of a .scx.
// Later Invictus engines write POL4 / POL5 with a per-mesh vertex-format
// word and decimetre positions; neither appears in this install.
//
// Object placement is in the text, not the binary: a record carrying
//
//     gametype 0x00010035
//     params 0x00000005,0,0,0,0,0,0
//
// places the object type named by `gametype` at the position and Euler
// rotation in `params`. Sections use `params 0x...` for a render id instead,
// which is how the two are told apart.
//
// Credit where due: the section layout, the POLY vertex format and the
// placement records are all in Delo's own invo importer, which is what this
// reader was written against.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace slrr {

struct RpkPack;
struct RpkEntry;
class ResourceDB;

struct MapMesh {
    int32_t  material = 0;
    uint32_t vertexCount = 0;
    uint32_t triangleCount = 0;
    uint32_t fileOffset = 0;        // where its vertices start
};

struct MapPoly {
    uint32_t             offset = 0;
    std::vector<MapMesh> meshes;
    size_t verts() const;
    size_t tris()  const;
};

// Bounds over one section's POLY vertices, in metres. False when it has none.
bool sectionBounds(const RpkPack& pk, const struct MapSection& s,
                   float lo[3], float hi[3]);

struct MapPhys {
    uint32_t offset = 0;
    uint32_t faces = 0;
    uint32_t verts = 0;
};

// One placed object: a gametype id plus position and Euler rotation.
struct MapInstance {
    uint32_t gametype = 0;
    float    pos[3] = {0, 0, 0};
    float    rot[3] = {0, 0, 0};
    uint32_t textOff = 0;   // where its RSD text is in the pack
    uint32_t nodeId = 0;    // the spatial node whose body holds that text (the engine's scene
                            // node for the placement has this id, with the pack's own index
                            // in the high half); 0 if none
};

// A node in the section's spatial tree. A section body is
//
//     i32 0, i32 childCount, childCount x node record, [RSD text chunk]
//
// and a node record has exactly the shape of a pack entry record followed by
// the 48-byte box:
//
//     u32 super (the PARENT node's id, or the type id at the top level)
//     u32 id, u16 tag, f32 scale, u32 bodyOff, u32 bodySize, u8 nameLen
//     48 bytes: centre 3f, half-extents 3f, 24 reserved
//     nameLen bytes of name
//
// A node's own body is another such table, so the whole thing recurses, and
// each node's box is the union of its children's. The render and collision
// blocks for a node sit in the file immediately after that node's body, up to
// wherever the next body of any node begins -- which is why the bodies have
// to be collected across the whole tree before any region can be walked.
struct MapNode {
    uint32_t super = 0, id = 0;
    uint16_t tag = 0;
    uint32_t bodyOff = 0, bodySize = 0;
    // Where this node's own child table ends inside its body. The node's RSD
    // text and its own render and collision blocks follow, up to the body's
    // end; the children's bodies sit AFTER the body, not inside it.
    uint32_t tableEnd = 0;
    std::string name;
    bool  hasBox = false;
    float boxCentre[3] = {0, 0, 0};
    float boxHalf[3]   = {0, 0, 0};
    int   depth = 0;
    std::vector<MapPoly> polys;
    std::vector<MapPhys> phys;
    std::vector<std::string> otherTags;   // block tags this reader does not decode
    std::vector<MapNode> children;
};

// What a section's POLY material indices mean. The chain is:
//
//   section RSD  "params 0xR,<x>,<y>,<z>,<yaw>,<pitch>,<roll>,<path>"
//     -> render resource R (kind 14), whose RSD carries
//          "mesh 0xM"  and an ORDERED list of "texture 0x..." ids
//     -> mesh resource M (kind 5) -> sourcefile, a .scy
//     -> the .scy is an SCX v3 file holding materials and nothing else
//        (every mesh in it has zero vertices and zero faces)
//
// A POLY mesh's materialIndex indexes the .scy's material list; that
// material's map indices index the render's texture list; and those resolve
// to .dds / .jpg / .bmp files on disk.
struct MapMaterials {
    uint32_t                 renderId = 0;
    std::string              scyPath;        // as named by the record
    std::string              scyResolved;    // as found on disk, or empty
    std::vector<std::string> texturePaths;   // in the render's own order
    std::vector<std::string> textureResolved;
    std::vector<std::string> names;          // one per .scy material
    std::vector<int>         diffuse;        // index into texturePaths, or -1
    // Which UV set the diffuse map reads. 16 of city.scy's 108 materials say
    // 2 rather than 0, and sampling those with UV1 is what drew the dark
    // slabs above the rooflines.
    std::vector<int>         diffuseChannel;
    std::vector<int>         illum;          // illumination map, or -1
    std::vector<int>         layer2;         // second diffuse layer, or -1
    std::vector<int>         layer2Channel;
    std::vector<uint32_t>    matFlags;       // SCX v3 material flags; bit 0 = AlphaOpacity
    std::vector<float>       matAlpha;       // the diffuse colour's alpha
    // Reflection. The SLOT says a material reflects and how strongly; WHAT it
    // reflects is not stored here at all - maps\skydome\envmaps holds one
    // environment map per sky (Am_01_envmap, Dusk_03_envmap,
    // Stary_sky_envmap, ...) plus one per garage, so the reflected world is
    // chosen by time of day and location.
    std::vector<int>         reflection;     // index into texturePaths, or -1
    std::vector<float>       reflectAmount;  // the material's reflectIntensity
    std::vector<float>       specAmount;     // specIntensity
    std::vector<float>       gloss;          // the v3 shininess exponent
    bool ok() const { return !names.empty(); }
};

struct MapSection {
    std::string            name;
    uint32_t               id = 0;
    // Every map section in this install is also an instance entry carrying
    // the 48-byte block, so the scene root and the section are one and the
    // same thing and each section has its own bounding box.
    bool                   hasBox = false;
    float                  boxCentre[3] = {0, 0, 0};
    float                  boxHalf[3]   = {0, 0, 0};
    uint32_t               regionStart = 0, regionEnd = 0;
    size_t                 nodeRecords = 0;     // spatial nodes walked over
    std::vector<MapPoly>   polys;
    std::vector<MapPhys>   phys;
    std::vector<std::string> unknownTags;
    uint32_t               tableEnd = 0;   // end of the section's own child table
    MapMaterials           materials;
    std::vector<MapNode>   nodes;          // the section's spatial tree
    size_t                 treeNodes = 0;  // nodes in it, at every depth
    bool                   treeOk = true;  // every body table closed cleanly
};

struct MapFile {
    std::string               pack;
    std::string               sceneName;        // the kind-1 instance's name
    bool                      hasBox = false;
    float                     boxCentre[3] = {0, 0, 0};
    float                     boxHalf[3]   = {0, 0, 0};
    std::vector<MapSection>   sections;
    std::vector<MapInstance>  instances;
    size_t totalVerts() const;
    size_t totalTris()  const;
    size_t totalPhysFaces() const;
};

// Depth-first over a node level and everything below it.
void forEachNode(const std::vector<MapNode>& level,
                 const std::function<void(const MapNode&)>& fn);

// Resolves one section's material chain. `root` is the install directory,
// used to find the .scy and the texture files on disk.
bool readMaterials(const ResourceDB& db, const RpkPack& pk, const RpkEntry& section,
                   const std::string& root, MapMaterials& out);

// Reads every map section out of one already-loaded pack. Returns false only
// when the pack holds no section at all.
bool readMap(const RpkPack& pk, MapFile& out,
             const ResourceDB* db = nullptr, const std::string& root = "");

// Pulls the position and rotation out of every placement record in a pack.
void readInstances(const RpkPack& pk, std::vector<MapInstance>& out);

} // namespace slrr
