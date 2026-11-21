// The UI layer: fonts as glyph-atlas meshes, and drawing into a framebuffer.
#pragma once
#include "raster.h"
#include "texture.h"
#include <string>
#include <vector>

namespace slrr {

struct UiGlyph {
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;   // atlas rect
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // the cell's own quad
    float advance = 0;                      // how far the pen moves
    bool  present = false;
};

struct UiFont {
    std::string           name;
    std::vector<UiGlyph>  cells;        // indexed by character code
    size_t                cellCount = 0;
    TextureFile           atlas;
    float                 meanAdvance = 1.f;
    float                 lineHeight = 0.f;
};

// A kind-14 render object: a mesh plus a texture, which is all a font is too.
//     slii24  mesh 0x4A  texture 0x26   -> a 256-cell glyph atlas
//     etalon  mesh 0xD9  texture 0xAF   -> the stock button rectangle
struct UiResource {
    std::string           name;
    uint32_t              meshId = 0, texId = 0;
    std::vector<float>    quadXY;      // x0,y0,x1,y1 of the whole mesh
    TextureFile           tex;
    bool                  isAtlas = false;
    std::string           texMissing;  // the skin that was asked for and is not there
    std::string           texSubstitute;  // the sibling entry that stood in for it
    std::vector<UiGlyph>  cells;       // populated when isAtlas
    size_t                cellCount = 0;
    float                 meanAdvance = 1.f;
    float                 lineHeight = 0.f;
};

// Load the kind-14 entry `entryId` from `packPath`, with `texOverride`
// replacing its texture when nonzero (that is how a button gets its skin).
bool loadUiResource(const std::string& root, const std::string& packPath,
                    uint32_t entryId, uint32_t texOverride,
                    UiResource& out, std::string* err,
                    const std::string& texPackPath = std::string());

float uiResTextWidth(const UiResource& r, const std::string& s);

void uiDrawResText(Framebuffer& fb, const UiResource& r, const std::string& s,
                   float x, float y, float scale, int align,
                   const uint8_t rgba[4], float xScale = 1.f);

// Draw the resource's own quad, centred on (x,y) and scaled to (sx,sy).
void uiDrawQuad(Framebuffer& fb, const UiResource& r,
                float x, float y, float sx, float sy, const uint8_t rgba[4]);

// Load the font named by a kind-14 render-object entry id in `packPath`.
bool loadUiFont(const std::string& root, const std::string& packPath,
                uint32_t entryId, UiFont& out, std::string* err);

float uiTextWidth(const UiFont& f, const std::string& s);

// align: 0 right, 1 centre, 2 left - java.render.Text's own values.
void uiDrawText(Framebuffer& fb, const UiFont& f, const std::string& s,
                float x, float y, float scale, int align,
                const uint8_t rgba[4]);

const char* uiFontBasename(const UiFont& f);

}  // namespace slrr
