// The scene as the host holds it, and how one batch becomes a Material.
//
// This used to live inside main.cpp, which was fine while the software
// rasteriser was the only consumer. The GL backend is the second one, and the
// whole claim of this project is that the two agree - so the batch and the
// material derivation are shared rather than copied. If `materialFor` ever
// has to be duplicated, the duplicate is where the two renders will drift.
#pragma once
#include <cstdint>
#include <vector>

#include "raster.h"
#include "texture.h"

namespace slrr {

struct SceneBatch {
    std::vector<RVertex> verts;
    std::vector<uint32_t> idx;
    const TextureFile* texFile = nullptr;
    const Image* tex = nullptr;
    bool alphaTest = false;
    bool vertexColour = true;
    int  uvSet = 0;                 // which of the POLY vertex's three UVs
    // A POLY vertex's colour alpha is an OPACITY, not decoration: the
    // shoreline fades the land out over the water with alpha 0, and 1,137
    // of city.rpk's 257,560 vertices carry it. Drawn opaque they come out
    // black, because their RGB is zero where the alpha is.
    bool vertexAlpha = false;
    const TextureFile* tex2File = nullptr;
    const TextureFile* texIllum = nullptr;
    float reflectAmount = 0.f;
    // Material flag bit 4 rather than bit 3: reflect only where the diffuse
    // is not covering the surface. See Material::reflectMaskedByAlpha.
    bool  reflectMasked = false;
    const TextureFile* texEnv = nullptr;
    int  uv2Set = 0;
    int  layer2Mode = 0;            // 0 none, 1 by vertex colour, 2 by layer-1 alpha
    bool blend = false;
    float constantAlpha = 1.0f;
    float paint[3] = {1, 1, 1};
    bool paintUnderAlpha = false;
    bool surfaceInAlpha = false;
    // A lit lamp lens is not lit BY anything - it is the thing emitting - so
    // it is drawn at full brightness whatever the hour.
    bool selfLit = false;
    // Which triangles came from which PLACEMENT. Batches are merged by
    // material across the whole city, so object identity is otherwise lost -
    // and without it a distant building can only be rejected one triangle at
    // a time. With it, one sphere test throws away the lot.
    struct ObjRange {
        uint32_t first = 0, count = 0;     // in triangles
        float    c[3] = {0, 0, 0};
        float    r = 0.f;
    };
    std::vector<ObjRange> objects;
    // Each triangle's size, so the object test can be followed by the
    // per-triangle one. Rejecting a whole building in one sphere test is
    // cheap but coarse: the building that survives still has hundreds of
    // triangles that land on less than a pixel, and they cost the same to
    // set up as any other. Both tests, in that order, is the arrangement
    // that actually wins - the object test alone put MORE work through the
    // rasteriser than the triangle test it replaced.
    std::vector<float> triRad;
};

struct LookParams {
    float illumScale = 0.f;
    float dayScale = 1.f;
    float sunTint[3] = {1, 1, 1};
    float reflectGain = 1.f;
    const Image* envImage = nullptr;
    bool  layer2Invert = false;
    bool  noVertexColour = false;
};

// One batch's Material. Factored out because the GL backend has to reproduce
// it EXACTLY - if the two ever disagree, the software path is the reference
// and the difference is a bug, so they are built from one piece of code.
inline Material materialFor(const SceneBatch& b, const LookParams& lp) {
    Material m;
    m.texture = b.tex;
    if (b.texFile) {
        m.levels = b.texFile->levels.data();
        m.levelCount = b.texFile->levels.size();
    }
    m.illumScale = lp.illumScale;
    m.tintScale = lp.dayScale;
    for (int k = 0; k < 3; k++) m.tint[k] = lp.sunTint[k];
    if (b.reflectAmount > 0.f) {
        const Image* e2 = b.texEnv && b.texEnv->ok()
                        ? &b.texEnv->levels[0].image : lp.envImage;
        if (e2) {
            m.envMap = e2;
            m.reflectAmount = b.reflectAmount * lp.reflectGain;
            m.reflectMaskedByAlpha = b.reflectMasked;
        }
    }
    if (b.texIllum) {
        m.levelsIllum = b.texIllum->levels.data();
        m.levelCountIllum = b.texIllum->levels.size();
    }
    if (b.layer2Mode && b.tex2File) {
        m.levels2 = b.tex2File->levels.data();
        m.levelCount2 = b.tex2File->levels.size();
        m.layer2Mode = b.layer2Mode == 3 ? Material::kByLayer2Alpha
                     : b.layer2Mode == 2 ? Material::kByLayer1Alpha
                                         : Material::kByVertexColour;
        m.layer2Invert = lp.layer2Invert;
    }
    m.alphaTest = b.alphaTest;
    m.blend = b.blend;
    m.constantAlpha = b.constantAlpha;
    for (int q = 0; q < 3; q++) m.paint[q] = b.paint[q];
    m.paintMode = b.paintUnderAlpha ? Material::kPaintUnderAlpha
                                    : Material::kPaintMultiply;
    m.surfaceInAlpha = b.surfaceInAlpha;
    m.useVertexColour = b.vertexColour && !lp.noVertexColour;
    return m;
}

} // namespace slrr
