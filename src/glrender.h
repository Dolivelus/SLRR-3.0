// The same scene, on real hardware.
//
// The software rasteriser in raster.cpp stays the reference: it is what
// decoded the material model in the first place, and `--view` renders with
// it. This is the hardware path, and its job is to reproduce that output -
// not to be prettier. Where the two disagree, the software one is right and
// the difference is a bug, which is why both build their Material from the
// same piece of code and why `--glview` exists to diff them.
//
// OpenGL ES 3.0, so one backend covers desktop (Mesa/GL 4.3) and Android.
// The context comes from EGL: a window surface when there is one, and Mesa's
// surfaceless platform when there is not, so a headless box can still render
// and compare.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "raster.h"
#include "scene.h"
#include "texture.h"

namespace slrr {

// What a frame needs beyond the geometry. The software path assembles the
// same values into Material and Light.
struct GlFrame {
    Mat4  mvp;
    float eye[3] = {0, 0, 0};
    const Light* lit = nullptr;       // for batches without vertex colour
    const Light* unlit = nullptr;     // for batches that carry baked light
    const Light* selfLit = nullptr;   // lamp lenses: emits, never dimmed
    uint8_t clear[3] = {0, 0, 0};
    // Object-level culling. The buffers never move - only the index RANGE a
    // draw covers changes - so "upload once" still holds, and a building
    // behind the camera costs one sphere test instead of 500 triangles
    // through the vertex shader.
    bool  cull = false;
    float fwd[3] = {0, 0, 1};
    float farDist = 0.f;
    float cosHalf = -1.f;
    // The skydome, if this frame has one. It is drawn first and with its OWN
    // matrix, because it rides with the camera - the software path does the
    // same, and without it almost every pixel of a comparison differs for a
    // reason that has nothing to do with the shader.
    const RVertex*     skyVerts = nullptr;
    size_t             skyVertexCount = 0;
    const uint32_t*    skyIdx = nullptr;
    size_t             skyIndexCount = 0;
    Mat4               skyMvp;
    const TextureFile* skyTex = nullptr;
};

// Where the frame is to land. With no target, EGL's surfaceless platform and
// an offscreen FBO: that is how a headless box renders and how `--view ... gl`
// reads a frame back to compare it. With one, a real window surface and
// eglSwapBuffers - which is the only arrangement Android will accept, and the
// right one everywhere else, because reading a frame back off the GPU to blit
// it with the CPU throws away most of what the GPU just saved.
struct GlTarget {
    enum Platform { kSurfaceless = 0, kX11, kAndroid, kWin32 };
    Platform platform = kSurfaceless;
    void* nativeDisplay = nullptr;    // X11 Display*; nullptr on Android
    void* nativeWindow = nullptr;     // X11 Window id; ANativeWindow* on Android
};

class GlRenderer : public RasterBackend {
public:
    // Both declared out of line: the Batch and Tex members are opaque here,
    // so the vector's constructor and destructor must be instantiated in
    // glrender.cpp, where they are complete.
    GlRenderer();
    ~GlRenderer();

    // Bring up a context and an offscreen target. Returns false and fills
    // `err` when there is no GL to be had, which is not fatal - the caller
    // falls back to the software path.
    bool init(int w, int h, std::string* err, const GlTarget* target = nullptr);
    void shutdown();
    bool ok() const { return ok_; }
    const std::string& info() const { return info_; }

    // Upload the static scene ONCE. This is the whole point: the software
    // path walks the city through culling and setup every frame, and here it
    // goes to the card at load and stays there.
    void upload(const std::vector<SceneBatch>& batches);
    // How many of the uploaded batches a frame actually drew.
    size_t drawnBatches() const { return drawn_; }
    // Triangles the last frame actually submitted, after culling.
    size_t drawnTriangles() const { return tested_; }
    size_t uploadedBatches() const;
    size_t uploadedTriangles() const { return tris_; }
    size_t uploadedBytes() const { return bytes_; }
    // How many textures went up as compressed blocks and how many as RGBA8.
    size_t compressedTextures() const { return compressed_; }
    size_t plainTextures() const { return plain_; }
    bool   haveS3tc() const { return s3tc_; }

    // Drop the CPU-side decoded images for every texture the card now holds.
    // Returns the bytes freed. Only safe once nothing else will sample them,
    // which on the hardware path means after upload - the software rasteriser
    // is the one consumer left and it is not running.
    size_t releaseUploadedImages(std::map<std::string, TextureFile>& cache);

    // Batches that change every frame - the cars. They go into a pool of
    // buffers that is reused rather than reallocated, because a car is
    // re-stamped from scratch each frame and uploading 90k triangles into
    // fresh buffers sixty times a second is how a GL backend ends up slower
    // than the software one it replaced.
    void uploadDynamic(const std::vector<SceneBatch>& batches);

    // Draw every uploaded batch, opaque pass then blended.
    void draw(const GlFrame& f, const LookParams& lp);

