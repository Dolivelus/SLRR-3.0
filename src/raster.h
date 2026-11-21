// A software rasteriser, so the host can draw its own frames.
//
// Everything this project has rendered so far was rasterised outside the
// host. This is the inside version: a depth-buffered, perspective-correct
// triangle rasteriser with texture sampling, vertex colour and an alpha
// test, which is the whole of what SLRR's own geometry needs.
//
// Coordinates stay in the engine's frame throughout -- x right, y up,
// z forward -- so nothing here has to agree with Blender's axes.
#pragma once
#include <cstdint>
#include <vector>

#include "texture.h"

namespace slrr {

struct Mat4 {
    // Row-major: m[row * 4 + col].
    float m[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
};

Mat4 operator*(const Mat4& a, const Mat4& b);
Mat4 perspective(float fovYdeg, float aspect, float zNear, float zFar);
Mat4 lookAt(const float eye[3], const float at[3], const float up[3]);

struct RVertex {
    float   pos[3]  = {0, 0, 0};
    float   uv[2]   = {0, 0};
    float   uv2[2]  = {0, 0};        // the second diffuse layer's UV set
    uint8_t rgba[4] = {255, 255, 255, 255};
    float   nrm[3]  = {0, 1, 0};
};

// How one batch of triangles is shaded.
struct Material {
    // The whole mip chain, largest first. Minification without mips is what
    // turns a distant grass field into salt-and-pepper noise, so the level is
    // chosen per triangle from the ratio of texel area to screen area.
    const TexLevel* levels = nullptr;
    size_t levelCount = 0;
    const Image* texture = nullptr;      // levels[0], for callers with one image
    bool  alphaTest = false;       // discard where alpha < 0.5 (cutouts)
    // Alpha blending, for materials whose AlphaOpacity bit is set. Blended
    // batches are drawn after the opaque ones and do not write depth, which
    // is as close as a single-pass rasteriser gets without sorting every
    // triangle back to front.
    bool  blend = false;
    float constantAlpha = 1.0f;

    // The second diffuse layer. 46 of the install's 449 map materials carry
    // one, and the weight comes from the material's own flags:
    //   bit 12 (0x1000) L2VertexColorBlend  -- the vertex colour is the weight
    //   bit  6 (0x0040) Layer2BlendByAlpha  -- layer 1's alpha is the weight
    // That is what the POLY vertex colour is actually for; it is not lighting.
    // Where the weight that blends the two diffuse layers comes from.
    //
    // kByLayer2Alpha is how a CAR BODY is built, and missing it is why they
    // had no panel detail at all: layer 1 is `default_white.png`, a plain
    // white surface for the paint, and layer 2 is the real panel texture
    // whose alpha says where the paint shows through and where the printed
    // detail - panel lines, badges, grille, lamp surrounds - takes over.
    enum LayerBlend { kNoLayer2 = 0, kByVertexColour, kByLayer1Alpha,
                      kByLayer2Alpha };
    LayerBlend      layer2Mode = kNoLayer2;
    const TexLevel* levels2 = nullptr;
    size_t          levelCount2 = 0;
    bool            layer2Invert = false;   // weight 1 selects layer 1, not 2

