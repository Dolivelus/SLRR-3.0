// Direct3D 9 on OpenGL ES 3. See d3d9gl.h.
//
// Conventions that matter for getting the same picture:
// - D3D matrices are row-major and multiply row vectors (v * M). Uploaded
//   untransposed, GLSL sees M^T and `M * v` on a column vector is the same
//   product.
// - D3D clip z runs 0..w, GL's -w..w: z' = 2z - w.
// - D3D9 puts pixel centres on integer coordinates, GL on half-integers: the
//   whole image sits half a pixel up and left of GL's. Corrected in clip
//   space (posFixup), as the runtime's own reference rasteriser would.
// - Every surface is stored top row first, as D3D addresses it: clip y is
//   negated, so GL row 0 is the picture's top. A texture the engine rendered
//   then samples the way one it uploaded does, viewports and scissors take
//   D3D's y unchanged, and a readback needs no flip (only showing the back
//   buffer in a window does). The flip mirrors the winding: D3D's CCW faces
//   are GL's CW (back) faces.
// - The back buffer is X8R8G8B8: alpha is never written and reads as 1.
#include "d3d9gl.h"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <unordered_set>
#include <set>
#include <mutex>
#include <thread>
#include "texture.h"
#include "x86host.h"
#include "gl_api.h"
#include "cityprops.h"
#include "nodebeam_tyre.h"
#include "impact_damage.h"
#include "softbeam.h"
#include "car_fx.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace slrr {
namespace x86 { bool detMode(); }   // (x86threads.cpp: SLRR_DETERMINISTIC is on)
namespace d3d9gl {

namespace {

// ---------------------------------------------------------------- D3D enums
enum RS {
    RS_ZENABLE = 7, RS_FILLMODE = 8, RS_ZWRITEENABLE = 14, RS_ALPHATESTENABLE = 15, RS_SRCBLEND = 19,
    RS_DESTBLEND = 20, RS_CULLMODE = 22, RS_ZFUNC = 23, RS_ALPHAREF = 24, RS_ALPHAFUNC = 25,
    RS_ALPHABLENDENABLE = 27, RS_FOGENABLE = 28, RS_SPECULARENABLE = 29, RS_FOGCOLOR = 34,
    RS_FOGTABLEMODE = 35, RS_FOGSTART = 36, RS_FOGEND = 37, RS_FOGDENSITY = 38, RS_RANGEFOGENABLE = 48,
    RS_STENCILENABLE = 52, RS_STENCILFAIL = 53, RS_STENCILZFAIL = 54, RS_STENCILPASS = 55,
    RS_STENCILFUNC = 56, RS_STENCILREF = 57, RS_STENCILMASK = 58, RS_STENCILWRITEMASK = 59,
    RS_TEXTUREFACTOR = 60, RS_LIGHTING = 137, RS_AMBIENT = 139, RS_FOGVERTEXMODE = 140,
    RS_COLORVERTEX = 141, RS_LOCALVIEWER = 142, RS_NORMALIZENORMALS = 143, RS_DIFFUSEMATERIALSOURCE = 145,
    RS_SPECULARMATERIALSOURCE = 146, RS_AMBIENTMATERIALSOURCE = 147, RS_EMISSIVEMATERIALSOURCE = 148,
    RS_COLORWRITEENABLE = 168, RS_BLENDOP = 171, RS_SCISSORTESTENABLE = 174, RS_SLOPESCALEDEPTHBIAS = 175,
    RS_TWOSIDEDSTENCILMODE = 185, RS_CCW_STENCILFAIL = 186, RS_CCW_STENCILZFAIL = 187,
    RS_CCW_STENCILPASS = 188, RS_CCW_STENCILFUNC = 189, RS_BLENDFACTOR = 193, RS_DEPTHBIAS = 195,
    RS_SEPARATEALPHABLENDENABLE = 206, RS_SRCBLENDALPHA = 207, RS_DESTBLENDALPHA = 208, RS_BLENDOPALPHA = 209,
};
enum TSS {
    TSS_COLOROP = 1, TSS_COLORARG1 = 2, TSS_COLORARG2 = 3, TSS_ALPHAOP = 4, TSS_ALPHAARG1 = 5,
    TSS_ALPHAARG2 = 6, TSS_TEXCOORDINDEX = 11, TSS_TEXTURETRANSFORMFLAGS = 24, TSS_COLORARG0 = 26,
    TSS_ALPHAARG0 = 27, TSS_RESULTARG = 28, TSS_CONSTANT = 32,
};
enum SS { SS_ADDRESSU = 1, SS_ADDRESSV = 2, SS_ADDRESSW = 3, SS_BORDERCOLOR = 4, SS_MAGFILTER = 5, SS_MINFILTER = 6, SS_MIPFILTER = 7, SS_MIPMAPLODBIAS = 8, SS_MAXMIPLEVEL = 9, SS_MAXANISOTROPY = 10 };
enum { TOP_DISABLE = 1 };
enum { FMT_A8R8G8B8 = 21, FMT_X8R8G8B8 = 22, FMT_R5G6B5 = 23, FMT_X1R5G5B5 = 24, FMT_A1R5G5B5 = 25, FMT_A4R4G4B4 = 26,
       FMT_A8 = 28, FMT_X4R4G4B4 = 30, FMT_A8B8G8R8 = 32, FMT_X8B8G8R8 = 33, FMT_L8 = 50, FMT_A8L8 = 51, FMT_R8G8B8 = 20,
       FMT_INDEX16 = 101, FMT_INDEX32 = 102 };
const uint32_t FOURCC_DXT1 = 0x31545844, FOURCC_DXT2 = 0x32545844, FOURCC_DXT3 = 0x33545844, FOURCC_DXT4 = 0x34545844, FOURCC_DXT5 = 0x35545844;

// ---------------------------------------------------------------- methods
enum Me {
    ME_OTHER, ME_SetRenderState, ME_SetTransform, ME_MultiplyTransform, ME_SetTexture, ME_SetMaterial,
    ME_SetLight, ME_LightEnable, ME_SetFVF, ME_SetViewport, ME_Clear, ME_SetStreamSource, ME_SetIndices,
    ME_DrawPrimitive, ME_DrawIndexedPrimitive, ME_DrawPrimitiveUP, ME_DrawIndexedPrimitiveUP,
    ME_SetTextureStageState, ME_SetSamplerState, ME_Present, ME_SetScissorRect, ME_SetVertexShader,
    ME_SetPixelShader, ME_SetVertexDeclaration, ME_SetRenderTarget, ME_SetDepthStencilSurface,
    ME_Release, ME_CreateDevice, ME_StretchRect, ME_UpdateSurface, ME_UpdateTexture, ME_ColorFill,
    ME_GetRenderTargetData, ME_Reset, ME_CreateTexture, ME_CreateCubeTexture, ME_GetBackBuffer, ME_GetRenderTarget,
    ME_GetDepthStencilSurface, ME_CreateRenderTarget, ME_CreateDepthStencilSurface,
    ME_CreateQuery, ME_Issue, ME_GetData, ME_CreateVertexShader, ME_SetVertexShaderConstantF, ME_CreateVertexDeclaration,
    ME_LockRect, ME_UnlockRect,
};
struct MeName { const char* n; Me e; };
const MeName kMe[] = {
    {"SetRenderState", ME_SetRenderState}, {"SetTransform", ME_SetTransform}, {"MultiplyTransform", ME_MultiplyTransform},
    {"SetTexture", ME_SetTexture}, {"SetMaterial", ME_SetMaterial}, {"SetLight", ME_SetLight},
    {"LightEnable", ME_LightEnable}, {"SetFVF", ME_SetFVF}, {"SetViewport", ME_SetViewport}, {"Clear", ME_Clear},
    {"SetStreamSource", ME_SetStreamSource}, {"SetIndices", ME_SetIndices}, {"DrawPrimitive", ME_DrawPrimitive},
    {"DrawIndexedPrimitive", ME_DrawIndexedPrimitive}, {"DrawPrimitiveUP", ME_DrawPrimitiveUP},
    {"DrawIndexedPrimitiveUP", ME_DrawIndexedPrimitiveUP}, {"SetTextureStageState", ME_SetTextureStageState},
    {"SetSamplerState", ME_SetSamplerState}, {"Present", ME_Present}, {"SetScissorRect", ME_SetScissorRect},
    {"SetVertexShader", ME_SetVertexShader}, {"SetPixelShader", ME_SetPixelShader},
    {"SetVertexDeclaration", ME_SetVertexDeclaration}, {"SetRenderTarget", ME_SetRenderTarget},
    {"SetDepthStencilSurface", ME_SetDepthStencilSurface}, {"Release", ME_Release}, {"CreateDevice", ME_CreateDevice},
    {"StretchRect", ME_StretchRect}, {"LockRect", ME_LockRect}, {"UnlockRect", ME_UnlockRect}, {"UpdateSurface", ME_UpdateSurface}, {"UpdateTexture", ME_UpdateTexture},
    {"ColorFill", ME_ColorFill}, {"GetRenderTargetData", ME_GetRenderTargetData}, {"Reset", ME_Reset},
    {"CreateTexture", ME_CreateTexture}, {"CreateCubeTexture", ME_CreateCubeTexture}, {"GetBackBuffer", ME_GetBackBuffer},
    {"GetRenderTarget", ME_GetRenderTarget}, {"GetDepthStencilSurface", ME_GetDepthStencilSurface},
    {"CreateRenderTarget", ME_CreateRenderTarget}, {"CreateDepthStencilSurface", ME_CreateDepthStencilSurface},
    {"CreateQuery", ME_CreateQuery}, {"Issue", ME_Issue}, {"GetData", ME_GetData},
    {"CreateVertexShader", ME_CreateVertexShader}, {"SetVertexShaderConstantF", ME_SetVertexShaderConstantF},
    {"CreateVertexDeclaration", ME_CreateVertexDeclaration},
};
// The method names come from x86com's interface tables, one pointer per method for the whole
// run: a direct-mapped cache on the pointer (the pointer's low 48 bits and the method in one atomic
// word, so a lookup from another thread never sees half an entry), the names compared only on a miss.
std::atomic<uint64_t> gMeCache[512];
Me methodOf(const char* n) {
    const uint64_t key = (uint64_t)(uintptr_t)n & 0xffffffffffffull;
    std::atomic<uint64_t>& slot = gMeCache[(key >> 3) & 511];
    const uint64_t v = slot.load(std::memory_order_relaxed);
    if ((v & 0xffffffffffffull) == key && key) return (Me)(v >> 48);
    Me e = ME_OTHER;
    for (const auto& k : kMe) if (!std::strcmp(k.n, n)) { e = k.e; break; }
    slot.store(key | ((uint64_t)e << 48), std::memory_order_relaxed);
    return e;
}

// ---------------------------------------------------------------- matrices
struct Mat { float m[16]; };
Mat ident() { Mat r{}; r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1; return r; }
Mat mul(const Mat& a, const Mat& b) {   // row-major a*b
    Mat r;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a.m[i * 4 + k] * b.m[k * 4 + j];
            r.m[i * 4 + j] = s;
        }
    return r;
}
// inverse of the upper 3x3 (row-major), into r (row-major 3x3)
void inv3(const Mat& a, float r[9]) {
    const float* m = a.m;
    const float a00 = m[0], a01 = m[1], a02 = m[2], a10 = m[4], a11 = m[5], a12 = m[6], a20 = m[8], a21 = m[9], a22 = m[10];
    const float c00 = a11 * a22 - a12 * a21, c01 = a12 * a20 - a10 * a22, c02 = a10 * a21 - a11 * a20;
    float det = a00 * c00 + a01 * c01 + a02 * c02;
    if (std::fabs(det) < 1e-30f) det = 1e-30f;
    const float id = 1.f / det;
    r[0] = c00 * id; r[1] = (a02 * a21 - a01 * a22) * id; r[2] = (a01 * a12 - a02 * a11) * id;
    r[3] = c01 * id; r[4] = (a00 * a22 - a02 * a20) * id; r[5] = (a02 * a10 - a00 * a12) * id;
    r[6] = c02 * id; r[7] = (a01 * a20 - a00 * a21) * id; r[8] = (a00 * a11 - a01 * a10) * id;
}
void xformPoint(const Mat& M, const float p[3], float o[3]) {   // (p,1) * M
    for (int j = 0; j < 3; ++j) o[j] = p[0] * M.m[j] + p[1] * M.m[4 + j] + p[2] * M.m[8 + j] + M.m[12 + j];
}
void xformDir(const Mat& M, const float p[3], float o[3]) {     // (p,0) * M
    for (int j = 0; j < 3; ++j) o[j] = p[0] * M.m[j] + p[1] * M.m[4 + j] + p[2] * M.m[8 + j];
}

float f32(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
void argb(uint32_t c, float o[4]) { o[0] = ((c >> 16) & 255) / 255.f; o[1] = ((c >> 8) & 255) / 255.f; o[2] = (c & 255) / 255.f; o[3] = (c >> 24) / 255.f; }

// ---------------------------------------------------------------- state
struct Light { uint32_t type = 1; float diffuse[4] = {1, 1, 1, 0}, specular[4] = {0}, ambient[4] = {0}, pos[3] = {0}, dir[3] = {0, 0, 1}, range = 0, falloff = 0, att0 = 0, att1 = 0, att2 = 0, theta = 0, phi = 0; bool on = false; };
struct Material { float diffuse[4] = {0}, ambient[4] = {0}, specular[4] = {0}, emissive[4] = {0}, power = 0; };
struct Viewport { uint32_t x = 0, y = 0, w = 800, h = 600; float minz = 0, maxz = 1; };

const int kBlendMats = 16;   // world matrices kept for vertex blending: WORLDMATRIX(0..15)
struct State {
    uint32_t rs[256];
    uint32_t tss[8][33];
    uint32_t ss[16][14];
    Mat world = ident(), view = ident(), proj = ident(), tex[8];
    Mat worldN[kBlendMats];     // D3DTS_WORLDMATRIX(1..): the other matrices of vertex blending
    Material mat;
    Light lights[8];
    Viewport vp;
    uint32_t scissor[4] = {0, 0, 800, 600};
    uint32_t textures[8] = {0};
    uint32_t vb = 0, vbOffset = 0, vbStride = 0, ib = 0, fvf = 0;   // stream 0 (also st[0])
    struct Stream { uint32_t vb = 0, offset = 0, stride = 0; } st[16];
    float vsConst[256][4];
    uint32_t vs = 0, ps = 0, decl = 0;
    uint32_t rt = 0;            // colour target surface; 0 = the back buffer
    uint32_t ds = 0;            // depth surface; 0 = the device's own, kNoDepth = none
};
const uint32_t kNoDepth = 0xffffffffu;
State S;

void defaults() {
    for (int i = 0; i < kBlendMats; ++i) S.worldN[i] = ident();
    std::memset(S.rs, 0, sizeof S.rs);
    std::memset(S.vsConst, 0, sizeof S.vsConst);
    S.rs[RS_ZENABLE] = 1; S.rs[RS_FILLMODE] = 3; S.rs[9] = 2; S.rs[RS_ZWRITEENABLE] = 1; S.rs[16] = 1;
    S.rs[RS_SRCBLEND] = 2; S.rs[RS_DESTBLEND] = 1; S.rs[RS_CULLMODE] = 3; S.rs[RS_ZFUNC] = 4; S.rs[RS_ALPHAFUNC] = 8;
    float one = 1; std::memcpy(&S.rs[RS_FOGEND], &one, 4); std::memcpy(&S.rs[RS_FOGDENSITY], &one, 4);
    S.rs[RS_STENCILFAIL] = S.rs[RS_STENCILZFAIL] = S.rs[RS_STENCILPASS] = 1; S.rs[RS_STENCILFUNC] = 8;
    S.rs[RS_STENCILMASK] = S.rs[RS_STENCILWRITEMASK] = 0xffffffffu; S.rs[RS_TEXTUREFACTOR] = 0xffffffffu;
    S.rs[RS_CCW_STENCILFAIL] = S.rs[RS_CCW_STENCILZFAIL] = S.rs[RS_CCW_STENCILPASS] = 1; S.rs[RS_CCW_STENCILFUNC] = 8;
    S.rs[RS_LIGHTING] = 1; S.rs[RS_COLORVERTEX] = 1; S.rs[RS_LOCALVIEWER] = 1; S.rs[RS_DIFFUSEMATERIALSOURCE] = 1;
    S.rs[RS_SPECULARMATERIALSOURCE] = 2; S.rs[RS_COLORWRITEENABLE] = 0xf; S.rs[RS_BLENDOP] = 1;
    S.rs[RS_BLENDFACTOR] = 0xffffffffu; S.rs[RS_SRCBLENDALPHA] = 2; S.rs[RS_DESTBLENDALPHA] = 1; S.rs[RS_BLENDOPALPHA] = 1;
    S.rs[136] = 1;   // CLIPPING
    for (int i = 0; i < 8; ++i) {
        std::memset(S.tss[i], 0, sizeof S.tss[i]);
        S.tss[i][TSS_COLOROP] = i == 0 ? 4 : 1; S.tss[i][TSS_COLORARG1] = 2; S.tss[i][TSS_COLORARG2] = 1;
        S.tss[i][TSS_ALPHAOP] = i == 0 ? 2 : 1; S.tss[i][TSS_ALPHAARG1] = 2; S.tss[i][TSS_ALPHAARG2] = 1;
        S.tss[i][TSS_TEXCOORDINDEX] = (uint32_t)i; S.tss[i][TSS_COLORARG0] = 1; S.tss[i][TSS_ALPHAARG0] = 1;
        S.tss[i][TSS_RESULTARG] = 1;
        S.tex[i] = ident();
    }
    for (int i = 0; i < 16; ++i) {
        std::memset(S.ss[i], 0, sizeof S.ss[i]);
        S.ss[i][SS_ADDRESSU] = S.ss[i][SS_ADDRESSV] = S.ss[i][SS_ADDRESSW] = 1;
        S.ss[i][SS_MAGFILTER] = S.ss[i][SS_MINFILTER] = 1; S.ss[i][SS_MIPFILTER] = 0; S.ss[i][SS_MAXANISOTROPY] = 1;
    }
}

// ---------------------------------------------------------------- GL objects
struct Tex { GLuint id = 0; uint32_t gen = ~0u; bool cube = false; int levels = 0; bool gpu = false; };   // gpu: a render target, never uploaded
struct Buf { GLuint id = 0; uint32_t gen = ~0u; uint32_t bytes = 0; };
std::unordered_map<uint32_t, Tex> gTex;
std::unordered_map<uint32_t, Buf> gBuf;
GLuint gFbo = 0, gColor = 0, gDepth = 0, gVao = 0, gUpBuf = 0, gUpIdx = 0, gWhite = 0, gWhiteCube = 0;
GLuint gSamplers[8] = {0};
int gW = 800, gH = 600;
int gTargetW = 800, gTargetH = 600;   // the bound colour target
bool gReady = false;
std::thread::id gGlThread;   // the thread init() ran on: the one GL may be used from
// occlusion queries: D3D's counts pixels; GLES can only say whether any
// passed, so there a visible query reports the pixels of the draws inside it
struct Query { GLuint id = 0; uint32_t type = 0; bool active = false, issued = false, pending = false; uint64_t pixels = 0; uint32_t seq = 0; };
std::unordered_map<uint32_t, Query> gQueries;
#if defined(SLRR_GL_DESKTOP)
const GLenum kOcclusionTarget = GL_SAMPLES_PASSED;
#else
const GLenum kOcclusionTarget = GL_ANY_SAMPLES_PASSED;
#endif
Query* gActiveQuery = nullptr;
PresentFn gPresent = nullptr; void* gPresentUser = nullptr;
Stats gStats;
std::map<std::string, int> gWarned;
void glDeleteQueries_safe(GLuint) { /* queries are few and live as long as the device */ }
std::mutex gWarnMu;   // (said from either thread)
void warnOnce(const std::string& w) { std::lock_guard<std::mutex> lk(gWarnMu); if (gWarned[w]++ == 0) { std::fprintf(stderr, "[d3d9gl] %s\n", w.c_str()); gStats.unsupported++; } }

// ---- what GL is known to be set to, so a draw sets only what changed
// The engine sets every render state before every draw, mostly to what it already was; GL calls
// are what a driver charges for (a phone's most of all). Anything that changes GL state outside
// the draws (clears, copies, presenting, readbacks, uploads) forgets this (glForget, or
// gC.texDirty for texture bindings) so the next draw sets everything again.
struct GlCache {
    uint64_t blendKey = ~0ull, depthKey = ~0ull, stencilKey = ~0ull, cullKey = ~0ull, offsetKey = ~0ull;
    int colorMask = -1, scissorOn = -1;
    GLint vp[4] = {-1, -1, -1, -1}, sc[4] = {-1, -1, -1, -1};
    float dr[2] = {-1, -1};
    GLuint prog = ~0u;
    bool vao = false;
    int unit = -1;
    GLuint tex2d[8], texCube[8];
    bool samplerBound[8] = {false};
    uint64_t samplerKey[8], samplerKey2[8];
    uint32_t attribs = 0xffffffffu;   // enabled vertex attributes (unknown: all)
    bool texDirty = true;
    GlCache() { for (int i = 0; i < 8; ++i) { tex2d[i] = texCube[i] = ~0u; samplerKey[i] = samplerKey2[i] = ~0ull; } }
};
GlCache gC;
void glForget() { gC = GlCache(); }
bool gKeepsAlpha = false;   // the current target keeps alpha (set when the target is bound)

void makeBackBuffer(int w, int h) {
    if (w <= 0 || h <= 0) { w = 800; h = 600; }
    gW = w; gH = h;
    if (!gFbo) glGenFramebuffers(1, &gFbo);
    if (!gColor) glGenTextures(1, &gColor);
    if (!gDepth) glGenRenderbuffers(1, &gDepth);
    glBindTexture(GL_TEXTURE_2D, gColor);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindRenderbuffer(GL_RENDERBUFFER, gDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, gFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gColor, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, gDepth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) warnOnce("back buffer FBO incomplete");
    glClearColor(0, 0, 0, 1); glClearDepthf(1); glClearStencil(0);
    glColorMask(1, 1, 1, 1); glDepthMask(1); glStencilMask(0xff);
    glDisable(GL_SCISSOR_TEST);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glForget();
    S.vp = Viewport{0, 0, (uint32_t)w, (uint32_t)h, 0, 1};
    S.scissor[0] = S.scissor[1] = 0; S.scissor[2] = (uint32_t)w; S.scissor[3] = (uint32_t)h;
}

// ---------------------------------------------------------------- textures
// one level of engine memory to RGBA8
void toRgba(uint32_t fmt, const uint8_t* src, uint32_t w, uint32_t h, uint32_t pitch, std::vector<uint8_t>& out) {
    out.assign((size_t)w * h * 4, 255);
    if (fmt == FOURCC_DXT1 || fmt == FOURCC_DXT2 || fmt == FOURCC_DXT3 || fmt == FOURCC_DXT4 || fmt == FOURCC_DXT5) {
        const int kind = fmt == FOURCC_DXT1 ? 1 : (fmt == FOURCC_DXT2 || fmt == FOURCC_DXT3) ? 3 : 5;
        const uint32_t bs = kind == 1 ? 8 : 16, bw = (w + 3) / 4, bh = (h + 3) / 4;
        uint8_t px[16][4];
        for (uint32_t by = 0; by < bh; ++by)
            for (uint32_t bx = 0; bx < bw; ++bx) {
                decodeDxt(src + (size_t)by * pitch + bx * bs, kind, px);
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x) {
                        const uint32_t X = bx * 4 + x, Y = by * 4 + y;
                        if (X < w && Y < h) std::memcpy(&out[((size_t)Y * w + X) * 4], px[y * 4 + x], 4);
                    }
            }
        return;
    }
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* s = src + (size_t)y * pitch;
        uint8_t* d = &out[(size_t)y * w * 4];
        for (uint32_t x = 0; x < w; ++x, d += 4) {
            switch (fmt) {
            case FMT_A8R8G8B8: d[0] = s[4 * x + 2]; d[1] = s[4 * x + 1]; d[2] = s[4 * x]; d[3] = s[4 * x + 3]; break;
            case FMT_X8R8G8B8: d[0] = s[4 * x + 2]; d[1] = s[4 * x + 1]; d[2] = s[4 * x]; break;
            case FMT_A8B8G8R8: std::memcpy(d, s + 4 * x, 4); break;
            case FMT_X8B8G8R8: std::memcpy(d, s + 4 * x, 3); break;
            case FMT_R8G8B8: d[0] = s[3 * x + 2]; d[1] = s[3 * x + 1]; d[2] = s[3 * x]; break;
            case FMT_R5G6B5: { const uint16_t v = (uint16_t)(s[2 * x] | s[2 * x + 1] << 8); d[0] = (uint8_t)(((v >> 11) & 31) * 255 / 31); d[1] = (uint8_t)(((v >> 5) & 63) * 255 / 63); d[2] = (uint8_t)((v & 31) * 255 / 31); break; }
            case FMT_X1R5G5B5: case FMT_A1R5G5B5: { const uint16_t v = (uint16_t)(s[2 * x] | s[2 * x + 1] << 8); d[0] = (uint8_t)(((v >> 10) & 31) * 255 / 31); d[1] = (uint8_t)(((v >> 5) & 31) * 255 / 31); d[2] = (uint8_t)((v & 31) * 255 / 31); d[3] = fmt == FMT_A1R5G5B5 ? ((v & 0x8000) ? 255 : 0) : 255; break; }
            case FMT_A4R4G4B4: case FMT_X4R4G4B4: { const uint16_t v = (uint16_t)(s[2 * x] | s[2 * x + 1] << 8); d[0] = (uint8_t)(((v >> 8) & 15) * 17); d[1] = (uint8_t)(((v >> 4) & 15) * 17); d[2] = (uint8_t)((v & 15) * 17); d[3] = fmt == FMT_A4R4G4B4 ? (uint8_t)((v >> 12) * 17) : 255; break; }
            case FMT_A8: d[0] = d[1] = d[2] = 0; d[3] = s[x]; break;
            case FMT_L8: d[0] = d[1] = d[2] = s[x]; break;
            case FMT_A8L8: d[0] = d[1] = d[2] = s[2 * x]; d[3] = s[2 * x + 1]; break;
            default: d[0] = 255; d[1] = 0; d[2] = 255; break;   // unknown: magenta
            }
        }
    }
}

std::vector<uint16_t> gScratch16;   // (GL thread only)

// The GL format for a DXT texture if the driver takes S3TC, else 0. DXT2
// and DXT4 are the premultiplied variants of 3 and 5; the blocks are the same.
GLenum s3tcFormat(uint32_t fmt) {
    static int have = -1;
    if (have < 0) {
        have = 0;
        if (!std::getenv("D3D9GL_NO_S3TC")) {
            GLint n = 0;
            glGetIntegerv(GL_NUM_EXTENSIONS, &n);
            for (GLint i = 0; i < n; ++i) {
                const char* e = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
                if (e && (!std::strcmp(e, "GL_EXT_texture_compression_s3tc") || !std::strcmp(e, "GL_ANGLE_texture_compression_dxt5"))) have = 1;
            }
        }
        std::fprintf(stderr, "[d3d9gl] DXT textures %s\n", have ? "uploaded compressed" : "decoded on the CPU");
    }
    if (!have) return 0;
    switch (fmt) {
    case FOURCC_DXT1: return 0x83F1;                    // COMPRESSED_RGBA_S3TC_DXT1: 1-bit alpha, as D3D's
    case FOURCC_DXT2: case FOURCC_DXT3: return 0x83F2;
    case FOURCC_DXT4: case FOURCC_DXT5: return 0x83F3;
    default: return 0;
    }
}

