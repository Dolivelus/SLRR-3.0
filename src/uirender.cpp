#include <cstdlib>
// Drawing what the game's own UI toolkit builds.
//
// SLRR's interface is not engine code: java.render.Osd is 73 methods of
// shipped script - createButton, createSlider, createText, menus, dialogs,
// focus - and the only thing underneath it is a handful of natives that make
// render nodes. So the host can run the real toolkit and then draw the scene
// graph those calls produced, which is what this does.
//
// Text is the interesting half. There is no font engine anywhere in SLRR.
// A font is a kind-14 render object whose record names a mesh and a texture:
//
//     slii24  ->  mesh 0x0000004A   frontend\meshes\Fonts\slii24.scx
//                 texture 0x00000026 frontend\textures\Fonts\SLII24.png
//
// and the mesh is a 256-cell GLYPH ATLAS: 1024 vertices, 512 triangles, four
// vertices per cell. The cell index is the character's own code - cells 33
// to 126 carry a texture rect, which is exactly the 94 printable ASCII
// characters, with 32 (space) deliberately blank. Each cell's quad already
// holds that glyph's proportional width, so a string is drawn by emitting one
// cell per character and advancing by the cell's own x extent. The same shape
// turns up in cars/meshes: font.scx, lcdfont.scx and osdfont.scx are all
// 1024/512 atlases, and so is slider.scx, which is a font and not a slider.
#include "uirender.h"
#include "rpk.h"
#include "scx.h"
#include "texture.h"
#include <cctype>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace slrr {

namespace {

// The populated cell range, and the blank cell the engine leaves for space.
constexpr size_t kCells = 256;
constexpr size_t kSpaceCell = 32;

const char* basename2(const char* p) {
    const char* s = std::strrchr(p, '/');
    return s ? s + 1 : p;
}

// "sourcefile a\b\c.png" -> "<root>/a/b/c.png", with the separators and the
// case fixed up the way the install actually stores them.
// Name as given, else case-folded: the records were written on Windows.
// No .ptx fallback: a missing source is the engine's untextured default
// (see loadUiResource), and the shipped build draws it that way.
std::string onDisk(const std::string& root, std::string rel) {
    for (char& c : rel) if (c == '\\') c = '/';
    const std::string direct = root + "/" + rel;
    if (FILE* fh = std::fopen(direct.c_str(), "rb")) { std::fclose(fh); return direct; }
    const std::string hit = resolveCaseInsensitive(root, rel);
    return hit.empty() ? direct : hit;
}

}  // namespace

static std::string lowerAscii(std::string v) {
    for (char& c : v) c = (char)std::tolower((unsigned char)c);
    return v;
}