    // The illumination map: self-lit windows and signage. 86 of the
    // install's map materials declare one, and in city they sit on the
    // building facades (`homlok*.dds`, Hungarian homlokzat = facade) paired
    // with F_light.dds / N_light.dds. Added on top, scaled by how dark it is.
    const TexLevel* levelsIllum = nullptr;
    size_t          levelCountIllum = 0;
    float           illumScale = 0.0f;
    // An EQUIRECTANGULAR environment map, sampled by the reflection vector:
    // u from the azimuth, v from the elevation. maps\skydome\envmaps\*.dds
    // are 256-square lat-long images - sky on top, a city skyline band across
    // the middle, ground below - one per sky, so what a surface reflects
    // follows the time of day.
    const Image*    envMap = nullptr;
    float           reflectAmount = 0.0f;
    // Material flag bit 4 (0x10). Bits 3 and 4 never appear together on any
    // of the install's 4,714 v4 materials and between them cover every one
    // that carries a reflection map, so they are two reflection MODES. Every
    // bit-4 material either has no diffuse texture at all (glass, chrome) or
    // has two diffuse layers (chassis, hood, doors) - which is to say every
    // one of them has an ALPHA to mask with, while no bit-3 material needs
    // one. So bit 4 reflects only where the diffuse is transparent: on a
    // body panel the paint reflects and the printed grille, badges and lamp
    // surrounds do not, which is the one place a mirror-finish car looked
    // wrong.
    bool            reflectMaskedByAlpha = false;
    float           specAmount = 0.0f;
    float           tintScale = 1.0f;       // dims the lit-by-daylight part
    bool  twoSided  = true;        // SLRR geometry is not reliably wound
    bool  useVertexColour = true;  // map POLY carries baked lighting here
    float tint[3] = {1, 1, 1};
    // The body colour, multiplied into the texel. A traffic car's skin is
    // painted white where the paint goes and the cfg carries the palette:
    //     colors 16 0x00EEB621 0x00E3E3E3 0x00D30C0C ... 0x001F1F1F
    // Only the Erbilac and the Wagon have one - every other traffic car's
    // `colors` lines are single lamp colours - and those two are exactly
    // the ones whose body material has flag bit 0 set with no texture
    // index of its own. Left at 1,1,1 nothing is tinted.
    float paint[3] = {1, 1, 1};
    // How `paint` is applied. kPaintMultiply is the plain case: the texel
    // is already the colour and the paint only scales it.
    //
    // kPaintUnderAlpha is what a traffic car's skin actually wants.
    // Erbilac_chassis.dds and Wagon_chassis.dds are not pictures of a car:
    // their RGB holds only the DETAIL - the tail-light bar, the grille, the
    // headlamps, the chrome window surrounds, the badges - on black, and
    // their ALPHA is the mask saying where that detail is. Over the panels
    // alpha is 0.1 and the RGB is 0, so drawing the texel straight paints
    // the whole car gloss black, which is exactly what it did. The body
    // colour goes UNDER it and the detail composites over:
    //     c = rgb * a + paint * (1 - a)
    // and the alpha is a mask, not a cutout, so alphaTest must be off.
    enum PaintMode { kPaintMultiply = 0, kPaintUnderAlpha };
    PaintMode paintMode = kPaintMultiply;
    // The texture's alpha is the SURFACE and its RGB is a decal sitting on
    // a flat background. City's building facades are stored this way: the
    // ALPHA channel holds a photograph of the wall - concrete, brick,
    // stone - with the window opening blown out to white, and the RGB
    // holds the window itself on a background that is pure white
    // (homlok1, homlok4, homlok12, falak1) or pure black (homlok8,
    // homlok11). Drawing the RGB alone gives a window floating on a flat
    // slab, which is what every building in the city looked like.
    //
    // Where the RGB is saturated the background is showing and the alpha
    // is the surface; everywhere else the RGB is the decal. Multiplying
    // the two instead works only for the white-backed half and turns the
    // black-backed facades into black slabs.
    bool surfaceInAlpha = false;
};

struct Framebuffer {
    int w = 0, h = 0;
    std::vector<uint8_t> colour;   // w*h*4
    std::vector<float>   depth;    // w*h, 1/w, larger is nearer
    void resize(int width, int height);
    void clear(uint8_t r, uint8_t g, uint8_t b);
    Image toImage() const;
};

// Simple headlight-style shading: a directional term from the vertex normal,
// plus ambient. Set dir to zero for flat unlit output.
// A placed point light, as objects.rpk's kind-13 records describe one. The
// record is a serialised D3DLIGHT9, so the attenuation is D3D's:
//     1 / (a0 + a1*d + a2*d*d)
// and the shipped street lamp uses (1.0, 0.03, 0.0) over a 500 m range.
struct PointLight {
    float pos[3] = {0, 0, 0};
    float colour[3] = {1, 1, 1};
    float range = 100.f;
    float atten[3] = {1.f, 0.03f, 0.f};
    float strength = 1.f;
    // A spot adds a cone. D3D's own falloff: full inside theta, zero outside
    // phi, and between them
    //     ((cos(a) - cos(phi/2)) / (cos(theta/2) - cos(phi/2))) ^ falloff
    // The shipped values are in radians and name the FULL cone angle -
    // 1.396 = 80 degrees inner, 1.920 = 110 degrees outer - which is why
    // they are halved here.
    bool  spot = false;
    float dir[3] = {0, 0, 1};      // where it points, normalised
    float cosInner = 1.f, cosOuter = 0.f;
    float falloff = 1.f;
    // SLRR does not leave a headlight beam to the cone maths. The record
    // carries attenuation TEXTURES that shape it:
    //     attH_texture   cars\racers\textures\light_beams\attH.dds   256x4
    //     attV_texture   cars\racers\textures\light_beams\attV.ptx 256x256
    // a horizontal ramp and a soft beam footprint, projected from the light.
    // Given these, the cone only decides what falls outside the projection.
    const Image* attH = nullptr;
    const Image* attV = nullptr;
    float right[3] = {1, 0, 0};    // light basis, built from dir
    float up[3]    = {0, 1, 0};
    float tanHalf  = 1.f;          // tan(phi/2), the projection's half-extent
};

struct Light {
    float eye[3] = {0, 0, 0};      // needed for reflections and speculars
    float dir[3] = {-0.45f, -0.80f, -0.40f};
    float ambient = 0.55f;
    float strength = 0.45f;
    // Evaluated per vertex and ADDED, like self-illumination, so the lamps
    // survive the same daylight dimming that makes night night.
    const PointLight* points = nullptr;
    size_t pointCount = 0;
    // Spots are evaluated PER PIXEL instead: a headlight pool falls across a
    // road built of a few very large triangles, so per-vertex would put the
    // whole beam between three corners and interpolate it away.
    const PointLight* spots = nullptr;
    size_t spotCount = 0;
};

// Fills in a spot's basis and projection extent from its direction and phi.
void prepareSpot(PointLight& pl);

// A lens-flare glow: a screen-aligned, additively blended sprite drawn at a
// light's position after the scene, depth-tested at its centre.
//
// This - not surface lighting - is what SLRR's night actually looks like. A
// reference screenshot settles it: the road under a line of street lamps is
// essentially black, and what the eye reads as "lit" is a bright core with a
// soft halo at each lamp head. The record carries a whole flare rig:
//
//     lf_texture        the flare atlas
//     lf_glow_color     a r g b
//     lf_glow_minsize   size when far     lf_glow_maxsize  size when near
//     lf_ray_*          the starburst streaks
//     lf_flare_*        the ghost discs along the lens axis
//     lf_glow_offset, lf_texturemode, lf_glow_colortype
//
// (`lf_ray_minlenght` is spelled that way in the data.)
struct Glow {
    float pos[3] = {0, 0, 0};
    float colour[3] = {1, 1, 1};
    float minSize = 2.f, maxSize = 40.f;   // pixels, far and near
    float range = 500.f;
    const Image* tex = nullptr;
    float uv[4] = {0, 0, 1, 1};            // u0, v0, u1, v1 in the atlas
};

// Draws glows into an already-rendered frame. Depth-tests each centre against
// fb.depth so a lamp behind a building does not shine through it.
size_t drawGlows(Framebuffer& fb, const Mat4& mvp, const float eye[3],
                 const Glow* glows, size_t count, float gain);

struct RasterStats {
    size_t triangles = 0, drawn = 0, clipped = 0, culled = 0, pixels = 0;
};

// Draws an indexed triangle list. `mvp` takes engine-space positions to clip
// space. Returns running totals in `stats` if given.
// One batch's worth of work for drawBatches. The Material and Light must
// outlive the call: the parallel path keeps pointers to them between its two
// stages rather than copying them per triangle.
struct DrawItem {
    const RVertex*  verts = nullptr;
    size_t          vertexCount = 0;
    const uint32_t* idx = nullptr;
    size_t          indexCount = 0;
    const Material* mat = nullptr;
    const Light*    light = nullptr;
};

// A second implementation of this file's entry points. When one is set for
// a framebuffer, everything drawn into THAT framebuffer goes to it instead
// of to the pixels: the career's scene, UI and text all arrive here as
// DrawItems, so putting a GPU behind this one seam moves all of it at once.
struct RasterBackend {
    virtual ~RasterBackend() = default;
    virtual void rbDraw(const Mat4& mvp, const DrawItem* items, size_t n) = 0;
    virtual void rbClear(uint8_t r, uint8_t g, uint8_t b) = 0;
    virtual void rbClearDepth() = 0;
    // A finished picture, alpha-blended at (x, y) from the top left.
    virtual void rbBlit(int x, int y, int w, int h, const uint8_t* rgba) = 0;
};
void setRasterBackend(RasterBackend* be, const Framebuffer* target);
RasterBackend* rasterBackendFor(const Framebuffer& fb);
// Clears that follow the framebuffer to wherever it is being drawn.
void clearDepth(Framebuffer& fb);
void clearColour(Framebuffer& fb, uint8_t r, uint8_t g, uint8_t b);

// Draw many batches in one pass, across `threads` cores. Setup splits by
// batch and the fill splits by horizontal band, so blending still sees the
// batches in the order they were given. threads <= 1 is the sequential path
// and draws exactly what drawTriangles would.
void drawBatches(Framebuffer& fb, const Mat4& mvp, const DrawItem* items,
                 size_t itemCount, int threads, RasterStats* stats);

void drawTriangles(Framebuffer& fb, const Mat4& mvp,
                   const RVertex* verts, size_t vertexCount,
                   const uint32_t* indices, size_t indexCount,
                   const Material& mat, const Light& light,
                   RasterStats* stats = nullptr);

} // namespace slrr
