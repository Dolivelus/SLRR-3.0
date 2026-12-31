// The city's props drawn by the host: see cityprops.h.
#include "cityprops.h"

#if defined(SLRR_HAVE_GL)
#define CITYPROPS_GL 1
#include "gl_api.h"
#endif

#include "map.h"
#include "objlib.h"
#include "rpk.h"
#include "scx.h"
#include "texture.h"
#include "x86host.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace slrr {
namespace cityprops {
namespace {

// ------------------------------------------------------------------ data
struct Vtx { float p[3]; float n[3]; float uv[2]; };
struct Sub { uint32_t first = 0, count = 0; int tex = -1; uint8_t mode = 0; };   // mode: 0 opaque, 1 cutout, 2 blended
struct Proto { std::vector<Sub> subs; float c[3] = {0, 0, 0}; float r = 0; std::string name; };
struct Inst { float m[12]; uint32_t proto = 0; float c[3]; float r = 0; uint8_t when = 0; uint32_t gametype = 0; uint16_t node = 0; };   // when: 0 always, 1 day, 2 night
struct Cell { float lo[3], hi[3]; std::vector<uint32_t> insts; };
struct Data {
    std::string pack;
    std::vector<Vtx> verts;
    std::vector<uint32_t> idx;
    std::vector<Proto> protos;
    std::vector<Inst> insts;
    std::vector<const TextureFile*> texs;
    std::map<std::string, std::unique_ptr<TextureFile>> texStore;
    std::vector<Cell> cells;
    size_t skipped = 0;
    std::map<uint32_t, size_t> skippedTypes;   // gametypes without a definition the host can read
    std::unordered_map<uint64_t, std::vector<uint32_t>> at;   // its parts by 1 m cell (drawsAt)
    std::unordered_map<uint32_t, int8_t> nodes;   // the nodes it draws, by id (low 16 bits): 1 always, 2 by day
    std::unordered_set<uint32_t> known;           // the nodes that hold placements
    // the nodes the engine has been told to skip (handedOver): the host draws a placement only once
    // its node is one of them, so nothing is drawn by both (a house front in Valo fighting itself
    // in the depth buffer, Delo #1) and nothing by neither while the decision is still to come
    std::unique_ptr<std::atomic<uint8_t>[]> handed{new std::atomic<uint8_t>[65536]()};
    size_t partsFlagged = 0;                  // parts left out for flags other than day/night
    size_t leftToEngine = 0;                  // placements in nodes the engine keeps
    size_t byDayOnly = 0;                     // placements the host draws by day only (lamps)
};

// a world position as a 1 m cell
uint64_t cellKey(int64_t x, int64_t y, int64_t z) {
    return ((uint64_t)(x & 0x1fffff) << 42) | ((uint64_t)(y & 0x1fffff) << 21) | (uint64_t)(z & 0x1fffff);
}
int64_t q1(float v) { return (int64_t)std::floor(v); }

const uint32_t kFlagsDay = 68, kFlagsNight = 4;

void mul3(const float a[9], const float b[9], float o[9]) {
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) o[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
}

const TextureFile* texture(Data& d, const std::string& root, const std::string& rel, int& id) {
    id = -1;
    if (rel.empty()) return nullptr;
    const std::string path = resolveCaseInsensitive(root, rel);
    if (path.empty()) return nullptr;
    auto it = d.texStore.find(path);
    if (it == d.texStore.end()) {
        std::unique_ptr<TextureFile> tf(new TextureFile);
        std::string e;
        if (loadTexture(path, *tf, &e)) buildMipChain(*tf);
        if (!tf->ok()) tf.reset();
        it = d.texStore.emplace(path, std::move(tf)).first;
    }
    if (!it->second) return nullptr;
    const TextureFile* t = it->second.get();
    for (size_t i = 0; i < d.texs.size(); ++i) if (d.texs[i] == t) { id = (int)i; return t; }
    d.texs.push_back(t);
    id = (int)d.texs.size() - 1;
    return t;
}

// One mesh with the part's texture list, in its own frame.
uint32_t proto(Data& d, std::unordered_map<std::string, uint32_t>& protos, std::map<std::string, ScxFile>& meshes,
               const std::string& root, const std::string& meshPath, const std::vector<std::string>& texPaths) {
    std::string key = meshPath;
    for (const std::string& t : texPaths) { key += '|'; key += t; }
    auto it = protos.find(key);
    if (it != protos.end()) return it->second;
    auto mit = meshes.find(meshPath);
    if (mit == meshes.end()) {
        ScxFile sf; std::string e;
        if (!loadScx(meshPath, sf, &e)) sf.meshes.clear();
        mit = meshes.emplace(meshPath, std::move(sf)).first;
    }
    Proto p;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (const ScxMesh& sm : mit->second.meshes) {
        if (sm.physics || sm.verts.empty() || sm.indices.size() < 3) continue;
        Sub s;
        const ScxTexMap& base = sm.material.baseMap();
        if (base.present && base.index < texPaths.size()) {
            const TextureFile* tf = texture(d, root, texPaths[base.index], s.tex);
            if (tf) {
                switch (classifyAlpha(tf->levels[0].image).kind) {
                case AlphaKind::kCutout: s.mode = 1; break;
                case AlphaKind::kDecal: s.mode = 2; break;
                case AlphaKind::kModulate: bakeModulate(*const_cast<TextureFile*>(tf)); break;
                default: break;
                }
            }
        }
        const uint32_t v0 = (uint32_t)d.verts.size();
        for (const ScxVertex& v : sm.verts) {
            Vtx o;
            for (int k = 0; k < 3; ++k) { o.p[k] = v.pos[k]; o.n[k] = v.nrm[k]; lo[k] = std::min(lo[k], v.pos[k]); hi[k] = std::max(hi[k], v.pos[k]); }
            o.uv[0] = v.uv[0][0]; o.uv[1] = v.uv[0][1];
            d.verts.push_back(o);
        }
        s.first = (uint32_t)d.idx.size();
        for (size_t t = 0; t + 2 < sm.indices.size(); t += 3) {
            const uint32_t a = sm.indices[t], b = sm.indices[t + 1], c = sm.indices[t + 2];
            if (a >= sm.verts.size() || b >= sm.verts.size() || c >= sm.verts.size()) continue;
            d.idx.push_back(v0 + a); d.idx.push_back(v0 + b); d.idx.push_back(v0 + c);
        }
        s.count = (uint32_t)d.idx.size() - s.first;
        if (s.count) p.subs.push_back(s);
    }
    if (!p.subs.empty()) {
        float rr = 0;
        for (int k = 0; k < 3; ++k) { p.c[k] = (lo[k] + hi[k]) * 0.5f; const float h = (hi[k] - lo[k]) * 0.5f; rr += h * h; }
        p.r = std::sqrt(rr);
    }
    p.name = meshPath.substr(meshPath.find_last_of("/\\") + 1);
    const uint32_t id = (uint32_t)d.protos.size();
    d.protos.push_back(std::move(p));
    protos.emplace(key, id);
    return id;
}

// A lottery slot's choice: the engine's own seed is not known, so a hash of the placement's position
// (stable for a building, different between neighbours).
uint32_t lottery(const MapInstance& inst, const ObjRenderPart& part) {
    uint32_t h = 2166136261u;
    for (int k = 0; k < 3; ++k) {
        uint32_t bits; const float q = std::floor(inst.pos[k] * 16.0f);
        std::memcpy(&bits, &q, 4);
        h = (h ^ bits) * 16777619u;
    }
    h ^= part.renderId * 2654435761u;
    return part.variants[h % part.variants.size()];
}

bool build(const std::string& root, const std::string& packName, Data& d) {
    static std::mutex dbMu;   // (one build at a time: the resource database is shared)
    std::lock_guard<std::mutex> lk(dbMu);
    const auto t0 = std::chrono::steady_clock::now();
    ResourceDB& db = resourceDB();
    if (!db.packCount()) db.loadAll(root);
    std::string base = packName;
    for (char& c : base) if (c == '\\') c = '/';
    const RpkPack* pk = db.pack(base.substr(base.find_last_of('/') + 1));
    if (!pk) { std::fprintf(stderr, "[city] %s: no such pack\n", packName.c_str()); return false; }
    MapFile mf;
    if (!readMap(*pk, mf, &db, root)) { std::fprintf(stderr, "[city] %s: no map in it\n", packName.c_str()); return false; }
    std::map<uint32_t, ObjectDef> defs;
    std::map<uint32_t, std::pair<std::string, std::vector<std::string>>> variantMesh;
    std::unordered_map<std::string, uint32_t> protos;
    std::map<std::string, ScxFile> meshes;
    // What the host takes: placements of objects that are static meshes only. An object with a
    // part that has no mesh (a light and its glow) or a traffic light's lens (lit by the traffic
    // logic) stays with the engine. The engine walks a map node with all its placements, so a
    // node is the host's only as far as every placement in it is (classOf, nodeCls); the engine
    // skips exactly those nodes (drawsNode) and keeps the rest whole.
    auto defOf = [&](uint32_t gametype) -> const ObjectDef& {
        auto it = defs.find(gametype);
        if (it == defs.end()) {
            ObjectDef def;
            if (readObjectDef(db, *pk, gametype, root, def)) keepTopLod(def);
            it = defs.emplace(gametype, std::move(def)).first;
        }
        return it->second;
    };
    std::map<uint32_t, size_t> engineKeeps;   // gametype -> placements, for the log
    // 1: static meshes only; 2: meshes and a light (a street lamp: the host's by day, the
    // engine's at night, when its light and glow are on); 0: the engine's (no definition the
    // host reads, or a traffic light's lens, which the traffic logic lights)
    auto classOf = [&](uint32_t gametype) -> int {
        const ObjectDef& def = defOf(gametype);
        if (!def.ok()) return 0;
        int cls = 1;
        for (const ObjRenderPart& part : def.parts) {
            if (part.meshResolved.empty()) { cls = 2; continue; }     // a light
            std::string lo = part.meshResolved;
            for (char& ch : lo) ch = (char)std::tolower((unsigned char)ch);
            if (lo.find("lamp_lane") != std::string::npos || lo.find("lamp_walker") != std::string::npos) return 0;
        }
        return cls;
    };
    std::unordered_map<uint32_t, int> nodeCls;   // the lowest class of a node's placements
    auto worse = [](int a, int b) { return (a == 0 || b == 0) ? 0 : std::max(a, b); };
    for (const MapInstance& inst : mf.instances) {
        const int cls = classOf(inst.gametype);
        if (cls != 1) engineKeeps[inst.gametype]++;
        if (!inst.nodeId) continue;
        auto nit = nodeCls.find(inst.nodeId);
        if (nit == nodeCls.end()) nodeCls.emplace(inst.nodeId, cls); else nit->second = worse(nit->second, cls);
    }
    for (auto& kv : nodeCls) d.known.insert(kv.first & 0xffff);
    // (a node skipped by the engine takes the nodes under it along: it is the host's only as far
    // as they all are)
    std::function<int(const MapNode&)> treeCls = [&](const MapNode& n) {
        int cls = 1;
        for (const MapNode& ch : n.children) cls = worse(cls, treeCls(ch));
        auto nit = nodeCls.find(n.id);
        if (nit != nodeCls.end()) { cls = worse(cls, nit->second); nit->second = cls; }
        return cls;
    };
    for (const MapSection& sec : mf.sections) for (const MapNode& n : sec.nodes) treeCls(n);
    for (const MapInstance& inst : mf.instances) {
        const ObjectDef& def = defOf(inst.gametype);
        if (!def.ok()) { d.skipped++; d.skippedTypes[inst.gametype]++; continue; }
        const int cls = inst.nodeId ? nodeCls[inst.nodeId] : classOf(inst.gametype);
        if (cls == 0) { d.leftToEngine++; continue; }
        if (cls == 2) d.byDayOnly++;
        static const std::string traceNodes = [] { const char* e = std::getenv("SLRR_CITY_NODES"); return std::string(e ? e : ""); }();
        if (!traceNodes.empty()) {
            char key[16]; std::snprintf(key, sizeof key, "%04x", inst.nodeId & 0xffff);
            if (traceNodes.find(key) != std::string::npos) {
                std::fprintf(stderr, "[citynode] %s gametype %08x pos %.4f %.4f %.4f rot %.5f %.5f %.5f\n", key, inst.gametype, inst.pos[0], inst.pos[1], inst.pos[2], inst.rot[0], inst.rot[1], inst.rot[2]);
                for (const ObjRenderPart& part : def.parts)
                    std::fprintf(stderr, "[citynode]   part %x pos %.4f %.4f %.4f rot %.5f %.5f %.5f %s\n", part.renderId, part.pos[0], part.pos[1], part.pos[2], part.rot[0], part.rot[1], part.rot[2], part.meshResolved.c_str());
            }
        }
        float wm[9];
        yprMatrix(inst.rot, wm);
        for (const ObjRenderPart& part : def.parts) {
            if (part.meshResolved.empty()) continue;           // a light, or a gap
            uint8_t when = 0;
            if (part.flags == kFlagsDay) when = 1;
            else if (part.flags == kFlagsNight) when = 2;
            else if (part.flags != 0) { d.partsFlagged++; continue; }
            if (cls == 2) { if (when == 2) continue; when = 1; }   // (a lamp: by day only)
            std::string meshPath = part.meshResolved;
            std::vector<std::string> texPaths = part.texturePaths;
            if (!part.variants.empty()) {
                const uint32_t pick = lottery(inst, part);
                if (pick == 0) continue;                       // an empty slot
                if (pick != part.renderId) {
                    auto vit = variantMesh.find(pick);
                    if (vit == variantMesh.end()) {
                        std::string mp;
                        const RpkPack* vp = nullptr;
                        const RpkEntry* ro = db.resolve(def.ownerPack ? *def.ownerPack : *pk, pick, &vp);
                        if (ro) {
                            const std::string mr = ro->value("mesh");
                            const RpkEntry* me = ro;
                            if (!mr.empty() && vp) me = db.resolve(*vp, (uint32_t)std::strtoul(mr.c_str(), nullptr, 0));
                            if (me && !me->sourceFile().empty()) {
                                std::string ext = me->sourceFile().size() > 4 ? me->sourceFile().substr(me->sourceFile().size() - 4) : "";
                                for (char& c : ext) c = (char)std::tolower((unsigned char)c);
                                if (ext == ".scx" || ext == ".scy") mp = resolveCaseInsensitive(root, me->sourceFile());
                            }
                        }
                        vit = variantMesh.emplace(pick, std::make_pair(mp, texPaths)).first;
                    }
                    if (vit->second.first.empty()) continue;
                    meshPath = vit->second.first;
                }
            }
            const uint32_t pid = proto(d, protos, meshes, root, meshPath, texPaths);
            const Proto& P = d.protos[pid];
            if (P.subs.empty()) continue;
            float pm[9], R[9];
            yprMatrix(part.rot, pm);
            mul3(wm, pm, R);
            float t[3];
            transformPoint(wm, inst.pos, part.pos, t);
            Inst in;
            for (int r = 0; r < 3; ++r) { in.m[r * 4] = R[r * 3]; in.m[r * 4 + 1] = R[r * 3 + 1]; in.m[r * 4 + 2] = R[r * 3 + 2]; in.m[r * 4 + 3] = t[r]; }
            for (int r = 0; r < 3; ++r) in.c[r] = R[r * 3] * P.c[0] + R[r * 3 + 1] * P.c[1] + R[r * 3 + 2] * P.c[2] + t[r];
            in.r = P.r;
            in.proto = pid;
            in.when = when;
            in.gametype = inst.gametype;
            in.node = (uint16_t)(inst.nodeId & 0xffff);
            d.at[cellKey(q1(in.m[3]), q1(in.m[7]), q1(in.m[11]))].push_back((uint32_t)d.insts.size());
            if (inst.nodeId) d.nodes[inst.nodeId & 0xffff] = (int8_t)cls;
            d.insts.push_back(in);
        }
    }
    if (std::getenv("SLRR_CITY_LOG")) {
        // the meshes placed most often, and the object definitions behind the most placements
        std::vector<std::pair<uint32_t, uint32_t>> n(d.protos.size());
        for (uint32_t i = 0; i < n.size(); ++i) n[i] = {0, i};
        for (const Inst& in : d.insts) n[in.proto].first++;
        std::sort(n.rbegin(), n.rend());
        for (const auto& kv : protos) for (size_t i = 0; i < n.size() && i < 25; ++i) if (kv.second == n[i].second)
            std::fprintf(stderr, "[city]   mesh x%-5u r %6.2f  %zu subs  %s\n", n[i].first, d.protos[kv.second].r, d.protos[kv.second].subs.size(), kv.first.c_str());
        std::map<uint32_t, int> byDef;
        for (const MapInstance& inst : mf.instances) byDef[inst.gametype]++;
        std::vector<std::pair<int, uint32_t>> bd;
        for (auto& kv : byDef) bd.push_back({kv.second, kv.first});
        std::sort(bd.rbegin(), bd.rend());
        for (size_t i = 0; i < bd.size() && i < 12; ++i) {
            ObjectDef def;
            readObjectDef(db, *pk, bd[i].second, root, def);   // (all its levels of detail)
            std::fprintf(stderr, "[city]   object %08x x%d %s (%zu parts):", bd[i].second, bd[i].first, def.name.c_str(), def.parts.size());
            for (const ObjRenderPart& pt : def.parts) std::fprintf(stderr, " [%x lod %d-%d fl %u var %zu %s]", pt.renderId, pt.lodLo, pt.lodHi, pt.flags, pt.variants.size(), pt.meshPath.c_str());
            std::fprintf(stderr, "\n");
            for (const ObjRenderPart& pt : def.parts) for (uint32_t v : pt.variants) {
                const RpkPack* vp = nullptr;
                const RpkEntry* ro = v ? db.resolve(def.ownerPack ? *def.ownerPack : *pk, v, &vp) : nullptr;
                std::string mesh = "-";
                if (ro) {
                    const std::string mr = ro->value("mesh");
                    const RpkEntry* me = (!mr.empty() && vp) ? db.resolve(*vp, (uint32_t)std::strtoul(mr.c_str(), nullptr, 0)) : ro;
                    mesh = me ? me->sourceFile() : std::string("(mesh id unresolved)");
                }
                std::fprintf(stderr, "[city]     render %x variant %x: %s %s\n", pt.renderId, v, ro ? ro->name.c_str() : "(unresolved)", mesh.c_str());
            }
        }
    }
    // the grid: 64 m cells in plan
    std::map<std::pair<int, int>, size_t> cellOf;
    for (uint32_t i = 0; i < d.insts.size(); ++i) {
        const Inst& in = d.insts[i];
        const std::pair<int, int> key((int)std::floor(in.c[0] / 64.f), (int)std::floor(in.c[2] / 64.f));
        auto it = cellOf.find(key);
        if (it == cellOf.end()) {
            Cell c;
            for (int k = 0; k < 3; ++k) { c.lo[k] = 1e30f; c.hi[k] = -1e30f; }
            d.cells.push_back(c);
            it = cellOf.emplace(key, d.cells.size() - 1).first;
        }
        Cell& c = d.cells[it->second];
        for (int k = 0; k < 3; ++k) { c.lo[k] = std::min(c.lo[k], in.c[k] - in.r); c.hi[k] = std::max(c.hi[k], in.c[k] + in.r); }
        c.insts.push_back(i);
    }
    // within a cell, by mesh: the instances of one mesh are drawn together
    for (Cell& c : d.cells) std::sort(c.insts.begin(), c.insts.end(), [&](uint32_t a, uint32_t b) { return d.insts[a].proto < d.insts[b].proto; });
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "[city] %s: %zu placements -> %zu instances of %zu meshes, %zu triangles, %zu textures, %zu cells (%zu without a definition), %.1f s\n",
                 packName.c_str(), mf.instances.size(), d.insts.size(), d.protos.size(), d.idx.size() / 3, d.texs.size(), d.cells.size(), d.skipped, s);
    if (std::getenv("SLRR_CITY_PROTOS")) {   // which meshes the host draws, with how many placements each
        std::vector<size_t> n(d.protos.size(), 0);
        for (const Inst& in : d.insts) if (in.proto < n.size()) n[in.proto]++;
        for (size_t i = 0; i < d.protos.size(); ++i) std::fprintf(stderr, "[city]   mesh %s x%zu r %.1f\n", d.protos[i].name.c_str(), n[i], d.protos[i].r);
    }
    {
        size_t withNode = 0;
        for (const MapInstance& inst : mf.instances) if (inst.nodeId) ++withNode;
        std::fprintf(stderr, "[city]   %zu of %zu placements tied to their scene node; %zu nodes drawn by the host (%zu placements by day only), %zu placements left to the engine (traffic lights, or sharing a node with one); %zu parts left out for their flags\n",
                     withNode, mf.instances.size(), d.nodes.size(), d.byDayOnly, d.leftToEngine, d.partsFlagged);
        std::string list; size_t n = 0;
        for (auto& kv : engineKeeps) if (++n <= 24) { char b[32]; std::snprintf(b, sizeof b, " %08x x%zu", kv.first, kv.second); list += b; }
        std::fprintf(stderr, "[city]   objects the engine keeps:%s%s\n", list.c_str(), n > 24 ? " ..." : "");
    }
    if (!d.skippedTypes.empty()) {   // (the engine keeps drawing these: drawsAt says no)
        std::string list;
        for (auto& kv : d.skippedTypes) { char b[32]; std::snprintf(b, sizeof b, " %08x x%zu", kv.first, kv.second); list += b; }
        std::fprintf(stderr, "[city]   left to the engine (no definition the host reads):%s\n", list.c_str());
    }
    return !d.insts.empty();
}

// ------------------------------------------------------------------ packs
struct Pack {
    std::atomic<int> state{0};   // 0 building, 1 ready, 2 failed
    std::unique_ptr<Data> data;
    bool uploaded = false;
#ifdef CITYPROPS_GL
    GLuint vbo = 0, ibo = 0;
    std::vector<GLuint> tex;
#endif
};
std::mutex gMu;
std::map<std::string, std::shared_ptr<Pack>> gPacks;

} // namespace

