// Textures: DDS and PTX, decoded to RGBA8.
//
// DDS is the usual thing -- 1,560 files in this install, 1,156 DXT1,
// 252 DXT5, 150 DXT3 and 2 uncompressed. The block formats are standard.
//
// PTX is Invictus's own, and in this build it is a JPEG container, not a DXT
// one. The layout, checked against all 127 files:
//
//   +0   u32  format tag (0 here)
//   +4   u32  mipCount
//   +8   u32  width       of the LARGEST level
//   +12  u32  height
//   then mipCount level records, SMALLEST FIRST:
//       +0   u32  payload bytes for this level
//       +4   u32  colour JPEG bytes
//       +8   u32  alpha JPEG bytes   (0 when the texture is opaque)
//       +12  u32  0
//       +16  f32  (level + 1) / mipCount
//       +20  the colour JPEG, then the alpha JPEG
//
// The alpha is a second, single-component JPEG because JPEG has no alpha
// channel. Every one of the 577 streams in the install is baseline (SOF0):
// colour is 3-component 4:2:0, alpha is 1-component with no subsampling.
//
// All 127 files walk to exactly EOF with exactly mipCount levels, and all
// 339 colour streams decode to exactly the size their level implies.
//
// Delo's note described a DXT-based PTX (tag 0x1801 = DXT1, 0x2001 = DXT5)
// with width at +4. That is a different variant: here the first word is 0
// and the width is at +8. The first word is very likely the same format
// field, with a value his sample did not carry.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slrr {

struct Image {
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> rgba;          // width * height * 4
    bool ok() const { return width && height && rgba.size() == (size_t)width * height * 4; }
    bool hasAlpha() const;
};

// What a texture's alpha channel actually CONTAINS.
//
// The renderer used to call any alpha channel a cutout, which is only right
// for a billboard or a railing. An alpha channel in this install is one of
// four things, and the difference is visible: alpha-testing a soft one
// loses every texel under 0.5, and the city's road markings came out as
// smeared bands because of it.
enum class AlphaKind {
    kNone,       // every texel opaque
    kCutout,     // binary: a silhouette with an antialiased edge
    kDecal,      // a soft opacity ramp - road strips, water
    kModulate,   // the alpha is the SURFACE and the RGB is a decal on a
                 // flat background; the two multiply into one image
};

struct AlphaStats {
    AlphaKind kind = AlphaKind::kNone;
    float softFrac = 0.f;    // texels strictly between clear and opaque
    float flatRgbFrac = 0.f; // texels whose RGB is pure black or pure white
};

AlphaStats classifyAlpha(const Image& im);
struct TextureFile;
void bakeModulate(TextureFile& t);
const char* alphaKindName(AlphaKind k);

// One mip level of a texture, largest first in TextureFile::levels.
struct TexLevel {
    Image image;
    bool  fromAlphaStream = false;      // PTX only: alpha came from its own JPEG
    // The level's ORIGINAL compressed blocks, kept only for block formats and
    // only when someone asked for them (keepBlocks below). A GPU reads DXT
    // natively, so handing it these instead of the decoded image is a quarter
    // to an eighth of the bytes - which on a phone, where the GPU and the CPU
    // share one pool of RAM, is the difference that decides whether the city
    // fits at all.
    std::vector<uint8_t> blocks;
};

struct TextureFile {
    std::string path;
    std::string format;                 // "DXT1", "DXT5", "PTX/JPEG", ...
    uint32_t    width = 0, height = 0;
    uint32_t    declaredMips = 0;
    std::vector<TexLevel> levels;       // largest first
    // The GL internal format matching `blocks`, or 0 when none were kept.
    // GL_COMPRESSED_RGB_S3TC_DXT1_EXT and friends, spelled out in texture.cpp
    // so this header does not have to pull in a GL one.
    uint32_t blockFormat = 0;
    bool ok() const { return !levels.empty() && levels[0].image.ok(); }
    // True only when EVERY level has its blocks: GL will not take a texture
    // whose mip chain mixes compressed and uncompressed levels, and a file
    // that shipped one level had the rest box-filtered in software.
    bool hasBlocks() const {
        if (!blockFormat || levels.empty()) return false;
        for (const TexLevel& l : levels) if (l.blocks.empty()) return false;
        return true;
    }
};

// Keep the original compressed blocks alongside the decoded image when a
// texture is loaded. Off by default: the software rasteriser has no use for
// them and they are not free. The GL backend turns it on before anything is
// loaded.
void setKeepTextureBlocks(bool on);
bool keepTextureBlocks();

// Decodes a .dds. Mip levels beyond the first are decoded too.
bool loadDds(const std::string& path, TextureFile& out, std::string* err);

// Decodes a .ptx. Levels come back largest first, the file's own order
// reversed, so levels[0] is always the full-resolution image.
bool loadPtx(const std::string& path, TextureFile& out, std::string* err);

// Picks by extension.
bool loadTexture(const std::string& path, TextureFile& out, std::string* err);

// Box-filters a chain down to 1x1 when a file carries only its top level.
// Without mips, minification picks a random texel per pixel and a distant
// grass field turns to salt-and-pepper noise.
void buildMipChain(TextureFile& tf);

// Baseline JPEG (SOF0), 1 or 3 components, any integral sampling factors.
// Returns false on anything it does not implement, with a reason in err.
bool decodeJpeg(const uint8_t* data, size_t n, Image& out, std::string* err);

// Minimal PNG writer, so decoded textures can be looked at.
bool writePng(const std::string& path, const Image& img);

// One 4x4 block of DXT1 (kind 1), DXT3 (3) or DXT5 (5) to RGBA.
void decodeDxt(const uint8_t* src, int kind, uint8_t out[16][4]);

} // namespace slrr
