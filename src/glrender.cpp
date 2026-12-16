#include "glrender.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#if defined(SLRR_HAVE_GL)
#if defined(_WIN32)
#include "gl_api.h"           // pulls in windows.h and GL/gl.h
#else
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include "gl_api.h"
#endif
#if defined(__ANDROID__)
#include <android/native_window.h>
#endif
#endif

namespace slrr {

#if defined(SLRR_HAVE_GL)

// The batch, as the card holds it. Uploaded once at load; a frame only binds
// it and issues one draw.
struct GlRenderer::Batch {
    GLuint vbo = 0, ibo = 0;
    GLsizei count = 0;
    const SceneBatch* src = nullptr;
    GLuint tex = 0, tex2 = 0, illum = 0, env = 0;
};

struct GlRenderer::Tex {
    const void* key = nullptr;        // the TextureFile, or the Image
    GLuint id = 0;
};

// Geometry rbDraw has seen before: a car's batch is the same vertex array
// every frame, so it goes up once. `sum` catches an array freed and another
// built at the same address.
struct GlRenderer::Geo {
    const void* v = nullptr; size_t vn = 0;
    const void* i = nullptr; size_t in = 0;
    uint32_t sum = 0;
    GLuint vbo = 0, ibo = 0;
    long last = 0;
};
struct GlRenderer::ImgTex {
    const Image* key = nullptr;
    const uint8_t* data = nullptr;
    uint32_t w = 0, h = 0;
    GLuint id = 0;
};

namespace {

// ---------------------------------------------------------------- shaders
//
// This is raster.cpp's fill loop, in GLSL. The composition at the end is the
// part that has to agree exactly:
//     lightSum = min(1, shade * tint * tintScale + lamp + spot)
//     val      = diffuse * paintK * vertexColour * lightSum + glow + reflection
// including the clamp, which is there because fixed-function hardware summed
// ambient and every light and clamped before modulating the texture - without
// it eight street lamps reach about 4.7 and every surface burns out.
// GLSL ES 300 and GLSL 330 core differ, for what this renderer uses, in
// exactly two lines: the version, and whether precision qualifiers mean
// anything. So the shaders carry neither and get the right prelude bolted on
// at compile time - one set of sources for the phone and the desktop.
#if defined(SLRR_GL_DESKTOP)
const char* kGlsl = "#version 330 core\n"
                    "#define highp\n#define mediump\n#define lowp\n";
#else
const char* kGlsl = "#version 300 es\nprecision highp float;\n";
#endif

const char* kVert = R"(
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec2 aUV2;
layout(location = 3) in vec4 aCol;
layout(location = 4) in vec3 aNrm;

uniform mat4  uMVP;
uniform float uUseVertexColour;
uniform float uLit;
uniform vec3  uLdir;            // already negated and normalised
uniform float uAmbient;
uniform float uStrength;

const int MAXL = 8;
uniform int   uNumPoints;
uniform vec3  uPPos[MAXL];
uniform vec3  uPCol[MAXL];
uniform vec3  uPAtt[MAXL];
uniform vec3  uPDir[MAXL];
uniform float uPRange[MAXL];
uniform float uPStr[MAXL];
uniform float uPSpot[MAXL];
uniform float uPCosIn[MAXL];
uniform float uPCosOut[MAXL];
uniform float uPFall[MAXL];

out vec2  vUV;
out vec2  vUV2;
out vec4  vCol;
out float vLw;
out float vShade;
out vec3  vLamp;
out vec3  vWP;
out vec3  vWN;

void main() {
    gl_Position = uMVP * vec4(aPos, 1.0);
    vUV  = aUV;
    vUV2 = aUV2;
    // The layer-2 weight is the RAW vertex colour red, whether or not the
    // material uses vertex colour for anything else.
    vLw  = aCol.r;
    vCol = (uUseVertexColour > 0.5) ? aCol : vec4(1.0);
    vWP  = aPos;

    vec3 n = normalize(aNrm);
    vWN = n;
    vShade = (uLit > 0.5) ? (uAmbient + uStrength * max(0.0, dot(n, uLdir)))
                          : 1.0;

    // Point lights are evaluated HERE, per vertex, exactly as the software
    // path does - spots are the ones that need per pixel.
    vec3 lamp = vec3(0.0);
    for (int i = 0; i < MAXL; i++) {
        if (i >= uNumPoints) break;
        vec3 to = uPPos[i] - aPos;
        float d2 = dot(to, to);
        if (d2 > uPRange[i] * uPRange[i]) continue;
        float d = sqrt(d2);
        float den = uPAtt[i].x + uPAtt[i].y * d + uPAtt[i].z * d2;
        if (den <= 0.0) continue;
        float f = uPStr[i] / den;
        if (d > 1e-4) {
            to /= d;
            f *= max(0.0, dot(n, to));
            if (uPSpot[i] > 0.5) {
                float ca = -dot(to, uPDir[i]);
                if (ca <= uPCosOut[i]) { f = 0.0; }
                else if (ca < uPCosIn[i]) {
                    float dd = uPCosIn[i] - uPCosOut[i];
                    float k = dd > 1e-6 ? (ca - uPCosOut[i]) / dd : 1.0;
                    if (abs(uPFall[i] - 1.0) > 1e-4) k = pow(k, uPFall[i]);
                    f *= k;
                }
            }
        }
        lamp += uPCol[i] * f;
    }
    vLamp = lamp;
}
)";

const char* kFrag = R"(
in vec2  vUV;
in vec2  vUV2;
in vec4  vCol;
in float vLw;
in float vShade;
in vec3  vLamp;
in vec3  vWP;
in vec3  vWN;

uniform sampler2D uTex;
uniform sampler2D uTex2;
uniform sampler2D uIllum;
uniform sampler2D uEnv;

uniform float uHasTex;
uniform float uHasTex2;
uniform float uHasIllum;
uniform float uHasEnv;
uniform int   uLayer2Mode;        // 0 none, 1 vertex colour, 2 layer-1 alpha,
                                  // 3 layer-2's own alpha (car bodies)
uniform float uLayer2Invert;
uniform float uSurfaceInAlpha;
uniform int   uPaintMode;         // 0 multiply, 1 under alpha
uniform vec3  uPaint;
uniform float uAlphaTest;
uniform float uBlend;
uniform float uConstAlpha;
uniform float uIllumScale;
uniform float uTintScale;
uniform vec3  uTint;
uniform float uReflect;
uniform float uReflectMasked;
uniform vec3  uEye;
uniform float uInvGamma;

const int MAXS = 8;
uniform int   uNumSpots;
uniform vec3  uSPos[MAXS];
uniform vec3  uSCol[MAXS];
uniform vec3  uSAtt[MAXS];
uniform vec3  uSDir[MAXS];
uniform float uSRange[MAXS];
uniform float uSStr[MAXS];
uniform float uSCosIn[MAXS];
uniform float uSCosOut[MAXS];

out vec4 oColour;

const float PI = 3.14159265;

void main() {
    vec4 c = (uHasTex > 0.5) ? texture(uTex, vUV) : vec4(1.0);
    // How much opaque diffuse covers the surface, for uReflectMasked.
    float diffuseCover = (uHasTex > 0.5) ? c.a : 0.0;

    if (uLayer2Mode != 0 && uHasTex2 > 0.5) {
        vec4 d2 = texture(uTex2, vUV2);
        float wgt = (uLayer2Mode == 3) ? d2.a
                  : (uLayer2Mode == 2) ? c.a : vLw;
        if (uLayer2Invert > 0.5) wgt = 1.0 - wgt;
        wgt = clamp(wgt, 0.0, 1.0);
        c.rgb += (d2.rgb - c.rgb) * wgt;
        diffuseCover = wgt;
    }
    if (uSurfaceInAlpha > 0.5) {
        float am = clamp(c.a, 0.0, 1.0);
        float mn = min(c.r, min(c.g, c.b));
        float mx = max(c.r, max(c.g, c.b));
        // 1 where the RGB is a flat saturated background, 0 where it carries
        // the decal, with a small ramp so the window frame does not alias.
        float bg = clamp(max((mn - 0.90) / 0.10, (0.10 - mx) / 0.10), 0.0, 1.0);
        c.rgb += (am - c.rgb) * bg;
        c.a = 1.0;
    }
    if (uPaintMode == 1) {
        // Body paint under the detail layer: here the alpha IS the mask and
        // the surface is opaque.
        float am = clamp(c.a, 0.0, 1.0);
        c.rgb = c.rgb * am + uPaint * (1.0 - am);
        c.a = 1.0;
    }

    float alpha = c.a * vCol.a * uConstAlpha;
    if (uAlphaTest > 0.5 && alpha < 0.5) discard;
    if (uBlend > 0.5 && alpha <= 0.004) discard;

    vec3 glow = (uHasIllum > 0.5)
              ? texture(uIllum, vUV).rgb * uIllumScale : vec3(0.0);

    vec3 wn = normalize(vWN);

    // Spots, per pixel: a headlight pool falls across road triangles far too
    // big for per-vertex, which would put the whole beam between three
    // corners and interpolate it away.
    vec3 spotAdd = vec3(0.0);
    for (int i = 0; i < MAXS; i++) {
        if (i >= uNumSpots) break;
        vec3 L = vWP - uSPos[i];
        float z = dot(L, uSDir[i]);
        if (z <= 0.05) continue;
        float d2 = dot(L, L);
        if (d2 > uSRange[i] * uSRange[i]) continue;
        float d = sqrt(d2);
        float den = uSAtt[i].x + uSAtt[i].y * d + uSAtt[i].z * d2;
        if (den <= 0.0) continue;
        float f = uSStr[i] / den;
        vec3 toL = -L / d;
        f *= max(0.0, dot(wn, toL));
        if (f <= 0.0) continue;
        float ca = -dot(toL, uSDir[i]);
        if (ca <= uSCosOut[i]) continue;
        if (ca < uSCosIn[i]) {
            float dd = uSCosIn[i] - uSCosOut[i];
            f *= dd > 1e-6 ? (ca - uSCosOut[i]) / dd : 1.0;
        }
        spotAdd += uSCol[i] * f;
    }

    // Reflection: bounce the view off the surface and read the environment
    // map in that direction. Added, like the lamps - a reflection is light
    // arriving, not a tint.
    vec3 refl = vec3(0.0);
    if (uHasEnv > 0.5 && uReflect > 0.0) {
        vec3 vd = normalize(vWP - uEye);
        float dn = dot(vd, wn);
        vec3 R = vd - 2.0 * dn * wn;
        float az = atan(R.x, R.z);
        float el = acos(clamp(R.y, -1.0, 1.0));
        vec3 es = texture(uEnv, vec2(az * (0.5 / PI) + 0.5, el / PI)).rgb;
        float fres = 0.25 + 0.75 * pow(1.0 - abs(dn), 3.0);
        refl = es * uReflect * fres;
        // Material flag bit 4: reflect only where the diffuse is not
        // covering the surface, so printed detail stays matte.
        if (uReflectMasked > 0.5)
            refl *= clamp(1.0 - diffuseCover, 0.0, 1.0);
    }

    vec3 lamp = vLamp + spotAdd;
    vec3 lightSum = min(vec3(1.0), vShade * uTint * uTintScale + lamp);
    vec3 paintK = (uPaintMode == 0) ? uPaint : vec3(1.0);
    vec3 val = c.rgb * paintK * vCol.rgb * lightSum + glow + refl;
    if (uInvGamma != 1.0) val = pow(max(val, vec3(0.0)), vec3(uInvGamma));
    oColour = vec4(val, alpha);
}
)";

