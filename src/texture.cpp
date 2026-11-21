#include "texture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <zlib.h>

namespace slrr {

namespace {

uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }

std::vector<uint8_t> readFile(const std::string& path, bool* ok) {
    std::vector<uint8_t> d;
    *ok = false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return d;
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    // fopen succeeds on a directory on Linux and ftell then reports
    // LONG_MAX; a UI node that resolves to a folder must fail, not abort.
    if (n > 0 && n < (1L << 28)) {
        d.resize((size_t)n);
        *ok = std::fread(d.data(), 1, (size_t)n, f) == (size_t)n;
    }
    std::fclose(f);
    return d;
}

// ------------------------------------------------------------------ DXT

void dxtColours(const uint8_t* b, uint8_t c[4][4], bool dxt1) {
    const uint16_t c0 = (uint16_t)(b[0] | (b[1] << 8));
    const uint16_t c1 = (uint16_t)(b[2] | (b[3] << 8));
    auto unpack = [](uint16_t v, uint8_t* o) {
        o[0] = (uint8_t)(((v >> 11) & 31) * 255 / 31);
        o[1] = (uint8_t)(((v >> 5) & 63) * 255 / 63);
        o[2] = (uint8_t)((v & 31) * 255 / 31);
        o[3] = 255;
    };
    unpack(c0, c[0]);
    unpack(c1, c[1]);
    if (!dxt1 || c0 > c1) {
        for (int k = 0; k < 3; k++) {
            c[2][k] = (uint8_t)((2 * c[0][k] + c[1][k]) / 3);
            c[3][k] = (uint8_t)((c[0][k] + 2 * c[1][k]) / 3);
        }
        c[2][3] = c[3][3] = 255;
    } else {
        for (int k = 0; k < 3; k++) c[2][k] = (uint8_t)((c[0][k] + c[1][k]) / 2);
        c[2][3] = 255;
        c[3][0] = c[3][1] = c[3][2] = 0;
        c[3][3] = 0;                     // the 1-bit-alpha case
    }
}

void blitBlock(Image& img, int bx, int by, const uint8_t rgba[16][4]) {
    for (int y = 0; y < 4; y++) {
        const int py = by + y;
        if (py >= (int)img.height) break;
        for (int x = 0; x < 4; x++) {
            const int px = bx + x;
            if (px >= (int)img.width) break;
            std::memcpy(&img.rgba[((size_t)py * img.width + px) * 4], rgba[y * 4 + x], 4);
        }
    }
}

void decodeDxtBlock(const uint8_t* src, int kind, uint8_t out[16][4]) {
    // kind: 1 = DXT1, 3 = DXT3, 5 = DXT5
    const uint8_t* col = kind == 1 ? src : src + 8;
    uint8_t c[4][4];
    dxtColours(col, c, kind == 1);
    const uint32_t idx = rd32(col + 4);
    for (int i = 0; i < 16; i++) std::memcpy(out[i], c[(idx >> (2 * i)) & 3], 4);

    if (kind == 3) {
        for (int i = 0; i < 16; i++) {
            const uint8_t n = src[i / 2];
            const uint8_t a = (i & 1) ? (uint8_t)(n >> 4) : (uint8_t)(n & 15);
            out[i][3] = (uint8_t)(a * 17);
        }
    } else if (kind == 5) {
        uint8_t a[8];
        a[0] = src[0];
        a[1] = src[1];
        if (a[0] > a[1]) {
            for (int k = 1; k < 7; k++)
                a[k + 1] = (uint8_t)(((7 - k) * a[0] + k * a[1]) / 7);
        } else {
            for (int k = 1; k < 5; k++)
                a[k + 1] = (uint8_t)(((5 - k) * a[0] + k * a[1]) / 5);
            a[6] = 0;
            a[7] = 255;
        }
        uint64_t bits = 0;
        for (int k = 0; k < 6; k++) bits |= (uint64_t)src[2 + k] << (8 * k);
        for (int i = 0; i < 16; i++) out[i][3] = a[(bits >> (3 * i)) & 7];
    }
}

} // namespace

void decodeDxt(const uint8_t* src, int kind, uint8_t out[16][4]) { decodeDxtBlock(src, kind, out); }

#include "jpeg.inc"

const char* alphaKindName(AlphaKind k) {
    switch (k) {
        case AlphaKind::kNone:     return "none";
        case AlphaKind::kCutout:   return "cutout";
        case AlphaKind::kDecal:    return "decal";
        case AlphaKind::kModulate: return "modulate";
    }
    return "?";
}

