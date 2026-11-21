// SCX mesh geometry.
//
// The format is magic "INVO" + u32 version. This install carries two:
// v4 (2682 files) and v3 (542). v5 exists in other games' packs (Level-R,
// Cross Racing) and is not present here, so it is not implemented.
//
// v3 -- a flat chain of (material, vertices, faces) triples, repeated until
//       the file runs out:
//
//   u32 size                      material block size; 0 ends the chain
//   f32 diffuse[4]
//   f32 specular[3], specIntensity, glossWeight
//   u32 flags
//   u16 diffuse, bump, specular, reflection, diffuseLayer2, pad
//   if size > 56:
//     u16 illumination, pad
//     u32 vertexSize              the per-vertex stride, explicitly
//     ... channel indices, unknowns, f32 illuminationColor[3]
//   if size > 104:
//     char name[32]
//   u32 vertexCount               then vertexCount * stride bytes
//   u32 faceCount                 then faceCount * 3 u32 indices
//
//   The v3 vertex layout is fixed, not flag-driven: pos[3], nrm[3], uv1[2],
//   uv2[2], rgba[4] = 44 bytes, and a stride >= 64 adds two unknown words,
//   uv3[2] and one more word. VertexSize is authoritative when present --
//   a 136-byte material with 44-byte vertices exists in the R34 pack.
//
// v4 -- an entry table, so blocks can sit anywhere in the file:
//
//   u32 entryCount
//   entryCount * { u32 type, u32 offset }
//     type 0  material      starts a new mesh
//     type 1  physics mesh marker; starts a mesh when it is the first entry
//     type 3  bone palette  u32 u32 (type,size), u32 0, u32 count, u32 bones
//     type 4  vertices      u32 u32 (type,size), u32 count, u32 vertexFlags
//     type 5  indices       u32 u32 (type,size), u32 indexCount, u16 indices
//
//   A skinned mesh carries one material and then a (3,4,5) group per bone
//   palette -- the drivers and pedestrians are built that way, four groups
//   under one material. So a type 3 starts a submesh too, inheriting the
//   material above it, and its palette is what the per-vertex bone bytes
//   index into. Treating only type 0 as a mesh boundary piles every group's
//   indices onto the last group's vertices: 25,974 of the install's indices
//   pointed past the end of their own vertex array, all of them in the 9
//   skinned files.
//
//   v4 vertices ARE flag-driven -- each bit in vertexFlags adds its channel
//   to the stride in a fixed order. Indices are u16 here and the count is
//   the index count, not the triangle count. Both differ from v3.
//
// Positions are stored in centimetres; kScxUnit converts to the metres the
// physics side uses. Everything else is kept exactly as stored -- no axis
// swap, since that belongs to whatever consumes the mesh, not the loader.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slrr {

// Positions are centimetres on disk.
constexpr float kScxUnit = 0.01f;

// Per-vertex channel bits, v4 only. The order here is the order on disk.
// The four bone-weight bits are a COUNT, not four independent channels:
// exactly one is set, and it says how many bones this group blends. The
// record then carries count-1 f32 weights, because the last weight is
// 1 - sum. Measured on Driver.SCX: group flags 0x263/0x265/0x269/0x271 have
// strides 36/40/44/48, which is 32 bytes of position+normal+uv plus
// (count-1)*4 plus the 4-byte index word -- and the weights in a 3-bone
// group read 0.715/0.285, summing to exactly 1.
enum ScxVertexBit : uint32_t {
    SCX_POSITION       = 0x00001,
    SCX_BONE_WEIGHT0   = 0x00002,   // 1 bone
    SCX_BONE_WEIGHT1   = 0x00004,   // 2 bones
    SCX_BONE_WEIGHT2   = 0x00008,   // 3
    SCX_BONE_WEIGHT3   = 0x00010,   // 4
    SCX_BONE_INDEX     = 0x00020,   // one u32: four byte indices into the palette
    SCX_NORMAL         = 0x00040,
    SCX_EMISSIVE       = 0x00080,
    SCX_COLOR          = 0x00100,
    SCX_UV1            = 0x00200,
    SCX_UV2            = 0x00400,
    SCX_UV3            = 0x00800,
    SCX_TANGENT        = 0x20000,
    SCX_BUMP_NORMAL    = 0x40000,
};