GLuint compile(GLenum kind, const char* src, std::string* err) {
    GLuint s = glCreateShader(kind);
    const char* parts[2] = { kGlsl, src };
    glShaderSource(s, 2, parts, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096] = {0};
        glGetShaderInfoLog(s, sizeof log - 1, nullptr, log);
        if (err) *err = std::string(kind == GL_VERTEX_SHADER ? "vertex: "
                                                             : "fragment: ") + log;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

void setF(GLuint p, const char* n, float v) { glUniform1f(glGetUniformLocation(p, n), v); }
void setI(GLuint p, const char* n, int v)   { glUniform1i(glGetUniformLocation(p, n), v); }
void set3(GLuint p, const char* n, const float* v) {
    glUniform3fv(glGetUniformLocation(p, n), 1, v);
}

} // namespace

GlRenderer::GlRenderer() = default;
GlRenderer::~GlRenderer() { shutdown(); }
size_t GlRenderer::uploadedBatches() const { return batches_.size(); }

size_t GlRenderer::releaseUploadedImages(std::map<std::string, TextureFile>& cache) {
    size_t freed = 0;
    for (auto& kv : cache) {
        TextureFile* tf = &kv.second;
        bool mine = false;
        for (const TextureFile* u : uploaded_) if (u == tf) { mine = true; break; }
        if (!mine) continue;
        for (TexLevel& lv : tf->levels) {
            freed += lv.image.rgba.size() * sizeof(uint8_t);
            // The dimensions stay - callers still ask how big a texture is -
            // but the pixels are the card's problem now.
            std::vector<uint8_t>().swap(lv.image.rgba);
        }
    }
    return freed;
}


// ----------------------------------------------------------------- shared
//
// Identical whichever way the context was obtained, so both init paths call
// these rather than keeping two copies that drift apart.

void GlRenderer::probeExtensions() {
    // Can the card take the game's own DXT blocks? Desktop drivers and most
    // Android ones can. Mali guarantees ASTC and ETC2 but not S3TC, so this
    // is a probe with a real fallback and not an assumption.
    GLint ne = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &ne);
    for (GLint i = 0; i < ne; i++) {
        const char* e = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && (!std::strcmp(e, "GL_EXT_texture_compression_s3tc")
               || !std::strcmp(e, "GL_EXT_texture_compression_dxt1")))
            s3tc_ = true;
    }
    if (getenv("SLRR_GL_NO_S3TC")) s3tc_ = false;
}

bool GlRenderer::buildTarget(std::string* err) {
    if (windowed_) {
        // The window's own buffer IS the target; there is nothing to build
        // and nothing to read back.
        target_ = 0;
        return true;
    }
    glGenTextures(1, &colour_);
    glBindTexture(GL_TEXTURE_2D, colour_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenRenderbuffers(1, &depth_);
    glBindRenderbuffer(GL_RENDERBUFFER, depth_);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w_, h_);
    glGenFramebuffers(1, &fbo_);
    // Explicitly fbo_, not target_: target_ is still 0 here, and binding 0
    // would configure the default framebuffer instead of the one being built.
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           colour_, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                              GL_RENDERBUFFER, depth_);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        if (err) *err = "framebuffer incomplete";
        shutdown();
        return false;
    }
    target_ = fbo_;
    return true;
}

bool GlRenderer::buildProgram(std::string* err) {
    std::string serr;
    GLuint vs = compile(GL_VERTEX_SHADER, kVert, &serr);
    if (!vs) { if (err) *err = serr; shutdown(); return false; }
    GLuint fs = compile(GL_FRAGMENT_SHADER, kFrag, &serr);
    if (!fs) { if (err) *err = serr; glDeleteShader(vs); shutdown(); return false; }
    prog_ = glCreateProgram();
    glAttachShader(prog_, vs);
    glAttachShader(prog_, fs);
    glLinkProgram(prog_);
    GLint linked = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &linked);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!linked) {
        char log[4096] = {0};
        glGetProgramInfoLog(prog_, sizeof log - 1, nullptr, log);
        if (err) *err = std::string("link: ") + log;
        shutdown();
        return false;
    }
    return true;
}

void GlRenderer::releaseGpuObjects() {
    for (Batch& b : batches_) {
        if (b.vbo) glDeleteBuffers(1, &b.vbo);
        if (b.ibo) glDeleteBuffers(1, &b.ibo);
    }
    for (Batch& b : dyn_) {
        if (b.vbo) glDeleteBuffers(1, &b.vbo);
        if (b.ibo) glDeleteBuffers(1, &b.ibo);
    }
    if (glowProg_) glDeleteProgram(glowProg_);
    if (glowVbo_) glDeleteBuffers(1, &glowVbo_);
#if defined(SLRR_GL_DESKTOP)
    if (vao_) glDeleteVertexArrays(1, &vao_);
#endif
    if (skyVbo_) glDeleteBuffers(1, &skyVbo_);
    if (skyIbo_) glDeleteBuffers(1, &skyIbo_);
    for (Geo& g : geo_) { glDeleteBuffers(1, &g.vbo); glDeleteBuffers(1, &g.ibo); }
    for (ImgTex& t : imgTex_) if (t.id) glDeleteTextures(1, &t.id);
    if (streamVbo_) { glDeleteBuffers(1, &streamVbo_); glDeleteBuffers(1, &streamIbo_); }
    if (blitTex_) glDeleteTextures(1, &blitTex_);
    for (Tex& t : textures_) if (t.id) glDeleteTextures(1, &t.id);
    if (prog_) glDeleteProgram(prog_);
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    if (colour_) glDeleteTextures(1, &colour_);
    if (depth_) glDeleteRenderbuffers(1, &depth_);
}

#if defined(_WIN32)

namespace {
// wglCreateContextAttribsARB is itself an extension, so a throwaway legacy
// context has to exist before it can be asked for. This is the standard
// two-step and there is no way around it.
typedef HGLRC (WINAPI *PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int*);
const int kCtxMajor = 0x2091, kCtxMinor = 0x2092, kCtxProfile = 0x9126;
const int kCoreBit = 0x0001;
} // namespace