// Classified from the data, not from a flag, because the flags do not
// separate these cases: city's road strips and its building facades both
// carry material flags 0x1900 and they need opposite treatment.
//
// The discriminator for kModulate is that the RGB is almost entirely pure
// white or pure black - a decal floating on a flat background - while the
// alpha carries a photographic surface. Across city's 29 soft-alpha
// textures the split is absolute: the facades (homlok1..12, falak1) are
// 75-100% flat RGB, and every other soft one - the road strips, the water,
// the tree lines, the railings - is under 2%.
AlphaStats classifyAlpha(const Image& im) {
    AlphaStats st;
    if (!im.ok()) return st;
    size_t opaque = 0, clear = 0, soft = 0, flat = 0, total = 0;
    // Every fourth texel is plenty for a histogram and keeps a 2048-wide
    // road atlas off the critical path.
    const size_t stride = 4 * 4;
    for (size_t i = 0; i + 3 < im.rgba.size(); i += stride) {
        const uint8_t r = im.rgba[i], g = im.rgba[i+1];
        const uint8_t b = im.rgba[i+2], a = im.rgba[i+3];
        total++;
        if (a >= 250)      opaque++;
        else if (a <= 5)   clear++;
        else               soft++;
        if ((r >= 250 && g >= 250 && b >= 250) || (r <= 5 && g <= 5 && b <= 5))
            flat++;
    }
    if (!total) return st;
    st.softFrac    = (float)soft / (float)total;
    st.flatRgbFrac = (float)flat / (float)total;
    // Thresholds, and why they sit where they do. Across city's 29
    // soft-alpha textures the fences, railings, signs and tree lines come
    // in under 12% soft - their alpha is a silhouette with an antialiased
    // edge, and the antialiasing is the only soft part. The facades are all
    // above 59% soft AND above 75% flat RGB. Nothing lands between.
    if (opaque == total)                 st.kind = AlphaKind::kNone;
    else if (st.softFrac < 0.12f)        st.kind = AlphaKind::kCutout;
    else if (st.flatRgbFrac > 0.60f
             && st.softFrac > 0.25f)     st.kind = AlphaKind::kModulate;
    else                                 st.kind = AlphaKind::kDecal;
    return st;
}

// kModulate, resolved: where the RGB is the flat background the texel
// becomes its alpha (the surface), where it carries the decal it stays; the
// result is opaque. Every level, and the compressed blocks go - they hold
// the unresolved image.
void bakeModulate(TextureFile& t) {
    for (TexLevel& lv : t.levels) {
        std::vector<uint8_t>& px = lv.image.rgba;
        for (size_t i = 0; i + 3 < px.size(); i += 4) {
            const uint8_t mn = std::min(px[i], std::min(px[i+1], px[i+2]));
            const uint8_t mx = std::max(px[i], std::max(px[i+1], px[i+2]));
            // Flat white, flat black - and the greys between them, which are
            // only the block compressor's blends of the two and left a wall
            // peppered with light specks when they were kept as "decal".
            if (mn >= 230 || mx <= 25 || mx - mn < 28) px[i] = px[i+1] = px[i+2] = px[i+3];
            px[i+3] = 255;
        }
        lv.blocks.clear();
    }
    t.blockFormat = 0;
}

bool Image::hasAlpha() const {
    for (size_t i = 3; i < rgba.size(); i += 4)
        if (rgba[i] != 255) return true;
    return false;
}

// ------------------------------------------------------------------ DDS

// The S3TC internal formats, by their GL enum values. Written out rather than
// included so this file stays free of a GL dependency - it is read by the
// software path too, on machines with no GL at all.
static const uint32_t kDxt1Rgb  = 0x83F0;   // GL_COMPRESSED_RGB_S3TC_DXT1_EXT
static const uint32_t kDxt1Rgba = 0x83F1;   // GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
static const uint32_t kDxt3     = 0x83F2;   // GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
static const uint32_t kDxt5     = 0x83F3;   // GL_COMPRESSED_RGBA_S3TC_DXT5_EXT

static bool g_keepBlocks = false;
void setKeepTextureBlocks(bool on) { g_keepBlocks = on; }
bool keepTextureBlocks() { return g_keepBlocks; }

