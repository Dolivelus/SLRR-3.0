#include "scx.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <limits>

namespace slrr {

namespace {

struct Cursor {
    const unsigned char* d;
    size_t n;
    size_t p = 0;
    bool   bad = false;

    bool have(size_t k) const { return !bad && p + k <= n; }
    void fail() { bad = true; }

    uint32_t u32() {
        if (!have(4)) { fail(); return 0; }
        uint32_t v;
        std::memcpy(&v, d + p, 4);
        p += 4;
        return v;
    }
    uint16_t u16() {
        if (!have(2)) { fail(); return 0; }
        uint16_t v;
        std::memcpy(&v, d + p, 2);
        p += 2;
        return v;
    }
    uint8_t u8() {
        if (!have(1)) { fail(); return 0; }
        return d[p++];
    }
    float f32() {
        uint32_t v = u32();
        float f;
        std::memcpy(&f, &v, 4);
        return f;
    }
    void skip(size_t k) {
        if (!have(k)) { fail(); return; }
        p += k;
    }
    void seek(size_t at) {
        if (at > n) { fail(); return; }
        p = at;
    }
    std::string str(size_t k) {
        if (!have(k)) { fail(); return {}; }
        const char* s = (const char*)(d + p);
        p += k;
        return std::string(s, strnlen(s, k));
    }
};

// ------------------------------------------------------------------ v3

// The v3 vertex record is fixed-layout; a longer stride only pads it.
constexpr size_t kV3Base = 44;
constexpr size_t kV3Long = 64;

bool readMaterialV3(Cursor& c, ScxMaterial& m, bool& chainEnd) {
    const uint32_t size = c.u32();
    if (c.bad) return false;
    if (size == 0) { chainEnd = true; return true; }
    // A material block has to be at least the 56-byte short form, and must
    // fit in the file -- otherwise this is not a material and the chain is
    // mis-synchronised, which matters more than salvaging one mesh.
    if (size < 56 || size > c.n) return false;
    const size_t start = c.p;

    for (int i = 0; i < 4; i++) m.diffuse[i] = c.f32();
    for (int i = 0; i < 3; i++) m.specular[i] = c.f32();
    m.specIntensity = c.f32();
    m.glossWeight = c.f32();
    m.flags = c.u32();

    m.diffuseMap.index    = c.u16(); m.diffuseMap.present    = m.diffuseMap.index    != 0xFFFF;
    m.bumpMap.index       = c.u16(); m.bumpMap.present       = m.bumpMap.index       != 0xFFFF;
    m.reflectionMap.index = 0;
    const uint16_t specIdx = c.u16();
    const uint16_t reflIdx = c.u16();
    m.reflectionMap.index = reflIdx; m.reflectionMap.present = reflIdx != 0xFFFF;
    m.diffuseMix2.index   = c.u16(); m.diffuseMix2.present   = m.diffuseMix2.index   != 0xFFFF;
    c.u16();                                  // unknown
    (void)specIdx;

    if (size > 56) {
        m.emissiveMap.index   = c.u16();
        m.emissiveMap.present = m.emissiveMap.index != 0xFFFF;
        c.u16();                              // a seventh, unused map slot
        m.vertexSize = c.u32();
        c.skip(4 + 2);                        // two unknowns
        m.diffuseMap.channel  = c.u16();
        m.diffuseMix2.channel = c.u16();
        m.bumpMap.channel     = c.u16();
        m.reflectionMap.channel = c.u16();
        c.skip(2 + 4 + 4 + 4);                // four unknowns
        for (int i = 0; i < 3; i++) m.emissive[i] = c.f32();
    }
    if (size > 104) m.name = c.str(32);
    if (m.name.empty()) m.name = "Material";

    // The declared size counts the size field itself, so the field region is
    // size - 4 bytes long. Seek to its end rather than trust that the walk
    // above consumed exactly that much: the trailing unknowns differ between
    // authoring tools and the walk is only known-good up to 136.
    //
    // Getting this off by those 4 bytes shifted every vertex count in the
    // chain and took all 542 v3 files in this install down at once.
    if (start + size - 4 > c.n) return false;
    c.seek(start + size - 4);
    return !c.bad;
}

// VertexSize is authoritative. Across all 542 v3 files in this install it
// equals the real stride in every one of the 837 long materials, solved
// independently by walking each file's mesh chain to its exact end.
size_t strideV3(const ScxMaterial& m, uint32_t matSize) {
    const uint32_t vs = m.vertexSize;
    if (vs >= kV3Base && vs <= 256 && vs % 4 == 0) return vs;
    return matSize > 56 ? kV3Long : kV3Base;
}

bool readMeshV3(Cursor& c, ScxMesh& mesh, size_t stride) {
    const uint32_t vcount = c.u32();
    if (c.bad) return false;
    if (stride < kV3Base) return false;
    if (vcount > (c.n - c.p) / stride) return false;

    mesh.verts.resize(vcount);
    for (uint32_t i = 0; i < vcount; i++) {
        const size_t vstart = c.p;
        ScxVertex& v = mesh.verts[i];
        for (int k = 0; k < 3; k++) v.pos[k] = c.f32() * kScxUnit;
        for (int k = 0; k < 3; k++) v.nrm[k] = c.f32();
        v.uv[0][0] = c.f32(); v.uv[0][1] = c.f32();
        v.uv[1][0] = c.f32(); v.uv[1][1] = c.f32();
        for (int k = 0; k < 4; k++) v.rgba[k] = c.u8();
        if (stride >= kV3Long) {
            c.skip(4 + 4);                    // two unknown words
            v.uv[2][0] = c.f32(); v.uv[2][1] = c.f32();
        }
        if (c.bad) return false;
        c.seek(vstart + stride);              // the stride is authoritative
        if (c.bad) return false;
    }

    const uint32_t fcount = c.u32();
    if (c.bad) return false;
    if (fcount > (c.n - c.p) / 12) return false;   // 3 x u32 per face
    mesh.indices.reserve((size_t)fcount * 3);
    for (uint32_t i = 0; i < fcount; i++)
        for (int k = 0; k < 3; k++) mesh.indices.push_back(c.u32());
    return !c.bad;
}

bool parseV3(Cursor& c, ScxFile& out, std::string* err) {
    while (c.p + 4 < c.n) {
        ScxMesh mesh;
        bool chainEnd = false;
        const size_t matStart = c.p;
        if (!readMaterialV3(c, mesh.material, chainEnd)) {
            if (err) *err = "v3: bad material block at " + std::to_string(matStart);
            return false;
        }
        if (chainEnd) break;
        uint32_t matSize;
        std::memcpy(&matSize, c.d + matStart, 4);
        if (!readMeshV3(c, mesh, strideV3(mesh.material, matSize))) {
            if (err) *err = "v3: bad geometry for material '" + mesh.material.name + "'";
            return false;
        }
        out.meshes.push_back(std::move(mesh));
    }
    return true;
}

// ------------------------------------------------------------------ v4

void readTexMapV4(Cursor& c, ScxTexMap& t) {
    t.present  = true;
    t.index    = c.u32();
    t.channel  = c.u32();
    t.tileFlag = c.u32();
    t.tile[0]   = c.f32(); t.tile[1]   = c.f32();
    t.offset[0] = c.f32(); t.offset[1] = c.f32();
}

// Returns false only when the member walk does not land exactly on the end
// of the declared block -- which is the one way to tell that a member's size
// was guessed wrong. The material itself is still filled in either way.
bool readMaterialV4(Cursor& c, ScxMaterial& m) {
    const size_t blockStart = c.p;
    m.typeWord = c.u32();           // chunk tag repeated, or a material type?
    const uint32_t blockSize = c.u32();
    m.flags = c.u32();
    c.u32();                        // MaterialOpacityRGBA
    const uint32_t count = c.u32();
    if (c.bad || count > 100) return false;

    for (uint32_t i = 0; i < count && !c.bad; i++) {
        const uint32_t type = c.u32();
        const uint32_t family = type >> 24;
        switch (type) {
        case 0x00000000:
            for (int k = 0; k < 4; k++) m.diffuse[k]  = c.u8() / 255.0f;
            break;
        case 0x00000001:
            for (int k = 0; k < 4; k++) m.specular[k] = c.u8() / 255.0f;
            break;
        case 0x00000002:
            for (int k = 0; k < 4; k++) m.emissive[k] = c.u8() / 255.0f;
            break;
        case 0x01000000: m.specIntensity    = c.f32() / 100.0f; break;
        case 0x01000001: m.reflectIntensity = c.f32();          break;
        case 0x01000002: m.bumpIntensity    = c.f32() / 100.0f; break;
        case 0x06000000: readTexMapV4(c, m.diffuseMap);    break;
        case 0x06000001: readTexMapV4(c, m.diffuseMix2);   break;
        case 0x06000002: readTexMapV4(c, m.bumpMap);       break;
        case 0x06000003: readTexMapV4(c, m.reflectionMap); break;
        case 0x06000004: readTexMapV4(c, m.emissiveMap);   break;
        case 0x06000005: readTexMapV4(c, m.slot5);         break;
        case 0x08000000: m.name = c.str(32);               break;
        default:
            if (const char* d = getenv("SLRR_MATMEMBERS"))
                (void)d, std::fprintf(stderr, "[matmember] 0x%08X\n", type);
            // Unknown member: the family in the top byte fixes its size, so
            // the stream stays aligned even for subtypes this build never
            // emits (the dirt and wreck overlays other games add, say).
            if (family == 0x06) { ScxTexMap t; readTexMapV4(c, t); }
            else if (family == 0x08) c.skip(32);
            else c.skip(4);
            break;
        }
    }
    if (m.name.empty()) m.name = "Material";
    if (c.bad) return false;
    return blockSize >= 20 && blockStart + blockSize <= c.n
        && c.p == blockStart + blockSize;
}

bool readVertsV4(Cursor& c, ScxMesh& mesh) {
    c.skip(8);                                  // block type and size
    const uint32_t count = c.u32();
    mesh.vertexFlags = c.u32();
    if (c.bad) return false;
    const size_t stride = scxVertexStride(mesh.vertexFlags);
    const int bones = scxBoneCount(mesh.vertexFlags);
    if (stride == 0) return false;
    if (count > (c.n - c.p) / stride) return false;

    mesh.verts.resize(count);
    const uint32_t f = mesh.vertexFlags;
    for (uint32_t i = 0; i < count; i++) {
        ScxVertex& v = mesh.verts[i];
        if (f & SCX_POSITION) for (int k = 0; k < 3; k++) v.pos[k] = c.f32() * kScxUnit;
        if (bones > 0) {
            float sum = 0;
            for (int k = 0; k < bones - 1; k++) { v.weight[k] = c.f32(); sum += v.weight[k]; }
            v.weight[bones - 1] = 1.0f - sum;          // the stored weights are one short
            for (int k = bones; k < 4; k++) v.weight[k] = 0;
        }
        if (f & SCX_BONE_INDEX) {
            const uint32_t w = c.u32();
            for (int k = 0; k < 4; k++) v.bone[k] = (uint8_t)((w >> (8 * k)) & 0xFF);
        }
        if (f & SCX_NORMAL) for (int k = 0; k < 3; k++) v.nrm[k] = c.f32();
        if (f & SCX_EMISSIVE) c.skip(4);
        if (f & SCX_COLOR) for (int k = 0; k < 4; k++) v.rgba[k] = c.u8();
        if (f & SCX_UV1) { v.uv[0][0] = c.f32(); v.uv[0][1] = c.f32(); }
        if (f & SCX_UV2) { v.uv[1][0] = c.f32(); v.uv[1][1] = c.f32(); }
        if (f & SCX_UV3) { v.uv[2][0] = c.f32(); v.uv[2][1] = c.f32(); }
        if (f & SCX_TANGENT)     c.skip(12);
        if (f & SCX_BUMP_NORMAL) c.skip(12);
        if (c.bad) return false;
    }
    return true;
}

// Entry type 3: the bone palette the following group's per-vertex bone
// bytes index into. u32 type, u32 size (header included), u32 0, u32 count,
// then count skeleton bone ids.
bool readBonesV4(Cursor& c, ScxMesh& mesh) {
    c.skip(8);                                  // block type and size
    c.skip(4);                                  // always 0 in this install
    const uint32_t count = c.u32();
    if (c.bad || count > 1024) return false;
    if (count > (c.n - c.p) / 4) return false;
    mesh.bonePalette.resize(count);
    for (uint32_t i = 0; i < count; i++) mesh.bonePalette[i] = c.u32();
    return !c.bad;
}

bool readIndicesV4(Cursor& c, ScxMesh& mesh) {
    c.skip(8);                                  // block type and size
    const uint32_t count = c.u32();             // index count, not faces
    if (c.bad) return false;
    const uint32_t tris = count / 3;
    if (tris > (c.n - c.p) / 6) return false;
    mesh.indices.reserve((size_t)tris * 3);
    for (uint32_t i = 0; i < tris * 3; i++) mesh.indices.push_back(c.u16());
    return !c.bad;
}

bool parseV4(Cursor& c, ScxFile& out, std::string* err) {
    const uint32_t count = c.u32();
    // A 12-byte file -- header plus a zero count -- is a deliberate empty
    // placeholder, not a broken mesh. The install ships 13 of them: fence
    // segments, a lamp holder, an ambience marker. Nothing to parse, and
    // nothing wrong either.
    if (c.bad || count > 4096) {
        if (err) *err = "v4: implausible entry count " + std::to_string(count);
        return false;
    }
    if (count == 0) return true;
    const size_t table = c.p;
    if (table + (size_t)count * 8 > c.n) {
        if (err) *err = "v4: entry table overruns the file";
        return false;
    }

    int mesh = -1;
    bool physics = false;
    for (uint32_t i = 0; i < count; i++) {
        c.seek(table + (size_t)i * 8);
        const uint32_t type = c.u32();
        const uint32_t off  = c.u32();
        if (c.bad) break;
        if (off >= c.n) continue;              // a dangling entry, not fatal

        if (mesh == -1 && type == 1) physics = true;
        if (type == 0 || (type == 1 && physics)) {
            out.meshes.push_back(ScxMesh());
            out.meshes.back().physics = physics;
            mesh++;
        } else if (type == 3) {
            // A skin group. It starts a submesh, but reuses the one the
            // material above it just opened rather than leaving that empty.
            if (mesh < 0 || !out.meshes[(size_t)mesh].verts.empty()) {
                ScxMesh next;
                if (mesh >= 0) next.material = out.meshes[(size_t)mesh].material;
                next.physics = physics;
                out.meshes.push_back(std::move(next));
                mesh++;
            }
        }
        if (mesh < 0) continue;

        c.seek(off);
        c.bad = false;
        ScxMesh& m = out.meshes[(size_t)mesh];
        switch (type) {
        case 0: if (!readMaterialV4(c, m.material)) out.matWalkMismatch++; break;
        case 3: if (!readBonesV4(c, m))   { if (err) *err = "v4: bad bone palette"; return false; } break;
        case 4: if (!readVertsV4(c, m))   { if (err) *err = "v4: bad vertex block"; return false; } break;
        case 5: if (!readIndicesV4(c, m)) { if (err) *err = "v4: bad index block";  return false; } break;
        default: break;                        // 1 is the marker itself
        }
        c.bad = false;
    }
    return true;
}

} // namespace

int scxBoneCount(uint32_t f) {
    if (f & SCX_BONE_WEIGHT3) return 4;
    if (f & SCX_BONE_WEIGHT2) return 3;
    if (f & SCX_BONE_WEIGHT1) return 2;
    if (f & SCX_BONE_WEIGHT0) return 1;
    return 0;
}

size_t scxVertexStride(uint32_t f) {
    size_t s = 0;
    if (f & SCX_POSITION)     s += 12;
    const int bones = scxBoneCount(f);
    if (bones > 1) s += 4 * (size_t)(bones - 1);   // the last weight is implied
    if (f & SCX_BONE_INDEX)   s += 4;
    if (f & SCX_NORMAL)       s += 12;
    if (f & SCX_EMISSIVE)     s += 4;
    if (f & SCX_COLOR)        s += 4;
    if (f & SCX_UV1)          s += 8;
    if (f & SCX_UV2)          s += 8;
    if (f & SCX_UV3)          s += 8;
    if (f & SCX_TANGENT)      s += 12;
    if (f & SCX_BUMP_NORMAL)  s += 12;
    return s;
}

size_t ScxFile::totalVerts() const {
    size_t n = 0;
    for (const ScxMesh& m : meshes) n += m.verts.size();
    return n;
}

size_t ScxFile::totalTris() const {
    size_t n = 0;
    for (const ScxMesh& m : meshes) n += m.triangles();
    return n;
}

bool ScxFile::bounds(float lo[3], float hi[3]) const {
    bool any = false;
    for (int k = 0; k < 3; k++) {
        lo[k] =  std::numeric_limits<float>::infinity();
        hi[k] = -std::numeric_limits<float>::infinity();
    }
    for (const ScxMesh& m : meshes)
        for (const ScxVertex& v : m.verts) {
            any = true;
            for (int k = 0; k < 3; k++) {
                if (v.pos[k] < lo[k]) lo[k] = v.pos[k];
                if (v.pos[k] > hi[k]) hi[k] = v.pos[k];
            }
        }
    return any;
}

bool parseScx(const unsigned char* d, size_t n, const std::string& name,
              ScxFile& out, std::string* err) {
    out.path = name;
    out.meshes.clear();
    if (n < 8 || std::memcmp(d, "INVO", 4) != 0) {
        if (err) *err = name + ": not an INVO mesh";
        return false;
    }
    Cursor c{d, n, 8, false};
    std::memcpy(&out.version, d + 4, 4);
    switch (out.version) {
    case 3:  return parseV3(c, out, err);
    case 4:
    case 6:
    case 11: return parseV4(c, out, err);
    default:
        if (err) *err = name + ": unsupported SCX version " + std::to_string(out.version);
        return false;
    }
}

bool loadScx(const std::string& path, ScxFile& out, std::string* err) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) { if (err) *err = "cannot open " + path; return false; }
    std::fseek(fp, 0, SEEK_END);
    const long n = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (n <= 0) { std::fclose(fp); if (err) *err = path + ": empty"; return false; }
    std::vector<unsigned char> d((size_t)n);
    const size_t got = std::fread(d.data(), 1, (size_t)n, fp);
    std::fclose(fp);
    if (got != (size_t)n) { if (err) *err = path + ": short read"; return false; }
    return parseScx(d.data(), d.size(), path, out, err);
}

} // namespace slrr