bool GlRenderer::init(int w, int h, std::string* err, const GlTarget* target) {
    shutdown();
    w_ = w; h_ = h;

    HWND hwnd = (target && target->nativeWindow)
              ? (HWND)target->nativeWindow : nullptr;
    windowed_ = (hwnd != nullptr);
    if (!hwnd) {
        // No window to draw in, but WGL insists on one anyway, so make an
        // invisible one and render to the offscreen buffer as usual.
        static bool reg = false;
        if (!reg) {
            WNDCLASSA wc = {};
            wc.lpfnWndProc = DefWindowProcA;
            wc.hInstance = GetModuleHandleA(nullptr);
            wc.lpszClassName = "SlrrGlHidden";
            RegisterClassA(&wc);
            reg = true;
        }
        hwnd = CreateWindowA("SlrrGlHidden", "", WS_OVERLAPPEDWINDOW,
                             0, 0, w, h, nullptr, nullptr,
                             GetModuleHandleA(nullptr), nullptr);
        if (!hwnd) { if (err) *err = "could not create a window for GL"; return false; }
        ownWindow_ = true;
    }

    HDC hdc = GetDC(hwnd);
    if (!hdc) { if (err) *err = "no device context"; return false; }

    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    const int pf = ChoosePixelFormat(hdc, &pfd);
    if (!pf || !SetPixelFormat(hdc, pf, &pfd)) {
        if (err) *err = "no suitable pixel format";
        ReleaseDC(hwnd, hdc);
        return false;
    }

    HGLRC legacy = wglCreateContext(hdc);
    if (!legacy) { if (err) *err = "wglCreateContext failed"; ReleaseDC(hwnd, hdc); return false; }
    wglMakeCurrent(hdc, legacy);

    HGLRC rc = nullptr;
    auto createAttribs = (PFN_wglCreateContextAttribsARB)
        wglGetProcAddress("wglCreateContextAttribsARB");
    if (createAttribs) {
        const int attribs[] = { kCtxMajor, 3, kCtxMinor, 3,
                                kCtxProfile, kCoreBit, 0 };
        rc = createAttribs(hdc, nullptr, attribs);
    }
    if (rc) {
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext(legacy);
        wglMakeCurrent(hdc, rc);
    } else {
        // No 3.3 core available. The compatibility context the driver just
        // handed us may still be modern enough; slrrGlLoad decides.
        rc = legacy;
    }

    dpy_ = (void*)hdc;
    ctx_ = (void*)rc;
    surf_ = (void*)hwnd;

    if (!slrrGlLoad()) {
        if (err) *err = "driver did not provide the GL 3.3 entry points";
        shutdown();
        return false;
    }
    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);

    char buf[256];
    std::snprintf(buf, sizeof buf, "%s on %s",
                  (const char*)glGetString(GL_VERSION),
                  (const char*)glGetString(GL_RENDERER));
    info_ = buf;
    probeExtensions();

    if (!buildTarget(err)) return false;
    if (!buildProgram(err)) return false;
    ok_ = true;
    return true;
}

bool GlRenderer::present() {
    if (!ok_ || !windowed_ || !dpy_) return false;
    return SwapBuffers((HDC)dpy_) == TRUE;
}

bool GlRenderer::setSwapInterval(int n) {
    if (!ok_ || !windowed_) return false;
    typedef BOOL (WINAPI *SwapFn)(int);
    static SwapFn f = (SwapFn)(void*)wglGetProcAddress("wglSwapIntervalEXT");
    return f && f(n);
}
bool GlRenderer::makeCurrent() { return ctx_ && wglMakeCurrent((HDC)dpy_, (HGLRC)ctx_) == TRUE; }
void GlRenderer::doneCurrent() { wglMakeCurrent(nullptr, nullptr); }
void GlRenderer::releaseForExit() {
    if (ctx_) glFinish();
    wglMakeCurrent(nullptr, nullptr);
    if (ctx_) wglDeleteContext((HGLRC)ctx_);
    if (dpy_ && surf_) ReleaseDC((HWND)surf_, (HDC)dpy_);
    ctx_ = dpy_ = nullptr;
    ok_ = false;
}

void GlRenderer::shutdown() {
    if (ctx_) {
        releaseGpuObjects();
        wglMakeCurrent(nullptr, nullptr);
        wglDeleteContext((HGLRC)ctx_);
        if (dpy_ && surf_) ReleaseDC((HWND)surf_, (HDC)dpy_);
        if (ownWindow_ && surf_) DestroyWindow((HWND)surf_);
    }
    batches_.clear();
    uploaded_.clear();
    s3tc_ = false;
    compressed_ = plain_ = 0;
    dyn_.clear();
    dynUsed_ = 0;
    textures_.clear();
    dpy_ = ctx_ = surf_ = nullptr;
    ownWindow_ = false;
    prog_ = fbo_ = colour_ = depth_ = 0;
    target_ = 0;
    windowed_ = false;
    skyVbo_ = skyIbo_ = 0;
    glowProg_ = glowVbo_ = 0;
    vao_ = 0;
    tris_ = bytes_ = 0;
    ok_ = false;
}

#else   // ------------------------------------------------------- EGL

bool GlRenderer::init(int w, int h, std::string* err, const GlTarget* target) {
    shutdown();
    w_ = w; h_ = h;

    // Headless first: Mesa's surfaceless platform means a box with no display
    // can still render and be compared against the software path. A real
    // window comes later and only changes these few lines.
    const GlTarget::Platform plat = target ? target->platform : GlTarget::kSurfaceless;
    windowed_ = (plat != GlTarget::kSurfaceless) && target && target->nativeWindow;

    EGLDisplay d = EGL_NO_DISPLAY;
    auto getPD = (PFNEGLGETPLATFORMDISPLAYEXTPROC)
                 eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (getPD) {
        if (plat == GlTarget::kX11)
            d = getPD(EGL_PLATFORM_X11_EXT, target->nativeDisplay, nullptr);
        else if (plat == GlTarget::kSurfaceless)
            d = getPD(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    }
    // Android has one display and gets it the plain way.
    if (d == EGL_NO_DISPLAY) d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (d == EGL_NO_DISPLAY) { if (err) *err = "no EGL display"; return false; }
    EGLint maj = 0, min = 0;
    if (!eglInitialize(d, &maj, &min)) {
        if (err) *err = "eglInitialize failed";
        return false;
    }
#if defined(SLRR_GL_DESKTOP)
    eglBindAPI(EGL_OPENGL_API);
#else
    eglBindAPI(EGL_OPENGL_ES_API);
#endif
    const EGLint cfga[] = { EGL_SURFACE_TYPE,
                            windowed_ ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT,
#if defined(SLRR_GL_DESKTOP)
                            EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
#else
                            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
#endif
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                            EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                            EGL_DEPTH_SIZE, 24, EGL_NONE };
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(d, cfga, &cfg, 1, &n) || n < 1) {
        if (err) *err = "no EGL config";
        eglTerminate(d);
        return false;
    }
#if defined(SLRR_GL_DESKTOP)
    // 3.3 core is the floor: it is where layout(location=) and the rest of
    // what these shaders use became standard, and every driver worth
    // supporting has had it for well over a decade.
    const EGLint ca[] = { EGL_CONTEXT_MAJOR_VERSION, 3,
                          EGL_CONTEXT_MINOR_VERSION, 3,
                          EGL_CONTEXT_OPENGL_PROFILE_MASK,
                          EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
#else
    const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
#endif
    EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, ca);
    if (c == EGL_NO_CONTEXT) {
        if (err) *err = "no EGL context";
        eglTerminate(d);
        return false;
    }
    EGLSurface s = EGL_NO_SURFACE;
    if (windowed_) {
        // Android wants the window's buffers reconfigured to the config's
        // own visual before the surface is made; X11 picked the visual when
        // the window was created, so there it is already right.
#if defined(__ANDROID__)
        if (plat == GlTarget::kAndroid) {
            EGLint vid = 0;
            eglGetConfigAttrib(d, cfg, EGL_NATIVE_VISUAL_ID, &vid);
            // Setting a size here asks the compositor to SCALE the window:
            // the game renders at w by h and the panel shows it stretched,
            // which on a phone is the cheapest frame-rate control there is.
            // A Mali-G57 MP1 has no business filling 1600x720 natively.
            ANativeWindow_setBuffersGeometry(
                (ANativeWindow*)target->nativeWindow, w, h, vid);
        }
#endif
        s = eglCreateWindowSurface(d, cfg,
                (EGLNativeWindowType)(uintptr_t)target->nativeWindow, nullptr);
        if (s == EGL_NO_SURFACE) {
            if (err) *err = "eglCreateWindowSurface failed";
            eglDestroyContext(d, c);
            eglTerminate(d);
            return false;
        }
    }
    if (!eglMakeCurrent(d, s, s, c)) {
        if (err) *err = "eglMakeCurrent failed";
        if (s != EGL_NO_SURFACE) eglDestroySurface(d, s);
        eglDestroyContext(d, c);
        eglTerminate(d);
        return false;
    }
    dpy_ = d; ctx_ = c; surf_ = (s == EGL_NO_SURFACE) ? nullptr : (void*)s; cfg_ = (void*)cfg;

#if defined(SLRR_GL_DESKTOP)
    if (!slrrGlLoad()) {
        if (err) *err = "driver did not provide the GL 3.3 entry points";
        shutdown();
        return false;
    }
    // A core profile has no usable default vertex array object, where GLES
    // is happy with zero. Without one bound, every vertex attribute call is
    // an error and nothing draws at all.
    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);