bool loadDds(const std::string& path, TextureFile& out, std::string* err) {
    bool ok = false;
    const std::vector<uint8_t> d = readFile(path, &ok);
    auto fail = [&](const std::string& why) {
        if (err) *err = path + ": " + why;
        return false;
    };
    if (!ok) return fail("cannot read");
    if (d.size() < 128 || std::memcmp(d.data(), "DDS ", 4) != 0) return fail("not a DDS");

    out.path = path;
    out.height = rd32(&d[12]);
    out.width  = rd32(&d[16]);
    out.declaredMips = rd32(&d[28]);
    const uint32_t pfFlags = rd32(&d[80]);
    const uint32_t rgbBits = rd32(&d[88]);
    const uint32_t rMask = rd32(&d[92]), gMask = rd32(&d[96]);
    const uint32_t bMask = rd32(&d[100]), aMask = rd32(&d[104]);

    int kind = 0;
    if (pfFlags & 4) {
        if (!std::memcmp(&d[84], "DXT1", 4)) { kind = 1; out.format = "DXT1"; }
        else if (!std::memcmp(&d[84], "DXT3", 4)) { kind = 3; out.format = "DXT3"; }
        else if (!std::memcmp(&d[84], "DXT5", 4)) { kind = 5; out.format = "DXT5"; }
        else return fail("unsupported FourCC " + std::string((const char*)&d[84], 4));
        // DXT1 carries one bit of alpha. The file says which by its own alpha
        // flag; without it the GPU must be told RGB, or every texel comes
        // back opaque where the game wanted a cutout - and the other way
        // round, a DXT1 with no alpha read as RGBA loses a colour.
        const bool dxt1Alpha = (pfFlags & 1) != 0;
        if (g_keepBlocks)
            out.blockFormat = kind == 1 ? (dxt1Alpha ? kDxt1Rgba : kDxt1Rgb)
                            : kind == 3 ? kDxt3 : kDxt5;
    } else {
        if (rgbBits != 32 && rgbBits != 24 && rgbBits != 16)
            return fail("unsupported uncompressed depth " + std::to_string(rgbBits));
        out.format = "RGB" + std::to_string(rgbBits);
    }

    size_t at = 128;
    uint32_t w = out.width, h = out.height;
    const uint32_t mips = std::max(1u, out.declaredMips);
    for (uint32_t level = 0; level < mips && w && h; level++) {
        TexLevel lv;
        lv.image.width = w;
        lv.image.height = h;
        lv.image.rgba.assign((size_t)w * h * 4, 255);
        if (kind) {
            const size_t blockBytes = kind == 1 ? 8 : 16;
            const size_t bw = (w + 3) / 4, bh = (h + 3) / 4;
            const size_t need = bw * bh * blockBytes;
            if (at + need > d.size()) break;
            if (out.blockFormat) lv.blocks.assign(&d[at], &d[at] + need);
            for (size_t by = 0; by < bh; by++)
                for (size_t bx = 0; bx < bw; bx++) {
                    uint8_t px[16][4];
                    decodeDxtBlock(&d[at + (by * bw + bx) * blockBytes], kind, px);
                    blitBlock(lv.image, (int)bx * 4, (int)by * 4, px);
                }
            at += need;
        } else {
            const size_t bpp = rgbBits / 8;
            const size_t need = (size_t)w * h * bpp;
            if (at + need > d.size()) break;
            auto shiftOf = [](uint32_t mask) {
                int s = 0;
                if (!mask) return 32;
                while (!(mask & 1)) { mask >>= 1; s++; }
                return s;
            };
            auto widthOf = [](uint32_t mask) {
                int c = 0;
                while (mask) { c += mask & 1; mask >>= 1; }
                return c ? c : 8;
            };
            const int rs = shiftOf(rMask), gs = shiftOf(gMask);
            const int bs = shiftOf(bMask), as = shiftOf(aMask);
            const int rwd = widthOf(rMask), gwd = widthOf(gMask);
            const int bwd = widthOf(bMask), awd = widthOf(aMask);
            for (size_t i = 0; i < (size_t)w * h; i++) {
                uint32_t v = 0;
                std::memcpy(&v, &d[at + i * bpp], bpp);
                uint8_t* o = &lv.image.rgba[i * 4];
                auto chan = [&](int shift, int width) -> uint8_t {
                    if (shift >= 32) return 255;
                    const uint32_t m = (1u << width) - 1;
                    return (uint8_t)(((v >> shift) & m) * 255 / m);
                };
                o[0] = chan(rs, rwd);
                o[1] = chan(gs, gwd);
                o[2] = chan(bs, bwd);
                o[3] = aMask ? chan(as, awd) : 255;
            }
            at += need;
        }
        out.levels.push_back(std::move(lv));
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
        if (w == 1 && h == 1 && level + 1 < mips) { /* last level */ }
    }
    if (out.levels.empty()) return fail("no level decoded");
    return true;
}