bool enabled() {
    static const bool on = [] { const char* e = std::getenv("SLRR_CITY"); return e && std::atoi(e) != 0; }();
    return on;
}

void dumpNear(const float eye[3], float R) {
    std::lock_guard<std::mutex> lk(gMu);
    for (auto& kv : gPacks) {
        if (kv.second->state.load() != 1 || !kv.second->data) continue;
        const Data& d = *kv.second->data;
        for (const Inst& in : d.insts) {
            const float dx = in.c[0] - eye[0], dz = in.c[2] - eye[2];
            if (dx * dx + dz * dz >= R * R) continue;
            std::fprintf(stderr, "[citycmp] host gametype %08x %s c %.1f %.1f %.1f r %.2f t %.1f %.1f %.1f when %u\n", in.gametype, d.protos[in.proto].name.c_str(),
                         in.c[0], in.c[1], in.c[2], in.r, in.m[3], in.m[7], in.m[11], in.when);
        }
    }
}

int drawsNode(const std::string& pack, uint32_t id) {
    std::shared_ptr<Pack> pk;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gPacks.find(pack);
        if (it == gPacks.end()) return -1;
        pk = it->second;
    }
    if (pk->state.load() != 1 || !pk->data) return -1;
    auto it = pk->data->nodes.find(id & 0xffff);
    if (it != pk->data->nodes.end()) return it->second;
    return pk->data->known.count(id & 0xffff) ? 0 : 3;
}