#endif

    char buf[256];
    std::snprintf(buf, sizeof buf, "%s on %s",
                  (const char*)glGetString(GL_VERSION),
                  (const char*)glGetString(GL_RENDERER));
    info_ = buf;

    probeExtensions();

    if (!buildTarget(err)) return false;

    if (!buildProgram(err)) return false;
    ok_ = true;
    return true;
}

bool GlRenderer::rebindWindow(void* win) {
#if defined(__ANDROID__)
    if (!dpy_ || !ctx_ || !windowed_) return false;
    EGLDisplay d = (EGLDisplay)dpy_;
    if (!win) {
        // the window is going: no surface, the context kept (EGL_KHR_surfaceless_context)
        eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, (EGLContext)ctx_);
        if (surf_) eglDestroySurface(d, (EGLSurface)surf_);
        surf_ = nullptr;
        return true;
    }
    EGLint vid = 0;
    eglGetConfigAttrib(d, (EGLConfig)cfg_, EGL_NATIVE_VISUAL_ID, &vid);
    ANativeWindow_setBuffersGeometry((ANativeWindow*)win, w_, h_, vid);
    EGLSurface s = eglCreateWindowSurface(d, (EGLConfig)cfg_, (EGLNativeWindowType)win, nullptr);
    if (s == EGL_NO_SURFACE) return false;
    if (!eglMakeCurrent(d, s, s, (EGLContext)ctx_)) { eglDestroySurface(d, s); return false; }
    surf_ = (void*)s;
    return true;
#else
    (void)win;
    return false;
#endif
}

void GlRenderer::shutdown() {
    if (dpy_) {
        releaseGpuObjects();
        eglMakeCurrent((EGLDisplay)dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE,
                       EGL_NO_CONTEXT);
        if (surf_) eglDestroySurface((EGLDisplay)dpy_, (EGLSurface)surf_);
        if (ctx_) eglDestroyContext((EGLDisplay)dpy_, (EGLContext)ctx_);
        eglTerminate((EGLDisplay)dpy_);
    }
    batches_.clear();
    uploaded_.clear();
    s3tc_ = false;
    compressed_ = plain_ = 0;
    dyn_.clear();
    dynUsed_ = 0;
    textures_.clear();
    dpy_ = ctx_ = surf_ = nullptr;
    prog_ = fbo_ = colour_ = depth_ = 0;
    target_ = 0;
    windowed_ = false;
    skyVbo_ = skyIbo_ = 0;
    vao_ = 0;
    glowProg_ = glowVbo_ = 0;
    tris_ = bytes_ = 0;
    ok_ = false;
}

bool GlRenderer::present() {
    if (!ok_ || !windowed_ || !surf_) return false;
    return eglSwapBuffers((EGLDisplay)dpy_, (EGLSurface)surf_) == EGL_TRUE;
}

bool GlRenderer::setSwapInterval(int n) {
    if (!ok_ || !windowed_) return false;
    return eglSwapInterval((EGLDisplay)dpy_, n) == EGL_TRUE;
}
bool GlRenderer::makeCurrent() {
    if (!dpy_ || !ctx_) return false;
    EGLSurface sf = surf_ ? (EGLSurface)surf_ : EGL_NO_SURFACE;
    return eglMakeCurrent((EGLDisplay)dpy_, sf, sf, (EGLContext)ctx_) == EGL_TRUE;
}
void GlRenderer::doneCurrent() { if (dpy_) eglMakeCurrent((EGLDisplay)dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); }
void GlRenderer::releaseForExit() {
    if (!dpy_) return;
    eglMakeCurrent((EGLDisplay)dpy_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (surf_) eglDestroySurface((EGLDisplay)dpy_, (EGLSurface)surf_);
    if (ctx_) eglDestroyContext((EGLDisplay)dpy_, (EGLContext)ctx_);
    surf_ = ctx_ = nullptr;
    ok_ = false;
}

#endif  // _WIN32 vs EGL

// These two are the same whichever context is underneath, so they sit
// outside the platform split rather than being written twice.

uint32_t GlRenderer::textureFor(const TextureFile* tf, const Image* img) {
    const void* key = tf ? (const void*)tf : (const void*)img;
    if (!key) return 0;
    for (const Tex& t : textures_) if (t.key == key) return t.id;
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    // The whole mip chain the host already built, level for level. The
    // software path picks a level per triangle and samples it bilinearly;
    // GL picks per pixel, which is strictly better and the main reason the
    // two renders are close rather than identical.
    size_t levels = 0;
    if (tf && tf->hasBlocks() && s3tc_) {
        // Straight to the card in the format the file already held. No
        // decode, a quarter to an eighth of the bytes, and on a phone that
        // saving is counted twice because the GPU is reading the same RAM.
        for (size_t l = 0; l < tf->levels.size(); l++) {
            const TexLevel& lv = tf->levels[l];
            if (lv.blocks.empty() || !lv.image.width) break;
            glCompressedTexImage2D(GL_TEXTURE_2D, (GLint)l,
                                   (GLenum)tf->blockFormat,
                                   (GLsizei)lv.image.width,
                                   (GLsizei)lv.image.height, 0,
                                   (GLsizei)lv.blocks.size(), lv.blocks.data());
            bytes_ += lv.blocks.size();
            levels++;
        }
        if (levels) compressed_++;
    }
    if (!levels && tf && tf->ok()) {
        for (size_t l = 0; l < tf->levels.size(); l++) {
            const Image& im = tf->levels[l].image;
            if (!im.ok()) break;
            glTexImage2D(GL_TEXTURE_2D, (GLint)l, GL_RGBA8, (GLsizei)im.width,
                         (GLsizei)im.height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                         im.rgba.data());
            bytes_ += im.rgba.size();
            levels++;
        }
        if (levels) plain_++;
    }
    if (!levels && img && img->ok()) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)img->width,
                     (GLsizei)img->height, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     img->rgba.data());
        bytes_ += img->rgba.size();
        levels = 1;
    }
    if (!levels) { glDeleteTextures(1, &id); return 0; }
    // SLRR_GL_NOMIP=1 clamps every texture to level 0. It exists as a
    // diagnostic: the software path chooses a mip per TRIANGLE and GL chooses
    // one per PIXEL, so a road built of a few enormous triangles differs
    // across its whole surface for that reason alone. With both pinned to
    // level 0 the difference has to go somewhere else or it was never mips.
    const bool noMip = getenv("SLRR_GL_NOMIP") != nullptr;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL,
                    noMip ? 0 : (GLint)levels - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    (levels > 1 && !noMip) ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    textures_.push_back(Tex{key, id});
    if (tf) uploaded_.push_back(tf);
    return id;
}


bool GlRenderer::readback(Image& out) {
    if (!ok_) return false;
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    out.width = (uint32_t)w_;
    out.height = (uint32_t)h_;
    out.rgba.assign((size_t)w_ * h_ * 4, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w_, h_, GL_RGBA, GL_UNSIGNED_BYTE, out.rgba.data());
    // GL's origin is bottom-left and the host's images are top-down.
    const size_t row = (size_t)w_ * 4;
    std::vector<uint8_t> tmp(row);
    for (int y = 0; y < h_ / 2; y++) {
        uint8_t* a = out.rgba.data() + (size_t)y * row;
        uint8_t* b = out.rgba.data() + (size_t)(h_ - 1 - y) * row;
        std::memcpy(tmp.data(), a, row);
        std::memcpy(a, b, row);
        std::memcpy(b, tmp.data(), row);
    }
    return true;
}


void GlRenderer::upload(const std::vector<SceneBatch>& batches) {
    if (!ok_) return;
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    for (const SceneBatch& b : batches) {
        if (b.verts.empty() || b.idx.empty()) continue;
        Batch g;
        g.src = &b;
        glGenBuffers(1, &g.vbo);
        glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)(b.verts.size() * sizeof(RVertex)),
                     b.verts.data(), GL_STATIC_DRAW);
        glGenBuffers(1, &g.ibo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ibo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                     (GLsizeiptr)(b.idx.size() * sizeof(uint32_t)),
                     b.idx.data(), GL_STATIC_DRAW);
        g.count = (GLsizei)b.idx.size();
        bytes_ += b.verts.size() * sizeof(RVertex) + b.idx.size() * 4;
        tris_ += b.idx.size() / 3;

        g.tex   = textureFor(b.texFile, b.tex);
        g.tex2  = b.layer2Mode ? textureFor(b.tex2File, nullptr) : 0;
        g.illum = textureFor(b.texIllum, nullptr);
        g.env   = textureFor(b.texEnv, nullptr);
        batches_.push_back(g);
    }
}