struct ScxTexMap {
    bool     present = false;
    uint32_t index   = 0;       // texture index, or a resource id
    uint32_t channel = 0;       // which UV set feeds it
    uint32_t tileFlag = 0;
    float    tile[2]   = {1, 1};
    float    offset[2] = {0, 0};
};

struct ScxMaterial {
    std::string name;
    uint32_t    flags = 0;
    // The word before `flags` in a v4 material block. Long assumed to be the
    // chunk tag repeated; another project reads it as a material TYPE with
    // meaning (0x15 masking the envmap by the second layer's alpha). Kept so
    // the question can be settled from the data rather than argued about.
    uint32_t    typeWord = 0;
    float       diffuse[4]  = {1, 1, 1, 1};
    float       specular[4] = {0, 0, 0, 0};
    float       emissive[4] = {0, 0, 0, 0};
    float       specIntensity = 0;
    float       reflectIntensity = 0;
    float       bumpIntensity = 0;
    // v3 reads a second scalar right after specIntensity. v4 has no keyed
    // equivalent and v3 has no keyed reflectIntensity, so this is the only
    // candidate for the reflection strength on a .scy map material.
    float       glossWeight = 0;
    // v3 keeps texture slots as u16 indices; v4 keeps them as map structs.
    ScxTexMap   diffuseMap, diffuseMix2, bumpMap, reflectionMap, emissiveMap;
    // Member key 0x06000005, on 597 of the install's v4 materials. A sixth
    // texture slot whose purpose is not settled; carried so it can be
    // measured rather than skipped.
    ScxTexMap   slot5;

    // ---- what the v4 flag word says ------------------------------------
    // Read off the whole install, 4,714 v4 materials. Three of the six bits
    // SLRR uses are exact in BOTH directions, which is as strong as this
    // kind of evidence gets:
    //
    //   bit 2 (0x04)  specular on   1408/1408 set have specIntensity > 0,
    //                               and 2944/2944 without it have it clear
    //   bit 3 (0x08)  reflection    974/974 set carry a reflection map with
    //                               reflectIntensity > 0, 3308/3308 converse
    //   bit 5 (0x20)  no diffuse    1133/1134 set carry no diffuse texture
    //                               at all - the material colour IS the
    //                               surface
    // and two more that are exact one way:
    //   bit 0 (0x01)  a second diffuse layer exists (1390/1395; 5 strays)
    //   bit 1 (0x02)  that layer is the BASE, with no first layer at all.
    //                 1124/1124 such materials set it and no material
    //                 without it has the shape.
    //
    // Bits 3 and 4 NEVER appear together (0 of 4,714) and between them cover
    // every material carrying a reflection map (974 + 431 of 1,406). They
    // are two reflection MODES, not a flag and a modifier. Every bit-4
    // material either has no diffuse texture (1,134 - glass and chrome) or
    // has two diffuse layers (83 - chassis, hood, doors), which is to say
    // every one of them HAS an alpha to mask with, while bit-3 materials
    // have no such requirement. That is the reading: bit 4 masks the
    // reflection by the diffuse alpha so the printed detail on a body panel
    // does not reflect, bit 3 reflects the whole surface.
    //
    // None of this transfers to the other Invictus game. Cross Racing
    // Championship's 8,503 v4 materials use eight flag bits plus a 0xFFFFFA
    // sentinel, overlap bits 3 and 4 on 3,586 materials, and carry 399 bump
    // maps to SLRR's one. Same container, later material model.
    enum MatFlag : uint32_t {
        kMatLayer2     = 0x01,   // a second diffuse layer is present
        kMatLayer2Base = 0x02,   // ...and it is the base, not an overlay
        kMatSpecular   = 0x04,
        kMatReflect    = 0x08,   // reflect the whole surface
        kMatReflectMasked = 0x10,// reflect where the diffuse alpha allows
        kMatNoDiffuse  = 0x20,   // the material colour is the surface
    };
    // The map that carries the SURFACE. 1,124 materials - 791 in objects,
    // 280 in parts, 50 in cars - name only the second slot and no first
    // one, and every renderer here used to guess a texture for them.
    const ScxTexMap& baseMap() const {
        return diffuseMap.present ? diffuseMap : diffuseMix2;
    }
    // The detail layer printed OVER the base, when there is one. A car body
    // is the case that matters: the base is the paint and this is the panel
    // texture whose alpha says where the print takes over.
    bool hasOverlay() const {
        return diffuseMap.present && diffuseMix2.present;
    }
    // A reflective material's reflectionMap slot does NOT name a texture.
    // Across the Baiern every one of them indexes one PAST the part's
    // texture list (door: index 2 of 2) or lands on a blank entry the
    // record reserved and never filled (grill: index 1 of 4, empty). The
    // slot marks the surface as reflective and reflectIntensity says how
    // hard; WHAT it reflects is the scene's own environment map, which is
    // why it follows the time of day.
    bool reflects() const { return (flags & (kMatReflect | kMatReflectMasked)) != 0; }
    bool reflectionMasked() const { return (flags & kMatReflectMasked) != 0; }
    uint32_t    vertexSize = 0;   // v3: the explicit per-vertex stride
};