bool loadUiFont(const std::string& root, const std::string& packPath,
                uint32_t entryId, UiFont& out, std::string* err) {
    ResourceDB db;
    std::string e;
    if (!db.loadPack(packPath, &e)) { if (err) *err = e; return false; }
    const RpkPack* p = &db.packs()[0];
    const RpkEntry* obj = p->byId(entryId);
    if (!obj) { if (err) *err = "no entry with that id"; return false; }
    out.name = obj->name;

    // The render object's record names its mesh and texture as pack-local ids.
    const std::string meshRef = obj->value("mesh");
    const std::string texRef  = obj->value("texture");
    if (meshRef.empty() || texRef.empty()) {
        if (err) *err = "entry " + obj->name + " names no mesh/texture";
        return false;
    }
    const uint32_t meshId = (uint32_t)std::strtoul(meshRef.c_str(), nullptr, 0);
    const uint32_t texId  = (uint32_t)std::strtoul(texRef.c_str(),  nullptr, 0);
    const RpkEntry* me = p->byId(meshId);
    const RpkEntry* te = p->byId(texId);
    if (!me || !te) { if (err) *err = "mesh or texture id does not resolve"; return false; }

    ScxFile f;
    if (!loadScx(onDisk(root, me->sourceFile()), f, &e)) {
        if (err) *err = "mesh: " + e;
        return false;
    }
    if (!loadTexture(onDisk(root, te->sourceFile()), out.atlas, &e)) {
        if (err) *err = "texture: " + e;
        return false;
    }
    buildMipChain(out.atlas);

    // One quad per cell, four vertices each, in cell order.
    out.cells.assign(kCells, UiGlyph{});
    size_t cell = 0;
    for (const ScxMesh& m : f.meshes) {
        if (m.physics) continue;
        const size_t quads = m.verts.size() / 4;
        for (size_t q = 0; q < quads && cell < kCells; q++, cell++) {
            UiGlyph& g = out.cells[cell];
            const ScxVertex& v0 = m.verts[q * 4];
            g.u0 = g.u1 = v0.uv[0][0];
            g.v0 = g.v1 = v0.uv[0][1];
            g.x0 = g.x1 = v0.pos[0];
            g.y0 = g.y1 = v0.pos[1];
            for (size_t k = 1; k < 4; k++) {
                const ScxVertex& v = m.verts[q * 4 + k];
                g.u0 = std::min(g.u0, v.uv[0][0]); g.u1 = std::max(g.u1, v.uv[0][0]);
                g.v0 = std::min(g.v0, v.uv[0][1]); g.v1 = std::max(g.v1, v.uv[0][1]);
                g.x0 = std::min(g.x0, v.pos[0]);   g.x1 = std::max(g.x1, v.pos[0]);
                g.y0 = std::min(g.y0, v.pos[1]);   g.y1 = std::max(g.y1, v.pos[1]);
            }
            g.present = (g.u1 > g.u0) && (g.v1 > g.v0);
            g.advance = g.x1 - g.x0;
        }
    }
    out.cellCount = cell;
    // Space has no rect of its own; the engine still advances by it. Use the
    // mean populated width, which is what the shipped layouts line up with.
    float sum = 0; size_t n = 0;
    for (const UiGlyph& g : out.cells) if (g.present) { sum += g.advance; n++; }
    out.meanAdvance = n ? sum / (float)n : 1.f;
    if (!out.cells[kSpaceCell].present)
        out.cells[kSpaceCell].advance = out.meanAdvance;
    for (const UiGlyph& g : out.cells) if (g.present) out.lineHeight =
        std::max(out.lineHeight, g.y1 - g.y0);
    return out.cellCount > 0;
}

float uiTextWidth(const UiFont& f, const std::string& s) {
    float w = 0;
    for (unsigned char c : s) if (c < f.cells.size()) w += f.cells[c].advance;
    return w;
}

void uiDrawText(Framebuffer& fb, const UiFont& f, const std::string& s,
                float x, float y, float scale, int align,
                const uint8_t rgba[4]) {
    if (f.cells.empty() || !f.atlas.ok()) return;
    const float total = uiTextWidth(f, s) * scale;
    // ALIGN_RIGHT 0, ALIGN_CENTER 1, ALIGN_LEFT 2 - java.render.Text's own
    // static values, which are not in the order the names suggest.
    float pen = x;
    if (align == 1) pen -= total * 0.5f;
    else if (align == 0) pen -= total;

    Material mat;
    mat.levels = f.atlas.levels.data();
    mat.levelCount = f.atlas.levels.size();
    mat.texture = &f.atlas.levels[0].image;
    mat.blend = true;                 // glyph edges are antialiased in alpha
    mat.alphaTest = false;
    mat.twoSided = true;
    mat.useVertexColour = true;
    mat.illumScale = 0.f;
    Light lit;
    lit.ambient = 1.0f;               // UI is unlit
    lit.strength = 0.0f;

    // Screen space straight through: an identity transform over clip
    // coordinates, with w = 1, so x and y are already normalised device
    // coordinates and the glyph quads land where the toolkit put them.
    const Mat4 id;
    std::vector<RVertex> vs;
    std::vector<uint32_t> is;
    vs.reserve(s.size() * 4);
    is.reserve(s.size() * 6);
    for (unsigned char c : s) {
        if (c >= f.cells.size()) continue;
        const UiGlyph& g = f.cells[c];
        const float w = g.advance * scale;
        if (g.present) {
            const float h = (g.y1 - g.y0) * scale;
            const uint32_t b = (uint32_t)vs.size();
            const float qx0 = pen, qx1 = pen + w;
            const float qy0 = y,   qy1 = y + h;
            const float uv[4][2] = {{g.u0, g.v1}, {g.u1, g.v1},
                                    {g.u1, g.v0}, {g.u0, g.v0}};
            const float px[4] = {qx0, qx1, qx1, qx0};
            const float py[4] = {qy0, qy0, qy1, qy1};
            for (int k = 0; k < 4; k++) {
                RVertex v;
                v.pos[0] = px[k]; v.pos[1] = py[k]; v.pos[2] = 0.f;
                v.uv[0] = uv[k][0]; v.uv[1] = uv[k][1];
                std::memcpy(v.rgba, rgba, 4);
                v.nrm[0] = 0; v.nrm[1] = 0; v.nrm[2] = 1;
                vs.push_back(v);
            }
            is.push_back(b); is.push_back(b + 1); is.push_back(b + 2);
            is.push_back(b); is.push_back(b + 2); is.push_back(b + 3);
        }
        pen += w;
    }
    if (is.empty()) return;
    drawTriangles(fb, id, vs.data(), vs.size(), is.data(), is.size(), mat, lit);
}