void handedOver(const std::string& pack, uint32_t id) {
    std::shared_ptr<Pack> pk;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gPacks.find(pack);
        if (it == gPacks.end()) return;
        pk = it->second;
    }
    if (pk->state.load() != 1 || !pk->data) return;
    pk->data->handed[id & 0xffff].store(1, std::memory_order_relaxed);
}

bool drawsAt(const std::string& pack, const float p[3], float tol) {
    std::shared_ptr<Pack> pk;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gPacks.find(pack);
        if (it == gPacks.end()) return false;
        pk = it->second;
    }
    if (pk->state.load() != 1 || !pk->data) return false;
    const Data& d = *pk->data;
    const int64_t x = q1(p[0]), y = q1(p[1]), z = q1(p[2]);
    const float tol2 = std::max(tol, 0.05f) * std::max(tol, 0.05f);
    for (int dx = -1; dx <= 1; ++dx)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dz = -1; dz <= 1; ++dz) {
                auto it = d.at.find(cellKey(x + dx, y + dy, z + dz));
                if (it == d.at.end()) continue;
                for (uint32_t i : it->second) {
                    const Inst& in = d.insts[i];
                    const float ex = in.m[3] - p[0], ey = in.m[7] - p[1], ez = in.m[11] - p[2];
                    if (ex * ex + ey * ey + ez * ez <= tol2) return true;
                }
            }
    return false;
}