// A texture's levels as the engine wrote them, for an upload: pointers into its memory (taken on
// the GL thread itself) or offsets into a frame's copy (taken for the render thread).
struct TexLv { uint32_t lv = 0, f = 0, pitch = 0, off = 0; const uint8_t* ptr = nullptr; };
struct TexUp {
    uint32_t obj = 0, fmt = 0, w = 0, h = 0, ciLevels = 0, written = 0, gen = 0;
    bool cube = false;
    int levels = 0;      // 0: nothing written yet (a white texel)
    std::vector<TexLv> lv;
};
// The GL texture of an engine texture (uploaded by uploadTexture when the engine changed it)
GLuint textureFor(uint32_t obj, bool& cube) {
    cube = false;
    if (!obj) return 0;
    auto it = gTex.find(obj);
    if (it == gTex.end() || !it->second.id) return 0;
    cube = it->second.cube;
    return it->second.id;
}
void uploadTexture(const TexUp& u, const uint8_t* blob) {
    Tex& t = gTex[u.obj];
    if (t.gpu) return;
    if (!t.id) glGenTextures(1, &t.id);
    gC.texDirty = true;
    const auto upStart = std::chrono::steady_clock::now();
    struct UpTime { std::chrono::steady_clock::time_point s; ~UpTime() { gStats.uploadMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s).count(); } } upTime{upStart};
    const bool isCube = u.cube;
    t.gen = u.gen; t.cube = isCube;
    const uint32_t obj = u.obj;
    const GLenum target = isCube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
    glBindTexture(target, t.id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    int levels = u.levels;
    const int faces = isCube ? 6 : 1;
    std::vector<uint8_t> rgba;
    if (!levels) {
        const uint8_t white[4] = {255, 255, 255, 255};
        for (int f = 0; f < faces; ++f)
            glTexImage2D(isCube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + f : GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
        levels = 1;
    } else {
        for (const TexLv& e : u.lv) {
                const uint32_t lv = e.lv; const int f = (int)e.f;
                uint32_t w = u.w >> lv, h = u.h >> lv;
                if (!w) w = 1;
                if (!h) h = 1;
                const uint32_t pitch = e.pitch;
                const uint8_t* const src = e.ptr ? e.ptr : blob + e.off;
                const GLenum face = isCube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + f : GL_TEXTURE_2D;
                // DXT straight to the card when it takes S3TC: no decode on
                // the CPU (the bulk of the cost of a load) and a quarter to
                // an eighth of the memory
                if (const GLenum cf = s3tcFormat(u.fmt)) {
                    const uint32_t bs = cf == 0x83F1 ? 8 : 16, bw = (w + 3) / 4, bh = (h + 3) / 4;
                    if (pitch == bw * bs && !std::getenv("D3D9GL_TEXDUMP")) {
                        glCompressedTexImage2D(face, (GLint)lv, cf, (GLsizei)w, (GLsizei)h, 0, (GLsizei)(bw * bh * bs), src);
                        continue;
                    }
                }
                toRgba(u.fmt, src, w, h, pitch, rgba);
                // No S3TC (the phones' GPUs): a DXT1 texture decoded to RGBA8 takes eight times the
                // memory it did. It goes up as 16-bit (RGB565, or RGB5A1 when it has transparent
                // texels) instead - DXT1's own colours are 565 - which halves that.
                if (u.fmt == FOURCC_DXT1 && !s3tcFormat(u.fmt) && !std::getenv("D3D9GL_DXT1_RGBA8")) {
                    bool alpha = false;
                    for (size_t k = 3; k < rgba.size() && !alpha; k += 4) alpha = rgba[k] < 128;
                    std::vector<uint16_t>& p16 = gScratch16;
                    p16.resize((size_t)w * h);
                    for (size_t k = 0; k < p16.size(); ++k) {
                        const uint8_t* c = &rgba[k * 4];
                        p16[k] = alpha ? (uint16_t)(((c[0] >> 3) << 11) | ((c[1] >> 3) << 6) | ((c[2] >> 3) << 1) | (c[3] >= 128 ? 1 : 0))
                                       : (uint16_t)(((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3));
                    }
                    if (alpha) glTexImage2D(face, (GLint)lv, 0x8057 /* RGB5_A1 */, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, 0x8034 /* UNSIGNED_SHORT_5_5_5_1 */, p16.data());
                    else glTexImage2D(face, (GLint)lv, 0x8D62 /* RGB565 */, (GLsizei)w, (GLsizei)h, 0, GL_RGB, 0x8363 /* UNSIGNED_SHORT_5_6_5 */, p16.data());
                    continue;
                }
                glTexImage2D(face, (GLint)lv, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                static const char* only = std::getenv("D3D9GL_TEXDUMP_ONLY");
                if (lv == 0 && f == 0 && (!only || std::strtoul(only, nullptr, 16) == obj)) if (const char* d = std::getenv("D3D9GL_TEXDUMP")) {
                    Image im; im.width = w; im.height = h; im.rgba = rgba;
                    char path[512]; std::snprintf(path, sizeof path, "%s/tex_%08x_%u.png", d, obj, u.gen);
                    writePng(path, im);
                }
        }
    }
    t.levels = levels;
    if (std::getenv("D3D9GL_TEXLOG")) std::fprintf(stderr, "[tex] %08x %s %ux%u fmt %x levels %u written %u -> %d uploaded\n", obj, isCube ? "IDirect3DCubeTexture9" : "IDirect3DTexture9", u.w, u.h, u.fmt, u.ciLevels, u.written, levels);
    glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, levels - 1);
    gStats.textureUploads++;
}

GLenum wrapOf(uint32_t a) {
    // 4 is BORDER: outside the texture is the border colour. Projected
    // textures (the car shadows) rely on it: clamped to the edge, whatever
    // the edge holds is smeared over everything outside the projection.
    switch (a) { case 2: return GL_MIRRORED_REPEAT; case 3: case 5: return GL_CLAMP_TO_EDGE; case 4: return 0x812D /* CLAMP_TO_BORDER */; default: return GL_REPEAT; }
}
void applySampler(int stage, int levels) {
    const uint32_t* s = S.ss[stage];
    const GLuint sm = gSamplers[stage];
    {   // (the same as last time on this unit: nothing to do)
        const uint64_t k1 = (uint64_t)s[SS_ADDRESSU] | (uint64_t)s[SS_ADDRESSV] << 8 | (uint64_t)s[SS_ADDRESSW] << 16 | (uint64_t)s[SS_MAGFILTER] << 24
                          | (uint64_t)s[SS_MINFILTER] << 32 | (uint64_t)s[SS_MIPFILTER] << 40 | (uint64_t)(levels > 1) << 48 | (uint64_t)(s[SS_MAXANISOTROPY] & 0xff) << 52;
        const uint64_t k2 = (uint64_t)s[SS_BORDERCOLOR] | (uint64_t)s[SS_MAXMIPLEVEL] << 32;
        if (gC.samplerKey[stage] == k1 && gC.samplerKey2[stage] == k2) return;
        gC.samplerKey[stage] = k1; gC.samplerKey2[stage] = k2;
    }
    glSamplerParameteri(sm, GL_TEXTURE_WRAP_S, (GLint)wrapOf(s[SS_ADDRESSU]));
    glSamplerParameteri(sm, GL_TEXTURE_WRAP_T, (GLint)wrapOf(s[SS_ADDRESSV]));
    glSamplerParameteri(sm, GL_TEXTURE_WRAP_R, (GLint)wrapOf(s[SS_ADDRESSW]));
    if (s[SS_ADDRESSU] == 4 || s[SS_ADDRESSV] == 4 || s[SS_ADDRESSW] == 4) {
        float bc[4]; argb(s[SS_BORDERCOLOR], bc);
        glSamplerParameterfv(sm, 0x1004 /* TEXTURE_BORDER_COLOR */, bc);
    }
    const bool magLin = s[SS_MAGFILTER] >= 2, minLin = s[SS_MINFILTER] >= 2;
    glSamplerParameteri(sm, GL_TEXTURE_MAG_FILTER, magLin ? GL_LINEAR : GL_NEAREST);
    GLint minf;
    if (s[SS_MIPFILTER] == 0 || levels <= 1) minf = minLin ? GL_LINEAR : GL_NEAREST;
    else if (s[SS_MIPFILTER] == 1) minf = minLin ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
    else minf = minLin ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    glSamplerParameteri(sm, GL_TEXTURE_MIN_FILTER, minf);
    glSamplerParameterf(sm, GL_TEXTURE_MIN_LOD, (float)s[SS_MAXMIPLEVEL]);
    // Anisotropic filtering, as a driver set to "application preference /
    // 16x" gives an old game: the engine asks for trilinear at best, which
    // smears the road and floor textures at the shallow angles it is all
    // seen at. SLRR_ANISO=n (1 = off) to choose.
    static float maxAniso = -1;
    if (maxAniso < 0) {
        maxAniso = 0;
        while (glGetError() != GL_NO_ERROR) {}
        GLfloat v = 0;
        glGetFloatv(0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY */, &v);
        if (glGetError() == GL_NO_ERROR && v > 1) {
            const char* e = std::getenv("SLRR_ANISO");
            maxAniso = std::min(v, e ? (float)std::atof(e) : 16.f);
        }
    }
    if (maxAniso > 1) {
        const float want = (minLin && levels > 1) ? std::max(maxAniso, (float)s[SS_MAXANISOTROPY]) : 1.f;
        glSamplerParameterf(sm, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY */, std::min(want, maxAniso));
    }
}

// ---------------------------------------------------------------- render targets
bool isDepthFormat(uint32_t f) { return (f >= 70 && f <= 80) || f == 82 || f == 83; }
// surfaces that stand for the device's own buffers (GetBackBuffer, and
// GetRenderTarget/GetDepthStencilSurface while those were current), and
// surfaces that alias a target (GetRenderTarget while a texture was bound)
std::unordered_map<uint32_t, int> gSurfKind;          // 1 back buffer, 2 device depth
std::unordered_map<uint32_t, uint32_t> gSurfAlias;
std::unordered_map<uint32_t, GLuint> gSurfTex, gSurfRb;   // standalone surfaces
std::map<std::vector<GLuint>, GLuint> gFbos;
bool gDrawOn = true;            // frames nobody will see are not drawn (setDrawing)
bool gWantFullscreen = false;   // the engine asked for a full screen mode
bool gTargetDirty = true;

// What the GL side needs of a surface the engine renders into (sent with the call that names
// it: the engine's object table is not the GL thread's to read)
struct SurfInfo { uint32_t w = 0, h = 0, parent = 0, sub = 0, fmt = 0, pw = 0, ph = 0; uint8_t pcube = 0, hasParent = 0, pad[2] = {0, 0}; };
std::unordered_map<uint32_t, SurfInfo> gSurfInfo;
const SurfInfo* surfInfo(uint32_t s) { auto it = gSurfInfo.find(s); return it == gSurfInfo.end() ? nullptr : &it->second; }
uint32_t resolveSurf(uint32_t s) { for (int k = 0; k < 4; ++k) { auto it = gSurfAlias.find(s); if (it == gSurfAlias.end()) break; s = it->second; } return s; }

void makeGpuTexture(uint32_t obj, uint32_t w, uint32_t h, bool cube) {
    Tex& t = gTex[obj];
    if (!t.id) glGenTextures(1, &t.id);
    t.gpu = true; t.cube = cube; t.levels = 1;
    gC.texDirty = true;
    const GLenum target = cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
    glBindTexture(target, t.id);
    for (int f = 0; f < (cube ? 6 : 1); ++f)
        glTexImage2D(cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + f : GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 0);
}

// bind the framebuffer for the current colour and depth surfaces
bool targetKeepsAlpha();
void bindTargetGl();
void bindTarget() {
    if (!gTargetDirty) return;
    gTargetDirty = false;
    bindTargetGl();
    gKeepsAlpha = targetKeepsAlpha();
}
void bindTargetGl() {
    const uint32_t rt = resolveSurf(S.rt);
    const uint32_t ds = S.ds == kNoDepth ? kNoDepth : resolveSurf(S.ds);
    const bool backRt = !rt || gSurfKind[rt] == 1;
    const bool defDs = !ds || (ds != kNoDepth && gSurfKind[ds] == 2);
    if (backRt && defDs) { glBindFramebuffer(GL_FRAMEBUFFER, gFbo); gTargetW = gW; gTargetH = gH; return; }
    GLuint colTex = 0; GLenum colTarget = GL_TEXTURE_2D; int w = gW, h = gH;
    if (backRt) colTex = gColor;
    else {
        const SurfInfo* ci = surfInfo(rt);
        if (!ci) { glBindFramebuffer(GL_FRAMEBUFFER, gFbo); return; }
        w = (int)ci->w; h = (int)ci->h;
        if (ci->parent) {
            Tex& t = gTex[ci->parent];
            if (!t.gpu && ci->hasParent) makeGpuTexture(ci->parent, ci->pw, ci->ph, ci->pcube != 0);
            colTex = t.id;
            if (t.cube) colTarget = GL_TEXTURE_CUBE_MAP_POSITIVE_X + (ci->sub >> 5);
            if ((ci->sub & 31) != 0) warnOnce("render target is a mip level > 0");
        } else {
            GLuint& id = gSurfTex[rt];
            if (!id) { gC.texDirty = true; glGenTextures(1, &id); glBindTexture(GL_TEXTURE_2D, id); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr); }
            colTex = id;
        }
    }
    GLuint depthRb = 0;
    if (ds == kNoDepth) depthRb = 0;
    else if (defDs) depthRb = gDepth;
    else {
        const SurfInfo* ci = surfInfo(ds);
        GLuint& rb = gSurfRb[ds];
        if (!rb && ci) { glGenRenderbuffers(1, &rb); glBindRenderbuffer(GL_RENDERBUFFER, rb); glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, (GLsizei)ci->w, (GLsizei)ci->h); }
        depthRb = rb;
    }
    const std::vector<GLuint> key{colTex, (GLuint)colTarget, depthRb};
    GLuint& fbo = gFbos[key];
    if (!fbo) {
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, colTarget, colTex, 0);
        if (depthRb) glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depthRb);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) warnOnce("render target FBO incomplete");
    } else glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    gTargetW = w; gTargetH = h;
}

// ---------------------------------------------------------------- surface copies
// Where a surface's pixels live for GL: the texture (and its level and face) or the back buffer.
// gpu: GL has the only up to date copy (a render target's texture, a standalone render target,
// the back buffer); otherwise the engine's memory has it and the texture is uploaded from it.
void ensureTextureNow(uint32_t obj);   // (the GL thread, while the engine waits)
void markGpuRec(uint32_t tex);
struct GlSurf { GLuint tex = 0; GLenum target = GL_TEXTURE_2D; int level = 0; int w = 0, h = 0; bool gpu = false, ok = false; uint32_t texObj = 0; };
GlSurf glSurf(uint32_t surf) {
    GlSurf g;
    const uint32_t r = resolveSurf(surf);
    if (!r) return g;
    if (gSurfKind[r] == 1) { g.tex = gColor; g.w = gW; g.h = gH; g.gpu = g.ok = true; return g; }
    x86::ComInfo* ci = x86::comInfo(r);
    if (!ci) return g;
    g.w = (int)ci->width; g.h = (int)ci->height;
    if (ci->parent) {
        x86::ComInfo* ti = x86::comInfo(ci->parent);
        if (!ti) return g;
        g.texObj = ci->parent;
        Tex& t = gTex[ci->parent];
        g.gpu = t.gpu;
        if (!t.gpu) ensureTextureNow(ci->parent);   // brought up to date from memory
        g.tex = t.id; g.level = (int)(ci->sub & 31);
        if (t.cube) g.target = GL_TEXTURE_CUBE_MAP_POSITIVE_X + (ci->sub >> 5);
        g.ok = g.tex != 0 && (t.gpu ? g.level == 0 : g.level < t.levels);
        return g;
    }
    auto it = gSurfTex.find(r);
    if (it != gSurfTex.end() && it->second) { g.tex = it->second; g.gpu = g.ok = true; }
    return g;   // a plain surface in memory: not in GL
}

// StretchRect / UpdateSurface. x86com copied the engine's memory already (both surfaces held
// there); this does what only GL can: a copy into a render target, or out of one. The paint
// mode renders into textures and copies them into the car's skin: the copy happened in memory
// only, and a texture that had been a render target never took an upload again, so the paint
// never reached the car.
void gpuCopy(x86::M& m, const uint32_t* a, bool point) {
    static const bool log = std::getenv("D3D9GL_RTLOG") != nullptr;
    if (std::this_thread::get_id() != gGlThread) { warnOnce("StretchRect/UpdateSurface off the GL thread: memory copy only"); return; }
    const GlSurf src = glSurf(a[0]), dst = glSurf(a[2]);
    int sl = 0, st = 0, sr = src.w, sb = src.h;
    if (a[1]) { sl = (int)m.r32(a[1]); st = (int)m.r32(a[1] + 4); sr = (int)m.r32(a[1] + 8); sb = (int)m.r32(a[1] + 12); }
    int dl = 0, dt = 0, dr = dst.w, db = dst.h;
    if (a[3]) {
        dl = (int)m.r32(a[3]); dt = (int)m.r32(a[3] + 4);
        if (point) { dr = dl + (sr - sl); db = dt + (sb - st); } else { dr = (int)m.r32(a[3] + 8); db = (int)m.r32(a[3] + 12); }
    } else if (point) { dr = sr - sl; db = sb - st; }
    const char* what = "memory only";
    if (src.ok && dst.ok && (src.gpu || dst.gpu)) {
        // a blit between the two textures' levels: both stored top row first, so D3D's
        // rectangles are GL's as they are
        static GLuint rfb = 0, dfb = 0;
        if (!rfb) { glGenFramebuffers(1, &rfb); glGenFramebuffers(1, &dfb); }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rfb);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, src.target, src.tex, src.level);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dfb);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, dst.target, dst.tex, dst.level);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(1, 1, 1, 1);
        const bool same = sr - sl == dr - dl && sb - st == db - dt;
        glBlitFramebuffer(sl, st, sr, sb, dl, dt, dr, db, GL_COLOR_BUFFER_BIT, (same || !point && a[4] != 2) ? GL_NEAREST : GL_LINEAR);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0); glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        gTargetDirty = true;
        glForget();
        what = "blit";
        if (!dst.gpu && dst.texObj) {
            // the destination is a texture the engine's memory holds (and may lock and paint
            // into): GL's result goes back there, so the memory stays the texture's real copy
            x86::ComInfo* ti = x86::comInfo(dst.texObj);
            const uint32_t fmt = ti ? ti->format : 0;
            uint32_t pitch = 0;
            uint8_t* store = ti ? const_cast<uint8_t*>(x86::comLevelHost(dst.texObj, dst.level + (dst.target == GL_TEXTURE_2D ? 0 : 32 * (dst.target - GL_TEXTURE_CUBE_MAP_POSITIVE_X)), &pitch)) : nullptr;
            if (store && (fmt == FMT_A8R8G8B8 || fmt == FMT_X8R8G8B8) && dr > dl && db > dt) {
                std::vector<uint8_t> px((size_t)(dr - dl) * (db - dt) * 4);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, dfb);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(dl, dt, dr - dl, db - dt, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
                glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
                for (int y = 0; y < db - dt; ++y)
                    for (int x = 0; x < dr - dl; ++x) {
                        const uint8_t* q = &px[((size_t)y * (dr - dl) + x) * 4];
                        uint8_t* o = store + (size_t)(dt + y) * pitch + (size_t)(dl + x) * 4;
                        o[0] = q[2]; o[1] = q[1]; o[2] = q[0]; o[3] = q[3];   // B, G, R, A
                    }
                what = "blit (and back into the engine's memory)";
            } else {
                // a format not read back: keep GL's copy as the texture's
                gTex[dst.texObj].gpu = true;
                markGpuRec(dst.texObj);
                what = "blit (destination now a GL texture)";
            }
        }
    } else if (src.ok && src.gpu && !dst.ok && !dst.gpu) {
        // out of GL into a plain surface the engine holds in memory (the paint mode's way back:
        // its render-target copy into a lockable surface, then a lock and a copy into the skin)
        x86::ComInfo* di = x86::comInfo(a[2]);
        uint32_t pitch = 0;
        if (di && !di->parent && di->data && (di->format == FMT_A8R8G8B8 || di->format == FMT_X8R8G8B8) && dr > dl && db > dt && sr - sl == dr - dl && sb - st == db - dt) {
            x86::comLevelBytes(*di, 0, &pitch);
            static GLuint rfb = 0;
            if (!rfb) glGenFramebuffers(1, &rfb);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, rfb);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, src.target, src.tex, src.level);
            std::vector<uint8_t> px((size_t)(dr - dl) * (db - dt) * 4);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(sl, st, sr - sl, sb - st, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
            gTargetDirty = true;
            uint8_t* store = x86::space().base + di->data;
            for (int y = 0; y < db - dt; ++y)
                for (int x = 0; x < dr - dl; ++x) {
                    const uint8_t* q = &px[((size_t)y * (dr - dl) + x) * 4];
                    uint8_t* o = store + (size_t)(dt + y) * pitch + (size_t)(dl + x) * 4;
                    o[0] = q[2]; o[1] = q[1]; o[2] = q[0]; o[3] = q[3];
                }
            what = "read back into a surface in memory";
        } else what = "not copied in GL (a surface GL does not have)";
    } else if (src.gpu || dst.gpu) what = "not copied in GL (a surface GL does not have)";
    // D3D9GL_RTDUMP=dir: both surfaces after the copy, as PNGs (the first 60 copies)
    static const char* dumpDir = std::getenv("D3D9GL_RTDUMP");
    static int dumps = 0;
    if (dumpDir && dumps < 60) {
        ++dumps;
        auto dump = [&](const GlSurf& g, uint32_t surf, const char* tag) {
            if (!g.ok && !g.gpu) return;
            Image im; im.width = g.w; im.height = g.h; im.rgba.assign((size_t)g.w * g.h * 4, 0);
            if (g.gpu || g.ok) {
                static GLuint fb = 0; if (!fb) glGenFramebuffers(1, &fb);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
                glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, g.target, g.tex, g.level);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, g.w, g.h, GL_RGBA, GL_UNSIGNED_BYTE, im.rgba.data());
                glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
                gTargetDirty = true;
            }
            char path[512]; std::snprintf(path, sizeof path, "%s/copy%02d_%s_%08x%s.png", dumpDir, dumps, tag, surf, g.gpu ? "_gpu" : "");
            writePng(path, im);
        };
        dump(src, a[0], "src"); dump(dst, a[2], "dst");
    }
    if (log) std::fprintf(stderr, "[rt] %s %08x(tex %08x)%s %dx%d lv%d -> %08x(tex %08x)%s %dx%d lv%d (%d,%d,%d,%d)->(%d,%d,%d,%d): %s\n", point ? "UpdateSurface" : "StretchRect",
                          a[0], src.texObj, src.gpu ? " gpu" : "", src.w, src.h, src.level, a[2], dst.texObj, dst.gpu ? " gpu" : "", dst.w, dst.h, dst.level,
                          sl, st, sr, sb, dl, dt, dr, db, what);
}

// Whether the colour target keeps alpha: the back buffer is X8R8G8B8 (alpha is never written
// and reads as 1), a render-target texture with an alpha channel keeps what is drawn and
// cleared into it (the paint mode's composites and the button icons are read back with it).
bool targetKeepsAlpha() {
    const uint32_t rt = resolveSurf(S.rt);
    if (!rt || gSurfKind[rt] == 1) return false;
    const SurfInfo* ci = surfInfo(rt);
    if (!ci) return false;
    const uint32_t f = ci->fmt;
    return f == FMT_A8R8G8B8 || f == FMT_A1R5G5B5 || f == FMT_A4R4G4B4 || f == FMT_A8B8G8R8 || f == FMT_A8;
}