    // Lens-flare glows, additively, after the scene. Camera-facing quads with
    // the depth test on and depth writes off, so a lamp behind a building is
    // occluded per pixel - which is strictly better than the software path's
    // single test at the sprite's centre.
    void drawGlowsGl(const GlFrame& f, const Glow* glows, size_t count,
                     float gain);

    // Straight into a software framebuffer's colour plane, for callers that
    // present through the existing path. Depth is not read back: nothing
    // downstream uses it once the glows are drawn on the card.
    bool readbackInto(Framebuffer& fb);
    float depthAt(int x, int yTop);     // one depth sample, -1 if unreadable

    // Pull the frame back for comparison with the software render.
    bool readback(Image& out);

    // Window-surface mode only: show the frame. Returns false when there is
    // no window surface, which is the caller's cue to read back and blit.
    bool present();
    // Wait for the display's refresh at each present (1) or not (0), where
    // the driver lets the program choose. False if it cannot be set.
    bool setSwapInterval(int n);
    bool windowed() const { return windowed_; }
    // Android takes the window away when the app goes to the background and hands a new one back:
    // drop the surface (null) and make one on the new window, keeping the context and everything
    // uploaded. False where that is not possible.
    bool rebindWindow(void* nativeWindow);
    // The context current on the calling thread / on none (moving GL to a render thread)
    bool makeCurrent();
    void doneCurrent();
    // The game is ending: the context let go of and deleted on the thread it is current on, and
    // nothing else (the process ends next). A full-screen window ending with its context still
    // alive left Delo's desktop darker (HDR) until the graphics driver was reset.
    void releaseForExit();

    // The rasteriser's own entry points, on the card (see RasterBackend).
    // Items are drawn in the order given, as the software path draws them.
    void rbDraw(const Mat4& mvp, const DrawItem* items, size_t n) override;
    void rbClear(uint8_t r, uint8_t g, uint8_t b) override;
    void rbClearDepth() override;
    void rbBlit(int x, int y, int w, int h, const uint8_t* rgba) override;
    // Forget the static batches (the city, when the career leaves it).
    void dropStatic();
    // Config.video_gamma: the engine sets a device ramp; here the shader
    // applies the same curve to what it writes.
    void setGamma(float g) { gamma_ = g; }
    // The frame number the geometry cache ages by; call once a frame.
    void nextFrame();
    size_t itemDraws() const { return itemDraws_; }

private:
    struct Batch;
    struct Tex;
    struct Geo;
    struct ImgTex;
    uint32_t imageTexture(const Image* img, const TexLevel* levels, size_t levelCount);
    uint32_t textureFor(const TextureFile* tf, const Image* img);
    // Shared by both context paths, so EGL and WGL cannot drift apart.
    void probeExtensions();
    bool buildTarget(std::string* err);
    bool buildProgram(std::string* err);
    void releaseGpuObjects();

    bool  ok_ = false;
    int   w_ = 0, h_ = 0;
    std::string info_;
    // EGL everywhere except Windows, where WGL is used instead and these
    // hold an HDC, an HGLRC and an HWND. Windows has no EGL of its own, and
    // the alternative was shipping ANGLE alongside the game.
    void* dpy_ = nullptr;             // EGLDisplay  | HDC
    void* ctx_ = nullptr;             // EGLContext  | HGLRC
    void* surf_ = nullptr;            // EGLSurface  | HWND
    void* cfg_ = nullptr;             // EGLConfig (EGL)
    bool  ownWindow_ = false;         // WGL: we made a hidden one to render in
    uint32_t fbo_ = 0, colour_ = 0, depth_ = 0;
    uint32_t target_ = 0;         // fbo_, or 0 for the window's own buffer
    bool     windowed_ = false;
    uint32_t prog_ = 0;
    uint32_t skyVbo_ = 0, skyIbo_ = 0;
    uint32_t vao_ = 0;        // desktop core profile needs one bound
    uint32_t glowProg_ = 0, glowVbo_ = 0;
    std::vector<Batch> batches_;
    std::vector<Batch> dyn_;      // reused every frame
    size_t dynUsed_ = 0;
    std::vector<Tex>   textures_;
    std::vector<Geo>    geo_;         // cached geometry for rbDraw
    std::vector<ImgTex> imgTex_;      // textures keyed by Image
    uint32_t streamVbo_ = 0, streamIbo_ = 0;
    uint32_t blitTex_ = 0;
    long     frameNo_ = 0;
    size_t   itemDraws_ = 0;
    float    gamma_ = 1.f;
    std::vector<uint8_t> staging_;   // one readback, flipped in memory
    std::vector<const TextureFile*> uploaded_;
    bool   s3tc_ = false;
    size_t compressed_ = 0, plain_ = 0;
    size_t tris_ = 0, bytes_ = 0, drawn_ = 0, tested_ = 0;
};

} // namespace slrr