float nearest(const std::string& pack, const float p[3], float out[3]) {
    std::shared_ptr<Pack> pk;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gPacks.find(pack);
        if (it == gPacks.end()) return -1;
        pk = it->second;
    }
    if (pk->state.load() != 1 || !pk->data) return -1;
    float best = 1e30f;
    const Inst* hit = nullptr;
    for (const Inst& in : pk->data->insts) {
        const float dx = in.m[3] - p[0], dy = in.m[7] - p[1], dz = in.m[11] - p[2], d = dx * dx + dy * dy + dz * dz;
        if (d < best) { best = d; out[0] = in.m[3]; out[1] = in.m[7]; out[2] = in.m[11]; hit = &in; }
    }
    if (hit) std::fprintf(stderr, "[city]     (the host's: gametype %08x %s, R row 0 %.3f %.3f %.3f)\n", hit->gametype, pk->data->protos[hit->proto].name.c_str(), hit->m[0], hit->m[1], hit->m[2]);
    return std::sqrt(best);
}

std::atomic<int> gDay{-1};   // set by glDraw from the sun the engine lights with; -1 not yet known
bool day() { return gDay.load() == 1; }

bool overlay() {
    static const bool on = [] { const char* e = std::getenv("SLRR_CITY_OVERLAY"); return e && std::atoi(e) != 0; }();
    return on;
}