// ---------------------------------------------------------------- buffers
#ifndef GL_COPY_WRITE_BUFFER
#define GL_COPY_WRITE_BUFFER 0x8F37
#endif
// What of a buffer the engine wrote since GL last had it: all of it (new, or a new size) or the
// span it locked
// mode (a partial update): 0 written over what the GPU may still read (synchronised), 1 the engine
// discarded the buffer (D3DLOCK_DISCARD: a fresh one, the old stays with the draws that use it),
// 2 every lock promised not to touch what is in use (D3DLOCK_NOOVERWRITE: written unsynchronised)
struct BufUp { uint32_t obj = 0, bytes = 0, lo = 0, len = 0, off = 0; bool whole = false; uint8_t mode = 0; const uint8_t* ptr = nullptr; };
void uploadBuffer(const BufUp& u, const uint8_t* blob) {
    Buf& b = gBuf[u.obj];
    if (!b.id) glGenBuffers(1, &b.id);
    // (through the copy target: the array and element bindings - the vertex array's - stay put)
    glBindBuffer(GL_COPY_WRITE_BUFFER, b.id);
    const uint8_t* p = u.ptr ? u.ptr : blob + u.off;
    const auto t0 = std::chrono::steady_clock::now();
    // D3D9GL_BUF: "plain" every partial update a glBufferSubData; "orphan" (the default) a buffer the
    // engine discarded gets fresh storage first; "map" also writes NOOVERWRITE updates through an
    // unsynchronised mapping (slower on the PC's driver: many small maps)
    static const int bufMode = [] { const char* e = std::getenv("D3D9GL_BUF"); return !e ? 1 : !std::strcmp(e, "plain") ? 0 : !std::strcmp(e, "map") ? 2 : 1; }();
    const bool plain = bufMode == 0;
    if (u.whole) { glBufferData(GL_COPY_WRITE_BUFFER, u.bytes, p, GL_DYNAMIC_DRAW); b.bytes = u.bytes; }
    else if (u.len) {
        // (a GPU that still reads the buffer makes a plain glBufferSubData copy or wait: on a phone's
        // driver that is much of a frame with the engine's dynamic buffers)
        if (u.mode == 1 && !plain) { glBufferData(GL_COPY_WRITE_BUFFER, b.bytes, nullptr, GL_DYNAMIC_DRAW); glBufferSubData(GL_COPY_WRITE_BUFFER, u.lo, u.len, p); }
        else if (u.mode == 2 && bufMode == 2 && glMapBufferRange && glUnmapBuffer) {
            void* d = glMapBufferRange(GL_COPY_WRITE_BUFFER, u.lo, u.len, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
            if (d) { std::memcpy(d, p, u.len); glUnmapBuffer(GL_COPY_WRITE_BUFFER); }
            else glBufferSubData(GL_COPY_WRITE_BUFFER, u.lo, u.len, p);
        } else glBufferSubData(GL_COPY_WRITE_BUFFER, u.lo, u.len, p);
    }
    gStats.bufMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
GLuint bufferFor(uint32_t obj, GLenum target) {
    auto it = gBuf.find(obj);
    if (it == gBuf.end() || !it->second.id) return 0;
    glBindBuffer(target, it->second.id);
    return it->second.id;
}

// ---------------------------------------------------------------- FVF
struct Attr { int loc, comps; GLenum type; bool norm, bgra; int offset, stream; };
struct Layout {
    std::vector<Attr> attrs;    // where each attribute location comes from
    bool rhw = false, normal = false, diffuse = false, specular = false;
    bool diffuseBgra = true, specularBgra = true;   // a D3DCOLOR (B,G,R,A bytes), not floats
    int weights = 0;            // blend weights (XYZB1..5)
    bool indices = false, indicesColor = false;   // blend indices (the last beta, or BLENDINDICES): UBYTE4 or a D3DCOLOR
    int ntex = 0, texSize[8] = {0};
    int offPos = 0, offWeights = 0, offNormal = 0, offPsize = -1, offDiffuse = 0, offSpecular = 0, offTex[8] = {0};
    int size = 0;
};
Layout layoutOf(uint32_t fvf) {
    Layout L;
    int o = 0;
    const uint32_t pos = fvf & 0x400e;
    L.offPos = 0;
    switch (pos) {
    case 0x002: o = 12; break;
    case 0x004: L.rhw = true; o = 16; break;
    case 0x4002: o = 16; break;   // XYZW
    case 0x006: case 0x008: case 0x00a: case 0x00c: case 0x00e:
        L.weights = (int)((pos - 0x004) / 2); o = 12; L.offWeights = 12; o += 4 * L.weights; break;
    default: o = 12; break;
    }
    if (fvf & 0x010) { L.normal = true; L.offNormal = o; o += 12; }
    if (fvf & 0x020) { L.offPsize = o; o += 4; }
    if (fvf & 0x040) { L.diffuse = true; L.offDiffuse = o; o += 4; }
    if (fvf & 0x080) { L.specular = true; L.offSpecular = o; o += 4; }
    L.ntex = (int)((fvf >> 8) & 0xf);
    if (L.ntex > 8) L.ntex = 8;
    for (int i = 0; i < L.ntex; ++i) {
        const uint32_t f = (fvf >> (16 + 2 * i)) & 3;
        L.texSize[i] = f == 0 ? 2 : f == 1 ? 3 : f == 2 ? 4 : 1;
        L.offTex[i] = o; o += 4 * L.texSize[i];
    }
    L.size = o;
    L.attrs.push_back({0, L.rhw ? 4 : 3, GL_FLOAT, false, false, 0, 0});
    if (L.weights && (fvf & 0x9000)) {
        // the last beta is the blend indices: four bytes, as UBYTE4 or as a D3DCOLOR
        const bool color = (fvf & 0x8000) != 0;
        L.attrs.push_back({5, 4, GL_UNSIGNED_BYTE, color, color, L.offWeights + 4 * (L.weights - 1), 0});
        L.weights -= 1;
        L.indices = true; L.indicesColor = color;
    }
    if (L.weights) L.attrs.push_back({4, L.weights > 4 ? 4 : L.weights, GL_FLOAT, false, false, L.offWeights, 0});
    if (L.normal) L.attrs.push_back({1, 3, GL_FLOAT, false, false, L.offNormal, 0});
    if (L.diffuse) L.attrs.push_back({2, 4, GL_UNSIGNED_BYTE, true, true, L.offDiffuse, 0});
    if (L.specular) L.attrs.push_back({3, 4, GL_UNSIGNED_BYTE, true, true, L.offSpecular, 0});
    for (int i = 0; i < L.ntex; ++i) L.attrs.push_back({8 + i, L.texSize[i], GL_FLOAT, false, false, L.offTex[i], 0});
    return L;
}

const char* kGlslHeadVS();

// ---------------------------------------------------------------- vertex declarations
// D3DVERTEXELEMENT9: stream, offset, type, method, usage, usage index
struct DeclEl { uint16_t stream, offset; uint8_t type, method, usage, index; };
std::unordered_map<uint32_t, std::vector<DeclEl>> gDecls;
// the attribute location a usage goes to, the same for the fixed-function
// pipeline and for translated shaders
int locOf(int usage, int index) {
    switch (usage) {
    case 0: case 9: return index == 0 ? 0 : -1;     // POSITION, POSITIONT
    case 1: return index == 0 ? 4 : -1;             // BLENDWEIGHT
    case 2: return index == 0 ? 5 : -1;             // BLENDINDICES
    case 3: return index == 0 ? 1 : -1;             // NORMAL
    case 4: return index == 0 ? 6 : -1;             // PSIZE
    case 5: return index < 8 ? 8 + index : -1;      // TEXCOORD
    case 6: return index == 0 ? 7 : -1;             // TANGENT
    case 7: return index == 0 ? 6 : -1;             // BINORMAL
    case 10: return index < 2 ? 2 + index : -1;     // COLOR
    default: return -1;
    }
}
bool declType(int t, int& comps, GLenum& type, bool& norm) {
    switch (t) {
    case 0: case 1: case 2: case 3: comps = t + 1; type = GL_FLOAT; norm = false; return true;
    case 4: comps = 4; type = GL_UNSIGNED_BYTE; norm = true; return true;       // D3DCOLOR
    case 5: comps = 4; type = GL_UNSIGNED_BYTE; norm = false; return true;      // UBYTE4
    case 6: comps = 2; type = GL_SHORT; norm = false; return true;
    case 7: comps = 4; type = GL_SHORT; norm = false; return true;
    case 8: comps = 4; type = GL_UNSIGNED_BYTE; norm = true; return true;       // UBYTE4N
    case 9: comps = 2; type = GL_SHORT; norm = true; return true;
    case 10: comps = 4; type = GL_SHORT; norm = true; return true;
    case 11: comps = 2; type = GL_UNSIGNED_SHORT; norm = true; return true;
    case 12: comps = 4; type = GL_UNSIGNED_SHORT; norm = true; return true;
    case 15: comps = 2; type = GL_HALF_FLOAT; norm = false; return true;
    case 16: comps = 4; type = GL_HALF_FLOAT; norm = false; return true;
    default: return false;
    }
}
Layout layoutOfDecl(uint32_t decl) {
    Layout L;
    auto it = gDecls.find(decl);
    if (it == gDecls.end()) return L;
    for (const DeclEl& e : it->second) {
        int comps; GLenum type; bool norm;
        const int loc = locOf(e.usage, e.index);
        if (loc < 0 || !declType(e.type, comps, type, norm)) continue;
        const bool bgra = e.type == 4;
        L.attrs.push_back({loc, comps, type, norm, bgra, e.offset, e.stream});
        if (e.usage == 9) L.rhw = true;
        if (e.usage == 3) L.normal = true;
        if (e.usage == 1) L.weights = comps;
        if (e.usage == 2) { L.indices = true; L.indicesColor = norm; }
        if (e.usage == 10 && e.index == 0) { L.diffuse = true; L.diffuseBgra = bgra; }
        if (e.usage == 10 && e.index == 1) { L.specular = true; L.specularBgra = bgra; }
        if (e.usage == 5 && e.index < 8) { L.ntex = std::max(L.ntex, (int)e.index + 1); L.texSize[e.index] = comps; }
        if (e.stream == 0) L.size = std::max(L.size, (int)e.offset + comps * (type == GL_FLOAT ? 4 : type == GL_SHORT || type == GL_UNSIGNED_SHORT || type == GL_HALF_FLOAT ? 2 : 1));
    }
    for (int i = 0; i < L.ntex; ++i) if (!L.texSize[i]) L.texSize[i] = 2;
    return L;
}
// (a draw asks for its layout; building one allocates: they are kept, by FVF or declaration)
std::unordered_map<uint64_t, Layout> gLayouts;
const Layout& currentLayout() {
    const uint64_t k = S.decl ? (1ull << 32) | S.decl : S.fvf;
    auto it = gLayouts.find(k);
    if (it != gLayouts.end()) return it->second;
    return gLayouts[k] = S.decl ? layoutOfDecl(S.decl) : layoutOf(S.fvf);
}

// ---------------------------------------------------------------- vertex shaders (vs_1_1 .. vs_2_x) to GLSL
std::unordered_map<uint32_t, std::vector<uint32_t>> gVShaders;

std::string vsReg(uint32_t t, bool& rel) {
    const int rt = (int)(((t >> 28) & 7) | ((t >> 8) & 0x18)), n = (int)(t & 0x7ff);
    rel = ((t >> 13) & 1) != 0;
    switch (rt) {
    case 0: return "r" + std::to_string(n);
    case 1: return "v" + std::to_string(n);
    case 2: return rel ? "uC[clamp(a0 + " + std::to_string(n) + ", 0, 255)]" : "uC[" + std::to_string(n) + "]";
    case 3: return "a0v";
    case 4: return n == 0 ? "oPos" : n == 1 ? "oFog" : "oPts";
    case 5: return "oD" + std::to_string(n);
    case 6: return "oT" + std::to_string(n);
    default: return "vec4(0.0)";
    }
}
std::string vsSrc(uint32_t t) {
    bool rel; std::string r = vsReg(t, rel);
    const uint32_t sw = (t >> 16) & 0xff, mod = (t >> 24) & 0xf;
    std::string w;
    for (int i = 0; i < 4; ++i) w += "xyzw"[(sw >> (2 * i)) & 3];
    if (w != "xyzw") r = "(" + r + ")." + w;
    if (mod == 1) r = "(-" + r + ")";
    return r;
}
// a constant row for the matrix macros: the source register plus k
std::string vsRow(uint32_t t, int k) {
    bool rel; const int n = (int)(t & 0x7ff) + k;
    rel = ((t >> 13) & 1) != 0;
    return rel ? "uC[clamp(a0 + " + std::to_string(n) + ", 0, 255)]" : "uC[" + std::to_string(n) + "]";
}

std::string genVSShader(const std::vector<uint32_t>& w, const Layout& L, int nst) {
    std::string s = kGlslHeadVS();
    s += "uniform vec4 uC[256]; uniform vec4 uVp, uFix;\n";
    s += "out vec4 vDiffuse; out vec4 vSpecular; out float vFog; out float vEyeZ;\n";
    for (int i = 0; i < nst; ++i) s += "out vec4 vTc" + std::to_string(i) + ";\n";
    std::string decl, body;
    bool bgraAt[16] = {false}, have[16] = {false};
    for (const Attr& a : L.attrs) if (a.loc >= 0 && a.loc < 16) { have[a.loc] = true; bgraAt[a.loc] = a.bgra; }
    const bool sm2 = (w.empty() ? 0 : (w[0] >> 8) & 0xff) >= 2;
    size_t i = 1;
    auto opnd = [&](size_t k) { return w.size() > k ? w[k] : 0u; };
    while (i < w.size() && w[i] != 0x0000ffffu) {
        const uint32_t t = w[i], op = t & 0xffff;
        if (op == 0xfffe) { i += 1 + ((t >> 16) & 0x7fff); continue; }
        if (op == 31) {   // dcl: which attribute an input register reads
            const uint32_t u = opnd(i + 1), d = opnd(i + 2);
            const int loc = locOf((int)(u & 31), (int)((u >> 16) & 15)), reg = (int)(d & 0x7ff);
            if (((d >> 28) & 7) == 1 && loc >= 0) {
                decl += "layout(location=" + std::to_string(loc) + ") in vec4 aIn" + std::to_string(loc) + ";\n";
                body = "  v" + std::to_string(reg) + " = aIn" + std::to_string(loc) + (bgraAt[loc] ? ".zyxw" : "") + ";\n" + body;
            }
            i += 3; continue;
        }
        if (op == 81) {   // def c#, x, y, z, w
            const uint32_t d = opnd(i + 1);
            float f[4]; for (int k = 0; k < 4; ++k) { const uint32_t u = opnd(i + 2 + k); std::memcpy(&f[k], &u, 4); }
            char b[160]; std::snprintf(b, sizeof b, "  uCdef[%u] = vec4(%.9g, %.9g, %.9g, %.9g);\n", d & 0x7ff, f[0], f[1], f[2], f[3]);
            (void)b;   // the engine's shaders define none; noted if one ever does
            warnOnce("vertex shader with def (local constants) - not applied");
            i += 6; continue;
        }
        int ns;
        switch (op) {
        case 0: ns = -1; break;
        case 1: case 6: case 7: case 14: case 15: case 16: case 19: case 46: case 78: case 79: ns = 1; break;
        case 4: case 18: ns = 3; break;
        default: ns = 2; break;
        }
        if (ns < 0) { i += 1; continue; }
        const uint32_t d = opnd(i + 1);
        size_t j = i + 2;
        std::vector<uint32_t> src;
        for (int k = 0; k < ns; ++k) { src.push_back(opnd(j)); j += (sm2 && ((opnd(j) >> 13) & 1)) ? 2 : 1; }
        auto S0 = [&](int k) { return vsSrc(src[k]); };
        std::string e;
        switch (op) {
        case 1: case 46: e = S0(0); break;
        case 2: e = S0(0) + " + " + S0(1); break;
        case 3: e = S0(0) + " - " + S0(1); break;
        case 4: e = S0(0) + " * " + S0(1) + " + " + S0(2); break;
        case 5: e = S0(0) + " * " + S0(1); break;
        case 6: e = "vec4(1.0 / (" + S0(0) + ").x)"; break;
        case 7: e = "vec4(inversesqrt(abs((" + S0(0) + ").x)))"; break;
        case 8: e = "vec4(dot((" + S0(0) + ").xyz, (" + S0(1) + ").xyz))"; break;
        case 9: e = "vec4(dot(" + S0(0) + ", " + S0(1) + "))"; break;
        case 10: e = "min(" + S0(0) + ", " + S0(1) + ")"; break;
        case 11: e = "max(" + S0(0) + ", " + S0(1) + ")"; break;
        case 12: e = "vec4(lessThan(" + S0(0) + ", " + S0(1) + "))"; break;
        case 13: e = "vec4(greaterThanEqual(" + S0(0) + ", " + S0(1) + "))"; break;
        case 14: case 78: e = "vec4(exp2((" + S0(0) + ").x))"; break;
        case 15: case 79: e = "vec4(log2(abs((" + S0(0) + ").x)))"; break;
        case 16: e = "d3dlit(" + S0(0) + ")"; break;
        case 17: e = "vec4(1.0, (" + S0(0) + ").y * (" + S0(1) + ").y, (" + S0(0) + ").z, (" + S0(1) + ").w)"; break;
        case 18: e = "mix(" + S0(2) + ", " + S0(1) + ", " + S0(0) + ")"; break;
        case 19: e = "fract(" + S0(0) + ")"; break;
        case 20: case 21: case 22: case 23: case 24: {
            // m4x4 m4x3 m3x4 m3x3 m3x2: rows of constants from the second source
            const int rows = op == 20 ? 4 : op == 21 ? 3 : op == 22 ? 4 : op == 23 ? 3 : 2;
            const bool three = op >= 22;
            std::string comp[4] = {"0.0", "0.0", "0.0", "0.0"};
            for (int k = 0; k < rows; ++k)
                comp[k] = three ? "dot((" + S0(0) + ").xyz, " + vsRow(src[1], k) + ".xyz)" : "dot(" + S0(0) + ", " + vsRow(src[1], k) + ")";
            e = "vec4(" + comp[0] + ", " + comp[1] + ", " + comp[2] + ", " + comp[3] + ")";
            break;
        }
        default: warnOnce("vertex shader opcode " + std::to_string(op)); e = "vec4(0.0)"; break;
        }
        bool rel; std::string dr = vsReg(d, rel);
        const uint32_t mask = (d >> 16) & 0xf;
        const int drt = (int)(((d >> 28) & 7) | ((d >> 8) & 0x18));
        if (drt == 3) {
            // the address register: vs_1_1 mov floors, vs_2 mova rounds
            body += op == 46 ? "  a0 = int(floor((" + e + ").x + 0.5));\n" : "  a0 = int(floor((" + e + ").x + 1e-4));\n";
        } else if (mask == 0xf) body += "  " + dr + " = " + e + ";\n";
        else {
            std::string m;
            for (int k = 0; k < 4; ++k) if (mask >> k & 1) m += "xyzw"[k];
            body += "  " + dr + "." + m + " = (" + e + ")." + m + ";\n";
        }
        i = j;
    }
    s += decl;
    s += "vec4 d3dlit(vec4 s) { vec4 r = vec4(1.0, 0.0, 0.0, 1.0); if (s.x > 0.0) { r.y = s.x; r.z = s.y > 0.0 ? pow(s.y, clamp(s.w, -128.0, 128.0)) : 0.0; } return r; }\n";
    s += "void main() {\n  int a0 = 0; vec4 a0v = vec4(0.0);\n";
    s += "  vec4 r0 = vec4(0.0), r1 = vec4(0.0), r2 = vec4(0.0), r3 = vec4(0.0), r4 = vec4(0.0), r5 = vec4(0.0), r6 = vec4(0.0), r7 = vec4(0.0), r8 = vec4(0.0), r9 = vec4(0.0), r10 = vec4(0.0), r11 = vec4(0.0);\n";
    s += "  vec4 v0 = vec4(0.0, 0.0, 0.0, 1.0)";
    for (int k = 1; k < 16; ++k) s += ", v" + std::to_string(k) + " = vec4(0.0, 0.0, 0.0, 1.0)";
    s += ";\n  vec4 oPos = vec4(0.0, 0.0, 0.0, 1.0), oFog = vec4(1.0), oPts = vec4(1.0), oD0 = vec4(1.0), oD1 = vec4(0.0);\n";
    s += "  vec4 oT0 = vec4(0.0, 0.0, 0.0, 1.0)";
    for (int k = 1; k < 8; ++k) s += ", oT" + std::to_string(k) + " = vec4(0.0, 0.0, 0.0, 1.0)";
    s += ";\n";
    s += body;
    s += "  vec4 c = oPos;\n  c.x += uFix.x * c.w; c.y = -c.y + uFix.y * c.w;\n  gl_Position = vec4(c.x, c.y, 2.0 * c.z - c.w, c.w);\n";
    if (std::getenv("D3D9GL_MARK_SHADERS")) s += "  oD0 = vec4(1.0, 0.0, 1.0, 1.0);\n";
    s += "  vDiffuse = clamp(oD0, 0.0, 1.0); vSpecular = clamp(oD1, 0.0, 1.0); vFog = clamp(oFog.x, 0.0, 1.0); vEyeZ = abs(oPos.w);\n";
    for (int k = 0; k < nst; ++k) s += "  vTc" + std::to_string(k) + " = oT" + std::to_string(k) + ";\n";
    s += "}\n";
    (void)have;
    return s;
}

// ---------------------------------------------------------------- the generated pipeline
// the node-beam tyre being drawn (the draw command's payload), or none
const nodebeam::Visual* gTyre = nullptr;
// a damaged car's part being drawn (the draw command's second payload): its dents and scratches
// in the mesh's own frame (src/impact_damage.h)
struct DmgDraw {
    float n = 0, ns = 0, clipOn = 0, jag = 0;   // dents, scratches; a clip plane (the half of a part that is drawn), its torn edge (mesh units)
    float clip[4] = {0, 0, 0, 0};             // mesh frame: drawn where dot(clip.xyz, p) + clip.w >= 0
    // the car's soft-beam body (src/softbeam.h): its box (car frame), mesh -> car, car -> mesh (directions), node displacements
    float glow[4] = {0, 0, 0, 0};             // a hot part's own light (src/car_fx.h): rgb, added after the lighting
    float sb = 0;
    float sbLo[4] = {0, 0, 0, 0}, sbHi[4] = {0, 0, 0, 0}, sbM[3][4] = {}, sbI[3][4] = {};
    float sbD[((softbeam::kNodes * 3 + 3) / 4) * 4] = {};
    float dentA[impact::kMaxDents][4], dentB[impact::kMaxDents][4];   // centre + radius; push (depth along the normal)
    float scrA[impact::kMaxScratches][4], scrB[impact::kMaxScratches][4];   // centre + radius; strength
};
const DmgDraw* gDmg = nullptr;
bool dmgBend(const Layout& L);
// whether this draw bends a tyre: a node-beam wheel's, through the fixed-function path, no blending
bool tyreBend(const Layout& L);
struct Prog {
    GLuint id = 0;
    GLint uWV, uProj, uNrm, uVp, uFix, uMatD, uMatA, uMatS, uMatE, uMatP, uAmb, uLD, uLS, uLA, uLP, uLDir, uLAtt, uLSpot, uLType;
    GLint uTexM, uTF, uFogC, uFogP, uARef, uSamp[8], uConst, uC, uWVb = -1;
    GLint uTy0 = -1, uTyDown = -1, uTyBins = -1;
    GLint uDmgGlow = -1;
    GLint uSbLo = -1, uSbHi = -1, uSbM = -1, uSbI = -1, uSbD = -1;
    GLint uDmgN = -1, uDmgClip = -1, uDmgA = -1, uDmgB = -1, uScrA = -1, uScrB = -1;
    bool shader = false;
    // what each uniform was last set to in this program (GL keeps a program's uniforms)
    std::unordered_map<GLint, std::vector<float>> last;
};
// a uniform set only when its value differs from what the program holds
bool uniformChanged(Prog& p, GLint loc, const float* v, size_t n) {
    if (loc < 0) return false;
    static const bool off = std::getenv("D3D9GL_NOUNICACHE") != nullptr;   // (debugging: every uniform every draw)
    if (off) return true;
    std::vector<float>& c = p.last[loc];
    if (c.size() == n && !std::memcmp(c.data(), v, n * sizeof(float))) return false;
    c.assign(v, v + n);
    return true;
}
void u4fv(Prog& p, GLint loc, int count, const float* v) { if (uniformChanged(p, loc, v, (size_t)count * 4)) glUniform4fv(loc, count, v); }
void uMat4(Prog& p, GLint loc, int count, const float* v) { if (uniformChanged(p, loc, v, (size_t)count * 16)) glUniformMatrix4fv(loc, count, GL_FALSE, v); }
void u1f(Prog& p, GLint loc, float v) { if (uniformChanged(p, loc, &v, 1)) glUniform1f(loc, v); }
std::unordered_map<std::string, Prog> gProgs;

int activeStages() {
    int n = 0;
    while (n < 8 && S.tss[n][TSS_COLOROP] != TOP_DISABLE) ++n;
    return n;
}
bool usesTexture(int st) {
    auto has = [&](uint32_t a) { return (a & 0xf) == 2; };
    const uint32_t* t = S.tss[st];
    const uint32_t cop = t[TSS_COLOROP], aop = t[TSS_ALPHAOP];
    bool u = false;
    if (cop != 1) u |= has(t[TSS_COLORARG1]) || has(t[TSS_COLORARG2]) || has(t[TSS_COLORARG0]) || cop == 13 || cop == 15;
    if (aop != 1) u |= has(t[TSS_ALPHAARG1]) || has(t[TSS_ALPHAARG2]) || has(t[TSS_ALPHAARG0]) || aop == 13 || aop == 15;
    return u;
}

// Fixed-function vertex blending (D3DRS_VERTEXBLEND, D3DRS_INDEXEDVERTEXBLENDENABLE): a vertex
// is the weighted sum of its position under WORLDMATRIX(0..n), the last weight one minus the
// others; indexed, the vertex's blend indices pick the matrices. The car's shocks and springs
// are drawn this way, one end on the hub and the other on the body: with only the world matrix
// both ends sat at the car's origin. Returns the number of weights read from the vertex
// (-1: no blending); `indexed` whether the indices pick the matrices.
int blendWeights(const Layout& L, bool& indexed) {
    indexed = false;
    if (L.rhw || S.vs) return -1;
    const uint32_t vb = S.rs[151];
    indexed = S.rs[167] != 0 && L.indices;
    int n;
    if (vb == 0 || vb == 256) n = 0;
    else if (vb >= 1 && vb <= 3) n = (int)vb;
    else { if (vb == 255) warnOnce("tweening (D3DVBF_TWEENING)"); n = 0; }
    if (n > L.weights) n = L.weights;
    if (n == 0 && !indexed) return -1;
    static std::set<int> seen;
    if (seen.insert(n * 2 + indexed).second) std::fprintf(stderr, "[d3d9gl] vertex blending: %d weight(s)%s\n", n, indexed ? ", indexed" : "");
    return n;
}

bool tyreBend(const Layout& L) {
    if (!gTyre || L.rhw || S.vs) return false;
    bool ix; return blendWeights(L, ix) < 0;
}
bool dmgBend(const Layout& L) {
    if (!gDmg || gTyre || L.rhw || S.vs) return false;
    bool ix; return blendWeights(L, ix) < 0;
}
bool sbBend(const Layout& L) { return dmgBend(L) && gDmg->sb > 0.5f; }

void key(std::string& k, const Layout& L, int nst, const bool* stageCube) {
    k.clear();
    auto put = [&](uint32_t v) { k.append((const char*)&v, 4); };
    put(L.rhw | L.normal << 1 | L.diffuse << 2 | L.specular << 3 | L.ntex << 4 | (uint32_t)L.weights << 8 | L.diffuseBgra << 12 | L.specularBgra << 13);
    { bool ix; const int bw = blendWeights(L, ix); put((uint32_t)(bw + 1) | (ix ? 0x100u : 0) | (L.indicesColor ? 0x200u : 0) | (tyreBend(L) ? 0x400u : 0) | (dmgBend(L) ? 0x800u : 0) | (sbBend(L) ? 0x1000u : 0)); }
    for (int i = 0; i < L.ntex; ++i) put((uint32_t)L.texSize[i]);
    const bool lit = S.rs[RS_LIGHTING] && !L.rhw;
    put(lit | (S.rs[RS_SPECULARENABLE] ? 2 : 0) | (S.rs[RS_FOGENABLE] ? 4 : 0) | (S.rs[RS_ALPHATESTENABLE] ? 8 : 0) | (S.rs[RS_RANGEFOGENABLE] ? 16 : 0));
    if (lit) {
        put(S.rs[RS_COLORVERTEX] | S.rs[RS_LOCALVIEWER] << 1 | S.rs[RS_NORMALIZENORMALS] << 2 | S.rs[RS_DIFFUSEMATERIALSOURCE] << 4 |
            S.rs[RS_SPECULARMATERIALSOURCE] << 6 | S.rs[RS_AMBIENTMATERIALSOURCE] << 8 | S.rs[RS_EMISSIVEMATERIALSOURCE] << 10);
    }
    if (S.rs[RS_FOGENABLE]) put(S.rs[RS_FOGTABLEMODE] | S.rs[RS_FOGVERTEXMODE] << 4);
    if (S.rs[RS_ALPHATESTENABLE]) put(S.rs[RS_ALPHAFUNC]);
    put((uint32_t)nst);
    for (int i = 0; i < nst; ++i) {
        const uint32_t* t = S.tss[i];
        put(t[TSS_COLOROP] | t[TSS_ALPHAOP] << 8 | t[TSS_RESULTARG] << 16 | (stageCube[i] ? 1u << 24 : 0));
        put(t[TSS_COLORARG1] | t[TSS_COLORARG2] << 8 | t[TSS_COLORARG0] << 16);
        put(t[TSS_ALPHAARG1] | t[TSS_ALPHAARG2] << 8 | t[TSS_ALPHAARG0] << 16);
        put(t[TSS_TEXCOORDINDEX]); put(t[TSS_TEXTURETRANSFORMFLAGS]);
    }
}

#if defined(SLRR_GL_DESKTOP)
const char* kGlslHead = "#version 330 core\n";
#else
const char* kGlslHead = "#version 300 es\nprecision highp float;\n";
#endif

const char* kGlslHeadVS() { return kGlslHead; }

// The node-beam tyre's bend (src/nodebeam_tyre.h), in the mesh's own frame: the axle along x, the
// hub at the origin. uTy0 = (radius, deflection, scale, rim share); uTyDown = the road's direction
// in the mesh's frame; uTyBins = the carcass's sideways (x) and along-the-tread (y) displacement by
// the angle from the road (bin 12 at the road). Only the tyre moves: the weight w rises from the rim
// (rim share x radius) to the tread (0.95 radius). Near the road the tread is held to the road
// (r - deflection from the hub along the road's direction), the sidewalls bulge, and the carcass
// moves sideways and along by its displacement there.
const char* kTyreBendGlsl =
    "uniform vec4 uTy0; uniform vec4 uTyDown; uniform vec4 uTyBins[24];\n"
    "vec3 tyreBend(vec3 P) {\n"
    "  vec3 ax = vec3(1.0, 0.0, 0.0);\n"
    "  float side = P.x; vec3 rad = vec3(0.0, P.y, P.z); float rho = length(rad);\n"
    "  if (rho < 1e-4) return P;\n"
    "  vec3 dn = uTyDown.xyz - ax * dot(uTyDown.xyz, ax); float dl = length(dn);\n"
    "  if (dl < 1e-4) return P;\n"
    "  dn /= dl; vec3 tg = cross(ax, dn);\n"
    "  vec3 u = rad / rho; float c = dot(u, dn), sn = dot(u, tg);\n"
    "  float beta = atan(sn, c);\n"
    "  float w = smoothstep(uTy0.x * uTy0.w, uTy0.x * 0.95, rho);\n"
    "  float side0 = uTy0.x * (1.0 - uTy0.w);\n"
    "  float def = min(uTy0.y * uTy0.z, 0.6 * side0);\n"
    "  float h = uTy0.x - def;\n"
    "  float flatAmt = c > 0.05 ? max(0.0, rho - h / c) : 0.0;\n"
    // the sidewall under the load: it gets shorter over its height (nothing at the rim, the whole
    // deflection at the tread) and barrels out sideways, most at half its height, over the arc
    // around the contact patch; uTyDown.w the bulge for a deflection (tyre_sidewall_bulge)
    "  float rimR = uTy0.x * uTy0.w;\n"
    "  float t = clamp((rho - rimR) / max(1e-4, uTy0.x - rimR), 0.0, 1.0);\n"
    "  float ca = smoothstep(0.5, 0.97, c);\n"
    "  float r2 = rho - max(w * flatAmt, def * t * ca);\n"
    "  vec3 Q = ax * side + u * r2;\n"
    "  Q += ax * sign(side) * (uTyDown.w * def * sin(3.14159265 * t) * ca);\n"
    "  float fb = (beta / 6.2831853 + 0.5) * 24.0; float fl = floor(fb);\n"
    "  int i0 = int(mod(fl, 24.0)); int i1 = int(mod(fl + 1.0, 24.0));\n"
    "  vec2 d = mix(uTyBins[i0].xy, uTyBins[i1].xy, fb - fl) * uTy0.z;\n"
    "  float dl2 = length(d); if (dl2 > 0.5 * side0) d *= 0.5 * side0 / dl2;\n"
    "  Q += (ax * d.x + cross(ax, u) * d.y) * w;\n"
    "  return Q;\n"
    "}\n";

// Impact damage (src/impact_damage.h), in the mesh's own frame: each dent pushes the vertices within
// its radius of the line through it along its normal by depth (1 - d^2/r^2)^2, the whole column from
// the skin to 3 radii in (the fender and the engine behind it move together, so a dent does not push
// one part into the next); each scratch marks the vertices within its
// radius (strength, fading out to its edge) for the fragment shader, which greys the paint there in
// fine streaks.
const char* kDmgBendGlsl =
    "uniform vec4 uDmgN; uniform vec4 uDmgClip; uniform vec4 uDmgA[24]; uniform vec4 uDmgB[24]; uniform vec4 uScrA[16]; uniform vec4 uScrB[16];\n"
    "out float vScr; out vec3 vObj;\n"
    "vec3 dmgBend(vec3 P) {\n"
    "  vec3 Q = P;\n"
    "  for (int i = 0; i < 24; ++i) {\n"
    "    if (float(i) >= uDmgN.x) break;\n"
    "    vec3 d = P - uDmgA[i].xyz; float r = uDmgA[i].w; vec3 pu = uDmgB[i].xyz; float pl = length(pu);\n"
    "    if (pl < 1e-6) continue;\n"
    "    vec3 nd = pu / pl; float al = dot(d, nd); vec3 lat = d - nd * al; float q = dot(lat, lat) / (r * r);\n"
    "    float col = clamp((al + 0.5 * r) / (0.5 * r), 0.0, 1.0) * clamp((3.0 * r - al) / (0.5 * r), 0.0, 1.0);\n"
    "    if (q < 1.0 && col > 0.0) { float f = 1.0 - q; Q += pu * (f * f * col); }\n"
    "  }\n"
    "  float sc = 0.0;\n"
    "  for (int i = 0; i < 16; ++i) {\n"
    "    if (float(i) >= uDmgN.y) break;\n"
    "    float q = length(P - uScrA[i].xyz) / uScrA[i].w;\n"
    "    if (q < 1.0) sc = max(sc, uScrB[i].x * (1.0 - q));\n"
    "  }\n"
    "  vScr = sc; vObj = P;\n"
    "  return Q;\n"
    "}\n";

// The soft-beam body (src/softbeam.h): every vertex of the car moves with the lattice around it -
// into the car's frame, the trilinear blend of the displacements of the 8 nodes around it (outside
// the box, of its nearest face), back into the mesh's frame - so all the car's parts bend as one.
// The scratches as with the dents.
const char* kSbBendGlsl =
    "uniform vec4 uDmgN; uniform vec4 uDmgClip; uniform vec4 uScrA[16]; uniform vec4 uScrB[16];\n"
    "uniform vec4 uSbLo; uniform vec4 uSbHi; uniform vec4 uSbM[3]; uniform vec4 uSbI[3]; uniform vec4 uSbD[102];\n"
    "out float vScr; out vec3 vObj;\n"
    "float sbF(int k) { vec4 v = uSbD[k >> 2]; int c = k & 3; return c == 0 ? v.x : (c == 1 ? v.y : (c == 2 ? v.z : v.w)); }\n"
    "vec3 sbNode(int ix, int iy, int iz) { int i = ((iz * 3 + iy) * 5 + ix) * 3; return vec3(sbF(i), sbF(i + 1), sbF(i + 2)); }\n"
    "vec3 dmgBend(vec3 P) {\n"
    "  vec4 P4 = vec4(P, 1.0);\n"
    "  vec3 pc = vec3(dot(uSbM[0], P4), dot(uSbM[1], P4), dot(uSbM[2], P4));\n"
    "  vec3 u = clamp((pc - uSbLo.xyz) / max(uSbHi.xyz - uSbLo.xyz, vec3(1e-3)), 0.0, 1.0) * vec3(4.0, 2.0, 8.0);\n"
    "  ivec3 i0 = min(ivec3(floor(u)), ivec3(3, 1, 7)); vec3 f = u - vec3(i0);\n"
    "  vec3 a = mix(mix(sbNode(i0.x, i0.y, i0.z), sbNode(i0.x + 1, i0.y, i0.z), f.x), mix(sbNode(i0.x, i0.y + 1, i0.z), sbNode(i0.x + 1, i0.y + 1, i0.z), f.x), f.y);\n"
    "  vec3 b = mix(mix(sbNode(i0.x, i0.y, i0.z + 1), sbNode(i0.x + 1, i0.y, i0.z + 1), f.x), mix(sbNode(i0.x, i0.y + 1, i0.z + 1), sbNode(i0.x + 1, i0.y + 1, i0.z + 1), f.x), f.y);\n"
    "  vec3 d = mix(a, b, f.z);\n"
    "  vec3 Q = P + vec3(dot(uSbI[0].xyz, d), dot(uSbI[1].xyz, d), dot(uSbI[2].xyz, d));\n"
    "  float sc = 0.0;\n"
    "  for (int i = 0; i < 16; ++i) {\n"
    "    if (float(i) >= uDmgN.y) break;\n"
    "    float q = length(P - uScrA[i].xyz) / uScrA[i].w;\n"
    "    if (q < 1.0) sc = max(sc, uScrB[i].x * (1.0 - q));\n"
    "  }\n"
    "  vScr = sc; vObj = P;\n"
    "  return Q;\n"
    "}\n";

std::string genVS(const Layout& L, int nst) {
    const bool lit = S.rs[RS_LIGHTING] && !L.rhw;
    std::string s = kGlslHead;
    s += "layout(location=0) in vec4 aPos;\n";
    if (L.normal) s += "layout(location=1) in vec3 aNormal;\n";
    if (L.diffuse) s += "layout(location=2) in vec4 aDiffuse;\n";
    if (L.specular) s += "layout(location=3) in vec4 aSpecular;\n";
    for (int i = 0; i < L.ntex; ++i) s += "layout(location=" + std::to_string(8 + i) + ") in vec4 aTex" + std::to_string(i) + ";\n";
    bool bix; const int bw = blendWeights(L, bix);
    if (bw > 0) s += "layout(location=4) in vec4 aWeight;\n";
    if (bix) s += "layout(location=5) in vec4 aIdx;\n";
    if (bw >= 0) s += "uniform mat4 uWVb[" + std::to_string(bix ? kBlendMats : bw + 1) + "];\n";   // (an ES 3 device has 256 vectors)
    s += "uniform mat4 uWV, uProj; uniform mat3 uNrm; uniform vec4 uVp, uFix;\n"
         "uniform vec4 uMatD, uMatA, uMatS, uMatE; uniform float uMatP; uniform vec4 uAmb;\n"
         "uniform vec4 uLD[8], uLS[8], uLA[8], uLP[8], uLDir[8], uLAtt[8], uLSpot[8], uLAtt2[8];\n"
         "uniform mat4 uTexM[8]; uniform vec4 uFogP;\n"
         "out vec4 vDiffuse; out vec4 vSpecular; out float vFog; out float vEyeZ;\n";
    const bool bend = tyreBend(L);
    if (bend) s += kTyreBendGlsl;
    const bool dmg = dmgBend(L);
    if (dmg) s += sbBend(L) ? kSbBendGlsl : kDmgBendGlsl;
    for (int i = 0; i < nst; ++i) s += "out vec4 vTc" + std::to_string(i) + ";\n";
    s += "void main() {\n";
    if (L.rhw) {
        s += "  float w = aPos.w != 0.0 ? 1.0 / aPos.w : 1.0;\n"
             "  float x = ((aPos.x + 0.5 - uVp.x) / uVp.z) * 2.0 - 1.0;\n"
             "  float y = ((aPos.y + 0.5 - uVp.y) / uVp.w) * 2.0 - 1.0;\n"
             "  gl_Position = vec4(x * w, y * w, (aPos.z * 2.0 - 1.0) * w, w);\n"
             "  vec3 eye = vec3(0.0, 0.0, w); vec3 N = vec3(0.0, 0.0, 1.0);\n";
    } else {
        if (bw >= 0) {
            // the weights: n from the vertex, the last one what they leave; the matrices by
            // the vertex's indices, or the first n + 1
            s += "  float bw[4]; float bsum = 0.0;\n";
            for (int i = 0; i < bw; ++i) s += "  bw[" + std::to_string(i) + "] = aWeight[" + std::to_string(i) + "]; bsum += bw[" + std::to_string(i) + "];\n";
            s += "  bw[" + std::to_string(bw) + "] = 1.0 - bsum;\n";
            if (bix) s += std::string("  vec4 bi = ") + (L.indicesColor ? "aIdx.zyxw * 255.0" : "aIdx") + ";\n";
            s += "  vec4 e4 = vec4(0.0); vec3 bN = vec3(0.0);\n";
            for (int i = 0; i <= bw; ++i) {
                const std::string m = bix ? "uWVb[clamp(int(bi[" + std::to_string(i) + "] + 0.5), 0, " + std::to_string(kBlendMats - 1) + ")]" : "uWVb[" + std::to_string(i) + "]";
                s += "  e4 += bw[" + std::to_string(i) + "] * (" + m + " * vec4(aPos.xyz, 1.0));\n";
                if (L.normal) s += "  bN += bw[" + std::to_string(i) + "] * (mat3(" + m + ") * aNormal);\n";
            }
            s += "  e4.w = 1.0; vec3 eye = e4.xyz;\n";
        } else if (bend) s += "  vec4 e4 = uWV * vec4(tyreBend(aPos.xyz), 1.0); vec3 eye = e4.xyz;\n";
        else if (dmg) s += "  vec4 e4 = uWV * vec4(dmgBend(aPos.xyz), 1.0); vec3 eye = e4.xyz;\n";
        else s += "  vec4 e4 = uWV * vec4(aPos.xyz, 1.0); vec3 eye = e4.xyz;\n";
        s += "  vec4 c = uProj * e4;\n"
             "  c.x += uFix.x * c.w; c.y = -c.y + uFix.y * c.w;\n"
             "  gl_Position = vec4(c.x, c.y, 2.0 * c.z - c.w, c.w);\n";
        if (L.normal && bw >= 0) {
            s += "  vec3 N = bN;\n";   // (the matrices' upper 3x3: no non-uniform scale on a car part)
            if (S.rs[RS_NORMALIZENORMALS]) s += "  N = normalize(N);\n";
        } else if (L.normal) {
            s += "  vec3 N = uNrm * aNormal;\n";
            if (S.rs[RS_NORMALIZENORMALS]) s += "  N = normalize(N);\n";
        } else s += "  vec3 N = vec3(0.0);\n";
    }
    s += "  vEyeZ = abs(eye.z);\n";
    const std::string vd = L.diffuse ? (L.diffuseBgra ? "aDiffuse.zyxw" : "aDiffuse") : "vec4(1.0)";
    const std::string vsp = L.specular ? (L.specularBgra ? "aSpecular.zyxw" : "aSpecular") : "vec4(0.0)";
    if (!lit) {
        s += "  vDiffuse = " + vd + ";\n  vSpecular = " + vsp + ";\n";
    } else {
        const bool cv = S.rs[RS_COLORVERTEX] != 0;
        auto src = [&](uint32_t sel, const char* matv) -> std::string {
            if (cv && sel == 1 && L.diffuse) return L.diffuseBgra ? "aDiffuse.zyxw" : "aDiffuse";
            if (cv && sel == 2 && L.specular) return L.specularBgra ? "aSpecular.zyxw" : "aSpecular";
            return matv;
        };
        s += "  vec4 Cd = " + src(S.rs[RS_DIFFUSEMATERIALSOURCE], "uMatD") + ";\n";
        s += "  vec4 Cs = " + src(S.rs[RS_SPECULARMATERIALSOURCE], "uMatS") + ";\n";
        s += "  vec4 Ca = " + src(S.rs[RS_AMBIENTMATERIALSOURCE], "uMatA") + ";\n";
        s += "  vec4 Ce = " + src(S.rs[RS_EMISSIVEMATERIALSOURCE], "uMatE") + ";\n";
        s += "  vec3 amb = vec3(0.0), dif = vec3(0.0), spe = vec3(0.0);\n";
        s += S.rs[RS_LOCALVIEWER] ? "  vec3 V = normalize(-eye);\n" : "  vec3 V = vec3(0.0, 0.0, -1.0);\n";
        // every light in one loop; its type is a uniform (0 = off), so the
        // engine switching lights on and off does not make new programs
        s += "  for (int i = 0; i < 8; ++i) {\n"
             "    int t = int(uLAtt2[i].x); if (t == 0) continue;\n"
             "    vec3 L; float att = 1.0;\n"
             "    if (t == 3) L = -uLDir[i].xyz;\n"
             "    else {\n"
             "      vec3 Lv = uLP[i].xyz - eye; float d = length(Lv); L = Lv / max(d, 1e-20);\n"
             "      if (d > uLAtt[i].w) continue;\n"
             "      att = 1.0 / max(uLAtt[i].x + uLAtt[i].y * d + uLAtt[i].z * d * d, 1e-20);\n"
             "      if (t == 2) {\n"
             "        float rho = dot(-L, uLDir[i].xyz);\n"
             "        att *= rho > uLSpot[i].x ? 1.0 : (rho <= uLSpot[i].y ? 0.0 : pow(max((rho - uLSpot[i].y) / max(uLSpot[i].x - uLSpot[i].y, 1e-20), 0.0), uLSpot[i].z));\n"
             "      }\n"
             "    }\n"
             "    float nl = max(dot(N, L), 0.0);\n"
             "    amb += att * uLA[i].rgb;\n"
             "    dif += att * nl * uLD[i].rgb;\n";
        if (S.rs[RS_SPECULARENABLE])
            s += "    if (nl > 0.0) { vec3 H = normalize(L + V); float nh = max(dot(N, H), 0.0); spe += att * (uMatP > 0.0 ? pow(nh, uMatP) : 1.0) * uLS[i].rgb; }\n";
        s += "  }\n";
        s += "  vDiffuse = vec4(clamp(Ce.rgb + Ca.rgb * (uAmb.rgb + amb) + Cd.rgb * dif, 0.0, 1.0), clamp(Cd.a, 0.0, 1.0));\n"
             "  vSpecular = vec4(clamp(Cs.rgb * spe, 0.0, 1.0), " + std::string(L.specular ? "aSpecular.w" : "0.0") + ");\n";
    }
    // fog factor (vertex fog, or the specular alpha when no fog mode is set)
    s += "  vFog = 1.0;\n";
    if (S.rs[RS_FOGENABLE] && S.rs[RS_FOGTABLEMODE] == 0) {
        const uint32_t fm = S.rs[RS_FOGVERTEXMODE];
        const std::string d = S.rs[RS_RANGEFOGENABLE] && !L.rhw ? "length(eye)" : "abs(eye.z)";
        if (fm == 3) s += "  vFog = clamp((uFogP.y - " + d + ") / max(uFogP.y - uFogP.x, 1e-20), 0.0, 1.0);\n";
        else if (fm == 1) s += "  vFog = clamp(exp(-" + d + " * uFogP.z), 0.0, 1.0);\n";
        else if (fm == 2) s += "  { float t = " + d + " * uFogP.z; vFog = clamp(exp(-t * t), 0.0, 1.0); }\n";
        else s += std::string("  vFog = ") + (L.specular ? "aSpecular.w" : "1.0") + ";\n";
    }
    // texture coordinates
    for (int i = 0; i < nst; ++i) {
        const uint32_t tci = S.tss[i][TSS_TEXCOORDINDEX], idx = tci & 0xffff, gen = tci >> 16;
        const uint32_t ttf = S.tss[i][TSS_TEXTURETRANSFORMFLAGS], cnt = ttf & 0xff;
        const std::string I = std::to_string(i);
        std::string in;   // the input, padded the way the runtime pads it for a transform
        int n = 0;
        if (gen == 0) {
            if ((int)idx < L.ntex) { n = L.texSize[idx]; in = "aTex" + std::to_string(idx); }
            else { n = 2; in = "vec4(0.0)"; }
        } else if (gen == 1) { n = 3; in = "vec4(N, 0.0)"; }
        else if (gen == 2) { n = 3; in = "vec4(eye, 0.0)"; }
        else if (gen == 3) { n = 3; in = "vec4(reflect(normalize(eye), N), 0.0)"; }
        else { n = 2; in = "vec4(0.0)"; }
        std::string v;
        if (n == 1) v = "vec4(" + in + ".x, 1.0, 0.0, 0.0)";
        else if (n == 2) v = "vec4(" + in + ".xy, 1.0, 0.0)";
        else if (n == 3) v = "vec4(" + in + ".xyz, 1.0)";
        else v = in;
        if (cnt) s += "  vTc" + I + " = uTexM[" + I + "] * " + v + ";\n";
        else s += "  vTc" + I + " = " + v + ";\n";
    }
    s += "}\n";
    return s;
}

std::string argExpr(uint32_t a, bool alpha, int stage, const char* texv) {
    std::string v;
    switch (a & 0xf) {
    case 0: v = "vDiffuse"; break;
    case 1: v = stage == 0 ? "vDiffuse" : "cur"; break;
    case 2: v = texv; break;
    case 3: v = "uTF"; break;
    case 4: v = "vSpecular"; break;
    case 5: v = "tmp"; break;
    case 6: v = "uConst[" + std::to_string(stage) + "]"; break;
    default: v = "vec4(1.0)"; break;
    }
    if (a & 0x20) v = "vec4(" + v + ".a)";            // ALPHAREPLICATE
    if (a & 0x10) v = "(vec4(1.0) - " + v + ")";      // COMPLEMENT
    return alpha ? "(" + v + ").a" : "(" + v + ").rgb";
}

std::string opExpr(uint32_t op, const std::string& a1, const std::string& a2, const std::string& a0, bool alpha, int stage, const char* texv) {
    auto al = [&](const std::string& v) { return "(" + v + ").a"; };
    switch (op) {
    case 2: return a1;
    case 3: return a2;
    case 4: return a1 + " * " + a2;
    case 5: return "2.0 * " + a1 + " * " + a2;
    case 6: return "4.0 * " + a1 + " * " + a2;
    case 7: return a1 + " + " + a2;
    case 8: return a1 + " + " + a2 + " - 0.5";
    case 9: return "2.0 * (" + a1 + " + " + a2 + " - 0.5)";
    case 10: return a1 + " - " + a2;
    case 11: return a1 + " + " + a2 + " - " + a1 + " * " + a2;
    case 12: return "mix(" + a2 + ", " + a1 + ", " + al("vDiffuse") + ")";
    case 13: return "mix(" + a2 + ", " + a1 + ", " + al(texv) + ")";
    case 14: return "mix(" + a2 + ", " + a1 + ", uTF.a)";
    case 15: return a1 + " + " + a2 + " * (1.0 - " + al(texv) + ")";
    case 16: return "mix(" + a2 + ", " + a1 + ", " + al(stage == 0 ? "vDiffuse" : "cur") + ")";
    case 24: return "vec3(clamp(4.0 * dot(" + a1 + " - 0.5, " + a2 + " - 0.5), 0.0, 1.0))";
    case 25: return a0 + " + " + a1 + " * " + a2;
    case 26: return "mix(" + a2 + ", " + a1 + ", " + a0 + ")";
    default: return a1;
    }
}

std::string genFS(const Layout& L, int nst, const bool* stageCube) {
    std::string s = kGlslHead;
    s += "in vec4 vDiffuse; in vec4 vSpecular; in float vFog; in float vEyeZ;\n";
    for (int i = 0; i < nst; ++i) s += "in vec4 vTc" + std::to_string(i) + ";\n";
    s += "uniform vec4 uTF, uFogC, uFogP; uniform float uARef; uniform vec4 uConst[8];\n";
    for (int i = 0; i < nst; ++i) s += std::string("uniform ") + (stageCube[i] ? "samplerCube" : "sampler2D") + " uS" + std::to_string(i) + ";\n";
    const bool dmg = dmgBend(L);
    if (dmg) s += "in float vScr; in vec3 vObj;\nuniform vec4 uDmgN; uniform vec4 uDmgClip; uniform vec4 uDmgGlow;\n";
    s += "out vec4 oColor;\nvoid main() {\n  vec4 cur = vDiffuse; vec4 tmp = vec4(0.0);\n";
    // a part split in two (src/impact_damage.h): only its half, with a torn edge
    if (dmg) s += "  if (uDmgN.z > 0.5) { float jk = 2.7 / max(uDmgN.w, 1e-5); float je = uDmgN.w * (0.6 * sin(vObj.y * jk) + 0.4 * sin(vObj.z * jk * 1.7 + vObj.y * jk * 0.5));\n"
                  "    if (dot(uDmgClip.xyz, vObj) + uDmgClip.w + je < 0.0) discard; }\n";
    for (int i = 0; i < nst; ++i) {
        const uint32_t* t = S.tss[i];
        const std::string I = std::to_string(i);
        const std::string tv = "t" + I;
        const uint32_t ttf = t[TSS_TEXTURETRANSFORMFLAGS], cnt = ttf & 0xff;
        const bool proj = (ttf & 0x100) != 0;
        std::string tc = "vTc" + I;
        if (stageCube[i]) s += "  vec4 " + tv + " = texture(uS" + I + ", " + tc + ".xyz);\n";
        else if (proj) {
            const char* last = cnt == 3 ? "z" : cnt == 4 ? "w" : "y";
            s += "  vec4 " + tv + " = texture(uS" + I + ", " + tc + ".xy / " + tc + "." + last + ");\n";
        } else s += "  vec4 " + tv + " = texture(uS" + I + ", " + tc + ".xy);\n";
        const uint32_t cop = t[TSS_COLOROP];
        uint32_t aop = t[TSS_ALPHAOP];
        const std::string dst = (t[TSS_RESULTARG] & 0xf) == 5 ? "tmp" : "cur";
        const std::string c1 = argExpr(t[TSS_COLORARG1], false, i, tv.c_str()), c2 = argExpr(t[TSS_COLORARG2], false, i, tv.c_str()), c0 = argExpr(t[TSS_COLORARG0], false, i, tv.c_str());
        const std::string a1 = argExpr(t[TSS_ALPHAARG1], true, i, tv.c_str()), a2 = argExpr(t[TSS_ALPHAARG2], true, i, tv.c_str()), a0 = argExpr(t[TSS_ALPHAARG0], true, i, tv.c_str());
        std::string rgb, al;
        if (cop == 18) rgb = c1 + " + " + argExpr(t[TSS_COLORARG1] | 0x20, false, i, tv.c_str()) + " * " + c2;          // MODULATEALPHA_ADDCOLOR
        else if (cop == 19) rgb = c1 + " * " + c2;                                                                      // MODULATECOLOR_ADDALPHA
        else if (cop == 20) rgb = "(1.0 - " + argExpr(t[TSS_COLORARG1], true, i, tv.c_str()) + ") * " + c2 + " + " + c1;  // MODULATEINVALPHA_ADDCOLOR
        else if (cop == 21) rgb = "(vec3(1.0) - " + c1 + ") * " + c2;                                                   // MODULATEINVCOLOR_ADDALPHA
        else rgb = opExpr(cop, c1, c2, c0, false, i, tv.c_str());
        if (cop == 19 || cop == 21) rgb += " + vec3(" + argExpr(t[TSS_COLORARG1], true, i, tv.c_str()) + ")";
        if (cop == 22 || cop == 23 || cop == 17) warnOnce("texture op " + std::to_string(cop) + " (bump/premodulate) treated as select arg1");
        if (aop == TOP_DISABLE) al = "(" + std::string(i == 0 ? "vDiffuse" : "cur") + ").a";
        else if (aop == 24) al = "";   // DOTPRODUCT3 replicates into alpha
        else al = opExpr(aop >= 18 && aop <= 21 ? 2 : aop, a1, a2, a0, true, i, tv.c_str());
        if (cop == 24) s += "  " + dst + " = vec4(" + rgb + ", (" + rgb + ").r);\n";
        else s += "  " + dst + " = clamp(vec4(" + rgb + ", " + (al.empty() ? "1.0" : al) + "), 0.0, 1.0);\n";
        if (cop == 24 && aop != TOP_DISABLE && aop != 24) s += "  " + dst + ".a = clamp(" + al + ", 0.0, 1.0);\n";
    }
    if (S.rs[RS_SPECULARENABLE]) s += "  cur.rgb = clamp(cur.rgb + vSpecular.rgb, 0.0, 1.0);\n";
    if (S.rs[RS_FOGENABLE]) {
        const uint32_t tm = S.rs[RS_FOGTABLEMODE];
        if (tm == 3) s += "  float f = clamp((uFogP.y - vEyeZ) / max(uFogP.y - uFogP.x, 1e-20), 0.0, 1.0);\n";
        else if (tm == 1) s += "  float f = clamp(exp(-vEyeZ * uFogP.z), 0.0, 1.0);\n";
        else if (tm == 2) s += "  float f = clamp(exp(-(vEyeZ * uFogP.z) * (vEyeZ * uFogP.z)), 0.0, 1.0);\n";
        else s += "  float f = vFog;\n";
        s += "  cur.rgb = mix(uFogC.rgb, cur.rgb, f);\n";
    }
    if (S.rs[RS_ALPHATESTENABLE]) {
        static const char* cmp[] = {"", "false", "<", "==", "<=", ">", "!=", ">=", "true"};
        const uint32_t f = S.rs[RS_ALPHAFUNC];
        if (f == 1) s += "  discard;\n";
        else if (f >= 2 && f <= 7) s += std::string("  if (!(floor(cur.a * 255.0 + 0.5) ") + cmp[f] + " uARef)) discard;\n";
    }
    if (dmg) s += "  float sn = fract(sin(dot(floor(vObj * vec3(12.0, 3.0, 12.0)), vec3(12.9898, 78.233, 45.164))) * 43758.5453);\n"
                  "  cur.rgb = mix(cur.rgb, vec3(0.62, 0.62, 0.6) * (0.75 + 0.25 * sn), clamp(vScr * step(0.55, sn) * 0.9, 0.0, 0.85));\n";
    if (dmg) s += "  cur.rgb += uDmgGlow.rgb;\n";
    s += "  oColor = cur;\n}\n";
    (void)L;
    return s;
}

GLuint compile(GLenum type, const std::string& src) {
    GLuint sh = glCreateShader(type);
    const char* p = src.c_str();
    glShaderSource(sh, 1, &p, nullptr);
    glCompileShader(sh);
    GLint ok = 0; glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096]; glGetShaderInfoLog(sh, sizeof log, nullptr, log);
        std::fprintf(stderr, "[d3d9gl] shader compile failed:\n%s\n%s\n", log, src.c_str());
    }
    return sh;
}