// ------------------------------------------------------------------ PTX

bool loadPtx(const std::string& path, TextureFile& out, std::string* err) {
    bool ok = false;
    const std::vector<uint8_t> d = readFile(path, &ok);
    auto fail = [&](const std::string& why) {
        if (err) *err = path + ": " + why;
        return false;
    };
    if (!ok) return fail("cannot read");
    if (d.size() < 36) return fail("too short for a PTX header");

    const uint32_t tag = rd32(&d[0]);
    out.path = path;
    out.declaredMips = rd32(&d[4]);
    out.width  = rd32(&d[8]);
    out.height = rd32(&d[12]);
    if (tag != 0) return fail("unsupported PTX format tag " + std::to_string(tag));
    if (!out.declaredMips || out.declaredMips > 20) return fail("implausible mip count");

    size_t at = 16;
    std::vector<TexLevel> levels;
    for (uint32_t level = 0; level < out.declaredMips; level++) {
        if (at + 20 > d.size()) return fail("level header runs past the end");
        const uint32_t total = rd32(&d[at]);
        const uint32_t cbytes = rd32(&d[at + 4]);
        const uint32_t abytes = rd32(&d[at + 8]);
        if (total != cbytes + abytes) return fail("level sizes disagree");
        const size_t base = at + 20;
        if (base + total > d.size()) return fail("level payload runs past the end");

        TexLevel lv;
        std::string jerr;
        if (!decodeJpeg(&d[base], cbytes, lv.image, &jerr))
            return fail("colour stream: " + jerr);
        if (abytes) {
            Image a;
            if (!decodeJpeg(&d[base + cbytes], abytes, a, &jerr))
                return fail("alpha stream: " + jerr);
            if (a.width == lv.image.width && a.height == lv.image.height) {
                for (size_t i = 0; i < (size_t)a.width * a.height; i++)
                    lv.image.rgba[i * 4 + 3] = a.rgba[i * 4];   // greyscale -> alpha
                lv.fromAlphaStream = true;
            }
        }
        levels.push_back(std::move(lv));
        at = base + total;
    }
    if (at != d.size()) return fail("levels do not fill the file");

    // The file stores smallest first; hand them back largest first.
    std::reverse(levels.begin(), levels.end());
    out.levels = std::move(levels);
    out.format = out.levels[0].fromAlphaStream ? "PTX/JPEG+A" : "PTX/JPEG";
    if (out.levels[0].image.width != out.width || out.levels[0].image.height != out.height)
        return fail("largest level does not match the declared size");
    return true;
}

// -------------------------------------------------------- PNG / BMP / TGA
//
// The install is not all DDS and PTX: 624 .png, 26 .jpg, 22 .tga and 10 .bmp
// are referenced as textures too, and a loader that skips them leaves grass
// and signage untextured.