const char* uiFontBasename(const UiFont& f) { return basename2(f.name.c_str()); }

// ---------------------------------------------------------------- resources

bool loadUiResource(const std::string& root, const std::string& packPath,
                    uint32_t entryId, uint32_t texOverride,
                    UiResource& out, std::string* err,
                    const std::string& texPackPath) {
    ResourceDB db;
    std::string e;
    if (!db.loadPack(packPath, &e)) { if (err) *err = e; return false; }
    const RpkPack* p = &db.packs()[0];
    // The skin can come from another pack than the stock object: Catalog's
    // page backgrounds swap misc.catalog textures onto frontend's `etalon`.
    const RpkPack* tp = p;
    if (!texPackPath.empty() && texPackPath != packPath) {
        if (db.loadPack(texPackPath, &e)) tp = &db.packs().back();
        p = &db.packs()[0];
    }
    const RpkEntry* obj = p->byId(entryId);
    if (!obj) { if (err) *err = "no entry with that id"; return false; }
    out.name = obj->name;

    const std::string meshRef = obj->value("mesh");
    const std::string texRef  = obj->value("texture");
    if (meshRef.empty()) { if (err) *err = obj->name + " names no mesh"; return false; }
    out.meshId = (uint32_t)std::strtoul(meshRef.c_str(), nullptr, 0);
    out.texId  = texOverride ? texOverride
                             : (uint32_t)std::strtoul(texRef.c_str(), nullptr, 0);

    const RpkEntry* me = p->byId(out.meshId);
    const RpkEntry* te = (texOverride ? tp : p)->byId(out.texId);
    if (!me) { if (err) *err = "mesh id does not resolve"; return false; }

    ScxFile f;
    if (!loadScx(onDisk(root, me->sourceFile()), f, &e)) {
        if (err) *err = "mesh: " + e;
        return false;
    }
    if (te && !loadTexture(onDisk(root, te->sourceFile()), out.tex, &e)) {
        // frontend.rpk's buttonX entry names frontend\textures\ButtonX.ptx,
        // and no such file ships in this install - only Button1.ptx does. So
        // the skin a Style asks for can simply not exist. Fall back to the
        // stock object's own texture and say so, rather than dropping the
        // whole panel.
        out.texMissing = te->sourceFile();
        // `frontend.rpk` 0x18 `buttonX` names frontend\textures\ButtonX.ptx
        // and no such file ships. That is NOT a lost asset: Osd.java declares
        //
        //     RRT_NONE = new ResourceRef(frontend:0x00000018r);
        //         //atlatszo textura, mesh-t se renderelunk ha ezt kapja
        //
        // - "transparent texture, and we do not render the mesh either if it
        // gets this". 0x18 is the NULL SKIN sentinel, so its file is supposed
        // to be absent. Fall back to the stock object's own texture and say
        // so, rather than dropping the whole panel.
        // Any OTHER missing skin is not a sentinel, and the engine does not
        // skip it: frontend 0x0e `dialog` names GPS_Dialog.png, only a .ptx
        // of a framed panel ships beside it, and build 606 draws every
        // dialog as a flat, half-transparent mid-grey slab - no frame, no
        // title bars. That is the engine's untextured default showing
        // through, so that is what a missing skin becomes here.
        if (out.texId != 0x18) {
            if (getenv("SLRR_UI_TRACE"))
                std::printf("[ui] tex %04x (%s) missing -> engine default\n",
                            out.texId, te->sourceFile().c_str());
            TexLevel lv;
            lv.image.width = lv.image.height = 4;
            lv.image.rgba.assign(4 * 4 * 4, 0);
            for (size_t k = 0; k < 16; k++) {
                lv.image.rgba[k * 4 + 0] = lv.image.rgba[k * 4 + 1] =
                lv.image.rgba[k * 4 + 2] = 128;
                lv.image.rgba[k * 4 + 3] = 128;
            }
            out.tex = TextureFile{};
            out.tex.format = "default";
            out.tex.width = out.tex.height = 4;
            out.tex.levels.push_back(std::move(lv));
        } else {
        const RpkEntry* base = p->byId(
            (uint32_t)std::strtoul(texRef.c_str(), nullptr, 0));
        if (!base || !loadTexture(onDisk(root, base->sourceFile()), out.tex, &e)) {
            if (err) *err = "texture: " + e;
            return false;
        }
        out.texId = base->id;
        }
    }
    if (out.tex.ok()) buildMipChain(out.tex);

    // Whole-mesh extent, for a plain quad.
    float lo[3], hi[3];
    if (f.bounds(lo, hi)) out.quadXY = {lo[0], lo[1], hi[0], hi[1]};

    // An atlas is 256 four-vertex cells. Anything smaller is a plain shape.
    size_t quads = 0;
    for (const ScxMesh& m : f.meshes) if (!m.physics) quads += m.verts.size() / 4;
    out.isAtlas = (quads >= kCells);
    if (!out.isAtlas) return true;

    out.cells.assign(kCells, UiGlyph{});
    size_t cell = 0;
    for (const ScxMesh& m : f.meshes) {
        if (m.physics) continue;
        const size_t q4 = m.verts.size() / 4;
        for (size_t q = 0; q < q4 && cell < kCells; q++, cell++) {
            UiGlyph& g = out.cells[cell];
            const ScxVertex& v0 = m.verts[q * 4];
            g.u0 = g.u1 = v0.uv[0][0]; g.v0 = g.v1 = v0.uv[0][1];
            g.x0 = g.x1 = v0.pos[0];   g.y0 = g.y1 = v0.pos[1];
            for (size_t k = 1; k < 4; k++) {
                const ScxVertex& v = m.verts[q * 4 + k];
                g.u0 = std::min(g.u0, v.uv[0][0]); g.u1 = std::max(g.u1, v.uv[0][0]);
                g.v0 = std::min(g.v0, v.uv[0][1]); g.v1 = std::max(g.v1, v.uv[0][1]);
                g.x0 = std::min(g.x0, v.pos[0]);   g.x1 = std::max(g.x1, v.pos[0]);
                g.y0 = std::min(g.y0, v.pos[1]);   g.y1 = std::max(g.y1, v.pos[1]);
            }
            g.present = (g.u1 > g.u0) && (g.v1 > g.v0);
            g.advance = g.x1 - g.x0;
        }
    }
    out.cellCount = cell;
    float sum = 0; size_t n = 0;
    for (const UiGlyph& g : out.cells) if (g.present) { sum += g.advance; n++; }
    out.meanAdvance = n ? sum / (float)n : 1.f;
    if (!out.cells[kSpaceCell].present) out.cells[kSpaceCell].advance = out.meanAdvance;
    for (const UiGlyph& g : out.cells)
        if (g.present) out.lineHeight = std::max(out.lineHeight, g.y1 - g.y0);
    return out.cellCount > 0;
}