namespace {

// The light arrays, uploaded whole. A frame has at most eight point lights
// and sixteen spots, which is the same ceiling the software path works to.
void uploadLights(GLuint p, const Light& L, bool spotsOnly) {
    const int MAXL = 8, MAXS = 16;
    float pos[3 * 16], col[3 * 16], att[3 * 16], dir[3 * 16];
    float rng[16], str[16], isSpot[16], cin[16], cout[16], fall[16];

    auto pack = [&](const PointLight* src, size_t n, size_t cap) -> int {
        const size_t m = n > cap ? cap : n;
        for (size_t i = 0; i < m; i++) {
            const PointLight& l = src[i];
            for (int k = 0; k < 3; k++) {
                pos[i * 3 + k] = l.pos[k];
                col[i * 3 + k] = l.colour[k];
                att[i * 3 + k] = l.atten[k];
                dir[i * 3 + k] = l.dir[k];
            }
            rng[i] = l.range;
            str[i] = l.strength;
            isSpot[i] = l.spot ? 1.f : 0.f;
            cin[i] = l.cosInner;
            cout[i] = l.cosOuter;
            fall[i] = l.falloff;
        }
        return (int)m;
    };

    if (!spotsOnly) {
        const int n = L.points ? pack(L.points, L.pointCount, MAXL) : 0;
        setI(p, "uNumPoints", n);
        if (n) {
            glUniform3fv(glGetUniformLocation(p, "uPPos"), n, pos);
            glUniform3fv(glGetUniformLocation(p, "uPCol"), n, col);
            glUniform3fv(glGetUniformLocation(p, "uPAtt"), n, att);
            glUniform3fv(glGetUniformLocation(p, "uPDir"), n, dir);
            glUniform1fv(glGetUniformLocation(p, "uPRange"), n, rng);
            glUniform1fv(glGetUniformLocation(p, "uPStr"), n, str);
            glUniform1fv(glGetUniformLocation(p, "uPSpot"), n, isSpot);
            glUniform1fv(glGetUniformLocation(p, "uPCosIn"), n, cin);
            glUniform1fv(glGetUniformLocation(p, "uPCosOut"), n, cout);
            glUniform1fv(glGetUniformLocation(p, "uPFall"), n, fall);
        }
    } else {
        const int n = L.spots ? pack(L.spots, L.spotCount, MAXS) : 0;
        setI(p, "uNumSpots", n);
        if (n) {
            glUniform3fv(glGetUniformLocation(p, "uSPos"), n, pos);
            glUniform3fv(glGetUniformLocation(p, "uSCol"), n, col);
            glUniform3fv(glGetUniformLocation(p, "uSAtt"), n, att);
            glUniform3fv(glGetUniformLocation(p, "uSDir"), n, dir);
            glUniform1fv(glGetUniformLocation(p, "uSRange"), n, rng);
            glUniform1fv(glGetUniformLocation(p, "uSStr"), n, str);
            glUniform1fv(glGetUniformLocation(p, "uSCosIn"), n, cin);
            glUniform1fv(glGetUniformLocation(p, "uSCosOut"), n, cout);
        }
    }
}

} // namespace

void GlRenderer::uploadDynamic(const std::vector<SceneBatch>& batches) {
    if (!ok_) return;
    dynUsed_ = 0;
    for (const SceneBatch& b : batches) {
        if (b.verts.empty() || b.idx.empty()) continue;
        if (dynUsed_ == dyn_.size()) {
            Batch g;
            glGenBuffers(1, &g.vbo);
            glGenBuffers(1, &g.ibo);
            dyn_.push_back(g);
        }
        Batch& g = dyn_[dynUsed_++];
        g.src = &b;
        // GL_STREAM_DRAW and a whole-buffer respecify: the driver orphans the
        // old storage rather than stalling on the one the last frame is still
        // reading.
        glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
        glBufferData(GL_ARRAY_BUFFER,
                     (GLsizeiptr)(b.verts.size() * sizeof(RVertex)),
                     b.verts.data(), GL_STREAM_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ibo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                     (GLsizeiptr)(b.idx.size() * sizeof(uint32_t)),
                     b.idx.data(), GL_STREAM_DRAW);
        g.count = (GLsizei)b.idx.size();
        g.tex   = textureFor(b.texFile, b.tex);
        g.tex2  = b.layer2Mode ? textureFor(b.tex2File, nullptr) : 0;
        g.illum = textureFor(b.texIllum, nullptr);
        g.env   = textureFor(b.texEnv, nullptr);
    }
}

bool GlRenderer::readbackInto(Framebuffer& fb) {
    if (!ok_ || fb.w != w_ || fb.h != h_) return false;
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    const size_t row = (size_t)w_ * 4;
    if (fb.colour.size() < row * (size_t)h_) fb.colour.assign(row * h_, 0);
    // ONE glReadPixels, then flip in memory. A read per row looks tidy and is
    // badly wrong: every call is a synchronisation point, and on a tile-based
    // GPU - which is every phone - it forces the tile buffers to be resolved
    // and the pipeline drained, once per row.
    if (staging_.size() < row * (size_t)h_) staging_.assign(row * h_, 0);
    glReadPixels(0, 0, w_, h_, GL_RGBA, GL_UNSIGNED_BYTE, staging_.data());
    for (int y = 0; y < h_; y++)
        std::memcpy(fb.colour.data() + (size_t)(h_ - 1 - y) * row,
                    staging_.data() + (size_t)y * row, row);
    return true;
}

// One pixel of depth (0 near .. 1 far), y from the top; -1 where the
// context cannot read depth back (OpenGL ES).
float GlRenderer::depthAt(int x, int yTop) {
#if defined(SLRR_GL_DESKTOP)
    if (!ok_ || x < 0 || yTop < 0 || x >= w_ || yTop >= h_) return -1.f;
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    float d = -1.f;
    glReadPixels(x, h_ - 1 - yTop, 1, 1, 0x1902 /* GL_DEPTH_COMPONENT */, 0x1406 /* GL_FLOAT */, &d);
    return d;
#else
    (void)x; (void)yTop;
    return -1.f;
#endif
}

// ------------------------------------------------------------------- glows

namespace {
const char* kGlowVert = R"(
layout(location = 0) in vec3 aNdc;
layout(location = 1) in vec2 aUV;
layout(location = 2) in vec3 aCol;
out vec2 vUV;
out vec3 vCol;
void main() {
    gl_Position = vec4(aNdc, 1.0);
    vUV = aUV;
    vCol = aCol;
}
)";
const char* kGlowFrag = R"(
in vec2 vUV;
in vec3 vCol;
uniform sampler2D uTex;
uniform float uHasTex;
uniform float uGain;
out vec4 oColour;
void main() {
    float w;
    if (uHasTex > 0.5) {
        vec3 s = texture(uTex, vUV).rgb;
        // The atlas is a white glow on black: its own luminance IS the
        // falloff, which is why these are added and not blended.
        w = (s.r + s.g + s.b) / 3.0;
    } else {
        vec2 d = vUV - vec2(0.5);
        w = max(0.0, 1.0 - dot(d, d) * 4.0);
    }
    w *= uGain;
    if (w <= 0.002) discard;
    oColour = vec4(vCol * w, 1.0);
}
)";
} // namespace

void GlRenderer::drawGlowsGl(const GlFrame& f, const Glow* glows, size_t count,
                             float gain) {
    if (!ok_ || !count || gain <= 0.f) return;
    if (!glowProg_) {
        std::string e;
        GLuint vs = compile(GL_VERTEX_SHADER, kGlowVert, &e);
        GLuint fs = vs ? compile(GL_FRAGMENT_SHADER, kGlowFrag, &e) : 0;
        if (!fs) { if (vs) glDeleteShader(vs); glowProg_ = 0; return; }
        glowProg_ = glCreateProgram();
        glAttachShader(glowProg_, vs);
        glAttachShader(glowProg_, fs);
        glLinkProgram(glowProg_);
        glDeleteShader(vs);
        glDeleteShader(fs);
        glGenBuffers(1, &glowVbo_);
    }

    // One quad per visible glow, built in NDC on the CPU. The projection is
    // the same matrix the scene used, so the quad's z lands exactly where the
    // light is and the depth test occludes it per pixel - where the software
    // path takes a single sample at the centre, which is what a hardware
    // occlusion query degenerates to for a point.
    struct GV { float x, y, z, u, v, r, g, b; };
    std::vector<GV> quads;
    quads.reserve(count * 6);
    size_t batched = 0;
    const Image* atlas = nullptr;
    for (size_t i = 0; i < count; i++) {
        const Glow& G = glows[i];
        float p[4];
        for (int r = 0; r < 4; r++)
            p[r] = f.mvp.m[r * 4 + 0] * G.pos[0] + f.mvp.m[r * 4 + 1] * G.pos[1]
                 + f.mvp.m[r * 4 + 2] * G.pos[2] + f.mvp.m[r * 4 + 3];
        if (p[3] <= 1e-4f) continue;
        const float iw = 1.0f / p[3];
        const float nx = p[0] * iw, ny = p[1] * iw, nz = p[2] * iw;
        const float dx = G.pos[0] - f.eye[0], dy = G.pos[1] - f.eye[1],
                    dz = G.pos[2] - f.eye[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > G.range) continue;
        const float t = G.range > 0.f ? std::fmin(1.0f, d / G.range) : 1.0f;
        // Authored at 768p, so the size follows the frame height.
        const float half = 0.5f * (G.maxSize + (G.minSize - G.maxSize) * t)
                         * (float)h_ / 768.0f;
        if (half < 0.5f) continue;
        const float hx = 2.0f * half / (float)w_, hy = 2.0f * half / (float)h_;
        if (G.tex && G.tex->ok() && !atlas) atlas = G.tex;
        const float u0 = G.uv[0], v0 = G.uv[1], u1 = G.uv[2], v1 = G.uv[3];
        // +y is the TOP of the quad, which is where v0 belongs.
        const GV a{nx - hx, ny + hy, nz, u0, v0, G.colour[0], G.colour[1], G.colour[2]};
        const GV b{nx + hx, ny + hy, nz, u1, v0, G.colour[0], G.colour[1], G.colour[2]};
        const GV c{nx + hx, ny - hy, nz, u1, v1, G.colour[0], G.colour[1], G.colour[2]};
        const GV e{nx - hx, ny - hy, nz, u0, v1, G.colour[0], G.colour[1], G.colour[2]};
        quads.push_back(a); quads.push_back(b); quads.push_back(c);
        quads.push_back(a); quads.push_back(c); quads.push_back(e);
        batched++;
    }
    if (quads.empty()) return;

    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    glUseProgram(glowProg_);
    glBindBuffer(GL_ARRAY_BUFFER, glowVbo_);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(quads.size() * sizeof(GV)),
                 quads.data(), GL_STREAM_DRAW);
    const GLsizei gstride = (GLsizei)sizeof(GV);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, gstride, (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, gstride, (void*)12);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, gstride, (void*)20);
    glEnableVertexAttribArray(3);
    glDisableVertexAttribArray(3);
    glEnableVertexAttribArray(4);
    glDisableVertexAttribArray(4);

    setI(glowProg_, "uTex", 0);
    setF(glowProg_, "uGain", gain);
    setF(glowProg_, "uHasTex", atlas ? 1.f : 0.f);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, atlas ? textureFor(nullptr, atlas) : 0);

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);          // additive: the glow IS light
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)quads.size());
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glUseProgram(prog_);
    setF(prog_, "uInvGamma", 1.f / gamma_);
}