namespace {

bool decodePng(const std::vector<uint8_t>& d, Image& out, std::string* err) {
    auto fail = [&](const char* why) { if (err) *err = why; return false; };
    static const uint8_t sig[8] = {137, 'P', 'N', 'G', 13, 10, 26, 10};
    if (d.size() < 8 || std::memcmp(d.data(), sig, 8) != 0) return fail("not a PNG");

    uint32_t w = 0, h = 0;
    int bitDepth = 0, colourType = 0, interlace = 0;
    std::vector<uint8_t> idat, palette, trns;
    size_t at = 8;
    auto be32 = [&](size_t o) {
        return ((uint32_t)d[o] << 24) | ((uint32_t)d[o+1] << 16)
             | ((uint32_t)d[o+2] << 8) | (uint32_t)d[o+3];
    };
    while (at + 8 <= d.size()) {
        const uint32_t len = be32(at);
        if (at + 12 + len > d.size()) break;
        const char* type = (const char*)&d[at + 4];
        const uint8_t* body = &d[at + 8];
        if (!std::memcmp(type, "IHDR", 4) && len >= 13) {
            w = be32(at + 8);
            h = be32(at + 12);
            bitDepth = body[8];
            colourType = body[9];
            interlace = body[12];
        } else if (!std::memcmp(type, "PLTE", 4)) {
            palette.assign(body, body + len);
        } else if (!std::memcmp(type, "tRNS", 4)) {
            trns.assign(body, body + len);
        } else if (!std::memcmp(type, "IDAT", 4)) {
            idat.insert(idat.end(), body, body + len);
        } else if (!std::memcmp(type, "IEND", 4)) {
            break;
        }
        at += 12 + len;
    }
    if (!w || !h || idat.empty()) return fail("PNG has no image data");
    if (interlace != 0 && interlace != 1) return fail("unknown PNG interlace method");
    if (bitDepth != 8 && bitDepth != 16) return fail("PNG bit depth not supported");

    int chan = 0;
    switch (colourType) {
    case 0: chan = 1; break;            // grey
    case 2: chan = 3; break;            // RGB
    case 3: chan = 1; break;            // palette index
    case 4: chan = 2; break;            // grey + alpha
    case 6: chan = 4; break;            // RGBA
    default: return fail("PNG colour type not supported");
    }
    const int bpp = chan * (bitDepth / 8);
    const size_t stride = (size_t)w * bpp;

    // Inflate everything first: the filtered rows of all seven Adam7 passes
    // are one continuous zlib stream, and a non-interlaced image is just the
    // degenerate case of a single pass covering the whole picture.
    size_t needed = 0;
    static const int kXStart[7] = {0, 4, 0, 2, 0, 1, 0};
    static const int kYStart[7] = {0, 0, 4, 0, 2, 0, 1};
    static const int kXStep[7]  = {8, 8, 4, 4, 2, 2, 1};
    static const int kYStep[7]  = {8, 8, 8, 4, 4, 2, 2};
    const int passes = interlace ? 7 : 1;
    for (int p2 = 0; p2 < passes; p2++) {
        const uint32_t pw = interlace
            ? (uint32_t)((w > (uint32_t)kXStart[p2]) ? (w - kXStart[p2] + kXStep[p2] - 1) / kXStep[p2] : 0)
            : w;
        const uint32_t ph = interlace
            ? (uint32_t)((h > (uint32_t)kYStart[p2]) ? (h - kYStart[p2] + kYStep[p2] - 1) / kYStep[p2] : 0)
            : h;
        if (!pw || !ph) continue;
        needed += ((size_t)pw * bpp + 1) * ph;
    }
    std::vector<uint8_t> raw(needed);
    uLongf got = (uLongf)raw.size();
    if (uncompress(raw.data(), &got, idat.data(), (uLong)idat.size()) != Z_OK)
        return fail("PNG zlib stream is corrupt");

    std::vector<uint8_t> img(stride * h, 0);
    size_t at2 = 0;
    for (int p2 = 0; p2 < passes; p2++) {
        const int xs = interlace ? kXStart[p2] : 0, ys = interlace ? kYStart[p2] : 0;
        const int xd = interlace ? kXStep[p2]  : 1, yd = interlace ? kYStep[p2]  : 1;
        const uint32_t pw = interlace
            ? (uint32_t)((w > (uint32_t)xs) ? (w - xs + xd - 1) / xd : 0) : w;
        const uint32_t ph = interlace
            ? (uint32_t)((h > (uint32_t)ys) ? (h - ys + yd - 1) / yd : 0) : h;
        if (!pw || !ph) continue;
        const size_t pstride = (size_t)pw * bpp;
        std::vector<uint8_t> row(pstride, 0), prevRow(pstride, 0);
        for (uint32_t y = 0; y < ph; y++) {
            if (at2 + 1 + pstride > raw.size()) return fail("PNG data ran out");
            const uint8_t f = raw[at2];
            const uint8_t* src = &raw[at2 + 1];
            at2 += 1 + pstride;
            for (size_t i = 0; i < pstride; i++) {
                const int a = i >= (size_t)bpp ? row[i - bpp] : 0;
                const int b = prevRow[i];
                const int c = i >= (size_t)bpp ? prevRow[i - bpp] : 0;
                int v = src[i];
                switch (f) {
                case 0: break;
                case 1: v += a; break;
                case 2: v += b; break;
                case 3: v += (a + b) / 2; break;
                case 4: {
                    const int pp = a + b - c;
                    const int pa = std::abs(pp - a), pb = std::abs(pp - b), pc = std::abs(pp - c);
                    v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                    break;
                }
                default: return fail("unknown PNG row filter");
                }
                row[i] = (uint8_t)v;
            }
            const uint32_t oy = (uint32_t)(ys + (int)y * yd);
            if (oy < h)
                for (uint32_t x = 0; x < pw; x++) {
                    const uint32_t ox = (uint32_t)(xs + (int)x * xd);
                    if (ox < w)
                        std::memcpy(&img[(size_t)oy * stride + (size_t)ox * bpp],
                                    &row[(size_t)x * bpp], bpp);
                }
            prevRow = row;
        }
    }

    out.width = w;
    out.height = h;
    out.rgba.assign((size_t)w * h * 4, 255);
    const int step = bitDepth / 8;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const uint8_t* p = &img[i * bpp];
        uint8_t* o = &out.rgba[i * 4];
        auto ch = [&](int k) { return p[k * step]; };      // 16-bit: take the high byte
        switch (colourType) {
        case 0: o[0] = o[1] = o[2] = ch(0); break;
        case 2: o[0] = ch(0); o[1] = ch(1); o[2] = ch(2); break;
        case 3: {
            const size_t ix = (size_t)ch(0) * 3;
            if (ix + 2 < palette.size()) {
                o[0] = palette[ix]; o[1] = palette[ix + 1]; o[2] = palette[ix + 2];
            }
            if (ch(0) < trns.size()) o[3] = trns[ch(0)];
            break;
        }
        case 4: o[0] = o[1] = o[2] = ch(0); o[3] = ch(1); break;
        case 6: o[0] = ch(0); o[1] = ch(1); o[2] = ch(2); o[3] = ch(3); break;
        default: break;
        }
    }
    return true;
}

