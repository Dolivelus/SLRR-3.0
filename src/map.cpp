#include "map.h"
#include "rpk.h"
#include "scx.h"

#include <algorithm>
#include <functional>
#include <cstring>
#include <cstdlib>
#include <limits>

namespace slrr {

namespace {

int32_t  i32(const unsigned char* p) { int32_t v;  std::memcpy(&v, p, 4); return v; }
uint32_t u32(const unsigned char* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

constexpr size_t kPolyVertex = 56;   // the only vertex format this build writes
constexpr size_t kPhysFace   = 28;   // surface id, three indices, plane normal
constexpr size_t kNodeFixed  = 71;   // plus a name, whose length byte is at +22

// A POLY block, but only if it closes exactly on its declared size. That is
// the whole validation: a mesh header walked at the wrong pitch leaves the
// cursor somewhere other than the end, so a block either reads or is rejected.
bool parsePoly(const std::vector<unsigned char>& d, size_t i, MapPoly& out) {
    if (i + 16 > d.size()) return false;
    const int32_t size  = i32(&d[i + 4]);
    const int32_t nmesh = i32(&d[i + 12]);
    if (size < 8) return false;
    const size_t end = i + 8 + (size_t)size;
    if (end > d.size() || nmesh <= 0 || nmesh > 1000000) return false;

    size_t o = i + 16;
    out.offset = (uint32_t)i;
    out.meshes.clear();
    for (int32_t k = 0; k < nmesh; k++) {
        if (o + 12 > end) return false;
        MapMesh m;
        m.material      = i32(&d[o]);
        m.vertexCount   = (uint32_t)i32(&d[o + 4]);
        m.triangleCount = (uint32_t)i32(&d[o + 8]);
        m.fileOffset    = (uint32_t)(o + 12);
        if (m.vertexCount > 20000000u || m.triangleCount > 20000000u) return false;
        const size_t vbytes = (size_t)m.vertexCount * kPolyVertex;
        const size_t ibytes = (size_t)m.triangleCount * 3 * 4;
        if (vbytes > end - o || ibytes > end - o - 12 - vbytes) return false;
        o = o + 12 + vbytes + ibytes;
        if (o > end) return false;
        out.meshes.push_back(m);
    }
    return o == end;
}

bool parsePhys(const std::vector<unsigned char>& d, size_t i, MapPhys& out) {
    if (i + 12 > d.size()) return false;
    const int32_t size = i32(&d[i + 4]);
    const int32_t nf   = i32(&d[i + 8]);
    if (size < 4 || nf < 0) return false;
    const size_t end = i + 8 + (size_t)size;
    if (end > d.size()) return false;
    const size_t vo = i + 12 + (size_t)nf * kPhysFace;
    if (vo + 4 > end) return false;
    const int32_t nv = i32(&d[vo]);
    if (nv < 0) return false;
    if (vo + 4 + (size_t)nv * 12 != end) return false;
    out.offset = (uint32_t)i;
    out.faces  = (uint32_t)nf;
    out.verts  = (uint32_t)nv;
    return true;
}

// A block tag is four bytes, and at least one real tag -- "RSD\0", the text
// chunk -- is NUL-padded rather than four characters. Accepting only fully
// printable tags made the walk stop dead at the first RSD chunk in a node,
// which is why no tag other than POLY and PHYS was ever reported.
bool tagLooksPrintable(const unsigned char* p) {
    bool pad = false;
    for (int k = 0; k < 4; k++) {
        if (p[k] == 0) { pad = true; continue; }
        if (pad) return false;                       // text, then NUL, then text
        if (p[k] < 0x20 || p[k] > 0x7E) return false;
    }
    return p[0] != 0;
}

} // namespace

namespace {

// One level of the node table: i32 0, i32 count, then count records. Returns
// false when the table does not read cleanly; `consumed` is where it ended,
// which should be the start of the body's RSD chunk or the body's end.
bool readNodeTable(const std::vector<unsigned char>& d, size_t at, size_t end,
                   std::vector<MapNode>& out, size_t* consumed) {
    if (at + 8 > end) return false;
    if (i32(&d[at]) != 0) return false;
    const int32_t cnt = i32(&d[at + 4]);
    if (cnt < 0 || cnt > 1000000) return false;
    size_t o = at + 8;
    for (int32_t k = 0; k < cnt; k++) {
        if (o + 23 > end) return false;
        MapNode n;
        n.super    = u32(&d[o]);
        n.id       = u32(&d[o + 4]);
        n.tag      = (uint16_t)(d[o + 8] | (d[o + 9] << 8));
        n.bodyOff  = u32(&d[o + 14]);
        n.bodySize = u32(&d[o + 18]);
        const unsigned nl = d[o + 22];
        if (o + 71 + nl > end) return false;
        // Name first, THEN the 48-byte block -- the same order as the pack's
        // own entry table. With an empty name the two orderings coincide,
        // which is why the first sections checked out either way; a named
        // node read box-first gives wild floats, because those bytes are the
        // name.
        if (nl) n.name.assign((const char*)&d[o + 23],
                              nl - (d[o + 23 + nl - 1] == 0 ? 1 : 0));
        const size_t bx = o + 23 + nl;
        n.hasBox = (n.tag & 0x100) != 0;
        std::memcpy(n.boxCentre, &d[bx], 12);
        std::memcpy(n.boxHalf,   &d[bx + 12], 12);
        out.push_back(std::move(n));
        o += 71 + nl;
    }
    if (consumed) *consumed = o;
    return true;
}

// Depth-first over the tree, reading each node's own table out of its body.
void readNodeTree(const std::vector<unsigned char>& d, std::vector<MapNode>& level,
                  int depth, size_t& total, bool& ok) {
    for (MapNode& n : level) {
        n.depth = depth;
        total++;
        if (depth > 24 || n.bodySize == 0) continue;
        const size_t a = n.bodyOff, b = (size_t)n.bodyOff + n.bodySize;
        if (b > d.size()) { ok = false; continue; }
        // A body that does not start with the i32 0 marker is a leaf: it holds
        // only an RSD chunk, which is normal and not a failure.
        n.tableEnd = n.bodyOff;
        if (a + 8 > b || i32(&d[a]) != 0) continue;
        size_t used = 0;
        if (!readNodeTable(d, a, b, n.children, &used)) { ok = false; continue; }
        n.tableEnd = (uint32_t)used;
        readNodeTree(d, n.children, depth + 1, total, ok);
    }
}

// Walks the tagged blocks in [at, end), collecting POLY and PHYS. Spatial
// node tables are skipped the same way as at section level.
void walkBlocks(const std::vector<unsigned char>& d, size_t at, size_t end,
                std::vector<MapPoly>& polys, std::vector<MapPhys>& phys,
                std::vector<std::string>* unknown) {
    size_t i = at;
    while (i + 8 <= end) {
        if (i32(&d[i]) == 0) {
            const int32_t cnt = i32(&d[i + 4]);
            if (cnt < 0 || cnt > 1000000) return;
            size_t o = i + 8;
            for (int32_t k = 0; k < cnt; k++) {
                if (o + 23 > end) return;
                o += kNodeFixed + d[o + 22];
            }
            if (o > end) return;
            i = o;
            continue;
        }
        if (!tagLooksPrintable(&d[i])) return;
        const int32_t sz = i32(&d[i + 4]);
        if (sz < 0 || (size_t)sz + 8 > end - i) return;
        const char tag[5] = {(char)d[i], (char)d[i+1], (char)d[i+2], (char)d[i+3], 0};
        if (!std::strcmp(tag, "POLY")) {
            MapPoly p;
            if (parsePoly(d, i, p)) polys.push_back(std::move(p));
            else if (unknown) unknown->push_back("POLY(unparsed)");
        } else if (!std::strcmp(tag, "PHYS")) {
            MapPhys p;
            if (parsePhys(d, i, p)) phys.push_back(p);
            else if (unknown) unknown->push_back("PHYS(unparsed)");
        } else if (unknown) {
            unknown->push_back(tag);
        }
        i += 8 + (size_t)sz;
    }
}

// A node's own blocks sit between the end of its child table and the end of
// its body. A few nodes' bodies extend over their children's bodies rather
// than stopping before them, so the region is clipped at the first child that
// starts inside it -- without that, 81 blocks in this install get attributed
// to both a parent and a child.
void collectBodyOffsets(const std::vector<MapNode>& level, std::vector<uint32_t>& out) {
    for (const MapNode& n : level) {
        out.push_back(n.bodyOff);
        collectBodyOffsets(n.children, out);
    }
}

void attachBlocks(const std::vector<unsigned char>& d, std::vector<MapNode>& level,
                  const std::vector<uint32_t>& bodies) {
    for (MapNode& n : level) {
        const size_t a = n.tableEnd ? n.tableEnd : (size_t)n.bodyOff;
        size_t b = (size_t)n.bodyOff + n.bodySize;
        // Clip at the next body anywhere in the tree, not just at a direct
        // child: a few nodes' bodies run over a grandchild's, and without
        // this clip 81 blocks in this install land under two nodes at once.
        const auto nx = std::upper_bound(bodies.begin(), bodies.end(), (uint32_t)a);
        if (nx != bodies.end() && (size_t)*nx < b) b = *nx;
        if (a < b && b <= d.size()) walkBlocks(d, a, b, n.polys, n.phys, &n.otherTags);
        attachBlocks(d, n.children, bodies);
    }
}

} // namespace

size_t MapPoly::verts() const {
    size_t n = 0;
    for (const MapMesh& m : meshes) n += m.vertexCount;
    return n;
}
size_t MapPoly::tris() const {
    size_t n = 0;
    for (const MapMesh& m : meshes) n += m.triangleCount;
    return n;
}

namespace {
void walkTree(const std::vector<MapNode>& level,
              const std::function<void(const MapNode&)>& fn) {
    for (const MapNode& n : level) { fn(n); walkTree(n.children, fn); }
}
} // namespace

void forEachNode(const std::vector<MapNode>& level,
                 const std::function<void(const MapNode&)>& fn) {
    walkTree(level, fn);
}

size_t MapFile::totalVerts() const {
    size_t n = 0;
    for (const MapSection& s : sections) {
        for (const MapPoly& p : s.polys) n += p.verts();
        forEachNode(s.nodes, [&](const MapNode& x) {
            for (const MapPoly& p : x.polys) n += p.verts();
        });
    }
    return n;
}
size_t MapFile::totalTris() const {
    size_t n = 0;
    for (const MapSection& s : sections) {
        for (const MapPoly& p : s.polys) n += p.tris();
        forEachNode(s.nodes, [&](const MapNode& x) {
            for (const MapPoly& p : x.polys) n += p.tris();
        });
    }
    return n;
}
size_t MapFile::totalPhysFaces() const {
    size_t n = 0;
    for (const MapSection& s : sections) {
        for (const MapPhys& p : s.phys) n += p.faces;
        forEachNode(s.nodes, [&](const MapNode& x) {
            for (const MapPhys& p : x.phys) n += p.faces;
        });
    }
    return n;
}

bool sectionBounds(const RpkPack& pk, const MapSection& s, float lo[3], float hi[3]) {
    bool any = false;
    for (int k = 0; k < 3; k++) {
        lo[k] =  std::numeric_limits<float>::infinity();
        hi[k] = -std::numeric_limits<float>::infinity();
    }
    std::vector<const MapPoly*> all;
    for (const MapPoly& p : s.polys) all.push_back(&p);
    forEachNode(s.nodes, [&](const MapNode& x) {
        for (const MapPoly& p : x.polys) all.push_back(&p);
    });
    for (const MapPoly* pp : all) {
        const MapPoly& p = *pp;
        for (const MapMesh& m : p.meshes)
            for (uint32_t v = 0; v < m.vertexCount; v++) {
                const size_t at = (size_t)m.fileOffset + (size_t)v * kPolyVertex;
                if (at + 12 > pk.raw.size()) return any;
                float pos[3];
                std::memcpy(pos, &pk.raw[at], 12);
                any = true;
                for (int k = 0; k < 3; k++) {
                    if (pos[k] < lo[k]) lo[k] = pos[k];
                    if (pos[k] > hi[k]) hi[k] = pos[k];
                }
            }
    }
    return any;
}

void readInstances(const RpkPack& pk, std::vector<MapInstance>& out) {
    // A placement is two lines of text:
    //   gametype 0x........
    //   params <x>,<y>,<z>,<yaw>,<pitch>,<roll>
    //
    // These are NOT confined to entry records. A section's binary region
    // carries its own RSD text chunks, and that is where the bulk of them
    // live -- 29,026 of them in this install, against none visible from the
    // entry bodies alone. So the scan is over the whole file.
    //
    // A section's own record also has a `params` line, but its first field is
    // a hex render id rather than a number, which is what tells the two apart.
    const std::vector<unsigned char>& d = pk.raw;
    const char* base = (const char*)d.data();
    const size_t n = d.size();
    size_t at = 0;
    while (at + 8 < n) {
        const void* hit = std::memchr(d.data() + at, 'g', n - at - 8);
        if (!hit) break;
        const size_t i = (const unsigned char*)hit - d.data();
        at = i + 1;
        if (std::strncmp(base + i, "gametype", 8) != 0) continue;

        const char* c = base + i + 8;
        const char* lineEnd = base + n;
        while (c < lineEnd && *c != '\n') c++;
        if (c >= lineEnd) continue;
        MapInstance inst;
        inst.textOff = (uint32_t)i;
        {
            const char* h = base + i + 8;
            while (h < c && *h != '0') h++;
            if (h + 1 >= c || h[1] != 'x') continue;
            inst.gametype = (uint32_t)std::strtoul(h, nullptr, 16);
        }
        // params must be the very next line, or this is not a placement.
        const char* q = c + 1;
        while (q < base + n && (*q == ' ' || *q == '\t' || *q == '\r')) q++;
        if (q + 6 >= base + n || std::strncmp(q, "params", 6) != 0) continue;
        q += 6;
        while (q < base + n && (*q == ' ' || *q == '\t')) q++;
        if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) continue;   // a section
        bool ok = true;
        for (int k = 0; k < 6; k++) {
            char* endp = nullptr;
            const float v = std::strtof(q, &endp);
            if (endp == q) { ok = false; break; }
            if (k < 3) inst.pos[k] = v; else inst.rot[k - 3] = v;
            q = endp;
            while (*q == ' ' || *q == '\t') q++;
            if (*q == ',') q++;
        }
        if (ok) out.push_back(inst);
    }
}

namespace {

// All "key 0x........" values from a record, in order.
std::vector<uint32_t> hexValues(const std::string& body, const char* key) {
    std::vector<uint32_t> out;
    const size_t klen = std::strlen(key);
    size_t at = 0;
    while ((at = body.find(key, at)) != std::string::npos) {
        const bool atLineStart = at == 0 || body[at - 1] == '\n' || body[at - 1] == '\r';
        at += klen;
        if (!atLineStart) continue;
        const size_t h = body.find("0x", at);
        const size_t nl = body.find('\n', at);
        if (h == std::string::npos || (nl != std::string::npos && h > nl)) continue;
        out.push_back((uint32_t)std::strtoul(body.c_str() + h, nullptr, 16));
        at = h;
    }
    return out;
}

} // namespace

bool readMaterials(const ResourceDB& db, const RpkPack& pk, const RpkEntry& section,
                   const std::string& root, MapMaterials& out) {
    const std::vector<uint32_t> params = hexValues(section.body, "params");
    if (params.empty()) return false;
    out.renderId = params[0];

    const RpkPack* rpkOf = nullptr;
    const RpkEntry* render = db.resolve(pk, out.renderId, &rpkOf);
    if (!render || !rpkOf) return false;

    // The mesh resource names the .scy; the texture ids are the lookup table
    // the materials' map indices point into, and their ORDER is what matters.
    const std::vector<uint32_t> meshIds = hexValues(render->body, "mesh");
    for (uint32_t tid : hexValues(render->body, "texture")) {
        const RpkEntry* tex = db.resolve(*rpkOf, tid);
        const std::string sf = tex ? tex->sourceFile() : std::string();
        out.texturePaths.push_back(sf);
        out.textureResolved.push_back(sf.empty() ? std::string()
                                                 : resolveCaseInsensitive(root, sf));
    }
    if (meshIds.empty()) return false;
    const RpkEntry* mesh = db.resolve(*rpkOf, meshIds[0]);
    if (!mesh) return false;
    out.scyPath = mesh->sourceFile();
    if (out.scyPath.empty()) return false;
    out.scyResolved = resolveCaseInsensitive(root, out.scyPath);
    if (out.scyResolved.empty()) return false;

    ScxFile scy;
    std::string err;
    if (!loadScx(out.scyResolved, scy, &err)) return false;
    for (const ScxMesh& m : scy.meshes) {
        out.names.push_back(m.material.name);
        // 1,124 materials in the install name the SECOND diffuse slot and
        // no first one - 791 of them in objects - so the second slot is the
        // surface and there is no overlay at all. Reading only the first
        // slot left every one of them untextured.
        const ScxTexMap& base = m.material.baseMap();
        const uint32_t di = base.index;
        out.diffuse.push_back(base.present && di < out.texturePaths.size()
                                  ? (int)di : -1);
        out.diffuseChannel.push_back((int)base.channel);
        const uint32_t il = m.material.emissiveMap.index;
        out.illum.push_back(m.material.emissiveMap.present && il < out.texturePaths.size()
                                ? (int)il : -1);
        const uint32_t l2 = m.material.diffuseMix2.index;
        out.layer2.push_back(m.material.hasOverlay() && l2 < out.texturePaths.size()
                                 ? (int)l2 : -1);
        out.layer2Channel.push_back((int)m.material.diffuseMix2.channel);
        const uint32_t rf = m.material.reflectionMap.index;
        out.reflection.push_back(m.material.reflectionMap.present
                                 && rf < out.texturePaths.size() ? (int)rf : -1);
        // The v3 scalar beside specIntensity runs 5.4 / 10.8 / 14.04 / 20.52
        // across the reflective materials - ratios of two and four, which is
        // a SHININESS exponent, not a 0..1 reflectivity. So v3 carries no
        // reflection strength at all: the slot's presence is the signal, and
        // how strong it looks is the renderer's to set.
        out.reflectAmount.push_back(m.material.reflectIntensity > 0.f
                                    ? m.material.reflectIntensity : 1.0f);
        out.gloss.push_back(m.material.glossWeight);
        out.specAmount.push_back(m.material.specIntensity);
        out.matFlags.push_back(m.material.flags);
        out.matAlpha.push_back(m.material.diffuse[3]);
    }
    return !out.names.empty();
}

bool readMap(const RpkPack& pk, MapFile& out, const ResourceDB* db,
             const std::string& root) {
    const std::vector<unsigned char>& d = pk.raw;
    out.pack = pk.path;
    out.sections.clear();

    // Each section's blocks run from the end of its record to the start of the
    // next record anywhere in the file -- the bodies are laid out in order,
    // so the next body's offset is the section's hard limit.
    std::vector<uint32_t> bodyStarts;
    for (const RpkEntry& e : pk.entries)
        if (e.bodySize > 0 || e.bodyOff > 0) bodyStarts.push_back(e.bodyOff);
    std::sort(bodyStarts.begin(), bodyStarts.end());

    for (const RpkEntry& e : pk.entries) {
        if (e.kind() != 1) continue;

        MapSection s;
        s.name = e.name;
        s.id   = e.id;
        s.hasBox = e.hasBox;
        if (e.hasBox) {
            std::memcpy(s.boxCentre, e.boxCentre, 12);
            std::memcpy(s.boxHalf, e.boxHalf, 12);
            if (out.sceneName.empty()) {
                out.sceneName = e.name;
                out.hasBox = true;
                std::memcpy(out.boxCentre, e.boxCentre, 12);
                std::memcpy(out.boxHalf, e.boxHalf, 12);
            }
        }
        s.regionStart = e.bodyOff + e.bodySize;
        const auto nxt = std::upper_bound(bodyStarts.begin(), bodyStarts.end(), e.bodyOff);
        s.regionEnd = nxt == bodyStarts.end() ? (uint32_t)d.size() : *nxt;
        if (s.regionEnd < s.regionStart) s.regionEnd = s.regionStart;

        // The section body is the root of its spatial tree.
        if (e.bodySize > 0 && (size_t)e.bodyOff + e.bodySize <= d.size()) {
            size_t used = 0;
            if (readNodeTable(d, e.bodyOff, (size_t)e.bodyOff + e.bodySize,
                              s.nodes, &used)) {
                s.tableEnd = (uint32_t)used;
                readNodeTree(d, s.nodes, 1, s.treeNodes, s.treeOk);
            }
            else
                s.treeOk = false;
        }

        // The section's own blocks, between its child table and the start of
        // the first child body. Everything else belongs to a node.
        {
            const size_t a = s.tableEnd ? s.tableEnd : (size_t)e.bodyOff;
            size_t b = (size_t)e.bodyOff + e.bodySize;
            for (const MapNode& c : s.nodes)
                if (c.bodyOff >= a && c.bodyOff < b) b = c.bodyOff;
            if (a < b && b <= d.size())
                walkBlocks(d, a, b, s.polys, s.phys, &s.unknownTags);
        }

        // Attribute blocks to individual nodes as well. The section-level
        // walk above covers the same bytes; this says WHICH node each block
        // belongs to, which is what a renderer needs for culling.
        {
            std::vector<uint32_t> bodies;
            collectBodyOffsets(s.nodes, bodies);
            std::sort(bodies.begin(), bodies.end());
            bodies.erase(std::unique(bodies.begin(), bodies.end()), bodies.end());
            attachBlocks(d, s.nodes, bodies);
        }

        if (db) readMaterials(*db, pk, e, root, s.materials);
        out.sections.push_back(std::move(s));
    }

    readInstances(pk, out.instances);
    // which node each placement belongs to: its RSD text sits in that node's body, after the
    // node's child table (the innermost such body)
    {
        struct Span { uint32_t a, b, id; int depth; };
        std::vector<Span> spans;
        std::function<void(const std::vector<MapNode>&)> add = [&](const std::vector<MapNode>& ns) {
            for (const MapNode& n : ns) {
                const uint32_t a = n.tableEnd ? n.tableEnd : n.bodyOff, b = n.bodyOff + n.bodySize;
                if (b > a) spans.push_back({a, b, n.id, n.depth});
                add(n.children);
            }
        };
        for (const MapSection& sec : out.sections) add(sec.nodes);
        std::sort(spans.begin(), spans.end(), [](const Span& x, const Span& y) { return x.a < y.a; });
        for (MapInstance& inst : out.instances) {
            auto it = std::upper_bound(spans.begin(), spans.end(), inst.textOff, [](uint32_t v, const Span& sp) { return v < sp.a; });
            int best = -1;
            for (int k = 0; it != spans.begin() && k < 64; ++k) {
                --it;
                if (inst.textOff < it->b && it->depth > best) { best = it->depth; inst.nodeId = it->id; }
            }
        }
    }
    return !out.sections.empty();
}

} // namespace slrr