void GlRenderer::draw(const GlFrame& f, const LookParams& lp) {
    if (!ok_) return;
    drawn_ = 0;
    tested_ = 0;
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    glViewport(0, 0, w_, h_);
    glClearColor(f.clear[0] / 255.f, f.clear[1] / 255.f, f.clear[2] / 255.f, 1.f);
    glClearDepthf(1.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    // SLRR's geometry is not reliably wound - Material::twoSided is true for
    // every batch in the corpus - so there is no back-face culling to do.
    glDisable(GL_CULL_FACE);
    glUseProgram(prog_);
    setF(prog_, "uInvGamma", 1.f / gamma_);

    // GL wants column-major; Mat4 is row-major.
    float mt[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) mt[c * 4 + r] = f.mvp.m[r * 4 + c];
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uMVP"), 1, GL_FALSE, mt);
    set3(prog_, "uEye", f.eye);

    setI(prog_, "uTex", 0);
    setI(prog_, "uTex2", 1);
    setI(prog_, "uIllum", 2);
    setI(prog_, "uEnv", 3);

    const Light fallback;
    const Light& lit     = f.lit     ? *f.lit     : fallback;
    const Light& unlit   = f.unlit   ? *f.unlit   : fallback;
    const Light& selfLit = f.selfLit ? *f.selfLit : fallback;

    const GLsizei stride = (GLsizei)sizeof(RVertex);
    auto bindAttribs = [&](const Batch& g) {
        glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ibo);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void*)12);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (void*)20);
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void*)28);
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, stride, (void*)32);
    };

    // The skydome first: its own matrix, no lighting of any kind (the sky IS
    // the light level), no lamps, depth written like any opaque surface.
    if (f.skyVerts && f.skyIndexCount && f.skyTex && f.skyTex->ok()) {
        GLuint sv = 0, si = 0;
        if (!skyVbo_) {
            glGenBuffers(1, &skyVbo_);
            glGenBuffers(1, &skyIbo_);
            glBindBuffer(GL_ARRAY_BUFFER, skyVbo_);
            glBufferData(GL_ARRAY_BUFFER,
                         (GLsizeiptr)(f.skyVertexCount * sizeof(RVertex)),
                         f.skyVerts, GL_STATIC_DRAW);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, skyIbo_);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                         (GLsizeiptr)(f.skyIndexCount * sizeof(uint32_t)),
                         f.skyIdx, GL_STATIC_DRAW);
        }
        sv = skyVbo_; si = skyIbo_;
        float st2[16];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) st2[c * 4 + r] = f.skyMvp.m[r * 4 + c];
        glUniformMatrix4fv(glGetUniformLocation(prog_, "uMVP"), 1, GL_FALSE, st2);
        setF(prog_, "uLit", 0.f);
        setF(prog_, "uAmbient", 1.f);
        setF(prog_, "uStrength", 0.f);
        setI(prog_, "uNumPoints", 0);
        setI(prog_, "uNumSpots", 0);
        setF(prog_, "uUseVertexColour", 0.f);
        setF(prog_, "uHasTex", 1.f);
        setF(prog_, "uHasTex2", 0.f);
        setF(prog_, "uHasIllum", 0.f);
        setF(prog_, "uHasEnv", 0.f);
        setI(prog_, "uLayer2Mode", 0);
        setF(prog_, "uLayer2Invert", 0.f);
        setF(prog_, "uSurfaceInAlpha", 0.f);
        setI(prog_, "uPaintMode", 0);
        const float one[3] = {1, 1, 1};
        set3(prog_, "uPaint", one);
        set3(prog_, "uTint", one);
        setF(prog_, "uTintScale", 1.f);
        setF(prog_, "uAlphaTest", 0.f);
        setF(prog_, "uBlend", 0.f);
        setF(prog_, "uConstAlpha", 1.f);
        setF(prog_, "uIllumScale", 0.f);
        setF(prog_, "uReflect", 0.f);
        setF(prog_, "uReflectMasked", 0.f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, textureFor(f.skyTex, nullptr));
        glBindBuffer(GL_ARRAY_BUFFER, sv);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, si);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void*)12);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (void*)20);
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void*)28);
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, stride, (void*)32);
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);
        glDrawElements(GL_TRIANGLES, (GLsizei)f.skyIndexCount, GL_UNSIGNED_INT,
                       (void*)0);
        // Back to the scene matrix.
        glUniformMatrix4fv(glGetUniformLocation(prog_, "uMVP"), 1, GL_FALSE, mt);
    }

    // Opaque first with depth writes on, then the blended batches with them
    // off. Same order, same reason, as the software path: one pass, no
    // per-triangle sorting.
    for (int pass = 0; pass < 2; pass++) {
        const bool blendPass = (pass == 1);
        if (blendPass) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
        } else {
            glDisable(GL_BLEND);
            glDepthMask(GL_TRUE);
        }
        for (size_t bi = 0; bi < batches_.size() + dynUsed_; bi++) {
            const Batch& g = bi < batches_.size() ? batches_[bi]
                                                  : dyn_[bi - batches_.size()];
            const SceneBatch& b = *g.src;
            if (b.blend != blendPass) continue;
            const Material m = materialFor(b, lp);
            const Light& L = b.selfLit ? selfLit : (b.vertexColour ? unlit : lit);

            float ldir[3] = {-L.dir[0], -L.dir[1], -L.dir[2]};
            const float ln = std::sqrt(ldir[0]*ldir[0] + ldir[1]*ldir[1]
                                     + ldir[2]*ldir[2]);
            if (ln > 1e-6f) for (int k = 0; k < 3; k++) ldir[k] /= ln;
            setF(prog_, "uLit", L.strength > 0.f ? 1.f : 0.f);
            set3(prog_, "uLdir", ldir);
            setF(prog_, "uAmbient", L.ambient);
            setF(prog_, "uStrength", L.strength);
            uploadLights(prog_, L, false);
            uploadLights(prog_, L, true);

            setF(prog_, "uUseVertexColour", m.useVertexColour ? 1.f : 0.f);
            setF(prog_, "uHasTex", g.tex ? 1.f : 0.f);
            setF(prog_, "uHasTex2", g.tex2 ? 1.f : 0.f);
            setF(prog_, "uHasIllum", (g.illum && m.illumScale > 0.f) ? 1.f : 0.f);
            setI(prog_, "uLayer2Mode",
                 m.layer2Mode == Material::kByLayer2Alpha ? 3
               : m.layer2Mode == Material::kByLayer1Alpha ? 2
               : m.layer2Mode == Material::kByVertexColour ? 1 : 0);
            setF(prog_, "uLayer2Invert", m.layer2Invert ? 1.f : 0.f);
            setF(prog_, "uSurfaceInAlpha", m.surfaceInAlpha ? 1.f : 0.f);
            setI(prog_, "uPaintMode", m.paintMode == Material::kPaintUnderAlpha ? 1 : 0);
            set3(prog_, "uPaint", m.paint);
            setF(prog_, "uAlphaTest", m.alphaTest ? 1.f : 0.f);
            setF(prog_, "uBlend", m.blend ? 1.f : 0.f);
            setF(prog_, "uConstAlpha", m.constantAlpha);
            setF(prog_, "uIllumScale", m.illumScale);
            setF(prog_, "uTintScale", m.tintScale);
            set3(prog_, "uTint", m.tint);
            // The env map may be the shared sky one, which has no batch
            // texture of its own - fetch it lazily the first time it is used.
            GLuint env = g.env;
            if (!env && m.envMap) env = textureFor(nullptr, m.envMap);
            setF(prog_, "uHasEnv", (env && m.reflectAmount > 0.f) ? 1.f : 0.f);
            setF(prog_, "uReflect", m.reflectAmount);
            setF(prog_, "uReflectMasked", m.reflectMaskedByAlpha ? 1.f : 0.f);

            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, g.tex);
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, g.tex2);
            glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, g.illum);
            glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, env);

            bindAttribs(g);
            // Whole batch, or just the object ranges that survive. Adjacent
            // survivors are merged so a street of visible buildings is one
            // draw and not forty.
            if (f.cull && !b.objects.empty()) {
                uint32_t runFirst = 0, runCount = 0;
                auto flush = [&]() {
                    if (!runCount) return;
                    glDrawElements(GL_TRIANGLES, (GLsizei)(runCount * 3),
                                   GL_UNSIGNED_INT,
                                   (void*)(uintptr_t)(runFirst * 3 * sizeof(uint32_t)));
                    tested_ += runCount;
                    runCount = 0;
                };
                for (const SceneBatch::ObjRange& o : b.objects) {
                    const float dx = o.c[0] - f.eye[0], dy = o.c[1] - f.eye[1],
                                dz = o.c[2] - f.eye[2];
                    const float d2 = dx*dx + dy*dy + dz*dz;
                    const float lim = f.farDist + o.r;
                    bool keep = !(f.farDist > 0.f && d2 > lim * lim);
                    if (keep && d2 > o.r * o.r) {
                        const float d = std::sqrt(d2);
                        const float hyp = std::sqrt(std::fmax(dx*dx + dz*dz, 1e-6f));
                        const float dp = (dx * f.fwd[0] + dz * f.fwd[2]) / hyp;
                        if (dp < f.cosHalf - o.r / d) keep = false;
                    }
                    if (!keep) { flush(); continue; }
                    if (runCount && runFirst + runCount == o.first) runCount += o.count;
                    else { flush(); runFirst = o.first; runCount = o.count; }
                }
                flush();
            } else {
                glDrawElements(GL_TRIANGLES, g.count, GL_UNSIGNED_INT, (void*)0);
                tested_ += (size_t)g.count / 3;
            }
            drawn_++;
        }
    }
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glFlush();
}