// Compiled programs kept between runs (SLRR_SHADER_CACHE=folder; GLES: glProgramBinary). A phone's
// shader compiler takes tens of milliseconds a program, and the game asks for new ones whenever
// something new comes into view (every camera cut of the demo); a stored binary loads in about one.
// Keyed by the two sources and the driver; a binary the driver no longer takes is compiled again.
const char* shaderCacheDir() { static const char* d = std::getenv("SLRR_SHADER_CACHE"); return d && *d ? d : nullptr; }
uint64_t fnv64(const std::string& a, uint64_t h = 1469598103934665603ull) { for (unsigned char c : a) { h ^= c; h *= 1099511628211ull; } return h; }
std::string cachePath(uint64_t h) {
    char b[32]; std::snprintf(b, sizeof b, "/%016llx.bin", (unsigned long long)h);
    return std::string(shaderCacheDir()) + b;
}
bool loadProgramBinary(GLuint id, uint64_t h) {
#if !defined(SLRR_GL_DESKTOP)
    FILE* f = std::fopen(cachePath(h).c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> d;
    uint32_t fmt = 0;
    bool ok = std::fread(&fmt, 4, 1, f) == 1;
    if (ok) { std::fseek(f, 0, SEEK_END); const long n = std::ftell(f) - 4; if (n > 0) { d.resize((size_t)n); std::fseek(f, 4, SEEK_SET); ok = std::fread(d.data(), 1, d.size(), f) == d.size(); } else ok = false; }
    std::fclose(f);
    if (!ok) return false;
    glProgramBinary(id, fmt, d.data(), (GLsizei)d.size());
    GLint linked = 0; glGetProgramiv(id, GL_LINK_STATUS, &linked);
    if (!linked) gStats.programsRejected++;   // (the driver would not take it back: compiled again, and stored anew)
    return linked != 0;
#else
    (void)id; (void)h; return false;
#endif
}
void saveProgramBinary(GLuint id, uint64_t h) {
#if !defined(SLRR_GL_DESKTOP)
    GLint n = 0; glGetProgramiv(id, GL_PROGRAM_BINARY_LENGTH, &n);
    if (n <= 0) return;
    std::vector<uint8_t> d((size_t)n);
    GLenum fmt = 0; GLsizei got = 0;
    glGetProgramBinary(id, n, &got, &fmt, d.data());
    if (got <= 0) return;
    const std::string path = cachePath(h), tmp = path + ".tmp";
    if (FILE* f = std::fopen(tmp.c_str(), "wb")) {
        const uint32_t f32 = fmt;
        const bool ok = std::fwrite(&f32, 4, 1, f) == 1 && std::fwrite(d.data(), 1, (size_t)got, f) == (size_t)got;
        std::fclose(f);
        if (ok) std::rename(tmp.c_str(), path.c_str()); else std::remove(tmp.c_str());
    }
#else
    (void)id; (void)h;
#endif
}

Prog& program(const Layout& L, int nst, const bool* stageCube) {
    static std::string k;   // (reused: no allocation per draw)
    key(k, L, nst, stageCube);
    const std::vector<uint32_t>* vsh = nullptr;
    if (S.vs) {
        auto vi = gVShaders.find(S.vs);
        if (vi != gVShaders.end()) {
            vsh = &vi->second;
            k += "VS"; k.append((const char*)&S.vs, 4);
            for (const Attr& a : L.attrs) { k += (char)a.loc; k += (char)a.bgra; }
        }
    }
    auto it = gProgs.find(k);
    if (it != gProgs.end()) return it->second;
    Prog& p = gProgs[k];
    if (std::getenv("D3D9GL_KEYS")) { std::fprintf(stderr, "[d3d9gl] program %zu key", gProgs.size()); for (size_t i = 0; i < k.size(); i += 4) { uint32_t v; std::memcpy(&v, k.data() + i, 4); std::fprintf(stderr, " %x", v); } std::fprintf(stderr, "\n"); }
    const auto tc0 = std::chrono::steady_clock::now();
    const std::string vsrc = vsh ? genVSShader(*vsh, L, nst) : genVS(L, nst), fsrc = genFS(L, nst, stageCube);
    p.shader = vsh != nullptr;
    p.id = glCreateProgram();
    static const std::string driver = [] { const char* r = (const char*)glGetString(GL_RENDERER); const char* v = (const char*)glGetString(GL_VERSION); return std::string(r ? r : "") + "|" + (v ? v : ""); }();
    const uint64_t h = fnv64(fsrc, fnv64(vsrc, fnv64(driver)));
    if (shaderCacheDir() && loadProgramBinary(p.id, h)) {
        gStats.programsCached++;
    } else {
        const GLuint vs = compile(GL_VERTEX_SHADER, vsrc), fs = compile(GL_FRAGMENT_SHADER, fsrc);
        glAttachShader(p.id, vs); glAttachShader(p.id, fs);
#if !defined(SLRR_GL_DESKTOP)
        if (shaderCacheDir()) glProgramParameteri(p.id, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
#endif
        glLinkProgram(p.id);
        GLint ok = 0; glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
        if (!ok) { char log[4096]; glGetProgramInfoLog(p.id, sizeof log, nullptr, log); std::fprintf(stderr, "[d3d9gl] link failed: %s\n", log); }
        glDeleteShader(vs); glDeleteShader(fs);
        if (ok && shaderCacheDir()) saveProgramBinary(p.id, h);
        gStats.programsCompiled++;
    }
    gStats.programMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tc0).count();
    auto U = [&](const char* n) { return glGetUniformLocation(p.id, n); };
    p.uWVb = U("uWVb"); p.uWV = U("uWV"); p.uProj = U("uProj"); p.uNrm = U("uNrm"); p.uVp = U("uVp"); p.uFix = U("uFix");
    p.uMatD = U("uMatD"); p.uMatA = U("uMatA"); p.uMatS = U("uMatS"); p.uMatE = U("uMatE"); p.uMatP = U("uMatP"); p.uAmb = U("uAmb");
    p.uLD = U("uLD"); p.uLS = U("uLS"); p.uLA = U("uLA"); p.uLP = U("uLP"); p.uLDir = U("uLDir"); p.uLAtt = U("uLAtt"); p.uLSpot = U("uLSpot"); p.uLType = U("uLAtt2");
    p.uTexM = U("uTexM"); p.uTF = U("uTF"); p.uFogC = U("uFogC"); p.uFogP = U("uFogP"); p.uARef = U("uARef"); p.uConst = U("uConst"); p.uC = U("uC");
    p.uTy0 = U("uTy0"); p.uTyDown = U("uTyDown"); p.uTyBins = U("uTyBins");
    p.uDmgGlow = U("uDmgGlow");
    p.uSbLo = U("uSbLo"); p.uSbHi = U("uSbHi"); p.uSbM = U("uSbM"); p.uSbI = U("uSbI"); p.uSbD = U("uSbD");
    p.uDmgN = U("uDmgN"); p.uDmgClip = U("uDmgClip"); p.uDmgA = U("uDmgA"); p.uDmgB = U("uDmgB"); p.uScrA = U("uScrA"); p.uScrB = U("uScrB");
    glUseProgram(p.id); gC.prog = p.id;
    for (int i = 0; i < 8; ++i) { const std::string n = "uS" + std::to_string(i); p.uSamp[i] = U(n.c_str()); if (p.uSamp[i] >= 0) glUniform1i(p.uSamp[i], i); }
    gStats.programs++;
    return p;
}

// ---------------------------------------------------------------- GL state from D3D state
GLenum blendOf(uint32_t b) {
    switch (b) {
    case 1: return GL_ZERO; case 2: return GL_ONE; case 3: return GL_SRC_COLOR; case 4: return GL_ONE_MINUS_SRC_COLOR;
    case 5: return GL_SRC_ALPHA; case 6: return GL_ONE_MINUS_SRC_ALPHA; case 7: return GL_DST_ALPHA; case 8: return GL_ONE_MINUS_DST_ALPHA;
    case 9: return GL_DST_COLOR; case 10: return GL_ONE_MINUS_DST_COLOR; case 11: return GL_SRC_ALPHA_SATURATE;
    case 14: return GL_CONSTANT_COLOR; case 15: return GL_ONE_MINUS_CONSTANT_COLOR;
    default: return GL_ONE;
    }
}
GLenum cmpOf(uint32_t c) {
    switch (c) { case 1: return GL_NEVER; case 2: return GL_LESS; case 3: return GL_EQUAL; case 4: return GL_LEQUAL; case 5: return GL_GREATER; case 6: return GL_NOTEQUAL; case 7: return GL_GEQUAL; default: return GL_ALWAYS; }
}
GLenum stencilOpOf(uint32_t o) {
    switch (o) { case 2: return GL_ZERO; case 3: return GL_REPLACE; case 4: return GL_INCR; case 5: return GL_DECR; case 6: return GL_INVERT; case 7: return GL_INCR_WRAP; case 8: return GL_DECR_WRAP; default: return GL_KEEP; }
}
GLenum blendOpOf(uint32_t o) {
    switch (o) { case 2: return GL_FUNC_SUBTRACT; case 3: return GL_FUNC_REVERSE_SUBTRACT; case 4: return GL_MIN; case 5: return GL_MAX; default: return GL_FUNC_ADD; }
}

void applyRaster(bool rhw) {
    const uint32_t* rs = S.rs;
    // blending
    {
        const uint64_t k = rs[RS_ALPHABLENDENABLE] ? (1ull << 63) | (uint64_t)rs[RS_SRCBLEND] | (uint64_t)rs[RS_DESTBLEND] << 5 | (uint64_t)rs[RS_SRCBLENDALPHA] << 10
                         | (uint64_t)rs[RS_DESTBLENDALPHA] << 15 | (uint64_t)rs[RS_BLENDOPALPHA] << 20 | (uint64_t)rs[RS_SEPARATEALPHABLENDENABLE] << 23
                         | (uint64_t)rs[RS_BLENDOP] << 24 | (uint64_t)rs[RS_BLENDFACTOR] << 27 : 0;
        if (k != gC.blendKey) {
            const bool was = gC.blendKey != ~0ull && (gC.blendKey >> 63);
            if (rs[RS_ALPHABLENDENABLE]) {
                if (!was) glEnable(GL_BLEND);
                uint32_t sb = rs[RS_SRCBLEND], db = rs[RS_DESTBLEND];
                if (sb == 12) { sb = 5; db = 6; } else if (sb == 13) { sb = 6; db = 5; }
                uint32_t sba = rs[RS_SRCBLENDALPHA], dba = rs[RS_DESTBLENDALPHA], opa = rs[RS_BLENDOPALPHA];
                if (!rs[RS_SEPARATEALPHABLENDENABLE]) { sba = sb; dba = db; opa = rs[RS_BLENDOP]; }
                glBlendFuncSeparate(blendOf(sb), blendOf(db), blendOf(sba), blendOf(dba));
                glBlendEquationSeparate(blendOpOf(rs[RS_BLENDOP]), blendOpOf(opa));
                float bf[4]; argb(rs[RS_BLENDFACTOR], bf); glBlendColor(bf[0], bf[1], bf[2], bf[3]);
            } else glDisable(GL_BLEND);
            gC.blendKey = k;
        }
    }
    // depth
    {
        const uint64_t k = (uint64_t)(rs[RS_ZENABLE] != 0) | (uint64_t)rs[RS_ZFUNC] << 1 | (uint64_t)(rs[RS_ZWRITEENABLE] && rs[RS_ZENABLE]) << 8;
        if (k != gC.depthKey) {
            if (rs[RS_ZENABLE]) { glEnable(GL_DEPTH_TEST); glDepthFunc(cmpOf(rs[RS_ZFUNC])); }
            else glDisable(GL_DEPTH_TEST);
            glDepthMask(rs[RS_ZWRITEENABLE] && rs[RS_ZENABLE] ? GL_TRUE : GL_FALSE);
            gC.depthKey = k;
        }
    }
    {
        const uint64_t k = (uint64_t)rs[RS_DEPTHBIAS] | (uint64_t)rs[RS_SLOPESCALEDEPTHBIAS] << 32;
        if (k != gC.offsetKey) {
            const float bias = f32(rs[RS_DEPTHBIAS]), slope = f32(rs[RS_SLOPESCALEDEPTHBIAS]);
            if (bias != 0 || slope != 0) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(slope, bias * 16777215.f); }
            else glDisable(GL_POLYGON_OFFSET_FILL);
            gC.offsetKey = k;
        }
    }
    // culling (see the top of the file)
    if ((uint64_t)rs[RS_CULLMODE] != gC.cullKey) {
        if (rs[RS_CULLMODE] == 1) glDisable(GL_CULL_FACE);
        else { glEnable(GL_CULL_FACE); glFrontFace(GL_CCW); glCullFace(rs[RS_CULLMODE] == 3 ? GL_BACK : GL_FRONT); }
        gC.cullKey = rs[RS_CULLMODE];
    }
    // stencil
    {
        uint64_t k = 0;
        if (rs[RS_STENCILENABLE]) {
            k = 1ull << 63 | (uint64_t)rs[RS_STENCILFUNC] | (uint64_t)rs[RS_STENCILFAIL] << 4 | (uint64_t)rs[RS_STENCILZFAIL] << 8 | (uint64_t)rs[RS_STENCILPASS] << 12
              | (uint64_t)(rs[RS_TWOSIDEDSTENCILMODE] != 0) << 16 | (uint64_t)rs[RS_CCW_STENCILFUNC] << 17 | (uint64_t)rs[RS_CCW_STENCILFAIL] << 21
              | (uint64_t)rs[RS_CCW_STENCILZFAIL] << 25 | (uint64_t)rs[RS_CCW_STENCILPASS] << 29 | (uint64_t)(rs[RS_STENCILREF] & 0xff) << 33
              | (uint64_t)(rs[RS_STENCILMASK] & 0xff) << 41 | (uint64_t)(rs[RS_STENCILWRITEMASK] & 0xff) << 49;
            if ((rs[RS_STENCILMASK] | rs[RS_STENCILWRITEMASK] | rs[RS_STENCILREF]) > 0xff) k = ~0ull - 1;   // (wide masks: always set)
        }
        if (k != gC.stencilKey || k == ~0ull - 1) {
            if (rs[RS_STENCILENABLE]) {
                glEnable(GL_STENCIL_TEST);
                glStencilFuncSeparate(GL_FRONT_AND_BACK, cmpOf(rs[RS_STENCILFUNC]), (GLint)rs[RS_STENCILREF], rs[RS_STENCILMASK]);
                glStencilOpSeparate(GL_FRONT_AND_BACK, stencilOpOf(rs[RS_STENCILFAIL]), stencilOpOf(rs[RS_STENCILZFAIL]), stencilOpOf(rs[RS_STENCILPASS]));
                if (rs[RS_TWOSIDEDSTENCILMODE]) {
                    // D3D's "CCW" faces are GL's back faces (see the top)
                    glStencilFuncSeparate(GL_BACK, cmpOf(rs[RS_CCW_STENCILFUNC]), (GLint)rs[RS_STENCILREF], rs[RS_STENCILMASK]);
                    glStencilOpSeparate(GL_BACK, stencilOpOf(rs[RS_CCW_STENCILFAIL]), stencilOpOf(rs[RS_CCW_STENCILZFAIL]), stencilOpOf(rs[RS_CCW_STENCILPASS]));
                }
                glStencilMask(rs[RS_STENCILWRITEMASK]);
            } else { glDisable(GL_STENCIL_TEST); }
            gC.stencilKey = k;
        }
    }
    const uint32_t cw = rs[RS_COLORWRITEENABLE];
    const int cm = (cw & 7) | ((gKeepsAlpha && (cw & 8)) ? 8 : 0);
    if (cm != gC.colorMask) { glColorMask(cm & 1, (cm >> 1) & 1, (cm >> 2) & 1, (cm >> 3) & 1); gC.colorMask = cm; }
    // viewport, depth range, scissor
    {
        const GLint v[4] = {(GLint)S.vp.x, (GLint)S.vp.y, (GLsizei)S.vp.w, (GLsizei)S.vp.h};
        if (std::memcmp(v, gC.vp, sizeof v)) { glViewport(v[0], v[1], v[2], v[3]); std::memcpy(gC.vp, v, sizeof v); }
        const float d0 = rhw ? 0.f : S.vp.minz, d1 = rhw ? 1.f : S.vp.maxz;
        if (d0 != gC.dr[0] || d1 != gC.dr[1]) { glDepthRangef(d0, d1); gC.dr[0] = d0; gC.dr[1] = d1; }
    }
    if (rs[RS_SCISSORTESTENABLE]) {
        if (gC.scissorOn != 1) { glEnable(GL_SCISSOR_TEST); gC.scissorOn = 1; }
        const GLint sc[4] = {(GLint)S.scissor[0], (GLint)S.scissor[1], (GLsizei)(S.scissor[2] - S.scissor[0]), (GLsizei)(S.scissor[3] - S.scissor[1])};
        if (std::memcmp(sc, gC.sc, sizeof sc)) { glScissor(sc[0], sc[1], sc[2], sc[3]); std::memcpy(gC.sc, sc, sizeof sc); }
    } else if (gC.scissorOn != 0) { glDisable(GL_SCISSOR_TEST); gC.scissorOn = 0; }
}