bool decodeBmp(const std::vector<uint8_t>& d, Image& out, std::string* err) {
    auto fail = [&](const char* why) { if (err) *err = why; return false; };
    if (d.size() < 54 || d[0] != 'B' || d[1] != 'M') return fail("not a BMP");
    const uint32_t dataOff = rd32(&d[10]);
    const uint32_t hdrSize = rd32(&d[14]);
    if (hdrSize < 12) return fail("BMP header too small");
    int32_t w, h;
    std::memcpy(&w, &d[18], 4);
    std::memcpy(&h, &d[22], 4);
    uint16_t bits;
    std::memcpy(&bits, &d[28], 2);
    const uint32_t compression = rd32(&d[30]);
    if (compression != 0) return fail("compressed BMP not supported");
    if (bits != 24 && bits != 32 && bits != 8) return fail("BMP depth not supported");
    const bool flip = h > 0;
    const uint32_t hh = (uint32_t)std::abs(h);
    if (w <= 0 || hh == 0) return fail("bad BMP size");

    std::vector<uint8_t> pal;
    if (bits == 8) {
        const size_t palAt = 14 + hdrSize;
        const size_t n = dataOff > palAt ? (dataOff - palAt) : 0;
        if (palAt + n <= d.size()) pal.assign(d.begin() + palAt, d.begin() + palAt + n);
    }
    const size_t rowBytes = (((size_t)w * bits / 8) + 3) & ~(size_t)3;
    if (dataOff + rowBytes * hh > d.size()) return fail("BMP data runs past the end");

    out.width = (uint32_t)w;
    out.height = hh;
    out.rgba.assign((size_t)w * hh * 4, 255);
    for (uint32_t y = 0; y < hh; y++) {
        const uint8_t* row = &d[dataOff + (size_t)(flip ? (hh - 1 - y) : y) * rowBytes];
        for (int32_t x = 0; x < w; x++) {
            uint8_t* o = &out.rgba[((size_t)y * w + x) * 4];
            if (bits == 8) {
                const size_t ix = (size_t)row[x] * 4;
                if (ix + 2 < pal.size()) { o[0] = pal[ix + 2]; o[1] = pal[ix + 1]; o[2] = pal[ix]; }
                else o[0] = o[1] = o[2] = row[x];
            } else {
                const uint8_t* p = row + (size_t)x * (bits / 8);
                o[0] = p[2]; o[1] = p[1]; o[2] = p[0];
                if (bits == 32) o[3] = p[3];
            }
        }
    }
    return true;
}