bool want(const std::string& root, const std::string& pack) {
    std::shared_ptr<Pack> p;
    {
        std::lock_guard<std::mutex> lk(gMu);
        auto it = gPacks.find(pack);
        if (it == gPacks.end()) {
            p = std::make_shared<Pack>();
            gPacks.emplace(pack, p);
            setKeepTextureBlocks(true);
            std::thread([p, pack, root] {
                std::unique_ptr<Data> d(new Data);
                d->pack = pack;
                const bool ok = build(root, pack, *d);
                if (ok) p->data = std::move(d);
                p->state.store(ok ? 1 : 2);
            }).detach();
            return false;
        }
        p = it->second;
    }
    return p->state.load() == 1;
}

#ifdef CITYPROPS_GL
namespace {
GLuint gProg = 0, gVao = 0, gInstBuf = 0;
GLint uView, uProj, uFix, uSunDir, uSunCol, uAmb, uFogP, uFogC, uMode, uTex, uARef, uTint;
bool gGlFailed = false;

GLuint compile(GLenum type, const std::string& src) {
    GLuint s = glCreateShader(type);
    const char* p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[1024]; glGetShaderInfoLog(s, sizeof log, nullptr, log); std::fprintf(stderr, "[city] shader: %s\n", log); glDeleteShader(s); return 0; }
    return s;
}
bool glSetup() {
    if (gProg) return true;
    if (gGlFailed) return false;
#if defined(SLRR_GL_DESKTOP)
    if (!glDrawElementsInstanced || !glVertexAttribDivisor) { gGlFailed = true; std::fprintf(stderr, "[city] the driver has no instanced drawing\n"); return false; }
    const std::string ver = "#version 330 core\n";
#else
    const std::string ver = "#version 300 es\nprecision highp float;\n";
#endif
    const std::string vs = ver +
        "layout(location = 0) in vec3 aPos; layout(location = 1) in vec3 aNrm; layout(location = 2) in vec2 aUv;\n"
        "layout(location = 3) in vec4 aR0; layout(location = 4) in vec4 aR1; layout(location = 5) in vec4 aR2;\n"
        "uniform mat4 uView, uProj; uniform vec4 uFix; uniform vec3 uSunDir, uSunCol, uAmb; uniform vec4 uFogP;\n"
        "out vec2 vUv; out vec3 vCol; out float vFog;\n"
        "void main() {\n"
        "  vec4 p = vec4(aPos, 1.0);\n"
        "  vec3 w = vec3(dot(aR0, p), dot(aR1, p), dot(aR2, p));\n"
        "  vec3 n = vec3(dot(aR0.xyz, aNrm), dot(aR1.xyz, aNrm), dot(aR2.xyz, aNrm));\n"
        "  float nl = length(n) > 0.0 ? max(dot(normalize(n), -uSunDir), 0.0) : 1.0;\n"
        "  vec4 e = uView * vec4(w, 1.0);\n"
        "  vec4 c = uProj * e;\n"
        "  c.x += uFix.x * c.w; c.y = -c.y + uFix.y * c.w;\n"
        "  gl_Position = vec4(c.x, c.y, 2.0 * c.z - c.w, c.w);\n"
        "  vCol = clamp(uAmb + uSunCol * nl, 0.0, 1.0);\n"
        "  vUv = aUv;\n"
        "  vFog = uFogP.w > 0.5 ? clamp((uFogP.y - abs(e.z)) / max(uFogP.y - uFogP.x, 1e-6), 0.0, 1.0) : 1.0;\n"
        "}\n";
    const std::string fs = ver +
        "in vec2 vUv; in vec3 vCol; in float vFog;\n"
        "uniform sampler2D uTex; uniform vec3 uFogC; uniform int uMode; uniform float uARef; uniform vec3 uTint;\n"
        "out vec4 oCol;\n"
        "void main() {\n"
        "  vec4 t = uMode >= 4 ? vec4(1.0) : texture(uTex, vUv);\n"
        "  int m = uMode & 3;\n"
        "  if (m == 1 && t.a < uARef) discard;\n"
        "  vec3 c = mix(uFogC, t.rgb * vCol, vFog);\n"
        "  oCol = vec4(c * uTint, m == 2 ? t.a : 1.0);\n"
        "}\n";
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) { gGlFailed = true; return false; }
    gProg = glCreateProgram();
    glAttachShader(gProg, v); glAttachShader(gProg, f);
    glLinkProgram(gProg);
    GLint ok = 0; glGetProgramiv(gProg, GL_LINK_STATUS, &ok);
    if (!ok) { char log[1024]; glGetProgramInfoLog(gProg, sizeof log, nullptr, log); std::fprintf(stderr, "[city] program: %s\n", log); gGlFailed = true; gProg = 0; return false; }
    uView = glGetUniformLocation(gProg, "uView"); uProj = glGetUniformLocation(gProg, "uProj"); uFix = glGetUniformLocation(gProg, "uFix");
    uSunDir = glGetUniformLocation(gProg, "uSunDir"); uSunCol = glGetUniformLocation(gProg, "uSunCol"); uAmb = glGetUniformLocation(gProg, "uAmb");
    uFogP = glGetUniformLocation(gProg, "uFogP"); uFogC = glGetUniformLocation(gProg, "uFogC"); uMode = glGetUniformLocation(gProg, "uMode");
    uTex = glGetUniformLocation(gProg, "uTex"); uARef = glGetUniformLocation(gProg, "uARef"); uTint = glGetUniformLocation(gProg, "uTint");
    glGenVertexArrays(1, &gVao);
    glGenBuffers(1, &gInstBuf);
    return true;
}
void upload(Pack& p) {
    Data& d = *p.data;
    glGenBuffers(1, &p.vbo); glGenBuffers(1, &p.ibo);
    glBindBuffer(GL_ARRAY_BUFFER, p.vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(d.verts.size() * sizeof(Vtx)), d.verts.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, p.ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(d.idx.size() * 4), d.idx.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    const double mb = (d.verts.size() * sizeof(Vtx) + d.idx.size() * 4) / 1048576.0;
    p.tex.assign(d.texs.size(), 0);
    bool s3tc = false;
    {
        GLint n = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &n);
        for (GLint i = 0; i < n; ++i) {
            const char* e = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
            if (e && !std::strcmp(e, "GL_EXT_texture_compression_s3tc")) s3tc = true;
        }
    }
    size_t texBytes = 0;
    for (size_t i = 0; i < d.texs.size(); ++i) {
        const TextureFile& t = *d.texs[i];
        GLuint id = 0;
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        // The file's own DXT blocks where every level has them and the card takes S3TC: a
        // quarter to an eighth of the memory. (Textures bakeModulate rewrote have none.)
        const bool packed = s3tc && t.hasBlocks();
        for (size_t l = 0; l < t.levels.size(); ++l) {
            const Image& im = t.levels[l].image;
            const std::vector<uint8_t>& bl = t.levels[l].blocks;
            texBytes += packed ? bl.size() : im.rgba.size();
            if (packed) glCompressedTexImage2D(GL_TEXTURE_2D, (GLint)l, (GLenum)t.blockFormat, (GLsizei)im.width, (GLsizei)im.height, 0, (GLsizei)bl.size(), bl.data());
            else glTexImage2D(GL_TEXTURE_2D, (GLint)l, GL_RGBA8, (GLsizei)im.width, (GLsizei)im.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, im.rgba.data());
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (GLint)t.levels.size() - 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        p.tex[i] = id;
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    p.uploaded = true;
    std::fprintf(stderr, "[city] %s on the card: %.1f MB of meshes, %zu textures in %.1f MB\n", d.pack.c_str(), mb, d.texs.size(), texBytes / 1048576.0);
    // GL has them now
    std::vector<Vtx>().swap(d.verts); std::vector<uint32_t>().swap(d.idx);
    d.texStore.clear(); d.texs.clear();
}

struct Batch { uint32_t proto; uint32_t first, count; };   // instances [first, first + count) of the frame's list

void drawPack(Pack& p, const Look& look, const Detail& det, bool night, double& tris, size_t& drawn) {
    Data& d = *p.data;
    // frustum planes from view * proj (row vectors: clip = p * M)
    float M[16];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
        float s = 0; for (int k = 0; k < 4; ++k) s += look.view[r * 4 + k] * look.proj[k * 4 + c];
        M[r * 4 + c] = s;
    }
    auto col = [&](int c, float o[4]) { for (int r = 0; r < 4; ++r) o[r] = M[r * 4 + c]; };
    float pl[6][4], c0[4], c1[4], c2[4], c3[4];
    col(0, c0); col(1, c1); col(2, c2); col(3, c3);
    for (int k = 0; k < 4; ++k) {
        pl[0][k] = c3[k] + c0[k]; pl[1][k] = c3[k] - c0[k];
        pl[2][k] = c3[k] + c1[k]; pl[3][k] = c3[k] - c1[k];
        pl[4][k] = c2[k];         pl[5][k] = c3[k] - c2[k];
    }
    for (auto& q : pl) { const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]); if (l > 0) for (int k = 0; k < 4; ++k) q[k] /= l; }
    auto sphereIn = [&](const float c[3], float r) {
        for (auto& q : pl) if (q[0] * c[0] + q[1] * c[1] + q[2] * c[2] + q[3] < -r) return false;
        return true;
    };
    auto boxIn = [&](const float lo[3], const float hi[3]) {
        for (auto& q : pl) {
            const float x = q[0] > 0 ? hi[0] : lo[0], y = q[1] > 0 ? hi[1] : lo[1], z = q[2] > 0 ? hi[2] : lo[2];
            if (q[0] * x + q[1] * y + q[2] * z + q[3] < 0) return false;
        }
        return true;
    };
    // the visible instances, by mesh
    static std::vector<uint32_t> vis;
    vis.clear();
    for (const Cell& c : d.cells) {
        if (!boxIn(c.lo, c.hi)) continue;
        for (uint32_t i : c.insts) {
            const Inst& in = d.insts[i];
            if (!d.handed[in.node].load(std::memory_order_relaxed)) continue;
            if (in.when == 1 && night) continue;
            if (in.when == 2 && !night) continue;
            const float dx = det.eye[0] - in.c[0], dy = det.eye[1] - in.c[1], dz = det.eye[2] - in.c[2];
            const float dd = dx * dx + dy * dy + dz * dz;
            float detail = det.maxDetail;
            if (dd >= det.nearSq) { detail = std::min(det.maxDetail, in.r * det.scale / std::sqrt(dd)); }
            if (detail + det.base < det.cut) continue;
            if (!sphereIn(in.c, in.r)) continue;
            vis.push_back(i);
        }
    }
    std::sort(vis.begin(), vis.end(), [&](uint32_t a, uint32_t b) { return d.insts[a].proto < d.insts[b].proto; });
    static std::vector<float> mats;
    static std::vector<Batch> batches;
    mats.resize(vis.size() * 12);
    batches.clear();
    for (size_t k = 0; k < vis.size(); ++k) {
        const Inst& in = d.insts[vis[k]];
        std::memcpy(&mats[k * 12], in.m, 48);
        if (batches.empty() || batches.back().proto != in.proto) batches.push_back({in.proto, (uint32_t)k, 0});
        batches.back().count++;
    }
    drawn += vis.size();
    if (vis.empty()) return;
    glBindBuffer(GL_ARRAY_BUFFER, gInstBuf);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(mats.size() * 4), mats.data(), GL_STREAM_DRAW);
    struct Draw { uint32_t batch; uint32_t off, count; int tex; uint8_t mode; };
    static std::vector<Draw> draws;
    draws.clear();
    for (uint32_t b = 0; b < batches.size(); ++b)
        for (const Sub& s : d.protos[batches[b].proto].subs) draws.push_back({b, s.first, s.count, s.tex, s.mode});
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, p.ibo);
    glBindBuffer(GL_ARRAY_BUFFER, p.vbo);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vtx), (const void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Vtx), (const void*)12);
    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), (const void*)24);
    for (int a = 3; a < 6; ++a) { glEnableVertexAttribArray((GLuint)a); glVertexAttribDivisor((GLuint)a, 1); }
    // opaque and cut out first, blended after (no depth write)
    for (int pass = 0; pass < 2; ++pass) {
        if (pass == 1) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); glDepthMask(GL_FALSE); }
        int curTex = -2, curMode = -1;
        uint32_t curBatch = ~0u;
        for (const Draw& dr : draws) {
            if ((dr.mode == 2) != (pass == 1)) continue;
            if (dr.batch != curBatch) {
                curBatch = dr.batch;
                glBindBuffer(GL_ARRAY_BUFFER, gInstBuf);
                const uintptr_t o = (uintptr_t)batches[dr.batch].first * 48;
                glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, 48, (const void*)o);
                glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, 48, (const void*)(o + 16));
                glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, 48, (const void*)(o + 32));
            }
            const int mode = dr.mode | (dr.tex < 0 ? 4 : 0);
            if (mode != curMode) { glUniform1i(uMode, mode); curMode = mode; }
            if (dr.tex != curTex && dr.tex >= 0) { glBindTexture(GL_TEXTURE_2D, p.tex[(size_t)dr.tex]); curTex = dr.tex; }
            glDrawElementsInstanced(GL_TRIANGLES, (GLsizei)dr.count, GL_UNSIGNED_INT, (const void*)(uintptr_t)(dr.off * 4), (GLsizei)batches[dr.batch].count);
            tris += (double)dr.count / 3 * batches[dr.batch].count;
        }
    }
    glDisable(GL_BLEND); glDepthMask(GL_TRUE);
    for (int a = 3; a < 6; ++a) { glVertexAttribDivisor((GLuint)a, 0); glDisableVertexAttribArray((GLuint)a); }
    for (int a = 0; a < 3; ++a) glDisableVertexAttribArray((GLuint)a);
}
} // namespace

