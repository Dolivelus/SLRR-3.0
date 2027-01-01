// The paint mode's resolution. A part that was never painted has the game's own colour for a skin, 256x256
// like all of them, and the engine makes the copy it paints in at the size of the skin it finds: here the
// skin is made SLRR_PAINT_RES a side first. So any part, a mod's too, is painted at that size from
// the first stroke. (Skins that come back from a save: x86files.cpp, skinStandIn.)
#include <cstdio>
#include <cstdlib>
#include "calls.h"
#include "../x86com.h"
#include "../x86host.h"
#include "../jpegwrite.h"
#include <cstring>

namespace slrr {
void h_gh_4827d0(x86::M& m);
namespace {
using namespace native;
using x86::M;
uint32_t gPaintFrame = 0;     // the last frame the paint mode asked for something (+1)
void painting(M& m) { gPaintFrame = m.r32(0x6200a4) + 1; }

// 0x482960 Painter.doPaint (a stroke of the brush or a decal, the preview under the cursor too)
void passDoPaint(M& m) { painting(m); x86::translated(0x482960)(m); }

// 0x4F6360 (GfxTexture, frames): gives a texture its copy to draw into: +4 the texture, +0x14 that while
// the copy is in its place, +0x10 the engine's format (9, 11: a render target already), +0x3C, +0x40
// its size, +0x44 its levels
void passPaintCopy(M& m) {
    const uint32_t t = m.ecx, res = (uint32_t)x86::paintRes(), f = m.r32(t + 0x10);
    // only for the paint mode: a crash draws its dents and cracks with the same function
    if (res && gPaintFrame && m.r32(0x6200a4) + 1 - gPaintFrame < 60 && m.r32(t + 4) && !m.r32(t + 0x14) && f != 9 && f != 11) {
        uint32_t w, h;
        const uint32_t ow = m.r32(t + 0x3c), oh = m.r32(t + 0x40);
        if (x86::comGrowTexture(m.r32(t + 4), res, w, h)) {
            m.w32(t + 0x3c, w); m.w32(t + 0x40, h); m.w32(t + 0x44, 1);
            static int told = 0;
            if (told++ < 8) std::fprintf(stderr, "[paint] a part's skin made %ux%u (it was %ux%u)\n", w, h, ow, oh);
        } else if (ow < res && oh < res) {
            static int told = 0;
            if (told++ < 8) std::fprintf(stderr, "[paint] a part's skin stays at %ux%u (format %u)\n", ow, oh, f);
        }
    }
    x86::translated(0x4f6360)(m);
}
// 0x5536F0 int writeJpeg(out, size*, picture, quality) (cdecl, 0 when it went well): libjpeg, translated.
// The pictures of 512 and more a side (the skins of a car being saved) are written by the host: the
// picture is {flags: 1 RGB, +4 another byte a pixel; bytes; width; height; where the pixels start}
void passWriteJpeg(M& m) {
    const uint32_t out = m.r32(m.esp + 4), size = m.r32(m.esp + 8), pic = m.r32(m.esp + 12), q = m.r32(m.esp + 16);
    const uint32_t f = m.r32(pic), w = m.r32(pic + 8), h = m.r32(pic + 12);
    if ((f & 3) == 1 && w >= 512 && h >= 512 && w <= 8192 && h <= 8192) {
        std::vector<uint8_t> j;
        writeJpeg(m.p(pic + m.r32(pic + 16)), 3 + (f >> 2 & 1), (int)w, (int)h, (int)q, j);
        if (j.size() <= m.r32(size)) {
            std::memcpy(m.p(out), j.data(), j.size());
            m.w32(size, (uint32_t)j.size());
            m.eax = 0; m.esp += 4; return;
        }
    }
    x86::translated(0x5536f0)(m);
}
void paintPart(M& m) { painting(m); h_gh_4827d0(m); }
} // namespace
void h_passDoPaint(x86::M& m) { x86::nativeEntry(m, 0x482960, passDoPaint, "passDoPaint"); }
void h_passPaintCopy(x86::M& m) { x86::nativeEntry(m, 0x4f6360, passPaintCopy, "passPaintCopy"); }
void h_passWriteJpeg(x86::M& m) { x86::nativeEntry(m, 0x5536f0, passWriteJpeg, "passWriteJpeg"); }
void h_paintPart(x86::M& m) { x86::nativeEntry(m, 0x4827d0, paintPart, "paintPart"); }
} // namespace slrr