// ------------------------------------------------------ the raster backend

uint32_t GlRenderer::imageTexture(const Image* img, const TexLevel* levels, size_t levelCount) {
    if (!img || !img->ok()) return 0;
    for (ImgTex& t : imgTex_)
        if (t.key == img) {
            if (t.data == img->rgba.data() && t.w == img->width && t.h == img->height) return t.id;
            glDeleteTextures(1, &t.id);       // the image was rebuilt in place
            t = imgTex_.back(); imgTex_.pop_back();
            break;
        }
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    size_t n = 0;
    if (levels && levelCount && &levels[0].image == img) {
        for (size_t l = 0; l < levelCount; l++) {
            const Image& im = levels[l].image;
            if (!im.ok()) break;
            // A chain is only a chain if every level halves.
            if (l && (im.width != std::max(1u, levels[l-1].image.width / 2)
                   || im.height != std::max(1u, levels[l-1].image.height / 2))) break;
            glTexImage2D(GL_TEXTURE_2D, (GLint)l, GL_RGBA8, (GLsizei)im.width, (GLsizei)im.height,
                         0, GL_RGBA, GL_UNSIGNED_BYTE, im.rgba.data());
            n++;
        }
    }
    if (!n) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei)img->width, (GLsizei)img->height,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, img->rgba.data());
        n = 1;
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, (GLint)n - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, n > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    ImgTex t; t.key = img; t.data = img->rgba.data(); t.w = img->width; t.h = img->height; t.id = id;
    imgTex_.push_back(t);
    return id;
}

void GlRenderer::nextFrame() {
    frameNo_++;
    itemDraws_ = 0;
    // Geometry nothing has drawn for ten seconds of frames is let go.
    if ((frameNo_ & 63) == 0)
        for (size_t k = 0; k < geo_.size(); ) {
            if (frameNo_ - geo_[k].last > 600) {
                glDeleteBuffers(1, &geo_[k].vbo);
                glDeleteBuffers(1, &geo_[k].ibo);
                geo_[k] = geo_.back(); geo_.pop_back();
            } else k++;
        }
}

void GlRenderer::dropStatic() {
    if (!ok_) return;
    for (Batch& b : batches_) {
        if (b.vbo) glDeleteBuffers(1, &b.vbo);
        if (b.ibo) glDeleteBuffers(1, &b.ibo);
    }
    batches_.clear();
    dynUsed_ = 0;
    // Their textures were keyed by TextureFile, and those files are about
    // to be freed with the city.
    for (Tex& t : textures_) if (t.id) glDeleteTextures(1, &t.id);
    textures_.clear();
    uploaded_.clear();
    if (skyVbo_) { glDeleteBuffers(1, &skyVbo_); glDeleteBuffers(1, &skyIbo_); skyVbo_ = skyIbo_ = 0; }
    tris_ = 0; bytes_ = 0;
}