// The engine hands D3D its world in units of 10 cm (the view matrix's translation is ten times
// the eye in metres, D3D9GL_CITYLOOK showed it); the props are built in metres
constexpr float kEngineUnitsPerMetre = 10.f;

void glDraw(const Look& engineLook, const Detail& det) {
    Look look = engineLook;
    for (int i = 0; i < 12; ++i) look.view[i] *= kEngineUnitsPerMetre;   // p * S(10) * view (rows 0-2)
    std::vector<std::shared_ptr<Pack>> ready;
    {
        std::lock_guard<std::mutex> lk(gMu);
        for (auto& kv : gPacks) if (kv.second->state.load() == 1) ready.push_back(kv.second);
    }
    if (ready.empty() || !glSetup()) return;
    for (auto& p : ready) if (!p->uploaded) upload(*p);
    glUseProgram(gProg);
    glBindVertexArray(gVao);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(uTex, 0);
    glUniformMatrix4fv(uView, 1, GL_FALSE, look.view);
    glUniformMatrix4fv(uProj, 1, GL_FALSE, look.proj);
    glUniform4f(uFix, look.fix[0], look.fix[1], 0, 0);
    glUniform3fv(uSunDir, 1, look.sunDir);
    glUniform3fv(uSunCol, 1, look.sunColour);
    glUniform3fv(uAmb, 1, look.ambient);
    glUniform4f(uFogP, look.fogStart, look.fogEnd, 0, look.fog ? 1.f : 0.f);
    glUniform3fv(uFogC, 1, look.fogColour);
    glUniform1f(uARef, std::max(look.alphaRef, 1.f / 255.f));
    { const float red[3] = {1.f, 0.35f, 0.35f}, white[3] = {1.f, 1.f, 1.f}; glUniform3fv(uTint, 1, overlay() ? red : white); }
    if (look.vp[2] > 0 && look.vp[3] > 0) glViewport(look.vp[0], look.vp[1], look.vp[2], look.vp[3]);
    glDepthRangef(look.depth[0], look.depth[1]);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); glDepthMask(GL_TRUE);
    glDisable(GL_CULL_FACE); glDisable(GL_BLEND); glDisable(GL_STENCIL_TEST); glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    const float sunLum = 0.2126f * look.sunColour[0] + 0.7152f * look.sunColour[1] + 0.0722f * look.sunColour[2];
    // (night as the time-of-day schedule has it: it has no "lamps on" flag, but its fog colour
    // tracks the dark, below 0.30 from 19:00 to 08:00; the sun stays too bright at night)
    const float fogLum = 0.2126f * look.fogColour[0] + 0.7152f * look.fogColour[1] + 0.0722f * look.fogColour[2];
    // The engine's own switch when it has one: System.syncGameTime (0x47BFF0) sets 0x6178D0 for
    // its night materials (20:00-01:00 and 05:00-07:00). Guessing from the fog took an overcast
    // day for night, and the host drew a house's night mesh over its day one: the dark dithered
    // house front in Valo (Delo, #1).
    bool night = look.fog ? fogLum < 0.3f : sunLum < 0.3f;
    if (x86::gSpaceBase) {
        uint32_t flag;
        std::memcpy(&flag, x86::gSpaceBase + 0x6178d0, 4);
        night = flag != 0;
    }
    if ((look.fog || gDay.load() < 0) && gDay.exchange(night ? 0 : 1) != (night ? 0 : 1))   // (no fog seen: as before)
        std::fprintf(stderr, "[city] %s (fog %.2f, sun %.2f): street lamps drawn by the %s\n", night ? "night" : "day", look.fog ? fogLum : -1.f, sunLum, night ? "engine" : "host");
    double tris = 0; size_t drawn = 0;
    for (auto& p : ready) drawPack(*p, look, det, gDay.load() == 0, tris, drawn);   // (the frame's night, as decided)
    glBindVertexArray(0);
    glUseProgram(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    static int frames = 0; static double sumTris = 0; static size_t sumDrawn = 0;
    sumTris += tris; sumDrawn += drawn;
    if (++frames == 300) {
        std::fprintf(stderr, "[city] per frame: %.0f props drawn, %.0f k triangles%s\n", sumDrawn / 300.0, sumTris / 300.0 / 1000.0, night ? " (night)" : "");
        frames = 0; sumTris = 0; sumDrawn = 0;
    }
}
#else
void glDraw(const Look&, const Detail&) {}
#endif

} // namespace cityprops
} // namespace slrr