bool decodeTga(const std::vector<uint8_t>& d, Image& out, std::string* err) {
    auto fail = [&](const char* why) { if (err) *err = why; return false; };
    if (d.size() < 18) return fail("not a TGA");
    const uint8_t idLen = d[0];
    const uint8_t type = d[2];
    const uint16_t w = (uint16_t)(d[12] | (d[13] << 8));
    const uint16_t h = (uint16_t)(d[14] | (d[15] << 8));
    const uint8_t bits = d[16];
    const uint8_t desc = d[17];
    if (type != 1 && type != 2 && type != 3 && type != 9 && type != 10)
        return fail("TGA type not supported");
    const bool mapped = (type == 1 || type == 9);
    if (bits != 24 && bits != 32 && bits != 8) return fail("TGA depth not supported");
    if (!w || !h) return fail("bad TGA size");
    const int bpp = bits / 8;
    size_t at = 18 + idLen;
    // A colour-mapped TGA stores palette indices; the palette sits between
    // the id field and the pixels.
    std::vector<uint8_t> cmap;
    int cmapEntry = 0;
    if (mapped) {
        const uint16_t first = (uint16_t)(d[3] | (d[4] << 8));
        const uint16_t count = (uint16_t)(d[5] | (d[6] << 8));
        cmapEntry = d[7] / 8;
        if (cmapEntry < 1 || cmapEntry > 4) return fail("TGA palette entry size");
        const size_t bytes = (size_t)count * cmapEntry;
        if (at + bytes > d.size()) return fail("TGA palette runs past the end");
        cmap.assign(d.begin() + at, d.begin() + at + bytes);
        at += bytes;
        (void)first;
    }

    std::vector<uint8_t> px((size_t)w * h * bpp);
    if (type == 10 || type == 9) {
        size_t o = 0;
        while (o < px.size() && at < d.size()) {
            const uint8_t p = d[at++];
            const int count = (p & 0x7F) + 1;
            if (p & 0x80) {
                if (at + bpp > d.size()) break;
                for (int k = 0; k < count && o + bpp <= px.size(); k++, o += bpp)
                    std::memcpy(&px[o], &d[at], bpp);
                at += bpp;
            } else {
                const size_t n = (size_t)count * bpp;
                if (at + n > d.size()) break;
                std::memcpy(&px[o], &d[at], std::min(n, px.size() - o));
                o += n;
                at += n;
            }
        }
    } else {
        if (at + px.size() > d.size()) return fail("TGA data runs past the end");
        std::memcpy(px.data(), &d[at], px.size());
    }

    const bool topDown = (desc & 0x20) != 0;
    out.width = w;
    out.height = h;
    out.rgba.assign((size_t)w * h * 4, 255);
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t sy = topDown ? y : (h - 1 - y);
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t* p = &px[((size_t)sy * w + x) * bpp];
            uint8_t* o = &out.rgba[((size_t)y * w + x) * 4];
            if (mapped) {
                // Palette entries are BGR(A), like TGA pixels; a 2-byte entry
                // is 1-5-5-5 with the high bit as alpha.
                const size_t ix = (size_t)p[0] * (size_t)cmapEntry;
                if (ix + (size_t)cmapEntry <= cmap.size()) {
                    if (cmapEntry >= 3) {
                        o[0] = cmap[ix + 2];
                        o[1] = cmap[ix + 1];
                        o[2] = cmap[ix];
                        if (cmapEntry == 4) o[3] = cmap[ix + 3];
                    } else if (cmapEntry == 2) {
                        const uint16_t v = (uint16_t)(cmap[ix] | (cmap[ix + 1] << 8));
                        o[0] = (uint8_t)(((v >> 10) & 31) * 255 / 31);
                        o[1] = (uint8_t)(((v >> 5) & 31) * 255 / 31);
                        o[2] = (uint8_t)((v & 31) * 255 / 31);
                        o[3] = (v & 0x8000) ? 255 : 255;
                    } else {
                        o[0] = o[1] = o[2] = cmap[ix];
                    }
                }
            } else if (bpp == 1) { o[0] = o[1] = o[2] = p[0]; }
            else {
                o[0] = p[2]; o[1] = p[1]; o[2] = p[0];
                if (bpp == 4) o[3] = p[3];
            }
        }
    }
    return true;
}

} // namespace