void GlRenderer::rbClear(uint8_t r, uint8_t g, uint8_t b) {
    if (!ok_) return;
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    glViewport(0, 0, w_, h_);
    glDepthMask(GL_TRUE);
    glClearColor(r / 255.f, g / 255.f, b / 255.f, 1.f);
    glClearDepthf(1.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

void GlRenderer::rbClearDepth() {
    if (!ok_) return;
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    glDepthMask(GL_TRUE);
    glClearDepthf(1.f);
    glClear(GL_DEPTH_BUFFER_BIT);
}

void GlRenderer::rbDraw(const Mat4& mvp, const DrawItem* items, size_t n) {
    if (!ok_ || !n) return;
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    glViewport(0, 0, w_, h_);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_CULL_FACE);
    glUseProgram(prog_);
    setF(prog_, "uInvGamma", 1.f / gamma_);
    float mt[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) mt[c * 4 + r] = mvp.m[r * 4 + c];
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uMVP"), 1, GL_FALSE, mt);
    setI(prog_, "uTex", 0);
    setI(prog_, "uTex2", 1);
    setI(prog_, "uIllum", 2);
    setI(prog_, "uEnv", 3);
    if (!streamVbo_) { glGenBuffers(1, &streamVbo_); glGenBuffers(1, &streamIbo_); }
    const GLsizei stride = (GLsizei)sizeof(RVertex);
    const Light fallbackL;
    const Material fallbackM;
    for (size_t k = 0; k < n; k++) {
        const DrawItem& it = items[k];
        if (!it.verts || !it.idx || !it.vertexCount || !it.indexCount) continue;
        const Material& m = it.mat ? *it.mat : fallbackM;
        const Light& L = it.light ? *it.light : fallbackL;

        set3(prog_, "uEye", L.eye);
        float ldir[3] = {-L.dir[0], -L.dir[1], -L.dir[2]};
        const float ln = std::sqrt(ldir[0]*ldir[0] + ldir[1]*ldir[1] + ldir[2]*ldir[2]);
        if (ln > 1e-6f) for (int q = 0; q < 3; q++) ldir[q] /= ln;
        setF(prog_, "uLit", L.strength > 0.f ? 1.f : 0.f);
        set3(prog_, "uLdir", ldir);
        setF(prog_, "uAmbient", L.ambient);
        setF(prog_, "uStrength", L.strength);
        uploadLights(prog_, L, false);
        uploadLights(prog_, L, true);

        const Image* base = (m.levels && m.levelCount) ? &m.levels[0].image : m.texture;
        const GLuint tex = imageTexture(base, m.levels, m.levelCount);
        const GLuint tex2 = (m.layer2Mode != Material::kNoLayer2 && m.levels2 && m.levelCount2)
                          ? imageTexture(&m.levels2[0].image, m.levels2, m.levelCount2) : 0;
        const GLuint illum = (m.levelsIllum && m.levelCountIllum && m.illumScale > 0.f)
                           ? imageTexture(&m.levelsIllum[0].image, m.levelsIllum, m.levelCountIllum) : 0;
        const GLuint env = (m.envMap && m.reflectAmount > 0.f) ? imageTexture(m.envMap, nullptr, 0) : 0;

        setF(prog_, "uUseVertexColour", m.useVertexColour ? 1.f : 0.f);
        setF(prog_, "uHasTex", tex ? 1.f : 0.f);
        setF(prog_, "uHasTex2", tex2 ? 1.f : 0.f);
        setF(prog_, "uHasIllum", illum ? 1.f : 0.f);
        setI(prog_, "uLayer2Mode",
             m.layer2Mode == Material::kByLayer2Alpha ? 3
           : m.layer2Mode == Material::kByLayer1Alpha ? 2
           : m.layer2Mode == Material::kByVertexColour ? 1 : 0);
        setF(prog_, "uLayer2Invert", m.layer2Invert ? 1.f : 0.f);
        setF(prog_, "uSurfaceInAlpha", m.surfaceInAlpha ? 1.f : 0.f);
        setI(prog_, "uPaintMode", m.paintMode == Material::kPaintUnderAlpha ? 1 : 0);
        set3(prog_, "uPaint", m.paint);
        setF(prog_, "uAlphaTest", m.alphaTest ? 1.f : 0.f);
        setF(prog_, "uBlend", m.blend ? 1.f : 0.f);
        setF(prog_, "uConstAlpha", m.constantAlpha);
        setF(prog_, "uIllumScale", m.illumScale);
        setF(prog_, "uTintScale", m.tintScale);
        set3(prog_, "uTint", m.tint);
        setF(prog_, "uHasEnv", env ? 1.f : 0.f);
        setF(prog_, "uReflect", m.reflectAmount);
        setF(prog_, "uReflectMasked", m.reflectMaskedByAlpha ? 1.f : 0.f);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, tex);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, tex2);
        glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, illum);
        glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, env);

        if (m.blend) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
        } else {
            glDisable(GL_BLEND);
            glDepthMask(GL_TRUE);
        }

        // Small things (a UI quad, a line of text) are built on the stack
        // every frame: streamed. Anything bigger is a mesh that persists.
        GLuint vbo = streamVbo_, ibo = streamIbo_;
        if (it.vertexCount > 256) {
            const uint8_t* vb = reinterpret_cast<const uint8_t*>(it.verts);
            const size_t vbytes = it.vertexCount * sizeof(RVertex);
            uint32_t sum = 2166136261u;
            for (size_t q = 0; q < 64 && q < vbytes; q++) sum = (sum ^ vb[q]) * 16777619u;
            for (size_t q = vbytes > 64 ? vbytes - 64 : 0; q < vbytes; q++) sum = (sum ^ vb[q]) * 16777619u;
            for (size_t q = vbytes / 2; q < vbytes / 2 + 64 && q < vbytes; q++) sum = (sum ^ vb[q]) * 16777619u;
            Geo* hit = nullptr;
            for (Geo& g : geo_)
                if (g.v == it.verts && g.vn == it.vertexCount && g.i == it.idx && g.in == it.indexCount) {
                    hit = &g; break;
                }
            if (hit && hit->sum != sum) {
                glBindBuffer(GL_ARRAY_BUFFER, hit->vbo);
                glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)vbytes, it.verts, GL_STATIC_DRAW);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, hit->ibo);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(it.indexCount * 4), it.idx, GL_STATIC_DRAW);
                hit->sum = sum;
            }
            if (!hit) {
                Geo g;
                g.v = it.verts; g.vn = it.vertexCount; g.i = it.idx; g.in = it.indexCount; g.sum = sum;
                glGenBuffers(1, &g.vbo);
                glBindBuffer(GL_ARRAY_BUFFER, g.vbo);
                glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)vbytes, it.verts, GL_STATIC_DRAW);
                glGenBuffers(1, &g.ibo);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g.ibo);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(it.indexCount * 4), it.idx, GL_STATIC_DRAW);
                geo_.push_back(g);
                hit = &geo_.back();
            }
            hit->last = frameNo_;
            vbo = hit->vbo; ibo = hit->ibo;
            glBindBuffer(GL_ARRAY_BUFFER, vbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
        } else {
            glBindBuffer(GL_ARRAY_BUFFER, vbo);
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(it.vertexCount * sizeof(RVertex)), it.verts, GL_STREAM_DRAW);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(it.indexCount * 4), it.idx, GL_STREAM_DRAW);
        }
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void*)12);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (void*)20);
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void*)28);
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, stride, (void*)32);
        glDrawElements(GL_TRIANGLES, (GLsizei)it.indexCount, GL_UNSIGNED_INT, (void*)0);
        itemDraws_++;
    }
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
}

void GlRenderer::rbBlit(int x, int y, int w, int h, const uint8_t* rgba) {
    if (!ok_ || w <= 0 || h <= 0 || !rgba) return;
    if (!blitTex_) glGenTextures(1, &blitTex_);
    glBindFramebuffer(GL_FRAMEBUFFER, target_);
    glViewport(0, 0, w_, h_);
    glUseProgram(prog_);
    setF(prog_, "uInvGamma", 1.f / gamma_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, blitTex_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const float x0 = (float)x / w_ * 2.f - 1.f, x1 = (float)(x + w) / w_ * 2.f - 1.f;
    const float y0 = 1.f - (float)y / h_ * 2.f, y1 = 1.f - (float)(y + h) / h_ * 2.f;
    RVertex v[4];
    const float px[4] = {x0, x1, x1, x0}, py[4] = {y0, y0, y1, y1};
    const float uu[4] = {0, 1, 1, 0}, vv[4] = {0, 0, 1, 1};
    for (int k = 0; k < 4; k++) {
        v[k].pos[0] = px[k]; v[k].pos[1] = py[k]; v[k].pos[2] = 0.f;
        v[k].uv[0] = uu[k]; v[k].uv[1] = vv[k];
        v[k].nrm[0] = 0; v[k].nrm[1] = 0; v[k].nrm[2] = 1;
    }
    const uint32_t ix[6] = {0, 1, 2, 0, 2, 3};
    const float idm[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uMVP"), 1, GL_FALSE, idm);
    setI(prog_, "uTex", 0);
    setF(prog_, "uLit", 0.f); setF(prog_, "uAmbient", 1.f); setF(prog_, "uStrength", 0.f);
    setI(prog_, "uNumPoints", 0); setI(prog_, "uNumSpots", 0);
    setF(prog_, "uUseVertexColour", 0.f);
    setF(prog_, "uHasTex", 1.f); setF(prog_, "uHasTex2", 0.f); setF(prog_, "uHasIllum", 0.f); setF(prog_, "uHasEnv", 0.f);
    setI(prog_, "uLayer2Mode", 0); setF(prog_, "uLayer2Invert", 0.f); setF(prog_, "uSurfaceInAlpha", 0.f);
    setI(prog_, "uPaintMode", 0);
    const float one[3] = {1, 1, 1};
    set3(prog_, "uPaint", one); set3(prog_, "uTint", one);
    setF(prog_, "uTintScale", 1.f); setF(prog_, "uAlphaTest", 0.f); setF(prog_, "uBlend", 1.f);
    setF(prog_, "uConstAlpha", 1.f); setF(prog_, "uIllumScale", 0.f);
    setF(prog_, "uReflect", 0.f); setF(prog_, "uReflectMasked", 0.f);
    if (!streamVbo_) { glGenBuffers(1, &streamVbo_); glGenBuffers(1, &streamIbo_); }
    glBindBuffer(GL_ARRAY_BUFFER, streamVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, streamIbo_);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof ix, ix, GL_STREAM_DRAW);
    const GLsizei stride = (GLsizei)sizeof(RVertex);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, (void*)12);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (void*)20);
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, (void*)28);
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 3, GL_FLOAT, GL_FALSE, stride, (void*)32);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_INT, (void*)0);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
}

#else   // built without GL

struct GlRenderer::Batch { int unused; };
struct GlRenderer::Tex { int unused; };
struct GlRenderer::Geo { int unused; };
struct GlRenderer::ImgTex { int unused; };
GlRenderer::GlRenderer() = default;
GlRenderer::~GlRenderer() {}
size_t GlRenderer::uploadedBatches() const { return 0; }
size_t GlRenderer::releaseUploadedImages(std::map<std::string, TextureFile>&) { return 0; }
bool GlRenderer::init(int, int, std::string* err, const GlTarget*) {
    if (err) *err = "built without GL (install libegl-dev and libgles-dev)";
    return false;
}
void GlRenderer::shutdown() {}
void GlRenderer::upload(const std::vector<SceneBatch>&) {}
void GlRenderer::draw(const GlFrame&, const LookParams&) {}
void GlRenderer::uploadDynamic(const std::vector<SceneBatch>&) {}
void GlRenderer::drawGlowsGl(const GlFrame&, const Glow*, size_t, float) {}
bool GlRenderer::readbackInto(Framebuffer&) { return false; }
float GlRenderer::depthAt(int, int) { return -1.f; }
uint32_t GlRenderer::textureFor(const TextureFile*, const Image*) { return 0; }
bool GlRenderer::readback(Image&) { return false; }
bool GlRenderer::present() { return false; }
bool GlRenderer::setSwapInterval(int) { return false; }
bool GlRenderer::makeCurrent() { return false; }
void GlRenderer::doneCurrent() {}
void GlRenderer::releaseForExit() {}
void GlRenderer::rbDraw(const Mat4&, const DrawItem*, size_t) {}
void GlRenderer::rbClear(uint8_t, uint8_t, uint8_t) {}
void GlRenderer::rbClearDepth() {}
void GlRenderer::rbBlit(int, int, int, int, const uint8_t*) {}
void GlRenderer::dropStatic() {}
void GlRenderer::nextFrame() {}
uint32_t GlRenderer::imageTexture(const Image*, const TexLevel*, size_t) { return 0; }

#endif

} // namespace slrr