float uiResTextWidth(const UiResource& r, const std::string& s) {
    float w = 0;
    for (unsigned char c : s) if (c < r.cells.size()) w += r.cells[c].advance;
    return w;
}

namespace {
void fillMaterial(Material& mat, const TextureFile& tex) {
    if (!tex.levels.empty()) {
        mat.levels = tex.levels.data();
        mat.levelCount = tex.levels.size();
        mat.texture = &tex.levels[0].image;
    }
    mat.blend = true;
    mat.alphaTest = false;
    mat.twoSided = true;
    mat.useVertexColour = true;
    mat.illumScale = 0.f;
}
Light flatLight() { Light l; l.ambient = 1.0f; l.strength = 0.0f; return l; }
}  // namespace

void uiDrawResText(Framebuffer& fb, const UiResource& r, const std::string& s,
                   float x, float y, float scale, int align,
                   const uint8_t rgba[4], float xScale) {
    if (!r.isAtlas || r.cells.empty()) return;
    // xScale: a glyph is square in PIXELS, and NDC x is wider per pixel than
    // NDC y on a 4:3 screen - drawn with one scale for both, every label
    // came out a third too wide and letter-spaced.
    const float total = uiResTextWidth(r, s) * scale * xScale;
    float pen = x;
    if (align == 1) pen -= total * 0.5f;         // ALIGN_CENTER
    else if (align == 0) pen -= total;           // ALIGN_RIGHT
    Material mat; fillMaterial(mat, r.tex);
    const Light lit = flatLight();
    const Mat4 id;
    std::vector<RVertex> vs;
    std::vector<uint32_t> is;
    for (unsigned char c : s) {
        if (c >= r.cells.size()) continue;
        const UiGlyph& g = r.cells[c];
        const float w = g.advance * scale * xScale;
        if (g.present) {
            const float h = (g.y1 - g.y0) * scale;
            const uint32_t b = (uint32_t)vs.size();
            const float px[4] = {pen, pen + w, pen + w, pen};
            // The coordinate a Text carries is the TOP of its line, not its
            // centre: Osd.createHeader places its label at UI y = -0.98,
            // hard against the top edge, and a centred glyph there would be
            // half off the screen.
            const float py[4] = {y - h, y - h, y, y};
            const float uv[4][2] = {{g.u0, g.v1}, {g.u1, g.v1}, {g.u1, g.v0}, {g.u0, g.v0}};
            for (int k = 0; k < 4; k++) {
                RVertex v;
                v.pos[0] = px[k]; v.pos[1] = py[k]; v.pos[2] = 0.f;
                v.uv[0] = uv[k][0]; v.uv[1] = uv[k][1];
                std::memcpy(v.rgba, rgba, 4);
                v.nrm[0] = 0; v.nrm[1] = 0; v.nrm[2] = 1;
                vs.push_back(v);
            }
            is.push_back(b); is.push_back(b + 1); is.push_back(b + 2);
            is.push_back(b); is.push_back(b + 2); is.push_back(b + 3);
        }
        pen += w;
    }
    if (!is.empty())
        drawTriangles(fb, id, vs.data(), vs.size(), is.data(), is.size(), mat, lit);
}

void uiDrawQuad(Framebuffer& fb, const UiResource& r,
                float x, float y, float sx, float sy, const uint8_t rgba[4]) {
    Material mat; fillMaterial(mat, r.tex);
    const Light lit = flatLight();
    const Mat4 id;
    const float hw = sx * 0.5f, hh = sy * 0.5f;
    RVertex vs[4];
    const float px[4] = {x - hw, x + hw, x + hw, x - hw};
    const float py[4] = {y - hh, y - hh, y + hh, y + hh};
    const float uv[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    for (int k = 0; k < 4; k++) {
        vs[k].pos[0] = px[k]; vs[k].pos[1] = py[k]; vs[k].pos[2] = 0.f;
        vs[k].uv[0] = uv[k][0]; vs[k].uv[1] = uv[k][1];
        std::memcpy(vs[k].rgba, rgba, 4);
        vs[k].nrm[0] = 0; vs[k].nrm[1] = 0; vs[k].nrm[2] = 1;
    }
    const uint32_t is[6] = {0, 1, 2, 0, 2, 3};
    drawTriangles(fb, id, vs, 4, is, 6, mat, lit);
}

}  // namespace slrr