void setUniforms(Prog& p, const Layout& L) {
    if (p.uC >= 0) u4fv(p, p.uC, 256, &S.vsConst[0][0]);
    const Mat wv = mul(S.world, S.view);
    uMat4(p, p.uWV, 1, wv.m);
    if (p.uWVb >= 0) {
        float b[16 * kBlendMats];
        std::memcpy(b, wv.m, 64);
        for (int i = 1; i < kBlendMats; ++i) { const Mat t = mul(S.worldN[i], S.view); std::memcpy(b + 16 * i, t.m, 64); }
        uMat4(p, p.uWVb, kBlendMats, b);
        static int logged = std::getenv("D3D9GL_BLENDLOG") ? 0 : 1000;
        static std::set<std::vector<int>> seenPairs;   // each distinct pair of translations once
        const std::vector<int> pk{(int)(S.world.m[12] * 100), (int)(S.world.m[13] * 100), (int)(S.world.m[14] * 100),
                                  (int)(S.worldN[1].m[12] * 100), (int)(S.worldN[1].m[13] * 100), (int)(S.worldN[1].m[14] * 100)};
        if (logged < 400 && seenPairs.insert(pk).second) {
            ++logged;
            std::fprintf(stderr, "[blend] vb %u ix %u w0 (%.3f %.3f %.3f) w1 (%.3f %.3f %.3f) w2 (%.3f %.3f %.3f) vs %x fvf %x decl %x\n", S.rs[151], S.rs[167],
                         S.world.m[12], S.world.m[13], S.world.m[14], S.worldN[1].m[12], S.worldN[1].m[13], S.worldN[1].m[14],
                         S.worldN[2].m[12], S.worldN[2].m[13], S.worldN[2].m[14], S.vs, S.fvf, S.decl);
        }
    }
    uMat4(p, p.uProj, 1, S.proj.m);
    float n3[9]; inv3(wv, n3);
    if (uniformChanged(p, p.uNrm, n3, 9)) glUniformMatrix3fv(p.uNrm, 1, GL_TRUE, n3);   // GLSL matrix = (WV3)^-1: n_eye = (WV3)^-1 * n ... as columns, see top
    { const float vp[4] = {(float)S.vp.x, (float)S.vp.y, (float)S.vp.w, (float)S.vp.h}; u4fv(p, p.uVp, 1, vp); }
    { const float fx[4] = {1.f / (float)S.vp.w, 1.f / (float)S.vp.h, 0, 0}; u4fv(p, p.uFix, 1, fx); }
    if (p.uMatD >= 0) {
        u4fv(p, p.uMatD, 1, S.mat.diffuse); u4fv(p, p.uMatA, 1, S.mat.ambient);
        u4fv(p, p.uMatS, 1, S.mat.specular); u4fv(p, p.uMatE, 1, S.mat.emissive); u1f(p, p.uMatP, S.mat.power);
        float a[4]; argb(S.rs[RS_AMBIENT], a); u4fv(p, p.uAmb, 1, a);
        float ld[32], ls[32], la[32], lp[32], ldir[32], latt[32], lspot[32], lt[32] = {0};
        for (int i = 0; i < 8; ++i) {
            const Light& l = S.lights[i];
            std::memcpy(ld + 4 * i, l.diffuse, 16); std::memcpy(ls + 4 * i, l.specular, 16); std::memcpy(la + 4 * i, l.ambient, 16);
            float e[3]; xformPoint(S.view, l.pos, e); lp[4 * i] = e[0]; lp[4 * i + 1] = e[1]; lp[4 * i + 2] = e[2]; lp[4 * i + 3] = 1;
            xformDir(S.view, l.dir, e);
            const float len = std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            for (int k = 0; k < 3; ++k) ldir[4 * i + k] = len > 0 ? e[k] / len : 0;
            ldir[4 * i + 3] = 0;
            latt[4 * i] = l.att0; latt[4 * i + 1] = l.att1; latt[4 * i + 2] = l.att2; latt[4 * i + 3] = l.range;
            lt[4 * i] = l.on ? (float)l.type : 0.f;
            lspot[4 * i] = std::cos(l.theta * 0.5f); lspot[4 * i + 1] = std::cos(l.phi * 0.5f); lspot[4 * i + 2] = l.falloff; lspot[4 * i + 3] = 0;
        }
        u4fv(p, p.uLD, 8, ld); u4fv(p, p.uLS, 8, ls); u4fv(p, p.uLA, 8, la); u4fv(p, p.uLP, 8, lp);
        u4fv(p, p.uLDir, 8, ldir); u4fv(p, p.uLAtt, 8, latt); u4fv(p, p.uLSpot, 8, lspot); u4fv(p, p.uLType, 8, lt);
    }
    if (p.uTexM >= 0) { float t[128]; for (int i = 0; i < 8; ++i) std::memcpy(t + 16 * i, S.tex[i].m, 64); uMat4(p, p.uTexM, 8, t); }
    float c[4];
    argb(S.rs[RS_TEXTUREFACTOR], c); u4fv(p, p.uTF, 1, c);
    argb(S.rs[RS_FOGCOLOR], c); u4fv(p, p.uFogC, 1, c);
    { const float fp[4] = {f32(S.rs[RS_FOGSTART]), f32(S.rs[RS_FOGEND]), f32(S.rs[RS_FOGDENSITY]), 0}; u4fv(p, p.uFogP, 1, fp); }
    u1f(p, p.uARef, (float)(S.rs[RS_ALPHAREF] & 0xff));
    if (p.uConst >= 0) { float k[32]; for (int i = 0; i < 8; ++i) argb(S.tss[i][TSS_CONSTANT], k + 4 * i); u4fv(p, p.uConst, 8, k); }
    if (p.uTy0 >= 0 && gTyre) {
        const float U = gTyre->units;
        const float t0[4] = {gTyre->r * U, gTyre->delta * U, gTyre->scale, gTyre->rim};
        u4fv(p, p.uTy0, 1, t0);
        // the road (world -y) in the mesh's frame: d = (0,-1,0) * inverse(world 3x3), row vectors
        const float* W = S.world.m;
        const float a00 = W[0], a01 = W[1], a02 = W[2], a10 = W[4], a11 = W[5], a12 = W[6], a20 = W[8], a21 = W[9], a22 = W[10];
        const float det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
        float dn[4] = {0, -1, 0, gTyre->bulge};
        if (std::fabs(det) > 1e-9f) {
            // row 1 of the inverse (adjugate / det), negated
            dn[0] = (a10 * a22 - a12 * a20) / det;
            dn[1] = -(a00 * a22 - a02 * a20) / det;
            dn[2] = (a00 * a12 - a02 * a10) / det;
        }
        u4fv(p, p.uTyDown, 1, dn);
        float b[4 * nodebeam::kVisualBins];
        for (int i = 0; i < nodebeam::kVisualBins; ++i) { b[4 * i] = gTyre->bins[i][0] * U; b[4 * i + 1] = gTyre->bins[i][1] * U; b[4 * i + 2] = 0; b[4 * i + 3] = 0; }
        u4fv(p, p.uTyBins, nodebeam::kVisualBins, b);
    }
    if (p.uDmgN >= 0 && gDmg) {
        const float nn[4] = {gDmg->n, gDmg->ns, gDmg->clipOn, gDmg->jag};
        u4fv(p, p.uDmgN, 1, nn);
        if (p.uDmgClip >= 0) u4fv(p, p.uDmgClip, 1, gDmg->clip);
        if (p.uDmgGlow >= 0) u4fv(p, p.uDmgGlow, 1, gDmg->glow);
        if (p.uSbD >= 0 && gDmg->sb > 0.5f) {
            u4fv(p, p.uSbLo, 1, gDmg->sbLo); u4fv(p, p.uSbHi, 1, gDmg->sbHi);
            u4fv(p, p.uSbM, 3, &gDmg->sbM[0][0]); u4fv(p, p.uSbI, 3, &gDmg->sbI[0][0]);
            u4fv(p, p.uSbD, (int)(sizeof gDmg->sbD / 16), gDmg->sbD);
        }
        u4fv(p, p.uDmgA, impact::kMaxDents, &gDmg->dentA[0][0]);
        u4fv(p, p.uDmgB, impact::kMaxDents, &gDmg->dentB[0][0]);
        u4fv(p, p.uScrA, impact::kMaxScratches, &gDmg->scrA[0][0]);
        u4fv(p, p.uScrB, impact::kMaxScratches, &gDmg->scrB[0][0]);
    }
    (void)L;
}

// One stream's attributes from the buffer bound to GL_ARRAY_BUFFER.
uint32_t gAttribWant = 0;   // the attributes this draw uses (attribsOff starts it, attribsOf adds)
void attribsCommit() {
    // (unknown, after glForget: every one set, enabled or not)
    const uint32_t diff = gC.attribs == 0xffffffffu ? 0xffffu : (gAttribWant ^ gC.attribs);
    if (diff) for (int i = 0; i < 16; ++i) if (diff & (1u << i)) { if (gAttribWant & (1u << i)) glEnableVertexAttribArray(i); else glDisableVertexAttribArray(i); }
    gC.attribs = gAttribWant;
}
void attribsOf(const Layout& L, int stream, uint32_t stride, uintptr_t base) {
    for (const Attr& a : L.attrs) {
        if (a.stream != stream) continue;
        gAttribWant |= 1u << a.loc;
        glVertexAttribPointer(a.loc, a.comps, a.type, a.norm ? GL_TRUE : GL_FALSE, (GLsizei)stride, (const void*)(base + (uintptr_t)a.offset));
    }
}
void attribsOff() { gAttribWant = 0; }
void attribs(const Layout& L, uint32_t stride, uintptr_t base) { attribsOff(); attribsOf(L, 0, stride, base); attribsCommit(); }
// every stream the layout reads, from the engine's vertex buffers
bool streamAttribs(const Layout& L, int32_t baseVertex) {
    attribsOff();
    bool used[16] = {false};
    for (const Attr& a : L.attrs) if (a.stream < 16) used[a.stream] = true;
    for (int s2 = 0; s2 < 16; ++s2) {
        if (!used[s2]) continue;
        const State::Stream& st = S.st[s2];
        if (!st.vb || !bufferFor(st.vb, GL_ARRAY_BUFFER)) return false;
        const uint32_t stride = st.stride ? st.stride : (uint32_t)L.size;
        const int64_t off = (int64_t)st.offset + (int64_t)baseVertex * stride;
        if (off < 0) { warnOnce("negative base vertex"); return false; }
        attribsOf(L, s2, stride, (uintptr_t)off);
    }
    attribsCommit();
    return true;
}

GLenum primMode(uint32_t t) {
    switch (t) { case 1: return GL_POINTS; case 2: return GL_LINES; case 3: return GL_LINE_STRIP; case 5: return GL_TRIANGLE_STRIP; case 6: return GL_TRIANGLE_FAN; default: return GL_TRIANGLES; }
}
uint32_t vertsFor(uint32_t t, uint32_t prims) {
    switch (t) { case 1: return prims; case 2: return prims * 2; case 3: return prims + 1; case 4: return prims * 3; default: return prims + 2; }
}

int gTraceLeft = -1;
const bool gPickOn = std::getenv("D3D9GL_PICK") != nullptr;
void traceDraw(x86::M& m, const char* what, uint32_t type, uint32_t prims, uint32_t data, uint32_t stride, uint32_t firstVertex) {
    if (gTraceLeft < 0) { const char* e = std::getenv("D3D9GL_TRACE"); gTraceLeft = e ? std::atoi(e) : 0; }
    if (gTraceLeft <= 0) return;
    if (const char* o = std::getenv("D3D9GL_TRACE_ONLY")) if (std::strcmp(o, what)) return;
    static const long fromFrame = std::getenv("D3D9GL_TRACE_FRAME") ? std::atol(std::getenv("D3D9GL_TRACE_FRAME")) : 0;
    if ((long)gStats.frames < fromFrame) return;
    static const bool onlyRhw = std::getenv("D3D9GL_TRACE_RHW") != nullptr;
    if (onlyRhw && !layoutOf(S.fvf).rhw) return;
    static const bool onlyNoZ = std::getenv("D3D9GL_TRACE_NOZ") != nullptr;
    if (onlyNoZ && S.rs[RS_ZENABLE]) return;
    static const bool onlyVs = std::getenv("D3D9GL_TRACE_VS") != nullptr;   // only draws through a vertex shader (the humans)
    if (onlyVs && !S.vs) return;
    static const bool onlyRtTex = std::getenv("D3D9GL_TRACE_RTTEX") != nullptr;   // only draws into a texture (the paint mode's)
    if (onlyRtTex) { const uint32_t rt = resolveSurf(S.rt); if (!rt || gSurfKind[rt] == 1) return; }
    static int skip = std::getenv("D3D9GL_TRACE_SKIP") ? std::atoi(std::getenv("D3D9GL_TRACE_SKIP")) : 0;
    if (skip > 0) { --skip; return; }
    gTraceLeft--;
    const Layout L = layoutOf(S.fvf);
    std::fprintf(stderr, "[draw] %s type %u prims %u fvf %x stride %u | z %u zw %u cull %u blend %u (%u,%u) atest %u light %u fog %u | vp %u %u %u %u | tex0 %x op %u/%u args %x %x | stages %d\n",
                 what, type, prims, S.fvf, stride, S.rs[RS_ZENABLE], S.rs[RS_ZWRITEENABLE], S.rs[RS_CULLMODE], S.rs[RS_ALPHABLENDENABLE], S.rs[RS_SRCBLEND], S.rs[RS_DESTBLEND],
                 S.rs[RS_ALPHATESTENABLE], S.rs[RS_LIGHTING], S.rs[RS_FOGENABLE], S.vp.x, S.vp.y, S.vp.w, S.vp.h, S.textures[0], S.tss[0][TSS_COLOROP], S.tss[0][TSS_ALPHAOP],
                 S.tss[0][TSS_COLORARG1], S.tss[0][TSS_COLORARG2], activeStages());
    for (int i = 0; i < activeStages(); ++i)
        std::fprintf(stderr, "    stage %d tex %08x cop %u (%x %x %x) aop %u (%x %x %x) res %u tci %x ttf %x\n", i, S.textures[i], S.tss[i][TSS_COLOROP], S.tss[i][TSS_COLORARG1], S.tss[i][TSS_COLORARG2], S.tss[i][TSS_COLORARG0],
                     S.tss[i][TSS_ALPHAOP], S.tss[i][TSS_ALPHAARG1], S.tss[i][TSS_ALPHAARG2], S.tss[i][TSS_ALPHAARG0], S.tss[i][TSS_RESULTARG], S.tss[i][TSS_TEXCOORDINDEX], S.tss[i][TSS_TEXTURETRANSFORMFLAGS]);
    std::fprintf(stderr, "    mat d %.2f %.2f %.2f %.2f a %.2f %.2f %.2f e %.2f %.2f %.2f | amb %08x tf %08x aref %u afunc %u colvtx %u src %u %u %u %u | lights", S.mat.diffuse[0], S.mat.diffuse[1], S.mat.diffuse[2], S.mat.diffuse[3],
                 S.mat.ambient[0], S.mat.ambient[1], S.mat.ambient[2], S.mat.emissive[0], S.mat.emissive[1], S.mat.emissive[2], S.rs[RS_AMBIENT], S.rs[RS_TEXTUREFACTOR], S.rs[RS_ALPHAREF], S.rs[RS_ALPHAFUNC],
                 S.rs[RS_COLORVERTEX], S.rs[RS_DIFFUSEMATERIALSOURCE], S.rs[RS_SPECULARMATERIALSOURCE], S.rs[RS_AMBIENTMATERIALSOURCE], S.rs[RS_EMISSIVEMATERIALSOURCE]);
    for (int i = 0; i < 8; ++i) if (S.lights[i].on) std::fprintf(stderr, " [%d t%u d %.2f %.2f %.2f a %.2f]", i, S.lights[i].type, S.lights[i].diffuse[0], S.lights[i].diffuse[1], S.lights[i].diffuse[2], S.lights[i].ambient[0]);
    std::fprintf(stderr, "\n");
    if (data) for (uint32_t v = 0; v < 3; ++v) {
        const uint32_t b = data + (firstVertex + v) * stride;
        std::fprintf(stderr, "    v%u pos %g %g %g %g", v, f32(m.r32(b)), f32(m.r32(b + 4)), f32(m.r32(b + 8)), L.rhw ? f32(m.r32(b + 12)) : 1.f);
        if (L.diffuse) std::fprintf(stderr, " col %08x", m.r32(b + (uint32_t)L.offDiffuse));
        if (L.specular) std::fprintf(stderr, " spec %08x", m.r32(b + (uint32_t)L.offSpecular));
        if (L.ntex) std::fprintf(stderr, " uv %g %g", f32(m.r32(b + (uint32_t)L.offTex[0])), f32(m.r32(b + (uint32_t)L.offTex[0] + 4)));
        std::fprintf(stderr, "\n");
    }
    if (const char* dd = std::getenv("D3D9GL_TRACE_DUMPTEX")) if (S.textures[0]) {
        // the stage 0 texture's top level as a PNG, with its format in the name
        static std::set<uint32_t> done;
        x86::ComInfo* ci = x86::comInfo(S.textures[0]);
        uint32_t pitch = 0;
        const uint8_t* src = ci ? x86::comLevelHost(S.textures[0], 0, &pitch) : nullptr;
        if (src && done.insert(S.textures[0]).second) {
            std::vector<uint8_t> rgba;
            toRgba(ci->format, src, ci->width, ci->height, pitch, rgba);
            Image im; im.width = ci->width; im.height = ci->height; im.rgba = rgba;
            char path[512]; std::snprintf(path, sizeof path, "%s/tex_%08x_fmt%x.png", dd, S.textures[0], ci->format);
            writePng(path, im);
        }
    }
    if (S.vs && data) {
        // the skinning shaders: c0 constants, c2..c5 view-projection, c20.. the bones (3 rows each,
        // index = byte * c0.w / 255); where the first vertices land under their first bone
        auto c = [&](int i) { return S.vsConst[i]; };
        std::fprintf(stderr, "    vs %08x frame %llu c0 %g %g %g %g c1 %g %g %g %g c18 %g %g c19 %g %g %g %g\n", S.vs, (unsigned long long)gStats.frames, c(0)[0], c(0)[1], c(0)[2], c(0)[3],
                     c(1)[0], c(1)[1], c(1)[2], c(1)[3], c(18)[0], c(18)[1], c(19)[0], c(19)[1], c(19)[2], c(19)[3]);
        std::fprintf(stderr, "    bones (translation, x-axis):");
        for (int k = 0; k < 12 && 22 + 3 * k < 256; ++k)
            std::fprintf(stderr, " [%g %g %g | %g %g %g]", c(20 + 3 * k)[3], c(21 + 3 * k)[3], c(22 + 3 * k)[3], c(20 + 3 * k)[0], c(21 + 3 * k)[0], c(22 + 3 * k)[0]);
        std::fprintf(stderr, "\n");
        const uint32_t offIdx = (S.fvf & 0xe) == 0x6 ? 12u : 24u;
        for (uint32_t v = 0; v < 3; ++v) {
            const uint32_t b = data + (firstVertex + v) * stride;
            const uint32_t ix = m.r32(b + offIdx);
            const float p[4] = {f32(m.r32(b)), f32(m.r32(b + 4)), f32(m.r32(b + 8)), 1.f};
            const int bone = (int)((ix >> 16 & 0xff) * c(0)[3] / 255.f + 1e-4f);   // .zyxw of the colour: byte 0 is x after the shader's own swizzle
            const int b0 = (int)((ix & 0xff) * c(0)[3] / 255.f + 1e-4f);
            float w[3] = {0, 0, 0};
            const int r = 20 + b0;
            if (r + 2 < 256) for (int k = 0; k < 3; ++k) w[k] = c(r + k)[0] * p[0] + c(r + k)[1] * p[1] + c(r + k)[2] * p[2] + c(r + k)[3];
            float cl[4];
            for (int k = 0; k < 4; ++k) cl[k] = c(2 + k)[0] * w[0] + c(2 + k)[1] * w[1] + c(2 + k)[2] * w[2] + c(2 + k)[3];
            std::fprintf(stderr, "    v%u idx %08x (row %d / %d) bone row0 %g %g %g %g -> world %g %g %g -> ndc %g %g %g (w %g)\n", v, ix, b0, bone,
                         r < 256 ? c(r)[0] : 0.f, r < 256 ? c(r)[1] : 0.f, r < 256 ? c(r)[2] : 0.f, r < 256 ? c(r)[3] : 0.f,
                         w[0], w[1], w[2], cl[0] / cl[3], cl[1] / cl[3], cl[2] / cl[3], cl[3]);
        }
    }
    if (!L.rhw) {
        auto pm = [&](const char* n, const Mat& M) { std::fprintf(stderr, "    %s", n); for (int i = 0; i < 16; ++i) std::fprintf(stderr, " %.3g", M.m[i]); std::fprintf(stderr, "\n"); };
        pm("world", S.world); pm("view", S.view); pm("proj", S.proj);
    }
}

// everything a draw needs except the vertex source
bool prepareImpl(const Layout*& Lp, Prog*& P);
// (timed for the [perf] line: the state, uniforms and binds of a draw)
bool prepare(const Layout*& Lp, Prog*& P) {
    const auto t0 = std::chrono::steady_clock::now();
    const bool r = prepareImpl(Lp, P);
    gStats.stateMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return r;
}
bool prepareImpl(const Layout*& Lp, Prog*& P) {
    static const bool noCache = std::getenv("D3D9GL_NOGLCACHE") != nullptr;   // (debugging: every GL state every draw)
    if (noCache) glForget();
    if (S.vs && !gVShaders.count(S.vs)) { warnOnce("draw with an unknown vertex shader"); return false; }
    if (S.ps) warnOnce("pixel shader set (ignored; fixed-function used)");
    bindTarget();
    Lp = &currentLayout();
    const Layout& L = *Lp;
    if (S.vs) { char b[96]; std::snprintf(b, sizeof b, "vertex shader %08x with fvf %x decl %08x", S.vs, S.fvf, S.decl); warnOnce(b); }
    if (L.attrs.empty()) { warnOnce("draw with no vertex format"); return false; }
    const int nst = activeStages();
    bool cube[8] = {false};
    GLuint ids[8] = {0};
    int levels[8] = {0};
    for (int i = 0; i < nst; ++i) {
        if (!usesTexture(i) || !S.textures[i]) continue;
        ids[i] = textureFor(S.textures[i], cube[i]);
        if (ids[i]) levels[i] = gTex[S.textures[i]].levels;
    }
    P = &program(L, nst, cube);
    if (gC.prog != P->id) { glUseProgram(P->id); gC.prog = P->id; }
    if (gC.texDirty) { for (int i = 0; i < 8; ++i) gC.tex2d[i] = gC.texCube[i] = ~0u; gC.unit = -1; gC.texDirty = false; }
    for (int i = 0; i < nst; ++i) {
        const GLuint t2 = cube[i] ? 0 : (ids[i] ? ids[i] : gWhite), tc = cube[i] ? (ids[i] ? ids[i] : gWhiteCube) : 0;
        if (gC.tex2d[i] != t2 || gC.texCube[i] != tc) {
            if (gC.unit != i) { glActiveTexture(GL_TEXTURE0 + i); gC.unit = i; }
            if (gC.tex2d[i] != t2) { glBindTexture(GL_TEXTURE_2D, t2); gC.tex2d[i] = t2; }
            if (gC.texCube[i] != tc) { glBindTexture(GL_TEXTURE_CUBE_MAP, tc); gC.texCube[i] = tc; }
        }
        if (!gC.samplerBound[i]) { glBindSampler(i, gSamplers[i]); gC.samplerBound[i] = true; }
        applySampler(i, ids[i] ? levels[i] : 1);
    }
    applyRaster(L.rhw);
    setUniforms(*P, L);
    if (!gC.vao) { glBindVertexArray(gVao); gC.vao = true; }
    return true;
}


// D3D9GL_PICK=X,Y,FRAME: in that frame, after every draw, read the pixel at
// (X, Y) (top-left origin) and print the draw (as D3D9GL_TRACE would) each
// time it changes: which draw made what is on screen there.
void pickCheck(x86::M& m, const char* what, uint32_t type, uint32_t prims, uint32_t data, uint32_t stride, uint32_t first) {
    static int px = -1, py = -1; static long pf = -1;
    // D3D9GL_PICK=x,y,frame; a frame of -2: every frame that draws (a nodraw run draws only
    // the frames it records)
    static bool every = false;
    if (pf == -1) {
        const char* e = std::getenv("D3D9GL_PICK");
        if (!e || std::sscanf(e, "%d,%d,%ld", &px, &py, &pf) != 3) { pf = 0x7fffffff; return; }
        if (pf == -2) every = true;
    }
    if (!every && (long)gStats.frames != pf) return;
    static uint32_t last = 0xdeadbeef;
    static long lastFrame = -1;
    if (every && (long)gStats.frames != lastFrame) { lastFrame = (long)gStats.frames; last = 0xdeadbeef; std::fprintf(stderr, "[pick] frame %ld\n", lastFrame); }
    uint8_t c[4] = {0, 0, 0, 0};
    glReadPixels(px, py, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    const uint32_t v = c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)c[3] << 24;
    if (v == last) return;
    last = v;
    std::fprintf(stderr, "[pick] (%d,%d) now %02x %02x %02x %02x after:\n", px, py, c[0], c[1], c[2], c[3]);
    const int keep = gTraceLeft; gTraceLeft = 1;
    traceDraw(m, what, type, prims, data, stride, first);
    gTraceLeft = keep;
}
// (a[6]: the index buffer is known, a[7]: its indices are 32-bit - the recorder looked)

// What the engine's last draw into the back buffer with a perspective camera looked like: the
// city's props are drawn with it (drawCity)
cityprops::Look gCityLook;
bool gCityLookOk = false;
// D3D9GL_CITYLOOK=FRAME: in that frame, every camera the scene's draws use, and the one the
// city's props are drawn with
bool cityLookLog() {
    static const long long at = [] { const char* e = std::getenv("D3D9GL_CITYLOOK"); return e ? std::atoll(e) : -1LL; }();
    return at == -2 || (at >= 0 && (long long)gStats.frames == at);   // (-2: every frame that draws)
}
void logMat(const char* what, const float* m) {
    std::fprintf(stderr, "[citylook]   %s", what);
    for (int i = 0; i < 16; ++i) std::fprintf(stderr, "%s%.4g", i % 4 ? " " : " | ", m[i]);
    std::fprintf(stderr, "\n");
}
void noteScene() {
    if (cityLookLog()) {
        static float lastV[16], lastP[16]; static uint32_t lastVp[4];
        const uint32_t vp[4] = {S.vp.x, S.vp.y, S.vp.w, S.vp.h};
        if (std::memcmp(lastV, S.view.m, 64) || std::memcmp(lastP, S.proj.m, 64) || std::memcmp(lastVp, vp, 16)) {
            std::fprintf(stderr, "[citylook] draw %llu rt %u z %u vs %u vp %u %u %u %u\n", (unsigned long long)gStats.draws, (unsigned)S.rt, S.rs[RS_ZENABLE], S.vs ? 1u : 0u, vp[0], vp[1], vp[2], vp[3]);
            logMat("view", S.view.m); logMat("proj", S.proj.m); logMat("world", S.world.m);
            std::memcpy(lastV, S.view.m, 64); std::memcpy(lastP, S.proj.m, 64); std::memcpy(lastVp, vp, 16);
        }
    }
    if (S.rt != 0 || S.proj.m[11] == 0.f || !S.rs[RS_ZENABLE]) return;
    cityprops::Look& L = gCityLook;
    std::memcpy(L.view, S.view.m, 64); std::memcpy(L.proj, S.proj.m, 64);
    L.fix[0] = 1.f / (float)(S.vp.w ? S.vp.w : 1); L.fix[1] = 1.f / (float)(S.vp.h ? S.vp.h : 1);
    L.vp[0] = (int)S.vp.x; L.vp[1] = (int)S.vp.y; L.vp[2] = (int)S.vp.w; L.vp[3] = (int)S.vp.h;
    L.depth[0] = S.vp.minz; L.depth[1] = S.vp.maxz;
    // (fog for the frame: some of the scene's draws switch it off, the props take the scene's)
    static unsigned long long fogFrame = ~0ull;
    if (gStats.frames != fogFrame) { fogFrame = gStats.frames; L.fog = false; }
    if (S.rs[RS_FOGENABLE]) {
        L.fog = true;
        float c[4]; argb(S.rs[RS_FOGCOLOR], c);
        for (int k = 0; k < 3; ++k) L.fogColour[k] = c[k];
        L.fogStart = f32(S.rs[RS_FOGSTART]); L.fogEnd = f32(S.rs[RS_FOGEND]);
    }
    if (S.rs[RS_LIGHTING]) {
        float a[4]; argb(S.rs[RS_AMBIENT], a);
        for (int i = 0; i < 8; ++i) {
            const Light& l = S.lights[i];
            if (!l.on || l.type != 3) continue;
            const float len = std::sqrt(l.dir[0] * l.dir[0] + l.dir[1] * l.dir[1] + l.dir[2] * l.dir[2]);
            for (int k = 0; k < 3; ++k) {
                L.sunDir[k] = len > 0 ? l.dir[k] / len : 0.f;
                L.sunColour[k] = l.diffuse[k];
                L.ambient[k] = a[k] + l.ambient[k];
            }
            break;
        }
    }
    if (S.rs[RS_ALPHATESTENABLE]) L.alphaRef = (float)(S.rs[RS_ALPHAREF] & 0xff) / 255.f;
    gCityLookOk = true;
}

// (the city's props go in before the scene's first blended or screen-space draw: after the opaque
// world, under what is see-through and the interface)
cityprops::Detail gCityDet;
bool gCityPending = false;
void cityNow() {
    if (!gDrawOn || !gCityLookOk) { gCityPending = false; return; }
    if (S.rt != 0) return;          // (not into a render target: wait for the back buffer)
    gCityPending = false;
    bindTarget();
    if (cityLookLog()) {
        GLint v[4] = {0, 0, 0, 0}; glGetIntegerv(GL_VIEWPORT, v);
        std::fprintf(stderr, "[citylook] city drawn at draw %llu, GL viewport %d %d %d %d, eye %.1f %.1f %.1f\n", (unsigned long long)gStats.draws, v[0], v[1], v[2], v[3], gCityDet.eye[0], gCityDet.eye[1], gCityDet.eye[2]);
        logMat("view", gCityLook.view); logMat("proj", gCityLook.proj);
    }
    cityprops::glDraw(gCityLook, gCityDet);
    glForget();
}
inline void cityBefore() {
    const bool rhw = !S.vs && !S.decl && (S.fvf & 0xe) == 0x4;
    if (!gCityPending) return;
    if (rhw || (S.rs[RS_ALPHABLENDENABLE] && !S.rs[RS_ZWRITEENABLE] && S.rs[RS_ZENABLE] && S.rt == 0)) cityNow();
}
void drawIndexed(const uint32_t* a) {
    const uint32_t type = a[0]; const int32_t base = (int32_t)a[1]; const uint32_t start = a[4], prims = a[5];
    if (!prims || !S.vb || !S.ib) return;
    cityBefore();
    if (gTraceLeft) { x86::ComInfo* vb = x86::comInfo(S.vb); x86::ComInfo* ib = x86::comInfo(S.ib);
        uint32_t first = 0; if (ib && ib->data) first = ib->format == FMT_INDEX32 ? x86::currentMachine()->r32(ib->data + 4 * start) : x86::currentMachine()->r16(ib->data + 2 * start);
        traceDraw(*x86::currentMachine(), "DIP", type, prims, vb ? vb->data + S.vbOffset : 0, S.vbStride, (uint32_t)(base + (int32_t)first)); }
    const Layout* L; Prog* P;
    if (!prepare(L, P)) return;
    if (!streamAttribs(*L, base)) return;
    if (!a[6] || !bufferFor(S.ib, GL_ELEMENT_ARRAY_BUFFER)) return;
    if (!L->rhw) noteScene();
    const bool i32 = a[7] != 0;
    glDrawElements(primMode(type), (GLsizei)vertsFor(type, prims), i32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, (const void*)(uintptr_t)(start * (i32 ? 4 : 2)));
    gStats.draws++; gStats.prims += prims;
    if (gPickOn) { x86::ComInfo* vb = x86::comInfo(S.vb); x86::ComInfo* ib = x86::comInfo(S.ib); uint32_t first = ib && ib->data ? (i32 ? x86::currentMachine()->r32(ib->data + 4 * start) : x86::currentMachine()->r16(ib->data + 2 * start)) : 0;
      pickCheck(*x86::currentMachine(), "DIP", type, prims, vb ? vb->data + S.vbOffset : 0, S.vbStride, (uint32_t)(base + (int32_t)first)); }
    if (gActiveQuery) gActiveQuery->pixels += prims * 32;
}

void drawPlain(const uint32_t* a) {
    const uint32_t type = a[0], startV = a[1], prims = a[2];
    if (!prims || !S.vb) return;
    cityBefore();
    const Layout* L; Prog* P;
    if (!prepare(L, P)) return;
    if (!streamAttribs(*L, 0)) return;
    if (gTraceLeft) { x86::ComInfo* vb = x86::comInfo(S.vb); traceDraw(*x86::currentMachine(), "DP", type, prims, vb ? vb->data + S.vbOffset : 0, S.vbStride, startV); }
    glDrawArrays(primMode(type), (GLint)startV, (GLsizei)vertsFor(type, prims));
    gStats.draws++; gStats.prims += prims;
    if (gPickOn) { x86::ComInfo* vb = x86::comInfo(S.vb); pickCheck(*x86::currentMachine(), "DP", type, prims, vb ? vb->data + S.vbOffset : 0, S.vbStride, startV); }
}