struct ScxVertex {
    float    pos[3]  = {0, 0, 0};   // metres, after kScxUnit
    float    nrm[3]  = {0, 0, 0};
    float    uv[3][2] = {{0, 0}, {0, 0}, {0, 0}};
    uint8_t  rgba[4] = {255, 255, 255, 255};
    // Skinning. weight[] holds all four, the implied last one included.
    float    weight[4] = {1, 0, 0, 0};
    uint8_t  bone[4]   = {0, 0, 0, 0};   // indices into the mesh's palette
};

struct ScxMesh {
    ScxMaterial              material;
    uint32_t                 vertexFlags = 0;   // v4; 0 for v3
    bool                     physics = false;   // v4 entry type 1
    std::vector<uint32_t>    bonePalette;       // skeleton bone ids, v4 type 3
    std::vector<ScxVertex>   verts;
    std::vector<uint32_t>    indices;           // triangle list, 3 per face
    size_t triangles() const { return indices.size() / 3; }
};

struct ScxFile {
    std::string          path;
    uint32_t             version = 0;
    std::vector<ScxMesh> meshes;
    // How many v4 material blocks the member walk did not consume exactly.
    // Nonzero means a member's size is wrong somewhere, even though the
    // geometry around it still reads.
    size_t               matWalkMismatch = 0;
    size_t totalVerts() const;
    size_t totalTris()  const;
    // Axis-aligned bounds over every mesh, in metres.
    bool bounds(float lo[3], float hi[3]) const;
};

// Parses path. Returns false and sets err on a structural problem; a file
// that parses to zero meshes is not an error (empty meshes exist on disk).
bool loadScx(const std::string& path, ScxFile& out, std::string* err);

// Same, from bytes already in hand -- the resource database hands out bodies.
bool parseScx(const unsigned char* d, size_t n, const std::string& name,
              ScxFile& out, std::string* err);

// The per-vertex stride a v4 flag word implies.
size_t scxVertexStride(uint32_t vertexFlags);

// How many bones a v4 flag word blends: 0 when the mesh is not skinned.
int scxBoneCount(uint32_t vertexFlags);

} // namespace slrr