void buildMipChain(TextureFile& tf) {
    if (tf.levels.size() != 1 || !tf.levels[0].image.ok()) return;
    while (true) {
        const Image& src = tf.levels.back().image;
        if (src.width <= 1 && src.height <= 1) break;
        const uint32_t w = std::max(1u, src.width / 2);
        const uint32_t h = std::max(1u, src.height / 2);
        TexLevel lv;
        lv.image.width = w;
        lv.image.height = h;
        lv.image.rgba.assign((size_t)w * h * 4, 255);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const uint32_t x0 = std::min(x * 2, src.width - 1);
                const uint32_t x1 = std::min(x * 2 + 1, src.width - 1);
                const uint32_t y0 = std::min(y * 2, src.height - 1);
                const uint32_t y1 = std::min(y * 2 + 1, src.height - 1);
                for (int c = 0; c < 4; c++) {
                    const int sum = src.rgba[((size_t)y0 * src.width + x0) * 4 + c]
                                  + src.rgba[((size_t)y0 * src.width + x1) * 4 + c]
                                  + src.rgba[((size_t)y1 * src.width + x0) * 4 + c]
                                  + src.rgba[((size_t)y1 * src.width + x1) * 4 + c];
                    lv.image.rgba[((size_t)y * w + x) * 4 + c] = (uint8_t)((sum + 2) / 4);
                }
            }
        tf.levels.push_back(std::move(lv));
        if (w == 1 && h == 1) break;
    }
}

bool loadTexture(const std::string& path, TextureFile& out, std::string* err) {
    if (path.size() < 4) { if (err) *err = path + ": no extension"; return false; }
    std::string ext = path.substr(path.size() - 4);
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext == ".dds") return loadDds(path, out, err);
    if (ext == ".ptx") return loadPtx(path, out, err);

    bool ok = false;
    const std::vector<uint8_t> d = readFile(path, &ok);
    if (!ok) { if (err) *err = path + ": cannot read"; return false; }
    Image img;
    std::string why;
    bool got = false;
    if (ext == ".png")      { got = decodePng(d, img, &why); out.format = "PNG"; }
    else if (ext == ".bmp") { got = decodeBmp(d, img, &why); out.format = "BMP"; }
    else if (ext == ".tga") { got = decodeTga(d, img, &why); out.format = "TGA"; }
    else if (ext == ".jpg" || path.size() >= 5
             && path.compare(path.size() - 5, 5, ".jpeg") == 0) {
        got = decodeJpeg(d.data(), d.size(), img, &why);
        out.format = "JPEG";
    } else {
        if (err) *err = path + ": not a texture this reader handles";
        return false;
    }
    if (!got) { if (err) *err = path + ": " + why; return false; }
    out.path = path;
    out.width = img.width;
    out.height = img.height;
    out.declaredMips = 1;
    TexLevel lv;
    lv.image = std::move(img);
    out.levels.push_back(std::move(lv));
    return true;
}

// ------------------------------------------------------------------ PNG

bool writePng(const std::string& path, const Image& img) {
    if (!img.ok()) return false;
    std::vector<uint8_t> raw;
    raw.reserve(((size_t)img.width * 4 + 1) * img.height);
    for (uint32_t y = 0; y < img.height; y++) {
        raw.push_back(0);                       // filter: none
        const uint8_t* row = &img.rgba[(size_t)y * img.width * 4];
        raw.insert(raw.end(), row, row + (size_t)img.width * 4);
    }
    uLongf clen = compressBound((uLong)raw.size());
    std::vector<uint8_t> comp(clen);
    if (compress2(comp.data(), &clen, raw.data(), (uLong)raw.size(), 6) != Z_OK) return false;
    comp.resize(clen);

    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const uint8_t sig[8] = {137, 'P', 'N', 'G', 13, 10, 26, 10};
    std::fwrite(sig, 1, 8, f);

    auto be = [](uint32_t v, uint8_t* o) {
        o[0] = (uint8_t)(v >> 24); o[1] = (uint8_t)(v >> 16);
        o[2] = (uint8_t)(v >> 8);  o[3] = (uint8_t)v;
    };
    auto chunk = [&](const char* type, const uint8_t* data, size_t n) {
        uint8_t hdr[4];
        be((uint32_t)n, hdr);
        std::fwrite(hdr, 1, 4, f);
        std::fwrite(type, 1, 4, f);
        if (n) std::fwrite(data, 1, n, f);
        uLong c = crc32(0, (const Bytef*)type, 4);
        if (n) c = crc32(c, (const Bytef*)data, (uInt)n);
        uint8_t cb[4];
        be((uint32_t)c, cb);
        std::fwrite(cb, 1, 4, f);
    };
    uint8_t ihdr[13];
    be(img.width, ihdr);
    be(img.height, ihdr + 4);
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    chunk("IHDR", ihdr, 13);
    chunk("IDAT", comp.data(), comp.size());
    chunk("IEND", nullptr, 0);
    std::fclose(f);
    return true;
}

} // namespace slrr