// (verts, idx: the vertex and index data, copied by the recorder or the engine's own)
void drawUP(const uint32_t* a, bool indexed, const uint8_t* verts, const uint8_t* idx) {
    // DrawPrimitiveUP(type, prims, data, stride)
    // DrawIndexedPrimitiveUP(type, minIndex, numVertices, prims, indices, indexFormat, data, stride)
    const uint32_t type = a[0];
    const uint32_t prims = indexed ? a[3] : a[1];
    const uint32_t data = indexed ? a[6] : a[2], stride = indexed ? a[7] : a[3];
    if (!prims || !data) return;
    cityBefore();
    if (gTraceLeft) traceDraw(*x86::currentMachine(), indexed ? "DIPUP" : "DPUP", type, prims, data, stride, 0);
    const Layout* L; Prog* P;
    if (!prepare(L, P)) return;
    const uint32_t nidx = vertsFor(type, prims);
    const uint32_t nverts = indexed ? a[1] + a[2] : nidx;
    // The paint mode's whole-part colour (0x4BE2B0) is a pre-transformed quad from (0,0) to
    // (w-1,h-1) over the part's 256x256 render-target copy: by the fill rule the last column and
    // row keep the old colour, a line of it along two edges of the skin (and in Copy part
    // paint). Such a quad over a texture target is drawn to (w,h).
    std::vector<uint8_t> grown;
    if (!indexed && type == 5 && nverts == 4 && S.fvf == 4 && stride >= 16 && gTargetW > 0 && S.rt && gSurfKind[resolveSurf(S.rt)] != 1) {
        float v[4][2]; bool full = true;
        for (int i = 0; i < 4; ++i) std::memcpy(v[i], verts + i * stride, 8);
        for (int i = 0; i < 4 && full; ++i)
            full = (v[i][0] == 0.f || v[i][0] == (float)(gTargetW - 1)) && (v[i][1] == 0.f || v[i][1] == (float)(gTargetH - 1));
        if (full) {
            grown.assign(verts, verts + 4 * stride);
            for (int i = 0; i < 4; ++i) {
                if (v[i][0] != 0.f) { const float w = (float)gTargetW; std::memcpy(&grown[i * stride], &w, 4); }
                if (v[i][1] != 0.f) { const float h = (float)gTargetH; std::memcpy(&grown[i * stride + 4], &h, 4); }
            }
            verts = grown.data();
        }
    }
    glBindBuffer(GL_ARRAY_BUFFER, gUpBuf);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)nverts * stride, verts, GL_STREAM_DRAW);
    attribs(*L, stride, 0);
    if (indexed) {
        const bool i32 = a[5] == FMT_INDEX32;
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gUpIdx);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)nidx * (i32 ? 4 : 2), idx, GL_STREAM_DRAW);
        glDrawElements(primMode(type), (GLsizei)nidx, i32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, nullptr);
    } else glDrawArrays(primMode(type), 0, (GLsizei)nidx);
    gStats.draws++; gStats.prims += prims;
    if (gPickOn) pickCheck(*x86::currentMachine(), indexed ? "DIPUP" : "DPUP", type, prims, data, stride, 0);
    // D3D9GL_RTDRAWLOG: a draw into a texture, its state and the pixel it should have changed
#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#endif
    static const bool rtDrawLog = std::getenv("D3D9GL_RTDRAWLOG") != nullptr;
    if (rtDrawLog && S.rt && gSurfKind[resolveSurf(S.rt)] != 1) {
        GLint fb = 0; glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
        GLint vp[4]; glGetIntegerv(GL_VIEWPORT, vp);
        GLboolean cmask[4]; glGetBooleanv(GL_COLOR_WRITEMASK, cmask);
        const GLboolean cull = glIsEnabled(GL_CULL_FACE), sc = glIsEnabled(GL_SCISSOR_TEST), bl = glIsEnabled(GL_BLEND), dt = glIsEnabled(GL_DEPTH_TEST), st = glIsEnabled(GL_STENCIL_TEST);
        GLint cf = 0; glGetIntegerv(GL_CULL_FACE_MODE, &cf);
        uint8_t px[4] = {0};
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)fb);
        glReadPixels(vp[0] + vp[2] / 2, vp[1] + vp[3] / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        std::fprintf(stderr, "[rtdraw] %s type %u prims %u fvf %x stride %u fbo %d vp %d %d %d %d cmask %d%d%d%d cull %d/%x scissor %d blend %d (%u,%u) depth %d stencil %d atest %u fog %u tf %08x cop %u/%u aop %u/%u stages %d -> centre %02x%02x%02x%02x\n",
                     indexed ? "DIPUP" : "DPUP", type, prims, S.fvf, stride, fb, vp[0], vp[1], vp[2], vp[3], cmask[0], cmask[1], cmask[2], cmask[3], cull, cf, sc, bl,
                     S.rs[RS_SRCBLEND], S.rs[RS_DESTBLEND], dt, st, S.rs[RS_ALPHATESTENABLE], S.rs[RS_FOGENABLE], S.rs[RS_TEXTUREFACTOR], S.tss[0][TSS_COLOROP], S.tss[0][TSS_COLORARG1],
                     S.tss[0][TSS_ALPHAOP], S.tss[0][TSS_ALPHAARG1], activeStages(), px[0], px[1], px[2], px[3]);
        if (verts && !indexed) for (uint32_t v = 0; v < nverts && v < 4; ++v) {
            float f[4]; std::memcpy(f, verts + v * stride, 16);
            std::fprintf(stderr, "    v%u %g %g %g %g\n", v, f[0], f[1], f[2], f[3]);
        }
    }
}

// (rects: count of them, 16 bytes each)
void clear(const uint32_t* a, const uint8_t* rects16) {
    const uint32_t count = a[0], rects = a[1], flags = a[2], color = a[3], stencil = a[5];
    const float z = f32(a[4]);
    bindTarget();
    if (!(flags & 2) || S.ds == kNoDepth) { /* nothing to clear there */ }
    float c[4]; argb(color, c);
    glClearColor(c[0], c[1], c[2], 1.f);
    glClearDepthf(z); glClearStencil((GLint)stencil);
    glColorMask(1, 1, 1, gKeepsAlpha); glDepthMask(1); glStencilMask(0xff);
    glClearColor(c[0], c[1], c[2], c[3]);
    GLbitfield bits = 0;
    {
        // (D3D9GL_PICK_MAGENTA: the pick frame's first full clear also paints the target magenta)
        static long pf = std::getenv("D3D9GL_PICK_MAGENTA") ? std::atol(std::getenv("D3D9GL_PICK_MAGENTA")) : -1;
        if (pf >= 0 && (long)gStats.frames == pf && gTargetW > 256) { bits |= GL_COLOR_BUFFER_BIT; glClearColor(1, 0, 1, 1); pf = -1; }
    }
    if (flags & 1) bits |= GL_COLOR_BUFFER_BIT;
    static const bool forceColor = std::getenv("D3D9GL_FORCE_COLOR_CLEAR") != nullptr;   // (debugging: what a frame leaves undrawn shows black)
    static uint64_t forcedFrame = ~0ull;
    if (forceColor && gTargetW > 256 && (flags & 2) && forcedFrame != gStats.frames) { forcedFrame = gStats.frames; bits |= GL_COLOR_BUFFER_BIT; glClearColor(0, 0, 0, 1); }
    if (flags & 2) bits |= GL_DEPTH_BUFFER_BIT;
    if (flags & 4) bits |= GL_STENCIL_BUFFER_BIT;
    glEnable(GL_SCISSOR_TEST);
    auto rect = [&](int x0, int y0, int x1, int y1) {
        // within the viewport
        x0 = std::max(x0, (int)S.vp.x); y0 = std::max(y0, (int)S.vp.y);
        x1 = std::min(x1, (int)(S.vp.x + S.vp.w)); y1 = std::min(y1, (int)(S.vp.y + S.vp.h));
        if (x1 <= x0 || y1 <= y0) return;
        glScissor(x0, y0, x1 - x0, y1 - y0);
        glClear(bits);
    };
    if (std::getenv("D3D9GL_CLEARLOG")) std::fprintf(stderr, "[clear] frame %llu count %u flags %x color %08x z %g vp %u %u %u %u target %dx%d\n", (unsigned long long)gStats.frames, count, flags, color, z, S.vp.x, S.vp.y, S.vp.w, S.vp.h, gTargetW, gTargetH);
    auto rd = [&](uint32_t i, int k) { int32_t v; std::memcpy(&v, rects16 + 16 * i + 4 * k, 4); return (int)v; };
    if (count && rects && rects16) for (uint32_t i = 0; i < count; ++i) rect(rd(i, 0), rd(i, 1), rd(i, 2), rd(i, 3));
    else rect(0, 0, gTargetW, gTargetH);
    glDisable(GL_SCISSOR_TEST);
    glForget();
}

// ---------------------------------------------------------------- recording and executing
// Every call the engine makes is handled in two steps. Recording (on the engine's thread) reads
// what it needs of the engine's memory and object table - argument blocks, vertex data of the UP
// draws, textures and buffers the engine changed since GL last had them - and makes a command of
// it. Executing does the GL work from the command alone. Run one after the other in place
// (the default without a render thread, and every scripted debugging run) or on a thread of its
// own that owns the GL context and runs a frame behind the engine, so the engine's next frame and
// GL's work on this one overlap.
enum Op : uint16_t { OP_TEXDATA = 200, OP_BUFDATA, OP_SURFINFO, OP_CALL, OP_RELEASE, OP_ISSUE, OP_GPUTEX };
struct Cmd {
    uint16_t op = 0;
    uint32_t self = 0;
    uint32_t a[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    const uint8_t* p[2] = {nullptr, nullptr};   // payloads: the engine's own memory (executed at once) ...
    uint32_t off[2] = {0, 0}, len[2] = {0, 0};  // ... or copied into the frame
};
struct Frame {
    std::vector<Cmd> cmds;
    std::vector<uint8_t> blob;
    std::vector<TexUp> tex;
    std::vector<BufUp> buf;
    std::vector<std::function<void()>> calls;
    void clear() {
        cmds.clear(); blob.clear(); tex.clear(); buf.clear(); calls.clear();
        if (blob.capacity() > (64u << 20)) std::vector<uint8_t>().swap(blob);   // (a loading frame's textures)
    }
};
bool gThreaded = false;
Frame gRec, gExec;
std::mutex gTmu;
std::condition_variable gTcv;
bool gBusy = false, gHostPending = false;
std::function<void()> gHostCall;
Stats gPub;                       // gStats as the GL thread left them after its last batch
double gEngMs = 0, gWaitMs = 0;   // the engine's thread: time in here, of it waiting for GL
double gThreadMs = 0;             // the GL thread: time busy
uint64_t gRecFrames = 0, gFrameSent = 0;

// the recorder's side: what it last gave GL
struct RecState { uint32_t tex[8] = {0}; uint32_t vb[16] = {0}; uint32_t ib = 0; uint32_t vbOff0 = 0, vbStride0 = 0; float world[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1}; bool worldKnown = true;
                  uint32_t fvf = 0, decl = 0, vs = 0, ps = 0; uint8_t mat[68] = {0}; bool haveMat = false; } R;
std::unordered_map<uint32_t, uint32_t> gRecTexGen;
struct RecBuf { uint32_t gen = 0, bytes = 0; };
std::unordered_map<uint32_t, RecBuf> gRecBuf;
std::unordered_set<uint32_t> gRecGpu, gRecSurf;   // render-target textures (never uploaded); surfaces described
// Occlusion queries with the render thread: the engine asks without waiting (GetData with no flush)
// and asks again next frame when the answer is "not yet", as a D3D9 driver often says. The GL
// thread publishes each query's result once GL has it; the recorder answers from that.
struct RecQuery { uint32_t type = 0, seq = 0, polls = 0; };
std::unordered_map<uint32_t, RecQuery> gRecQ;
struct QueryPub { uint32_t seq = 0, v = 0; };
std::unordered_map<uint32_t, QueryPub> gQPub;   // (gTmu)
uint64_t gSyncs = 0;                            // calls that waited for GL's answer

uint32_t blobPut(const uint8_t* src, size_t n) {
    const size_t o = gRec.blob.size();
    if (n) gRec.blob.insert(gRec.blob.end(), src, src + n);
    return (uint32_t)o;
}
void exec(const Cmd& c, const Frame* f);
// Whether this draw is a damaged car's (its world translation within 3.5 m of the car's body, at
// the renderer's 10x), and its dents and scratches moved into the mesh's own frame:
// render world = 10 (R p + pos); mesh = (world - t) inverse(W), row vectors.
bool damageDrawV(DmgDraw& dd, const impact::Visual& v, const float* W);
bool damageDraw(DmgDraw& dd) {
    const float pos[3] = {R.world[12] / 10.f, R.world[13] / 10.f, R.world[14] / 10.f};
    static impact::Visual v;
    if (!impact::nearCar(pos, 3.5f, v)) return false;
    return damageDrawV(dd, v, R.world);
}
bool damageDrawV(DmgDraw& dd, const impact::Visual& v, const float* W) {
    const float a00 = W[0], a01 = W[1], a02 = W[2], a10 = W[4], a11 = W[5], a12 = W[6], a20 = W[8], a21 = W[9], a22 = W[10];
    const float det = a00 * (a11 * a22 - a12 * a21) - a01 * (a10 * a22 - a12 * a20) + a02 * (a10 * a21 - a11 * a20);
    if (std::fabs(det) < 1e-9f) return false;
    const float inv[3][3] = {
        {(a11 * a22 - a12 * a21) / det, -(a01 * a22 - a02 * a21) / det, (a01 * a12 - a02 * a11) / det},
        {-(a10 * a22 - a12 * a20) / det, (a00 * a22 - a02 * a20) / det, -(a00 * a12 - a02 * a10) / det},
        {(a10 * a21 - a11 * a20) / det, -(a00 * a21 - a01 * a20) / det, (a00 * a11 - a01 * a10) / det}};
    const float scale = std::sqrt(a00 * a00 + a01 * a01 + a02 * a02);
    auto toWorld = [&](const float l[3], float out[3], bool point) {
        for (int i = 0; i < 3; ++i) {
            out[i] = v.pose.rot[i][0] * l[0] + v.pose.rot[i][1] * l[1] + v.pose.rot[i][2] * l[2];
            if (point) out[i] += v.pose.pos[i];
            out[i] *= 10.f;
        }
    };
    auto toMesh = [&](const float w[3], float out[3], bool point) {
        const float d[3] = {w[0] - (point ? W[12] : 0.f), w[1] - (point ? W[13] : 0.f), w[2] - (point ? W[14] : 0.f)};
        for (int j = 0; j < 3; ++j) out[j] = d[0] * inv[0][j] + d[1] * inv[1][j] + d[2] * inv[2][j];
    };
    std::memset(&dd, 0, sizeof dd);
    dd.n = (float)v.nDents; dd.ns = (float)v.nScratches;
    for (int i = 0; i < v.nDents; ++i) {
        const impact::Dent& d = v.dents[i];
        float w[3], l[3], push[3];
        toWorld(d.p, w, true); toMesh(w, l, true);
        const float nd[3] = {d.n[0] * d.depth, d.n[1] * d.depth, d.n[2] * d.depth};
        toWorld(nd, w, false); toMesh(w, push, false);
        dd.dentA[i][0] = l[0]; dd.dentA[i][1] = l[1]; dd.dentA[i][2] = l[2]; dd.dentA[i][3] = d.radius * 10.f / std::max(1e-4f, scale);
        dd.dentB[i][0] = push[0]; dd.dentB[i][1] = push[1]; dd.dentB[i][2] = push[2];
    }
    for (int i = 0; i < v.nScratches; ++i) {
        const impact::Scratch& sc = v.scratches[i];
        float w[3], l[3];
        toWorld(sc.p, w, true); toMesh(w, l, true);
        dd.scrA[i][0] = l[0]; dd.scrA[i][1] = l[1]; dd.scrA[i][2] = l[2]; dd.scrA[i][3] = sc.radius * 10.f / std::max(1e-4f, scale);
        dd.scrB[i][0] = sc.strength;
    }
    // the soft-beam body
    static softbeam::Field F;
    if (softbeam::field(v.car, F)) {
        dd.sb = 1.f;
        for (int k = 0; k < 3; ++k) { dd.sbLo[k] = F.lo[k]; dd.sbHi[k] = F.hi[k]; }
        for (int k = 0; k < 3; ++k) {
            for (int i = 0; i < 3; ++i) { float a = 0; for (int j = 0; j < 3; ++j) a += v.pose.rot[j][k] * W[i * 4 + j] / 10.f; dd.sbM[k][i] = a; }
            float t = 0; for (int j = 0; j < 3; ++j) t += v.pose.rot[j][k] * (W[12 + j] / 10.f - v.pose.pos[j]);
            dd.sbM[k][3] = t;
        }
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) { float a = 0; for (int i = 0; i < 3; ++i) a += 10.f * v.pose.rot[i][k] * inv[i][j]; dd.sbI[j][k] = a; }
        for (int i = 0; i < softbeam::kNodes; ++i) for (int k = 0; k < 3; ++k) dd.sbD[3 * i + k] = F.d[i][k];
    }
    return v.nDents > 0 || v.nScratches > 0 || dd.sb > 0.5f;
}

// Parts that fell off (src/impact_damage.cpp). The game drops a part as a loose body of its own;
// here each mesh drawn on a damaged car is followed in the car's frame (mesh -> car: l = A p + t).
// A mesh that leaves its place on the car just after the game reported a part falling near it is
// that part. A long one (a bumper) that fell to a hit off its middle is split in two at its middle:
// the game's loose body is drawn as the half that was hit, and the other half stays on the car,
// drawn at its old place with the mesh, buffers and material it had there, until a hit there takes
// it off too; then it falls as a loose piece of its own (a box on the ground: gravity, bounce,
// friction, tumbling). Both halves have a torn edge.
void emit(Cmd& c);
void refDraw();
void refBuffer(uint32_t obj);
struct MeshBox { float lo[3], hi[3]; bool ok; };
std::unordered_map<uint64_t, MeshBox> gMeshBox;
const MeshBox& meshBox(x86::M& m, const uint32_t* a) {
    const uint64_t key = (uint64_t)R.vb[0] << 32 ^ (uint64_t)(a[1] + a[2]) << 12 ^ a[3] ^ (uint64_t)R.vbOff0 << 40;
    auto it = gMeshBox.find(key);
    if (it != gMeshBox.end()) return it->second;
    MeshBox b; b.ok = false;
    for (int k = 0; k < 3; ++k) { b.lo[k] = 1e9f; b.hi[k] = -1e9f; }
    x86::ComInfo* vb = R.vb[0] ? x86::comInfo(R.vb[0]) : nullptr;
    const uint32_t n = std::min<uint32_t>(a[3], 30000), stride = R.vbStride0;
    if (vb && vb->data && stride >= 12 && n > 0)
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t at = vb->data + R.vbOff0 + stride * (uint32_t)((int32_t)a[1] + (int32_t)(a[2] + i));
            if (at + 12 > vb->data + vb->bytes) break;
            const float v[3] = {m.rf(at), m.rf(at + 4), m.rf(at + 8)};
            if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) continue;
            for (int k = 0; k < 3; ++k) { b.lo[k] = std::min(b.lo[k], v[k]); b.hi[k] = std::max(b.hi[k], v[k]); }
            b.ok = true;
        }
    return gMeshBox.emplace(key, b).first->second;
}

struct Debris {
    float x[3], v[3], Q[3][3], w[3], eh[3], c0[3], ground;
    bool asleep = false;
};
struct PTrack {
    uint32_t car = 0; uint64_t key = 0;
    double born = 0, seen = 0;    // the car's damage it belongs to; last drawn
    float A[3][3], t[3];          // on the car: mesh -> car frame (m)
    MeshBox box;
    int state = 0;                // 0 on the car, 1 fell whole, 2 fell split (the other half on the car), 3 both halves loose
    float plane[4] = {0, 0, 0, 0}; // mesh frame, >= 0: the half that fell
    float jag = 0;                // the torn edge's size, mesh units
    double tSplit = 0;
    float otherC[3] = {0, 0, 0}, otherE[3] = {0, 0, 0};
    float lastW[3] = {0, 0, 0};   // where the loose body was last drawn (physics m)
    uint64_t lastFrame = ~0ull;   // the frame the half on the car was last drawn
    double lastSim = 0;
    Debris deb;
    // what drawing it needs: stream 0, indices, the vertex format, textures, material, the draw
    uint32_t vb = 0, vbOff = 0, vbStride = 0, ib = 0, fvf = 0, decl = 0, tex[2] = {0, 0};
    uint8_t mat[68]; bool haveMat = false;
    uint32_t texGen = 0; bool captured = false;   // the paint it had last (a repaint changes the texture or the material)
    uint32_t args[6] = {0, 0, 0, 0, 0, 0}, ibInfo[2] = {0, 0};
};
std::vector<PTrack> gTracks;

uint64_t drawKey(const uint32_t* a) {
    return ((uint64_t)R.vb[0] << 32) ^ ((uint64_t)R.ib << 7) ^ ((uint64_t)a[4] << 20) ^ ((uint64_t)a[5] << 44) ^ (uint64_t)(a[1] + a[2]) ^ ((uint64_t)R.vbOff0 << 12);
}
// mesh -> car frame for world matrix W (render units, 10x) on a car at pose
void meshToCar(const float* W, const impact::Pose& P, float A[3][3], float t[3]) {
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 3; ++i) {
            float s = 0; for (int j = 0; j < 3; ++j) s += P.rot[j][k] * W[i * 4 + j] / 10.f;
            A[k][i] = s;
        }
        float s = 0; for (int j = 0; j < 3; ++j) s += P.rot[j][k] * (W[12 + j] / 10.f - P.pos[j]);
        t[k] = s;
    }
}
// the world matrix (render units) that draws a mesh at  Q (A p + t - c0) + x
void worldOf(const float Q[3][3], const float x[3], const float A[3][3], const float t[3], const float c0[3], float W[16]) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) { float s = 0; for (int k = 0; k < 3; ++k) s += Q[j][k] * A[k][i]; W[i * 4 + j] = 10.f * s; }
        W[i * 4 + 3] = 0.f;
    }
    for (int j = 0; j < 3; ++j) { float s = 0; for (int k = 0; k < 3; ++k) s += Q[j][k] * (t[k] - c0[k]); W[12 + j] = 10.f * (s + x[j]); }
    W[15] = 1.f;
}
void carBox(const PTrack& tr, float c[3], float e[3]) {
    float mid[3], half[3];
    for (int i = 0; i < 3; ++i) { mid[i] = 0.5f * (tr.box.lo[i] + tr.box.hi[i]); half[i] = 0.5f * (tr.box.hi[i] - tr.box.lo[i]); }
    for (int k = 0; k < 3; ++k) {
        c[k] = tr.t[k]; e[k] = 0;
        for (int i = 0; i < 3; ++i) { c[k] += tr.A[k][i] * mid[i]; e[k] += std::fabs(tr.A[k][i]) * half[i]; }
    }
}
bool sameTransform(const PTrack& tr, const float A[3][3], const float t[3]) {
    float sc = 0; for (int k = 0; k < 3; ++k) sc = std::max(sc, std::fabs(tr.A[k][0]) + std::fabs(tr.A[k][1]) + std::fabs(tr.A[k][2]));
    for (int k = 0; k < 3; ++k) {
        if (std::fabs(tr.t[k] - t[k]) > 0.05f) return false;
        for (int i = 0; i < 3; ++i) if (std::fabs(tr.A[k][i] - A[k][i]) > 0.04f * sc) return false;
    }
    return true;
}
// the ground under a car: its lowest mesh on the car, less a tyre's sidewall
float groundUnder(uint32_t car, const impact::Pose& P, const float at[3]) {
    nodebeam::Visual nv;
    if (nodebeam::visualNear(at, 4.f, nv) && nv.r > 0.1f) return nv.hub[1] - nv.r;
    float lowest = 0.f;
    for (const PTrack& o : gTracks) {
        if (o.car != car || o.state != 0 || !o.box.ok) continue;
        float c[3], e[3]; carBox(o, c, e);
        lowest = std::min(lowest, c[1] - e[1]);
    }
    return P.pos[1] + lowest - 0.08f;
}
void debrisStep(Debris& d, float dt) {
    if (d.asleep) return;
    const float mass = 6.f;
    const float I = mass * (d.eh[0] * d.eh[0] + d.eh[1] * d.eh[1] + d.eh[2] * d.eh[2]) / 3.f + 1e-3f;
    const int n = std::max(1, std::min(40, (int)std::ceil(dt / 0.004f)));
    const float h = dt / n;
    bool touched = false;
    for (int s = 0; s < n; ++s) {
        d.v[1] -= 9.81f * h;
        for (int i = 0; i < 3; ++i) { d.x[i] += d.v[i] * h; d.w[i] *= 0.9995f; }
        // Q += h [w]x Q, then orthonormal again
        float dQ[3][3];
        for (int c = 0; c < 3; ++c) {
            const float q0 = d.Q[0][c], q1 = d.Q[1][c], q2 = d.Q[2][c];
            dQ[0][c] = d.w[1] * q2 - d.w[2] * q1; dQ[1][c] = d.w[2] * q0 - d.w[0] * q2; dQ[2][c] = d.w[0] * q1 - d.w[1] * q0;
        }
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) d.Q[r][c] += h * dQ[r][c];
        for (int c = 0; c < 3; ++c) {
            for (int p = 0; p < c; ++p) {
                float dot = 0; for (int r = 0; r < 3; ++r) dot += d.Q[r][c] * d.Q[r][p];
                for (int r = 0; r < 3; ++r) d.Q[r][c] -= dot * d.Q[r][p];
            }
            float l = 0; for (int r = 0; r < 3; ++r) l += d.Q[r][c] * d.Q[r][c];
            l = std::sqrt(std::max(l, 1e-12f)); for (int r = 0; r < 3; ++r) d.Q[r][c] /= l;
        }
        // the box's corners on the ground
        for (int k = 0; k < 8; ++k) {
            const float lc[3] = {(k & 1 ? 1.f : -1.f) * d.eh[0], (k & 2 ? 1.f : -1.f) * d.eh[1], (k & 4 ? 1.f : -1.f) * d.eh[2]};
            float r[3]; for (int i = 0; i < 3; ++i) r[i] = d.Q[i][0] * lc[0] + d.Q[i][1] * lc[1] + d.Q[i][2] * lc[2];
            const float py = d.x[1] + r[1];
            if (py >= d.ground) continue;
            touched = true;
            d.x[1] += d.ground - py;
            const float vc[3] = {d.v[0] + d.w[1] * r[2] - d.w[2] * r[1], d.v[1] + d.w[2] * r[0] - d.w[0] * r[2], d.v[2] + d.w[0] * r[1] - d.w[1] * r[0]};
            if (vc[1] >= 0.f) continue;
            // r x n with n = y: (-r2, 0, r0)
            const float rn2 = r[2] * r[2] + r[0] * r[0];
            const float jn = -(1.f + 0.2f) * vc[1] / (1.f / mass + rn2 / I);
            float J[3] = {0.f, jn, 0.f};
            const float vt[3] = {vc[0], 0.f, vc[2]};
            const float vtl = std::sqrt(vt[0] * vt[0] + vt[2] * vt[2]);
            if (vtl > 1e-4f) {
                const float jt = std::min(0.6f * jn, vtl / (1.f / mass + (r[1] * r[1] + 0.5f * rn2) / I));
                J[0] = -jt * vt[0] / vtl; J[2] = -jt * vt[2] / vtl;
            }
            for (int i = 0; i < 3; ++i) d.v[i] += J[i] / mass;
            d.w[0] += (r[1] * J[2] - r[2] * J[1]) / I; d.w[1] += (r[2] * J[0] - r[0] * J[2]) / I; d.w[2] += (r[0] * J[1] - r[1] * J[0]) / I;
        }
    }
    const float v2 = d.v[0] * d.v[0] + d.v[1] * d.v[1] + d.v[2] * d.v[2], w2 = d.w[0] * d.w[0] + d.w[1] * d.w[1] + d.w[2] * d.w[2];
    if (touched && v2 < 0.01f && w2 < 0.02f) d.asleep = true;
}

// the half left on the car (or its loose piece), drawn with the mesh and state it had on the car
void drawOther(PTrack& tr, uint32_t self, const impact::Visual* v) {
    if (tr.lastFrame == gRecFrames) return;
    tr.lastFrame = gRecFrames;
    const double now = impact::now();
    float W[16];
    if (tr.state == 2) {
        impact::Visual cv;
        if (!v) { if (!impact::carVisual(tr.car, cv)) return; v = &cv; }
        if (v->born != tr.born) return;
        // a hit on it since the split takes it off too
        if (impact::energyNear(tr.car, tr.otherC, std::max(0.6f, tr.otherE[0] + 0.3f), tr.tSplit + 0.2) > impact::splitEnergy()) {
            Debris& d = tr.deb;
            std::memcpy(d.c0, tr.otherC, 12); std::memcpy(d.eh, tr.otherE, 12);
            std::memcpy(d.Q, v->pose.rot, 36);
            for (int i = 0; i < 3; ++i) {
                d.x[i] = v->pose.pos[i]; for (int k = 0; k < 3; ++k) d.x[i] += v->pose.rot[i][k] * tr.otherC[k];
                d.v[i] = v->vel[i]; d.w[i] = 0.f;
            }
            d.v[1] += 1.0f;
            const float side = tr.otherC[0] >= 0.f ? 1.f : -1.f;
            for (int i = 0; i < 3; ++i) d.v[i] += side * 1.2f * v->pose.rot[i][0];
            d.w[0] = 2.f; d.w[2] = -3.f * side;
            d.ground = groundUnder(tr.car, v->pose, d.x);
            d.asleep = false;
            tr.state = 3; tr.lastSim = now;
            std::fprintf(stderr, "[damage] car %08x: the other half of a split part fell too\n", tr.car);
        } else {
            const float zero[3] = {0, 0, 0};
            worldOf(v->pose.rot, v->pose.pos, tr.A, tr.t, zero, W);
        }
    }
    if (tr.state == 3) {
        debrisStep(tr.deb, (float)std::min(0.1, std::max(0.0, now - tr.lastSim)));
        tr.lastSim = now;
        worldOf(tr.deb.Q, tr.deb.x, tr.A, tr.t, tr.deb.c0, W);
    }
    // bind its state, draw its half, put the engine's state back
    static DmgDraw od;
    std::memset(&od, 0, sizeof od);
    od.clipOn = 1.f; od.jag = tr.jag;
    for (int i = 0; i < 4; ++i) od.clip[i] = -tr.plane[i];
    const uint32_t keepVb = R.vb[0], keepOff = R.vbOff0, keepStride = R.vbStride0, keepIb = R.ib, keepFvf = R.fvf, keepDecl = R.decl;
    const uint32_t keepTex[2] = {R.tex[0], R.tex[1]};
    auto cmd = [&](Me op, uint32_t a0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {
        Cmd c; c.op = (uint16_t)op; c.self = self; c.a[0] = a0; c.a[1] = a1; c.a[2] = a2; c.a[3] = a3; emit(c);
    };
    R.vb[0] = tr.vb; R.vbOff0 = tr.vbOff; R.vbStride0 = tr.vbStride; R.ib = tr.ib; R.tex[0] = tr.tex[0]; R.tex[1] = tr.tex[1];
    refDraw(); refBuffer(tr.vb); refBuffer(tr.ib);
    cmd(ME_SetStreamSource, 0, tr.vb, tr.vbOff, tr.vbStride);
    cmd(ME_SetIndices, tr.ib);
    if (tr.decl) cmd(ME_SetVertexDeclaration, tr.decl); else cmd(ME_SetFVF, tr.fvf);
    cmd(ME_SetTexture, 0, tr.tex[0]); cmd(ME_SetTexture, 1, tr.tex[1]);
    if (tr.haveMat) { Cmd c; c.op = ME_SetMaterial; c.self = self; c.p[0] = tr.mat; c.len[0] = 68; emit(c); }
    { Cmd c; c.op = ME_SetTransform; c.self = self; c.a[0] = 256; c.p[0] = (const uint8_t*)W; c.len[0] = 64; emit(c); }
    { Cmd c; c.op = ME_DrawIndexedPrimitive; c.self = self; for (int i = 0; i < 6; ++i) c.a[i] = tr.args[i]; c.a[6] = tr.ibInfo[0]; c.a[7] = tr.ibInfo[1];
      c.p[1] = (const uint8_t*)&od; c.len[1] = sizeof od; emit(c); }
    R.vb[0] = keepVb; R.vbOff0 = keepOff; R.vbStride0 = keepStride; R.ib = keepIb; R.fvf = keepFvf; R.decl = keepDecl; R.tex[0] = keepTex[0]; R.tex[1] = keepTex[1];
    cmd(ME_SetStreamSource, 0, keepVb, keepOff, keepStride);
    cmd(ME_SetIndices, keepIb);
    if (keepDecl) cmd(ME_SetVertexDeclaration, keepDecl); else cmd(ME_SetFVF, keepFvf);
    cmd(ME_SetTexture, 0, keepTex[0]); cmd(ME_SetTexture, 1, keepTex[1]);
    if (R.haveMat) { Cmd c; c.op = ME_SetMaterial; c.self = self; c.p[0] = R.mat; c.len[0] = 68; emit(c); }
    { Cmd c; c.op = ME_SetTransform; c.self = self; c.a[0] = 256; c.p[0] = (const uint8_t*)R.world; c.len[0] = 64; emit(c); }
}

// One indexed draw: true when it was emitted here (c is the command as recorded so far).
bool partsDraw(x86::M& m, const uint32_t* a, Cmd& c) {
    if (!impact::detachOn() || R.vs || R.ps) return false;
    const float pos[3] = {R.world[12] / 10.f, R.world[13] / 10.f, R.world[14] / 10.f};
    static impact::Visual v;
    const bool onCar = impact::nearCar(pos, 3.5f, v);
    const uint64_t key = drawKey(a);
    PTrack* tr = nullptr;
    const double tnow = impact::now();
    if (onCar) {
        // a repaired car: what was followed on it is over
        gTracks.erase(std::remove_if(gTracks.begin(), gTracks.end(), [&](const PTrack& t) { return t.car == v.car && t.born != v.born; }), gTracks.end());
        for (PTrack& t : gTracks) if (t.key == key && t.car == v.car) { tr = &t; break; }
    }
    if (!tr) {
        // a loose part is drawn wherever it went: the one of this mesh last drawn onCar here
        float best = 8.f;
        for (PTrack& t : gTracks) {
            if (t.key != key || t.state == 0) continue;
            const float dx = t.lastW[0] - pos[0], dy = t.lastW[1] - pos[1], dz = t.lastW[2] - pos[2];
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d < best) { best = d; tr = &t; }
        }
    }
    static DmgDraw dd;
    if (!tr) {
        if (!onCar) return false;
        if (gTracks.size() >= 600) {
            // make room: what has not been drawn for the longest, of the parts still on their cars
            auto old = gTracks.end();
            for (auto it = gTracks.begin(); it != gTracks.end(); ++it) if (it->state == 0 && (old == gTracks.end() || it->seen < old->seen)) old = it;
            if (old == gTracks.end() || tnow - old->seen < 5.0) return false;
            gTracks.erase(old);
        }
        const MeshBox& b = meshBox(m, a);
        if (!b.ok) return false;
        PTrack t; t.car = v.car; t.key = key; t.box = b; t.born = v.born;
        meshToCar(R.world, v.pose, t.A, t.t);
        gTracks.push_back(t);
        tr = &gTracks.back();
    }
    PTrack& T = *tr;
    T.seen = tnow;
    if (T.state == 0) {
        if (!onCar) return false;
        float A[3][3], t[3];
        meshToCar(R.world, v.pose, A, t);
        if (sameTransform(T, A, t)) {
            std::memcpy(T.A, A, 36); std::memcpy(T.t, t, 12);
            // what drawing it takes, should it be split later
            T.vb = R.vb[0]; T.vbOff = R.vbOff0; T.vbStride = R.vbStride0; T.ib = R.ib; T.fvf = R.fvf; T.decl = R.decl;
            // repainted (the paint shop sprays into the part's texture or gives it a new colour): its scratches are gone
            {
                x86::ComInfo* ti = R.tex[0] ? x86::comInfo(R.tex[0]) : nullptr;
                const uint32_t gen = ti ? ti->gen : 0u;
                if (T.captured && v.nScratches > 0 && impact::painting() && (T.tex[0] != R.tex[0] || T.texGen != gen || (R.haveMat && std::memcmp(T.mat, R.mat, 16) != 0))) {
                    float cc[3], ee[3], lo[3], hi[3];
                    carBox(T, cc, ee);
                    for (int k = 0; k < 3; ++k) { lo[k] = cc[k] - ee[k]; hi[k] = cc[k] + ee[k]; }
                    impact::clearScratches(T.car, lo, hi);
                }
                T.texGen = gen; T.captured = true;
            }
            T.tex[0] = R.tex[0]; T.tex[1] = R.tex[1]; T.haveMat = R.haveMat; std::memcpy(T.mat, R.mat, 68);
            for (int i = 0; i < 6; ++i) T.args[i] = a[i];
            T.ibInfo[0] = c.a[6]; T.ibInfo[1] = c.a[7];
            return false;   // on the car: dents and scratches as usual
        }
        // it moved: did a part fall off onCar it just now
        float cc[3], ee[3];
        carBox(T, cc, ee);
        const double now = impact::now();
        const impact::Fall* f = nullptr;
        for (int i = 0; i < v.nFalls; ++i) {
            const impact::Fall& x = v.falls[i];
            if (now - x.t > 1.5) continue;
            const float dx = x.hit[0] - cc[0], dy = x.hit[1] - cc[1], dz = x.hit[2] - cc[2];
            const float reach = 0.8f + std::max(ee[0], std::max(ee[1], ee[2]));
            if (dx * dx + dy * dy + dz * dz < reach * reach) { f = &x; break; }
        }
        if (!f) return false;   // a door swinging, the bonnet opening
        // well away from its place (a bent mount moves a part a few centimetres, with the car)
        {
            float mv = 0.f;
            for (int k = 0; k < 3; ++k) mv = std::max(mv, std::fabs(t[k] - T.t[k]));
            float sc = 0.f, rot = 0.f;
            for (int k = 0; k < 3; ++k) { sc = std::max(sc, std::fabs(T.A[k][0]) + std::fabs(T.A[k][1]) + std::fabs(T.A[k][2]));
                for (int i = 0; i < 3; ++i) rot = std::max(rot, std::fabs(A[k][i] - T.A[k][i])); }
            if (mv < 0.12f && rot < 0.15f * sc) return false;
        }
        T.state = 1;
        std::memcpy(T.lastW, pos, 12);
        const float h = f->hit[0] - cc[0];
        if (impact::splitOn() && 2.f * ee[0] > 0.9f && ee[0] > 1.5f * ee[1] && ee[0] > 1.5f * ee[2] && std::fabs(h) > 0.15f * ee[0] && T.vb && T.args[5]) {
            // split at its middle across the car: the half that was hit is the part that fell
            const float sg = h > 0.f ? 1.f : -1.f;
            const float ncar[3] = {sg, 0.f, 0.f}, dcar = -sg * cc[0];
            float nm[3], dm = dcar;
            for (int i = 0; i < 3; ++i) { nm[i] = 0; for (int k = 0; k < 3; ++k) nm[i] += T.A[k][i] * ncar[k]; }
            for (int k = 0; k < 3; ++k) dm += ncar[k] * T.t[k];
            const float l = std::sqrt(nm[0] * nm[0] + nm[1] * nm[1] + nm[2] * nm[2]);
            if (l > 1e-6f) {
                for (int i = 0; i < 3; ++i) T.plane[i] = nm[i] / l;
                T.plane[3] = dm / l;
                // mesh units per metre: 1 / l (|A^T n| for a unit n is metres per mesh unit)
                T.jag = 0.03f / l;
                T.state = 2; T.tSplit = now;
                T.otherC[0] = cc[0] - sg * 0.5f * ee[0]; T.otherC[1] = cc[1]; T.otherC[2] = cc[2];
                T.otherE[0] = 0.5f * ee[0]; T.otherE[1] = ee[1]; T.otherE[2] = ee[2];
            }
        }
        std::fprintf(stderr, "[damage] car %08x: a part fell off (%.2f x %.2f x %.2f m at %.2f %.2f %.2f)%s\n", T.car, 2 * ee[0], 2 * ee[1], 2 * ee[2],
                     cc[0], cc[1], cc[2], T.state == 2 ? ", split in two" : "");
        // the other halves of the same part (its other meshes) split with it
        if (T.state == 2)
            for (PTrack& o : gTracks) {
                if (&o == &T || o.car != T.car || o.state != 0 || !o.box.ok) continue;
                float oc[3], oe[3]; carBox(o, oc, oe);
                if (std::fabs(oc[0] - cc[0]) < 0.1f && std::fabs(oc[1] - cc[1]) < 0.1f && std::fabs(oc[2] - cc[2]) < 0.1f && std::fabs(oe[0] - ee[0]) < 0.1f) {
                    const float sg = h > 0.f ? 1.f : -1.f, ncar[3] = {sg, 0.f, 0.f};
                    float nm[3], dm = -sg * cc[0];
                    for (int i = 0; i < 3; ++i) { nm[i] = 0; for (int k = 0; k < 3; ++k) nm[i] += o.A[k][i] * ncar[k]; }
                    for (int k = 0; k < 3; ++k) dm += ncar[k] * o.t[k];
                    const float l = std::sqrt(nm[0] * nm[0] + nm[1] * nm[1] + nm[2] * nm[2]);
                    if (l < 1e-6f || !o.vb || !o.args[5]) continue;
                    for (int i = 0; i < 3; ++i) o.plane[i] = nm[i] / l;
                    o.plane[3] = dm / l; o.jag = 0.03f / l;
                    o.state = 2; o.tSplit = now;
                    std::memcpy(o.otherC, T.otherC, 12); std::memcpy(o.otherE, T.otherE, 12);
                }
            }
    }
    // the part that fell: the game's loose body
    std::memcpy(T.lastW, pos, 12);
    std::memset(&dd, 0, sizeof dd);
    if (T.state >= 2) {
        dd.clipOn = 1.f; dd.jag = T.jag;
        std::memcpy(dd.clip, T.plane, 16);
        c.p[1] = (const uint8_t*)&dd; c.len[1] = sizeof dd;
    }
    emit(c);
    if (T.state >= 2) drawOther(T, c.self, onCar ? &v : nullptr);
    return true;
}

// the halves left on a car are drawn with the car (after any draw of it), so they show while the
// part that fell is out of sight
void partsWithCar(uint32_t self) {
    if (!impact::detachOn() || gTracks.empty()) return;
    const float pos[3] = {R.world[12] / 10.f, R.world[13] / 10.f, R.world[14] / 10.f};
    static impact::Visual v;
    if (!impact::nearCar(pos, 3.5f, v)) return;
    for (PTrack& t : gTracks) if (t.car == v.car && t.born == v.born && t.state >= 2 && t.lastFrame != gRecFrames) drawOther(t, self, &v);
}

// A brake disc that is hot glows (src/car_fx.cpp): a mesh on a hot car whose box (in the car's
// frame) sits at a wheel, as thin as a disc (under 9 cm) and 35-85 % of the wheel across, takes
// that wheel's disc temperature as its own light: from 450 deg C dull red, orange by 800, yellow
// toward 1000 (a black body's colours, by eye).
bool glowDraw(x86::M& m, const uint32_t* a, DmgDraw& dd) {
    if (!R.worldKnown) return false;
    const float pos[3] = {R.world[12] / 10.f, R.world[13] / 10.f, R.world[14] / 10.f};
    static fx::HotCar hc;
    if (!fx::hotCarNear(pos, 3.5f, hc) || hc.heat.hottest < 450.f) return false;
    const MeshBox& b = meshBox(m, a);
    if (!b.ok) return false;
    const float* W = R.world;
    float A[3][3], t[3];
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < 3; ++i) { float s = 0; for (int j = 0; j < 3; ++j) s += hc.rot[j][k] * W[i * 4 + j] / 10.f; A[k][i] = s; }
        float s = 0; for (int j = 0; j < 3; ++j) s += hc.rot[j][k] * (W[12 + j] / 10.f - hc.pos[j]);
        t[k] = s;
    }
    float c[3], e[3];
    for (int k = 0; k < 3; ++k) {
        c[k] = t[k]; e[k] = 0;
        for (int i = 0; i < 3; ++i) { c[k] += A[k][i] * 0.5f * (b.lo[i] + b.hi[i]); e[k] += std::fabs(A[k][i]) * 0.5f * (b.hi[i] - b.lo[i]); }
    }
    for (int w = 0; w < hc.heat.n; ++w) {
        const float R0 = hc.heat.discR[w] > 0.1f ? hc.heat.discR[w] : 0.3f;
        const float* mt = hc.heat.disc[w];
        if (std::fabs(c[1] - mt[1]) > 0.25f || std::fabs(c[2] - mt[2]) > 0.25f || std::fabs(c[0] - mt[0]) > 0.35f) continue;
        if (2.f * e[0] > 0.09f) continue;
        const float dia = 2.f * std::max(e[1], e[2]);
        if (dia < 0.7f * R0 || dia > 1.7f * R0) continue;
        const float T = hc.heat.temp[w];
        if (T < 450.f) return false;
        static int told = 0;
        if (told < 4) { ++told; std::fprintf(stderr, "[car-fx] a disc glows: car %08x wheel %d at %.0f deg C (mesh %.2f x %.2f x %.2f m at %.2f %.2f %.2f)\n",
                                           hc.car, w, T, 2 * e[0], 2 * e[1], 2 * e[2], c[0], c[1], c[2]); }
        const float u = std::min(1.f, (T - 450.f) / 550.f);
        dd.glow[0] = 1.2f * std::pow(u, 0.6f);
        dd.glow[1] = 0.7f * std::pow(u, 1.8f);
        dd.glow[2] = 0.25f * std::pow(u, 4.f);
        return true;
    }
    return false;
}

// Whether this indexed draw is a node-beam wheel's: its world translation within 0.35 m of a hub the
// physics set this step, and the mesh the size of that tyre (its vertices out to about the radius
// from the origin, the axle along the mesh's x). The first few of each are logged.
bool tyreDraw(x86::M& m, const uint32_t* a, nodebeam::Visual& vis) {
    // The renderer's world is 10x the physics' (a draw at the camera's (-6265, 87, 3080) follows a
    // hub at (-625.8, 5.8, 304.3)); both scales are tried, the one that finds a hub kept.
    const float raw[3] = {R.world[12], R.world[13], R.world[14]};
    float units = 10.f;
    float pos[3] = {raw[0] / units, raw[1] / units, raw[2] / units};
    // within 2.5 m: the hubs worked out from the physics land about twice as far from the car's middle
    // as its wheels are drawn (the first run: a 2.9 m track), so a tyre takes its nearest hub; only
    // a tyre-shaped mesh (below) is bent, so nothing else near a car is touched
    bool found = nodebeam::visualNear(pos, 2.5f, vis);
    if (!found) { units = 1.f; pos[0] = raw[0]; pos[1] = raw[1]; pos[2] = raw[2]; found = nodebeam::visualNear(pos, 0.35f, vis); }
    // the mesh's own units: the world matrix may scale it (a wheel scaled by its car), so the physics'
    // radius, deflection and bins go through the render's units and then that scale
    if (found) {
        const float sc = std::sqrt(R.world[0] * R.world[0] + R.world[1] * R.world[1] + R.world[2] * R.world[2]);
        vis.units = sc > 1e-4f && std::isfinite(sc) ? units / sc : units;
    }
    else { pos[0] = raw[0] / 10.f; pos[1] = raw[1] / 10.f; pos[2] = raw[2] / 10.f; }
    if (!found) {
        // diagnostics: over each 20000 draws, the draw that came closest to a hub (the first 30 times)
        static uint64_t draws = 0; static int told = 0;
        static float minD = 1e30f, minPos[3], minHub[3];
        if (told < 30) {
            float d, hub[3];
            if (nodebeam::nearestHub(pos, d, hub) && d < minD) { minD = d; std::memcpy(minPos, pos, 12); std::memcpy(minHub, hub, 12); }
            if (++draws % 20000 == 0 && minD < 1e29f) {
                ++told;
                std::fprintf(stderr, "[nodebeam] no tyre: the closest draw (%.2f %.2f %.2f) was %.2f m from a hub (%.2f %.2f %.2f)\n",
                             minPos[0], minPos[1], minPos[2], minD, minHub[0], minHub[1], minHub[2]);
                minD = 1e30f;
            }
        }
        return false;
    }
    // the mesh: the vertex range [base + minIndex, + numVertices) of stream 0 (position first)
    static std::map<uint64_t, std::pair<float, float>> seen;   // (vb, range) -> a tyre's inner share of its radius (its rim), or -1: not a tyre; its outer radius
    const uint64_t key = (uint64_t)R.vb[0] << 32 ^ (uint64_t)(a[1] + a[2]) << 12 ^ a[3];
    auto it = seen.find(key);
    if (it == seen.end()) {
        x86::ComInfo* vb = R.vb[0] ? x86::comInfo(R.vb[0]) : nullptr;
        float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f}, rmax = 0, rmin = 1e9f;
        const uint32_t n = std::min<uint32_t>(a[3], 20000), stride = R.vbStride0;
        bool ok = vb && vb->data && stride >= 12 && n > 0;
        for (uint32_t i = 0; ok && i < n; ++i) {
            const uint32_t at = vb->data + R.vbOff0 + stride * (uint32_t)((int32_t)a[1] + (int32_t)(a[2] + i));
            if (at + 12 > vb->data + vb->bytes) break;
            const float v[3] = {m.rf(at), m.rf(at + 4), m.rf(at + 8)};
            for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], v[k]); hi[k] = std::max(hi[k], v[k]); }
            const float rv = std::sqrt(v[1] * v[1] + v[2] * v[2]);
            rmax = std::max(rmax, rv); rmin = std::min(rmin, rv);
        }
        // a tyre: thinnest along x, out to 0.85..1.15 of the physics radius in y and z
        const float ex = hi[0] - lo[0], ey = hi[1] - lo[1], ez = hi[2] - lo[2];
        const float rr = vis.r * vis.units;   // the tyre's radius in the mesh's units
        // and a ring, not a disc: a rim's spokes and hub reach in to the axle, a tyre stops at its bead
        const bool tyre = ok && ex < 0.8f * std::min(ey, ez) && rmax > 0.6f * rr && rmax < 1.4f * rr && rmin > 0.45f * rmax;
        // its inner edge (the bead, where the rim is): what the bending must not pass
        const float rimShare = rmax > 0.f ? std::max(0.35f, std::min(0.92f, rmin / rmax)) : 0.62f;
        it = seen.emplace(key, std::make_pair(tyre ? rimShare : -1.f, rmax)).first;
        static int told = 0;
        if (told++ < 24)
            std::fprintf(stderr, "[nodebeam] draw at (%.2f %.2f %.2f), hub (%.2f %.2f %.2f): mesh %u verts, extent %.3f %.3f %.3f, out to %.3f (tyre r %.3f) -> %s\n",
                         pos[0], pos[1], pos[2], vis.hub[0], vis.hub[1], vis.hub[2], a[3], ex, ey, ez, rmax, rr, tyre ? "bent" : "left alone");
        if (tyre) {
            static int toldT = 0;
            if (toldT++ < 12) std::fprintf(stderr, "[nodebeam] a tyre mesh: %u verts, out to %.3f, in to %.3f (rim share %.2f), radius %.3f in its units\n", a[3], rmax, rmin, rimShare, rr);
        }
    }
    if (it->second.first < 0.f) return false;
    vis.rim = it->second.first;
    // the drawn tyre's own radius (a mesh need not match the physics' wheel size), so the flattening
    // starts at its tread and the rim share is of it
    if (vis.units > 0.f) vis.r = it->second.second / vis.units;
    return true;
}

void emit(Cmd& c) {
    if (!gThreaded) { exec(c, nullptr); return; }
    for (int i = 0; i < 2; ++i) if (c.p[i]) { c.off[i] = blobPut(c.p[i], c.len[i]); c.p[i] = nullptr; }
    gRec.cmds.push_back(c);
}
void submit(bool wait);
template <class F> void syncCall(F&& fn) {
    if (!gThreaded) { fn(); return; }
    Cmd c; c.op = OP_CALL; c.a[0] = (uint32_t)gRec.calls.size();
    gRec.calls.emplace_back(std::forward<F>(fn));
    gRec.cmds.push_back(c);
    submit(true);
}
void markGpuRec(uint32_t tex) { gRecGpu.insert(tex); }

// A texture the engine changed since GL had it: its levels for an upload (copied, or pointed at)
bool texSnap(uint32_t obj, bool copy, TexUp& u) {
    if (!obj || gRecGpu.count(obj)) return false;
    x86::ComInfo* ci = x86::comInfo(obj);
    if (!ci) return false;
    const bool isCube = ci->iface == "IDirect3DCubeTexture9";
    if (!isCube && ci->iface != "IDirect3DTexture9") { warnOnce("SetTexture with a " + ci->iface); return false; }
    static const bool noCache = std::getenv("D3D9GL_NOCACHE") != nullptr;
    auto it = gRecTexGen.find(obj);
    if (it != gRecTexGen.end() && it->second == ci->gen && !noCache) return false;
    gRecTexGen[obj] = ci->gen;
    u.obj = obj; u.cube = isCube; u.fmt = ci->format; u.w = ci->width; u.h = ci->height; u.gen = ci->gen;
    u.ciLevels = ci->levels; u.written = (uint32_t)ci->hostLevels.size();
    // levels from 0 that the engine wrote, as one complete chain
    int levels = 0;
    const int faces = isCube ? 6 : 1;
    for (uint32_t lv = 0; lv < ci->levels && lv < 16; ++lv) {
        bool any = false;
        for (int f = 0; f < faces; ++f) if (ci->hostLevels.count(f * 32 + lv)) any = true;
        if (!any) break;
        levels = (int)lv + 1;
    }
    u.levels = levels;
    for (int lv = 0; lv < levels; ++lv)
        for (int f = 0; f < faces; ++f) {
            uint32_t pitch = 0;
            const uint8_t* const src = x86::comLevelHost(obj, (uint32_t)(f * 32 + lv), &pitch);
            if (!src) continue;
            TexLv e; e.lv = (uint32_t)lv; e.f = (uint32_t)f; e.pitch = pitch;
            if (copy) e.off = blobPut(src, x86::comLevelBytes(*ci, (uint32_t)lv, nullptr));
            else e.ptr = src;
            u.lv.push_back(e);
        }
    return true;
}
void refTexture(uint32_t obj) {
    if (!obj) return;
    if (!gThreaded) { TexUp u; if (texSnap(obj, false, u)) uploadTexture(u, nullptr); return; }
    TexUp u;
    if (!texSnap(obj, true, u)) return;
    Cmd c; c.op = OP_TEXDATA; c.a[0] = (uint32_t)gRec.tex.size();
    gRec.tex.push_back(std::move(u));
    gRec.cmds.push_back(c);
}
void ensureTextureNow(uint32_t obj) { TexUp u; if (texSnap(obj, false, u)) uploadTexture(u, nullptr); }
// A buffer the engine wrote since GL had it: all of it (new, or resized) or the span it locked
void refBuffer(uint32_t obj) {
    if (!obj) return;
    x86::ComInfo* ci = x86::comInfo(obj);
    if (!ci || !ci->data) return;
    auto it = gRecBuf.find(obj);
    const bool fresh = it == gRecBuf.end();
    RecBuf& b = fresh ? gRecBuf[obj] : it->second;
    const uint8_t* base = x86::space().base + ci->data;
    BufUp u; u.obj = obj;
    if (fresh || b.bytes != ci->bytes) {
        u.whole = true; u.bytes = ci->bytes; u.len = ci->bytes;
        b.gen = ci->gen; b.bytes = ci->bytes;
    } else if (b.gen != ci->gen) {
        // only what was locked since: the engine appends small pieces to
        // large dynamic buffers, and sending the whole buffer each time cost
        // more than the frame
        b.gen = ci->gen;
        if (ci->dirtyHi > ci->dirtyLo) { u.lo = ci->dirtyLo; u.len = ci->dirtyHi - ci->dirtyLo; }
        else { ci->dirtyLo = 0xffffffffu; ci->dirtyHi = 0; ci->lockOr = 0; ci->lockAnd = 0xffffffffu; return; }
        u.mode = (ci->lockOr & 0x2000) ? 1 : (ci->lockAnd & 0x1000) ? 2 : 0;
    } else return;
    ci->dirtyLo = 0xffffffffu; ci->dirtyHi = 0; ci->lockOr = 0; ci->lockAnd = 0xffffffffu;
    const uint8_t* src = base + (u.whole ? 0 : u.lo);
    if (!gThreaded) { u.ptr = src; uploadBuffer(u, nullptr); return; }
    u.off = blobPut(src, u.len);
    Cmd c; c.op = OP_BUFDATA; c.a[0] = (uint32_t)gRec.buf.size();
    gRec.buf.push_back(u);
    gRec.cmds.push_back(c);
}
void refDraw() { for (int i = 0; i < 8; ++i) if (R.tex[i]) refTexture(R.tex[i]); }
void refStreams() { for (int s = 0; s < 16; ++s) if (R.vb[s]) refBuffer(R.vb[s]); }
// a surface the engine renders into: what GL needs of it, once
void noteSurf(uint32_t s) {
    if (!s || gRecSurf.count(s)) return;
    x86::ComInfo* ci = x86::comInfo(s);
    if (!ci) return;
    gRecSurf.insert(s);
    SurfInfo si; si.w = ci->width; si.h = ci->height; si.parent = ci->parent; si.sub = ci->sub; si.fmt = ci->format;
    if (ci->parent) if (x86::ComInfo* ti = x86::comInfo(ci->parent)) {
        si.hasParent = 1; si.pw = ti->width; si.ph = ti->height; si.pcube = ti->iface == "IDirect3DCubeTexture9"; si.fmt = ti->format;
    }
    Cmd c; c.op = OP_SURFINFO; c.self = s; c.p[0] = (const uint8_t*)&si; c.len[0] = sizeof si;
    emit(c);
}

uint32_t queryResult(uint32_t self);
void queryIssue(uint32_t self, uint32_t flags, uint32_t seq) {
    Query& q = gQueries[self];
    if (q.type != 9) { q.issued = true; return; }
    if (!q.id) glGenQueries(1, &q.id);
    if (flags & 2) {          // D3DISSUE_BEGIN
        if (gActiveQuery && gActiveQuery != &q) { glEndQuery(kOcclusionTarget); gActiveQuery->active = false; }
        bindTarget();
        glBeginQuery(kOcclusionTarget, q.id); q.active = true; q.pixels = 0; gActiveQuery = &q;
    } else if (flags & 1) {   // D3DISSUE_END
        if (q.active) { glEndQuery(kOcclusionTarget); q.active = false; if (gActiveQuery == &q) gActiveQuery = nullptr; }
        q.issued = true; q.seq = seq; q.pending = gThreaded;
    }
}
// (the GL thread, after a batch: the results GL has by now, for the recorder)
void queryPublish() {
    for (auto& kv : gQueries) {
        Query& q = kv.second;
        if (!q.pending || q.active || !q.id) continue;
        GLuint avail = 0;
        glGetQueryObjectuiv(q.id, GL_QUERY_RESULT_AVAILABLE, &avail);
        if (!avail) continue;
        q.pending = false;
        const uint32_t v = queryResult(kv.first);
        std::lock_guard<std::mutex> lk(gTmu);
        gQPub[kv.first] = QueryPub{q.seq, v};
    }
}
uint32_t queryResult(uint32_t self) {
    // the result is waited for, so it is always ready
    Query& q = gQueries[self];
    uint32_t v = 1;
    if (q.type == 9 && q.id && q.issued) {
        GLuint r = 0;
        glGetQueryObjectuiv(q.id, GL_QUERY_RESULT, &r);
#if defined(SLRR_GL_DESKTOP)
        v = r;
#else
        v = r ? (uint32_t)std::max<uint64_t>(q.pixels, 1) : 0;
#endif
    }
    return v;
}
void createDevice(x86::M& m, const uint32_t* a) {
    // the device object is in the out-parameter; its size was recorded by x86com
    const uint32_t devObj = m.r32(a[5]);
    x86::ComInfo* di = x86::comInfo(devObj);
    int w = di && di->width ? (int)di->width : 800, h = di && di->height ? (int)di->height : 600;
    if (a[4]) gWantFullscreen = m.r32(a[4] + 32) == 0;   // D3DPRESENT_PARAMETERS.Windowed
    std::fprintf(stderr, "[d3d9gl] device %dx%d%s\n", w, h, gWantFullscreen ? " full screen" : "");
    defaults();
    glBindFramebuffer(GL_FRAMEBUFFER, gFbo);
    makeBackBuffer(w, h);
    gTargetDirty = true;
}
void resetDevice(x86::M& m, const uint32_t* a) {
    // (D3DPRESENT_PARAMETERS*): a new back buffer size, everything else default again
    const int w = (int)m.r32(a[0]), h = (int)m.r32(a[0] + 4);
    gWantFullscreen = m.r32(a[0] + 32) == 0;
    std::fprintf(stderr, "[d3d9gl] reset %dx%d%s\n", w, h, gWantFullscreen ? " full screen" : "");
    defaults();
    makeBackBuffer(w > 0 ? w : gW, h > 0 ? h : gH);
    gTargetDirty = true;
}

// ---- recording (the engine's thread)
void rec(x86::M& m, uint32_t self, x86::ComInfo& ci, Me me, const uint32_t* a) {
    if (me == ME_Release) {
        if (ci.refs == 0) {
            // (x86com keeps every object: a surface released while it is still the target stays
            // described; textures and buffers are uploaded again if used again, as GL lets them go)
            gRecTexGen.erase(self); gRecBuf.erase(self); gRecGpu.erase(self);
            Cmd c; c.op = OP_RELEASE; c.self = self; emit(c);
        }
        return;
    }
    if (me == ME_CreateDevice) { syncCall([&] { createDevice(m, a); }); return; }
    if (ci.iface == "IDirect3DQuery9") {
        RecQuery& rq = gRecQ[self];
        if (me == ME_Issue) {
            if (a[0] & 1) rq.seq++;   // D3DISSUE_END: the result to come
            Cmd c; c.op = OP_ISSUE; c.self = self; c.a[0] = a[0]; c.a[1] = rq.seq; emit(c);
        } else if (me == ME_GetData) {
            // (pData, size, flags)
            uint32_t v = 1;
            static const bool det = x86::detMode();
            if (!gThreaded || det || rq.type != 9 || !rq.seq) {
                // in place, a deterministic run (the answer is part of the run), not an occlusion
                // query, or not issued: the result now, waited for
                if (rq.type == 9 && rq.seq) { syncCall([&] { v = queryResult(self); }); if (gThreaded) gSyncs++; }
            } else {
                bool ready = false;
                {
                    std::lock_guard<std::mutex> lk(gTmu);
                    auto it = gQPub.find(self);
                    if (it != gQPub.end() && it->second.seq == rq.seq) { v = it->second.v; ready = true; }
                }
                // (asked again and again within a frame: someone waits for it - give it)
                if (!ready && ++rq.polls > 64) { syncCall([&] { v = queryResult(self); }); gSyncs++; ready = true; }
                if (!ready) { m.eax = 1; return; }   // S_FALSE: not yet
                rq.polls = 0;
            }
            if (a[0] && a[1] >= 4) m.w32(a[0], v);
            m.eax = 0;
        }
        return;
    }
    if (ci.iface != "IDirect3DDevice9") return;
    Cmd c; c.op = (uint16_t)me; c.self = self;
    switch (me) {
    case ME_CreateTexture: case ME_CreateCubeTexture: {
        // (w, h, levels, usage, format, pool, out) / (edge, levels, usage, format, pool, out)
        const bool cube = me == ME_CreateCubeTexture;
        const uint32_t usage = cube ? a[2] : a[3], fmt = cube ? a[3] : a[4], out = cube ? a[5] : a[6];
        const uint32_t obj = out ? m.r32(out) : 0;
        if (obj && (usage & 1)) {
            gRecGpu.insert(obj);
            c.op = OP_GPUTEX; c.self = obj; c.a[0] = a[0]; c.a[1] = cube ? a[0] : a[1]; c.a[2] = cube;
            emit(c);
        }
        if (obj && (usage & 2 || isDepthFormat(fmt))) warnOnce("depth texture (shadow map?) created");
        return;
    }
    case ME_CreateVertexShader: {
        const uint32_t o = a[1] ? m.r32(a[1]) : 0;
        uint32_t n = 0; while (n < 65536 && m.r32(a[0] + 4 * n) != 0x0000ffffu) ++n;
        if (o) { c.self = o; c.p[0] = m.p(a[0]); c.len[0] = (n + 1) * 4; emit(c); }
        if (const char* d = std::getenv("D3D9GL_SHADER_DUMP")) {
            char path[512]; std::snprintf(path, sizeof path, "%s/vs_%08x.bin", d, o);
            if (FILE* f = std::fopen(path, "wb")) { std::fwrite(m.p(a[0]), 4, n + 1, f); std::fclose(f); }
        }
        return;
    }
    case ME_CreateQuery: { const uint32_t o = a[1] ? m.r32(a[1]) : 0; if (o) { gRecQ[o] = RecQuery{a[0], 0, 0}; c.self = o; c.a[0] = a[0]; emit(c); } return; }
    case ME_GetBackBuffer: { const uint32_t o = m.r32(a[3]); if (o) { c.self = o; emit(c); } return; }
    case ME_GetRenderTarget: { const uint32_t o = m.r32(a[1]); if (o) { c.self = o; emit(c); } return; }
    case ME_GetDepthStencilSurface: { const uint32_t o = m.r32(a[0]); if (o) { c.self = o; emit(c); } return; }
    case ME_SetRenderTarget: if (a[0] == 0) noteSurf(a[1]); c.a[0] = a[0]; c.a[1] = a[1]; emit(c); return;
    case ME_SetDepthStencilSurface: noteSurf(a[0]); c.a[0] = a[0]; emit(c); return;
    case ME_SetTexture: if (a[0] < 8) R.tex[a[0]] = a[1]; c.a[0] = a[0]; c.a[1] = a[1]; emit(c); return;
    case ME_SetStreamSource: if (a[0] < 16) R.vb[a[0]] = a[1]; if (a[0] == 0) { R.vbOff0 = a[2]; R.vbStride0 = a[3]; } c.a[0] = a[0]; c.a[1] = a[1]; c.a[2] = a[2]; c.a[3] = a[3]; emit(c); return;
    case ME_SetIndices: R.ib = a[0]; c.a[0] = a[0]; emit(c); return;
    case ME_SetRenderState: case ME_LightEnable: case ME_SetFVF: case ME_SetVertexDeclaration: case ME_SetVertexShader:
    case ME_SetPixelShader: case ME_SetTextureStageState: case ME_SetSamplerState:
        if (me == ME_SetFVF) { R.fvf = a[0]; R.decl = 0; }
        else if (me == ME_SetVertexDeclaration) { R.decl = a[0]; if (a[0]) R.fvf = 0; }
        else if (me == ME_SetVertexShader) R.vs = a[0];
        else if (me == ME_SetPixelShader) R.ps = a[0];
        c.a[0] = a[0]; c.a[1] = a[1]; c.a[2] = a[2]; emit(c); return;
    case ME_SetTransform: case ME_MultiplyTransform:
        if (a[0] == 256) {
            if (me == ME_SetTransform) { std::memcpy(R.world, m.p(a[1]), 64); R.worldKnown = true; } else R.worldKnown = false;
        }
        // diagnostics (nodebeam_log): which transforms carry a translation near a node-beam hub
        if (nodebeam::visualsOn()) {
            static int told = 0;
            const float* T = (const float*)m.p(a[1]);
            if (told < 40 && T) {
                const float pos[3] = {T[12] / 10.f, T[13] / 10.f, T[14] / 10.f};
                float d, hub[3];
                if (nodebeam::nearestHub(pos, d, hub) && d < 3.f) {
                    ++told;
                    std::fprintf(stderr, "[nodebeam] transform %u (%s) at (%.2f %.2f %.2f), %.2f m from hub (%.2f %.2f %.2f)\n", a[0],
                                 me == ME_SetTransform ? "set" : "multiply", pos[0], pos[1], pos[2], d, hub[0], hub[1], hub[2]);
                }
            }
            if (a[0] == 2 && me == ME_SetTransform && T) {
                // the camera: the view's inverse translation (rows are the camera's axes)
                static int toldV = 0;
                const float cx = -(T[12] * T[0] + T[13] * T[1] + T[14] * T[2]);
                const float cy = -(T[12] * T[4] + T[13] * T[5] + T[14] * T[6]);
                const float cz = -(T[12] * T[8] + T[13] * T[9] + T[14] * T[10]);
                const float cam[3] = {cx, cy, cz};
                float d, hub[3];
                if (toldV < 6 && nodebeam::nearestHub(cam, d, hub)) {
                    ++toldV;
                    std::fprintf(stderr, "[nodebeam] camera at (%.2f %.2f %.2f), nearest hub %.2f m (%.2f %.2f %.2f)\n", cx, cy, cz, d, hub[0], hub[1], hub[2]);
                }
            }
        }
        c.a[0] = a[0]; c.p[0] = m.p(a[1]); c.len[0] = 64; emit(c); return;
    case ME_SetMaterial: c.p[0] = m.p(a[0]); c.len[0] = 68; std::memcpy(R.mat, m.p(a[0]), 68); R.haveMat = true; emit(c); return;
    case ME_SetLight: if (a[0] < 8) { c.a[0] = a[0]; c.p[0] = m.p(a[1]); c.len[0] = 104; emit(c); } else warnOnce("light index >= 8"); return;
    case ME_SetViewport: c.p[0] = m.p(a[0]); c.len[0] = 24; emit(c); return;
    case ME_SetScissorRect: c.p[0] = m.p(a[0]); c.len[0] = 16; emit(c); return;
    case ME_SetVertexShaderConstantF: {
        // (start, data, count)
        const uint32_t n = a[0] < 256 ? std::min<uint32_t>(a[2], 256 - a[0]) : 0;
        c.a[0] = a[0]; c.a[2] = n;
        if (n) { c.p[0] = m.p(a[1]); c.len[0] = n * 16; }
        emit(c);
        return;
    }
    case ME_CreateVertexDeclaration: {
        const uint32_t o = a[1] ? m.r32(a[1]) : 0;
        if (!o) return;
        std::vector<DeclEl> els;
        for (uint32_t p2 = a[0]; els.size() < 64; p2 += 8) {
            DeclEl e; e.stream = m.r16(p2); e.offset = m.r16(p2 + 2); e.type = m.r8(p2 + 4); e.method = m.r8(p2 + 5); e.usage = m.r8(p2 + 6); e.index = m.r8(p2 + 7);
            if (e.stream == 0xff) break;
            els.push_back(e);
        }
        c.self = o; c.a[0] = (uint32_t)els.size();
        if (!els.empty()) { c.p[0] = (const uint8_t*)els.data(); c.len[0] = (uint32_t)(els.size() * sizeof(DeclEl)); }
        emit(c);
        return;
    }
    case ME_Clear:
        if (!gDrawOn) return;
        for (int i = 0; i < 6; ++i) c.a[i] = a[i];
        if (a[0] && a[1]) { c.p[0] = m.p(a[1]); c.len[0] = a[0] * 16; }
        emit(c);
        return;
    case ME_DrawIndexedPrimitive: {
        if (!gDrawOn) return;
        refDraw(); refStreams(); refBuffer(R.ib);
        for (int i = 0; i < 6; ++i) c.a[i] = a[i];
        x86::ComInfo* ib = R.ib ? x86::comInfo(R.ib) : nullptr;
        c.a[6] = ib != nullptr; c.a[7] = ib && ib->format == FMT_INDEX32;
        // a node-beam wheel's tyre: drawn at that wheel's hub (src/nodebeam_tyre.h)
        static nodebeam::Visual vis;
        if (R.worldKnown && nodebeam::visualsOn() && tyreDraw(m, a, vis)) { c.p[0] = (const uint8_t*)&vis; c.len[0] = sizeof vis; }
        else if (R.worldKnown && impact::on() && partsDraw(m, a, c)) return;
        else if (R.worldKnown) {
            static DmgDraw dd;
            const bool dmg = impact::visualOn() && damageDraw(dd);
            if (!dmg) std::memset(&dd, 0, sizeof dd);
            const bool hot = glowDraw(m, a, dd);
            if (dmg || hot) { c.p[1] = (const uint8_t*)&dd; c.len[1] = sizeof dd; }
        }
        emit(c);
        if (R.worldKnown && impact::on()) partsWithCar(c.self);
        return;
    }
    case ME_DrawPrimitive:
        if (!gDrawOn) return;
        refDraw(); refStreams();
        c.a[0] = a[0]; c.a[1] = a[1]; c.a[2] = a[2];
        emit(c);
        return;
    case ME_DrawPrimitiveUP: case ME_DrawIndexedPrimitiveUP: {
        // DrawPrimitiveUP(type, prims, data, stride)
        // DrawIndexedPrimitiveUP(type, minIndex, numVertices, prims, indices, indexFormat, data, stride)
        if (!gDrawOn) return;
        refDraw();
        const bool indexed = me == ME_DrawIndexedPrimitiveUP;
        for (int i = 0; i < 8; ++i) c.a[i] = a[i];
        const uint32_t type = a[0], prims = indexed ? a[3] : a[1];
        const uint32_t data = indexed ? a[6] : a[2], stride = indexed ? a[7] : a[3];
        if (prims && data) {
            const uint32_t nidx = vertsFor(type, prims);
            const uint32_t nverts = indexed ? a[1] + a[2] : nidx;
            c.p[0] = m.p(data); c.len[0] = nverts * stride;
            if (indexed) { c.p[1] = m.p(a[4]); c.len[1] = nidx * (a[5] == FMT_INDEX32 ? 4 : 2); }
        }
        emit(c);
        return;
    }
    case ME_Present:
        gRecFrames++;
        emit(c);
        if (gPresent) gPresent(gRecFrames, gPresentUser);
        if (gFrameSent != gRecFrames) { submit(false); gFrameSent = gRecFrames; }   // (the host normally sent it, with its presenting)
        return;
    case ME_StretchRect: case ME_UpdateSurface: {
        const bool point = me == ME_UpdateSurface;
        syncCall([&] { gpuCopy(m, a, point); });
        if (gThreaded) gSyncs++;
        return;
    }
    case ME_LockRect: {
        // the engine reading or writing a texture GL alone has up to date
        if (gThreaded) return;
        static const bool rtlog = std::getenv("D3D9GL_RTLOG") != nullptr;
        if (!rtlog) return;
        const uint32_t tex = ci.parent && ci.iface == "IDirect3DSurface9" ? ci.parent : self;
        auto it = gTex.find(tex);
        static std::set<uint32_t> said;
        if (it != gTex.end() && it->second.gpu && said.insert(tex).second)
            std::fprintf(stderr, "[rt] LockRect on %08x, a texture GL alone has (%s %ux%u)\n", tex, ci.iface.c_str(), ci.width, ci.height);
        return;
    }
    case ME_UpdateTexture: warnOnce("UpdateTexture"); return;
    case ME_ColorFill: warnOnce("ColorFill"); return;
    case ME_GetRenderTargetData: warnOnce("GetRenderTargetData"); return;
    case ME_Reset: syncCall([&] { resetDevice(m, a); }); return;
    default: return;
    }
}

// ---- executing (the GL thread)
uint32_t rd32(const uint8_t* p, int k) { uint32_t v; std::memcpy(&v, p + 4 * k, 4); return v; }
void exec(const Cmd& c, const Frame* f) {
    const uint8_t* P0 = c.p[0] ? c.p[0] : (f && c.len[0] ? f->blob.data() + c.off[0] : nullptr);
    const uint8_t* P1 = c.p[1] ? c.p[1] : (f && c.len[1] ? f->blob.data() + c.off[1] : nullptr);
    const uint32_t* a = c.a;
    switch (c.op) {
    case OP_TEXDATA: uploadTexture(f->tex[a[0]], f->blob.data()); return;
    case OP_BUFDATA: uploadBuffer(f->buf[a[0]], f->blob.data()); return;
    case OP_SURFINFO: { SurfInfo si; std::memcpy(&si, P0, sizeof si); gSurfInfo[c.self] = si; return; }
    case OP_CALL: f->calls[a[0]](); return;
    case OP_RELEASE: {
        auto t = gTex.find(c.self);
        if (t != gTex.end()) {
            // The framebuffers made for it go too. GL hands the name to the next texture made,
            // and an FBO cached under the name still held the deleted texture: the paint mode
            // makes a new render-target texture for every stroke, so from the second stroke on
            // it drew into the old one, and the car never took the new colour (nor decals).
            const GLuint id = t->second.id;
            for (auto it = gFbos.begin(); it != gFbos.end();) {
                if (!it->first.empty() && it->first[0] == id) {
                    glDeleteFramebuffers(1, &it->second);   // (if bound, GL falls back to 0: bound again at the next draw)
                    gTargetDirty = true;
                    it = gFbos.erase(it);
                } else ++it;
            }
            glDeleteTextures(1, &id); gTex.erase(t);
        }
        auto b = gBuf.find(c.self); if (b != gBuf.end()) { glDeleteBuffers(1, &b->second.id); gBuf.erase(b); }
        return;
    }
    case OP_ISSUE: queryIssue(c.self, a[0], a[1]); return;
    case OP_GPUTEX: makeGpuTexture(c.self, a[0], a[1], a[2] != 0); return;
    default: break;
    }
    switch ((Me)c.op) {
    case ME_CreateVertexShader: {
        std::vector<uint32_t>& v = gVShaders[c.self];
        v.resize(c.len[0] / 4);
        if (P0 && !v.empty()) std::memcpy(v.data(), P0, v.size() * 4);
        break;
    }
    case ME_CreateQuery: gQueries[c.self].type = a[0]; break;
    case ME_GetBackBuffer: gSurfKind[c.self] = 1; break;
    case ME_GetRenderTarget: { const uint32_t o = c.self; if (!S.rt) gSurfKind[o] = 1; else gSurfAlias[o] = S.rt; break; }
    case ME_GetDepthStencilSurface: { const uint32_t o = c.self; if (!S.ds) gSurfKind[o] = 2; else if (S.ds != kNoDepth) gSurfAlias[o] = S.ds; break; }
    case ME_SetRenderTarget:
        if (a[0] == 0) {
            const uint32_t r = resolveSurf(a[1]);
            S.rt = (!r || gSurfKind[r] == 1) ? 0 : r;
            gTargetDirty = true;
            static const bool rtlog = std::getenv("D3D9GL_RTLOG") != nullptr;
            static std::set<uint32_t> seenRt;
            if (rtlog && S.rt) if (const SurfInfo* ci = surfInfo(S.rt)) {
                const uint32_t key = ci->parent ? ci->parent : S.rt;
                static const bool every = std::getenv("D3D9GL_RTLOG") && std::getenv("D3D9GL_RTLOG")[0] == '2';
                if (seenRt.insert(key).second || every)
                    std::fprintf(stderr, "[rt] target %08x (tex %08x): %s %ux%u format %x level %u\n", S.rt, ci->parent, ci->hasParent ? "a texture's level" : "a surface",
                                 ci->w, ci->h, ci->fmt, ci->sub & 31);
            }
            // D3D9 resets the viewport and scissor to the new target
            uint32_t w = (uint32_t)gW, h = (uint32_t)gH;
            if (S.rt) if (const SurfInfo* ci = surfInfo(S.rt)) { w = ci->w; h = ci->h; }
            S.vp = Viewport{0, 0, w, h, 0, 1};
            S.scissor[0] = S.scissor[1] = 0; S.scissor[2] = w; S.scissor[3] = h;
        } else if (a[1]) warnOnce("multiple render targets");
        break;
    case ME_SetDepthStencilSurface: {
        const uint32_t d = resolveSurf(a[0]);
        S.ds = !d ? kNoDepth : gSurfKind[d] == 2 ? 0 : d;
        gTargetDirty = true;
        break;
    }
    case ME_SetRenderState: if (a[0] < 256) S.rs[a[0]] = a[1]; break;
    case ME_SetTransform: case ME_MultiplyTransform: {
        Mat v; std::memcpy(v.m, P0, 64);
        Mat* t = a[0] == 2 ? &S.view : a[0] == 3 ? &S.proj : a[0] == 256 ? &S.world : (a[0] >= 16 && a[0] < 24) ? &S.tex[a[0] - 16]
               : (a[0] > 256 && a[0] < 256u + kBlendMats) ? &S.worldN[a[0] - 256] : nullptr;
        if (t) *t = c.op == ME_SetTransform ? v : mul(v, *t);
        static const bool tl = std::getenv("D3D9GL_BLENDLOG") != nullptr;
        static int tn = 0;
        if (tl && a[0] >= 256 && a[0] < 300 && a[0] != 256 && (v.m[12] != 0 || v.m[13] != 0 || v.m[14] != 0) && tn++ < 200) std::fprintf(stderr, "[blend] transform %u (%.3f %.3f %.3f)\n", a[0], v.m[12], v.m[13], v.m[14]);
        break;
    }
    case ME_SetTexture: if (a[0] < 8) S.textures[a[0]] = a[1]; break;
    case ME_SetMaterial: std::memcpy(&S.mat, P0, 68); break;
    case ME_SetLight: {
        Light& l = S.lights[a[0]]; const bool on = l.on;
        const uint8_t* p = P0;
        std::memcpy(&l.type, p, 4); std::memcpy(l.diffuse, p + 4, 16); std::memcpy(l.specular, p + 20, 16); std::memcpy(l.ambient, p + 36, 16);
        std::memcpy(l.pos, p + 52, 12); std::memcpy(l.dir, p + 64, 12);
        std::memcpy(&l.range, p + 76, 4); std::memcpy(&l.falloff, p + 80, 4); std::memcpy(&l.att0, p + 84, 4); std::memcpy(&l.att1, p + 88, 4);
        std::memcpy(&l.att2, p + 92, 4); std::memcpy(&l.theta, p + 96, 4); std::memcpy(&l.phi, p + 100, 4);
        l.on = on;
        break;
    }
    case ME_LightEnable: if (a[0] < 8) S.lights[a[0]].on = a[1] != 0; break;
    case ME_SetFVF: S.fvf = a[0]; S.decl = 0; break;
    case ME_SetVertexDeclaration: S.decl = a[0]; if (a[0]) S.fvf = 0; break;
    case ME_SetVertexShader: S.vs = a[0]; break;
    case ME_SetPixelShader: S.ps = a[0]; break;
    case ME_SetViewport:
        S.vp.x = rd32(P0, 0); S.vp.y = rd32(P0, 1); S.vp.w = rd32(P0, 2); S.vp.h = rd32(P0, 3);
        S.vp.minz = f32(rd32(P0, 4)); S.vp.maxz = f32(rd32(P0, 5));
        if (!S.vp.w) S.vp.w = 1;
        if (!S.vp.h) S.vp.h = 1;
        break;
    case ME_SetScissorRect: for (int i = 0; i < 4; ++i) S.scissor[i] = rd32(P0, i); break;
    case ME_SetStreamSource:
        if (a[0] < 16) { S.st[a[0]].vb = a[1]; S.st[a[0]].offset = a[2]; S.st[a[0]].stride = a[3]; }
        if (a[0] == 0) { S.vb = a[1]; S.vbOffset = a[2]; S.vbStride = a[3]; }
        break;
    case ME_SetVertexShaderConstantF:
        for (uint32_t k = 0; k < a[2]; ++k)
            for (int cc = 0; cc < 4; ++cc) S.vsConst[a[0] + k][cc] = f32(rd32(P0, (int)(4 * k + cc)));
        break;
    case ME_CreateVertexDeclaration: {
        std::vector<DeclEl> els(a[0]);
        if (a[0]) std::memcpy(els.data(), P0, a[0] * sizeof(DeclEl));
        gDecls[c.self] = els;
        gLayouts.erase((1ull << 32) | c.self);   // (the address may have held another declaration)
        break;
    }
    case ME_SetIndices: S.ib = a[0]; break;
    case ME_SetTextureStageState: if (a[0] < 8 && a[1] < 33) S.tss[a[0]][a[1]] = a[2]; break;
    case ME_SetSamplerState: if (a[0] < 16 && a[1] < 14) S.ss[a[0]][a[1]] = a[2]; break;
    case ME_Clear: clear(a, P0); break;
    case ME_DrawIndexedPrimitive: case ME_DrawPrimitive: case ME_DrawPrimitiveUP: case ME_DrawIndexedPrimitiveUP: {
        const auto t0 = std::chrono::steady_clock::now();
        if (c.op == ME_DrawIndexedPrimitive) {
            gTyre = P0 && c.len[0] == sizeof(nodebeam::Visual) ? (const nodebeam::Visual*)P0 : nullptr;
            gDmg = P1 && c.len[1] == sizeof(DmgDraw) ? (const DmgDraw*)P1 : nullptr;
            drawIndexed(a);
            gTyre = nullptr; gDmg = nullptr;
        }
        else if (c.op == ME_DrawPrimitive) drawPlain(a);
        else drawUP(a, c.op == ME_DrawIndexedPrimitiveUP, P0, P1);
        gStats.drawMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        break;
    }
    case ME_Present:
        gStats.frames++;
        gTargetDirty = true;
        glForget();
        break;
    default: break;
    }
}

// ---- the thread
void execFrame(Frame& f) { for (const Cmd& c : f.cmds) exec(c, &f); }
void glThreadMain(std::function<bool()> acquire, bool* ok, bool* started) {
    const bool got = acquire();
    {
        std::lock_guard<std::mutex> lk(gTmu);
        *ok = got; *started = true;
        if (got) gGlThread = std::this_thread::get_id();
    }
    gTcv.notify_all();
    if (!got) return;
    std::unique_lock<std::mutex> lk(gTmu);
    for (;;) {
        gTcv.wait(lk, [] { return gBusy || gHostPending; });
        if (gBusy) {
            lk.unlock();
            const auto t0 = std::chrono::steady_clock::now();
            execFrame(gExec);
            gExec.clear();
            queryPublish();
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            lk.lock();
            gThreadMs += ms;
            gPub = gStats;
            gBusy = false;
            gTcv.notify_all();
            continue;
        }
        std::function<void()> fn = std::move(gHostCall);
        lk.unlock();
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        lk.lock();
        gThreadMs += ms;
        gPub = gStats;
        gHostPending = false;
        gTcv.notify_all();
    }
}
// Hand what was recorded to the GL thread (after the batch before it is done); wait: and for this
// one too (what the engine reads back, or the GL side's own state, needs it).
void submit(bool wait) {
    if (!gThreaded) return;
    if (gRec.cmds.empty() && !wait) return;
    const auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(gTmu);
    if (gBusy) {
        // GL is still on the last frame: the engine's other threads (the loader) may have the CPU
        // meanwhile. (Not when waiting for a result - the GL thread then reads the engine's
        // memory - nor in a deterministic run, where who gets the CPU when is part of the run.)
        static const bool det = x86::detMode();
        if (!wait && !det) {
            lk.unlock();
            const int cpu = x86::cpuSuspend();
            { std::unique_lock<std::mutex> l2(gTmu); gTcv.wait(l2, [] { return !gBusy && !gHostPending; }); }
            x86::cpuResume(cpu);
            lk.lock();
        }
        gTcv.wait(lk, [] { return !gBusy && !gHostPending; });
    }
    std::swap(gRec, gExec);
    gBusy = true;
    gTcv.notify_all();
    if (wait) gTcv.wait(lk, [] { return !gBusy; });
    gWaitMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

} // namespace

bool init(std::string* err) {
    gGlThread = std::this_thread::get_id();
    defaults();
    glGenVertexArrays(1, &gVao);
    glGenBuffers(1, &gUpBuf); glGenBuffers(1, &gUpIdx);
    glGenSamplers(8, gSamplers);
    const uint8_t white[4] = {255, 255, 255, 255};
    glGenTextures(1, &gWhite); glBindTexture(GL_TEXTURE_2D, gWhite);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glGenTextures(1, &gWhiteCube); glBindTexture(GL_TEXTURE_CUBE_MAP, gWhiteCube);
    for (int f = 0; f < 6; ++f) glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    makeBackBuffer(800, 600);
    gTraceLeft = std::getenv("D3D9GL_TRACE") ? std::atoi(std::getenv("D3D9GL_TRACE")) : 0;
    if (glGetError() != GL_NO_ERROR) { if (err) *err = "GL error during init"; return false; }
    gReady = true;
    return true;
}

// all of d3d9gl's work for one call, timed for the [perf] line
void observe(x86::M& m, uint32_t self, x86::ComInfo& ci, const char* method, const uint32_t* a) {
    const Me me = methodOf(method);
    if (me == ME_OTHER || !gReady) return;
    // Present runs the host's whole end of frame (presenting, pacing),
    // which it times itself
    if (me == ME_Present) { rec(m, self, ci, me, a); return; }
    // state setters are a few stores each: reading the clock around them
    // cost more than they do (thousands a frame)
    if (me == ME_SetRenderState || me == ME_SetTextureStageState || me == ME_SetSamplerState || me == ME_SetTransform
        || me == ME_SetTexture || me == ME_SetStreamSource || me == ME_SetIndices || me == ME_SetFVF || me == ME_SetMaterial
        || me == ME_LightEnable || me == ME_SetLight || me == ME_Release) { rec(m, self, ci, me, a); return; }
    const auto t0 = std::chrono::steady_clock::now();
    rec(m, self, ci, me, a);
    gEngMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

bool startThread(std::function<void()> release, std::function<bool()> acquire) {
    if (gThreaded || !gReady) return gThreaded;
    // SLRR_GL_THREAD=0: in place; and every run that reads the engine's memory from the draws to
    // debug them
    if (const char* e = std::getenv("SLRR_GL_THREAD")) if (std::atoi(e) == 0) return false;
    if (std::getenv("SLRR_ENGINE_SMP")) return false;   // (engine threads at once: the recording is one thread's)
    for (const char* dbg : {"D3D9GL_TRACE", "D3D9GL_PICK", "D3D9GL_TRACE_DUMPTEX", "D3D9GL_THREADCHECK"})
        if (std::getenv(dbg)) { std::fprintf(stderr, "[d3d9gl] %s: GL stays on the engine's thread\n", dbg); return false; }
    release();
    bool ok = false, started = false;
    std::thread(glThreadMain, std::move(acquire), &ok, &started).detach();
    std::unique_lock<std::mutex> lk(gTmu);
    gTcv.wait(lk, [&] { return started; });
    if (!ok) { lk.unlock(); std::fprintf(stderr, "[d3d9gl] could not move GL to a thread of its own\n"); return false; }
    gThreaded = true;
    std::fprintf(stderr, "[d3d9gl] GL on a thread of its own\n");
    return true;
}
void drawCity(const CityDetail& det, bool end) {
    cityprops::Detail d;
    for (int k = 0; k < 3; ++k) d.eye[k] = det.eye[k];
    d.scale = det.scale; d.base = det.base; d.maxDetail = det.maxDetail; d.nearSq = det.nearSq; d.cut = det.cut;
    auto f = [d, end] {
        if (!end) { gCityDet = d; gCityPending = true; return; }
        if (gCityPending) cityNow();
    };
    if (!gThreaded) { f(); return; }
    Cmd c; c.op = OP_CALL; c.a[0] = (uint32_t)gRec.calls.size();
    gRec.calls.emplace_back(f);
    gRec.cmds.push_back(c);
}
bool threaded() { return gThreaded; }
void runOnGl(std::function<void()> f, bool wait) {
    if (!gThreaded || std::this_thread::get_id() == gGlThread) { f(); return; }
    if (!wait) {
        // in order with the recorded calls (from the engine's thread, holding the CPU)
        Cmd c; c.op = OP_CALL; c.a[0] = (uint32_t)gRec.calls.size();
        gRec.calls.push_back(std::move(f));
        gRec.cmds.push_back(c);
        return;
    }
    // after everything handed over so far; not through the recording, which the engine's other
    // threads may be adding to now
    const auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(gTmu);
    gTcv.wait(lk, [] { return !gHostPending; });
    gHostCall = std::move(f);
    gHostPending = true;
    gTcv.notify_all();
    gTcv.wait(lk, [] { return !gHostPending; });
    gWaitMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
void submitFrame() { submit(false); gFrameSent = gRecFrames; }
void notePresentMs(double ms) { gStats.presentMs += ms; }

void setPresentCallback(PresentFn f, void* user) { gPresent = f; gPresentUser = user; }

bool readFrame(std::vector<uint8_t>& rgba, int& w, int& h) {
    if (!gReady) return false;
    if (gThreaded && std::this_thread::get_id() != gGlThread) { bool ok = false; runOnGl([&] { ok = readFrame(rgba, w, h); }, true); return ok; }
    w = gW; h = gH;
    std::vector<uint8_t> up((size_t)w * h * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, gFbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, up.data());
    gTargetDirty = true;
    rgba.swap(up);
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;
    return true;
}
unsigned backBufferTexture() { return gColor; }
bool gStretch = false;   // the frame fills the window whatever its shape (setStretch)
void setStretch(bool on) { gStretch = on; }
void fitRect(int w, int h, int& x, int& y, int& fw, int& fh) {
    if (gStretch || gW <= 0 || gH <= 0 || w <= 0 || h <= 0) { x = y = 0; fw = w; fh = h; return; }
    if ((int64_t)w * gH > (int64_t)h * gW) { fh = h; fw = (int)((int64_t)h * gW / gH); }
    else { fw = w; fh = (int)((int64_t)w * gH / gW); }
    x = (w - fw) / 2; y = (h - fh) / 2;
}
bool wantsFullscreen() { return gWantFullscreen; }
void setDrawing(bool on) { gDrawOn = on; }
void presentToDefault(int w, int h) {
    if (!gReady) return;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, gFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(1, 1, 1, 1);
    int x, y, fw, fh;
    fitRect(w, h, x, y, fw, fh);
    if (fw != w || fh != h) {   // bars where the window's shape is not the frame's
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    // stored top row first; the window's row 0 is its bottom
    glBlitFramebuffer(0, 0, gW, gH, x, h - y, x + fw, h - y - fh, GL_COLOR_BUFFER_BIT, (fw == gW && fh == gH) ? GL_NEAREST : GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, gFbo);
    gTargetDirty = true;
    glForget();
}
// The pointer, drawn by the host over the presented frame: in full screen the driver puts the
// picture over Windows' own arrow (Windows reports it shown, the player sees nothing). The arrow
// is Windows' 12x19 one in black and white, scaled with the screen; drawn with scissored clears,
// so it needs no program or texture. (x, y): its tip, in window pixels from the top left.
void drawPointer(int x, int y, int w, int h) {
    if (!gReady || x < 0 || y < 0 || x >= w || y >= h) return;
    static const char* const kArrow[19] = {
        "B...........", "BB..........", "BWB.........", "BWWB........", "BWWWB.......", "BWWWWB......",
        "BWWWWWB.....", "BWWWWWWB....", "BWWWWWWWB...", "BWWWWWWWWB..", "BWWWWWWWWWB.", "BWWWWWWBBBBB",
        "BWWWBWWB....", "BWWBBWWB....", "BWB..BWWB...", "BB...BWWB...", "B.....BWWB..", "......BWWB..",
        ".......BB..."};
    const int sc = std::max(1, h / 720);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glColorMask(1, 1, 1, 1);
    glEnable(GL_SCISSOR_TEST);
    for (int r = 0; r < 19; ++r) {
        const char* row = kArrow[r];
        for (int c = 0; c < 12; ) {
            const char ch = row[c];
            int e = c + 1;
            while (e < 12 && row[e] == ch) ++e;
            if (ch != '.') {
                const int px = x + c * sc, py = h - (y + (r + 1) * sc);
                glScissor(px, py, (e - c) * sc, sc);
                const float v = ch == 'W' ? 1.f : 0.f;
                glClearColor(v, v, v, 1.f);
                glClear(GL_COLOR_BUFFER_BIT);
            }
            c = e;
        }
    }
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, gFbo);
    gTargetDirty = true;
    glForget();
}
void backBufferSize(int& w, int& h) { w = gW; h = gH; }
Stats stats() {
    if (!gThreaded) { Stats s = gStats; s.glMs = gEngMs; return s; }
    std::lock_guard<std::mutex> lk(gTmu);
    Stats s = gPub;
    s.glMs = gEngMs; s.waitMs = gWaitMs; s.threadMs = gThreadMs; s.threaded = true; s.syncs = gSyncs;
    return s;
}

} // namespace d3d9gl
} // namespace slrr
