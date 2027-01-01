// COM objects for translated engine code: Direct3D 9, DirectInput 8 and
// DirectSound, built from the interface tables in gen/com_tables.inc.
//
// Every interface method is a host thunk (an address in a reserved range that
// M::icall routes to a host function). The default behaviour is a device that
// accepts everything: methods succeed, out-parameters that receive an
// interface get a fresh object of that interface, AddRef/Release count.
// Resources that the engine fills (textures, vertex and index buffers) get
// real memory in the address space so Lock hands back a usable pointer.
// What is drawn is not rendered here: a backend can observe the calls
// (setComObserver) and draw them.
#include "x86host.h"
#include "x86verify.h"
#include "x86com.h"
#include "workers.h"
#include <algorithm>
#include "x86dsound.h"
#include <chrono>
#include <cstdio>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>
#include <mutex>
#include <thread>
#include <atomic>
#include <string>
#include <vector>

namespace slrr {
namespace x86 { std::atomic<bool> gComTraceArmed{false}; }
namespace x86 {

namespace {
struct Method { const char* name; int nargs; const char* ret; const char* outs; };
struct Iface { const char* name; std::vector<Method> methods; };
const Iface kIfaces[] = {
#include "gen/com_tables.inc"
};

// Taken on every COM call (thousands a frame): a lock of one atomic exchange (MinGW's std::mutex
// was a few percent of the engine thread). A check build keeps std::mutex for CheckedLock, which
// lets a crashed rewrite's locks go.
#ifdef X86_WLOG
using ComMutex = std::mutex;
using ComGuard = CheckedLock;
#else
struct ComMutex {
    std::atomic<bool> held{false};
    void lock() {
        while (held.exchange(true, std::memory_order_acquire))
            while (held.load(std::memory_order_relaxed)) std::this_thread::yield();
    }
    bool try_lock() { return !held.exchange(true, std::memory_order_acquire); }
    void unlock() { held.store(false, std::memory_order_release); }
};
using ComGuard = std::lock_guard<ComMutex>;
#endif
ComMutex gMu;
// host thunks: address -> (iface index, method index)
const uint32_t kThunkBase = 0x7e000000u;
struct Thunk { int iface, method; };
std::vector<Thunk> gThunks;
std::map<std::string, uint32_t> gVtbl;          // interface -> vtable address
std::unordered_map<uint32_t, ComInfo> gObjs;    // object -> info (node based: references stay valid)
ComObserver gObserver = nullptr;
InputProvider* gInput = nullptr;
JoyProvider* gJoy = nullptr;

int ifaceIndex(const char* n) {
    for (size_t i = 0; i < sizeof(kIfaces) / sizeof(kIfaces[0]); ++i)
        if (!std::strcmp(kIfaces[i].name, n)) return (int)i;
    return -1;
}

uint32_t vtableFor(int ii) {
    auto it = gVtbl.find(kIfaces[ii].name);
    if (it != gVtbl.end()) return it->second;
    const auto& ms = kIfaces[ii].methods;
    const uint32_t vt = space().alloc(4 * (uint32_t)ms.size());
    for (size_t k = 0; k < ms.size(); ++k) {
        const uint32_t a = kThunkBase + 16u * (uint32_t)gThunks.size();
        gThunks.push_back({ii, (int)k});
        uint32_t v = a; std::memcpy(space().base + vt + 4 * k, &v, 4);
    }
    gVtbl[kIfaces[ii].name] = vt;
    return vt;
}

// gObjs.find on every method call was a few percent of a frame: a small cache in front of it, of
// node pointers (objects are never erased, and their memory is never given back, so an address
// keeps its node). Under gMu.
struct CiSlot { uint32_t obj = 0; ComInfo* ci = nullptr; };
CiSlot gCiCache[16384];
ComInfo* findLocked(uint32_t obj) {
    CiSlot& s = gCiCache[((obj >> 4) ^ (obj >> 18)) & 16383];
    if (s.obj == obj && s.ci) return s.ci;
    auto it = gObjs.find(obj);
    if (it == gObjs.end()) return nullptr;
    s.obj = obj; s.ci = &it->second;
    return s.ci;
}

uint32_t createLocked(const char* iface) {
    const int ii = ifaceIndex(iface);
    if (ii < 0) { std::fprintf(stderr, "[com] no interface table for %s\n", iface); return 0; }
    const uint32_t o = space().alloc(64);
    const uint32_t vt = vtableFor(ii);
    std::memcpy(space().base + o, &vt, 4);
    ComInfo ci; ci.iface = kIfaces[ii].name; ci.refs = 1;
    gObjs[o] = ci;
    return o;
}

uint32_t bytesPerPixel(uint32_t fmt) {
    switch (fmt) {
    case 20: return 3;                       // R8G8B8
    case 21: case 22: case 32: case 33: return 4;   // A8R8G8B8 X8R8G8B8 A8B8G8R8 X8B8G8R8
    case 23: case 24: case 25: case 26: case 29: case 30: return 2;   // R5G6B5 X1R5G5B5 A1R5G5B5 A4R4G4B4 A8R3G3B2 X4R4G4B4
    case 28: case 50: return 1;              // A8 L8
    case 51: return 2;                       // A8L8
    case 70: case 75: case 77: case 80: return 4;   // depth formats
    default: return 4;
    }
}
bool isDxt(uint32_t fmt) { return fmt == 0x31545844 || fmt == 0x32545844 || fmt == 0x33545844 || fmt == 0x34545844 || fmt == 0x35545844; }
uint32_t levelBytes(const ComInfo& ci, uint32_t level, uint32_t& pitch) {
    uint32_t w = ci.width >> level, h = ci.height >> level;
    if (!w) w = 1;
    if (!h) h = 1;
    if (isDxt(ci.format)) {
        const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bs = ci.format == 0x31545844 ? 8 : 16;
        pitch = bw * bs; return pitch * bh;
    }
    pitch = w * bytesPerPixel(ci.format);
    return pitch * h;
}

// where a locked sub-rectangle (RECT*: left, top, right, bottom) starts
uint32_t rectOffset(M& m, const ComInfo& ci, uint32_t rect, uint32_t pitch) {
    if (!rect) return 0;
    const uint32_t left = m.r32(rect), top = m.r32(rect + 4);
    if (isDxt(ci.format)) return (top / 4) * pitch + (left / 4) * (ci.format == 0x31545844 ? 8u : 16u);
    return top * pitch + left * bytesPerPixel(ci.format);
}

// The rows a lock with this rectangle covers: [lo, hi) of the level.
void rectSpan(M& m, const ComInfo& ci, uint32_t rect, uint32_t pitch, uint32_t n, uint32_t& lo, uint32_t& hi) {
    lo = 0; hi = n;
    if (!rect) return;
    const uint32_t top = m.r32(rect + 4), bottom = m.r32(rect + 12);
    if (isDxt(ci.format)) { lo = (top / 4) * pitch; hi = ((bottom + 3) / 4) * pitch; }
    else { lo = top * pitch; hi = bottom * pitch; }
    if (hi > n) hi = n;
    if (lo > hi) lo = hi;
}
// Map [lo, hi) of `store` into the engine's 4 GB for writing; returns the window.
uint32_t lockWindow(ComInfo& ci, std::vector<uint8_t>& store, uint32_t key, uint32_t lo, uint32_t hi) {
    ComInfo::LockWin& L = ci.locks[key];
    uint8_t* const base = space().base;
    if (!L.win) {
        L.win = space().heapAlloc(store.size() ? (uint32_t)store.size() : 4);
        L.lo = lo; L.hi = hi;
        if (hi > lo) std::memcpy(base + L.win + lo, store.data() + lo, hi - lo);
        return L.win;
    }
    // locked again before the unlock: bring in what is new
    if (lo < L.lo) { std::memcpy(base + L.win + lo, store.data() + lo, L.lo - lo); L.lo = lo; }
    if (hi > L.hi) { std::memcpy(base + L.win + L.hi, store.data() + L.hi, hi - L.hi); L.hi = hi; }
    return L.win;
}
void unlockWindow(ComInfo& ci, std::vector<uint8_t>& store, uint32_t key) {
    auto it = ci.locks.find(key);
    if (it == ci.locks.end()) return;
    const ComInfo::LockWin L = it->second;
    if (L.hi > L.lo && L.hi <= store.size()) std::memcpy(store.data() + L.lo, space().base + L.win + L.lo, L.hi - L.lo);
    space().heapFree(L.win);
    ci.locks.erase(it);
}
std::vector<uint8_t>& levelStore(ComInfo& ti, uint32_t key, uint32_t n) {
    std::vector<uint8_t>& v = ti.hostLevels[key];
    if (v.size() < n) v.resize(n ? n : 4, 0);
    return v;
}

// D3DCAPS9, at its real offsets (the fields used to sit 4 and 8 bytes late, so the engine and
// D3DX read MaxTextureWidth/Height as 255 and TextureCaps as POW2 | SQUAREONLY: every texture
// was squeezed square and small - the speedometer's 1024x600 osd.png came out a blurred 256x256
// - and the shader versions as 0). The shader versions stay at none, which is what the engine
// has run with all along: its fixed-function path is the one the renderer is checked against.
void fillCaps(M& m, uint32_t p) {
    std::memset(m.p(p), 0, 304);
    auto f32 = [&](uint32_t o, float v) { std::memcpy(m.p(p + o), &v, 4); };
    m.w32(p + 0, 1);                 // DeviceType: HAL
    m.w32(p + 8, 0x00020000);        // Caps: READ_SCANLINE
    m.w32(p + 12, 0x60020000);       // Caps2: CANAUTOGENMIPMAP, DYNAMICTEXTURES, FULLSCREENGAMMA
    m.w32(p + 16, 0x000003a0);       // Caps3
    m.w32(p + 20, 0x8000000f);       // PresentationIntervals
    m.w32(p + 24, 1);                // CursorCaps
    m.w32(p + 28, 0x001bbef0);       // DevCaps (hardware T&L, ...)
    m.w32(p + 32, 0x002fcef2);       // PrimitiveMiscCaps
    m.w32(p + 36, 0x07732191);       // RasterCaps
    m.w32(p + 40, 0xff);             // ZCmpCaps
    m.w32(p + 44, 0x3fff); m.w32(p + 48, 0x3fff);   // Src/DestBlendCaps
    m.w32(p + 52, 0xff);             // AlphaCmpCaps
    m.w32(p + 56, 0x00084208);       // ShadeCaps
    // TextureCaps: PERSPECTIVE, ALPHA, TEXREPEATNOTSCALEDBYSIZE, PROJECTED, CUBEMAP, VOLUMEMAP,
    // MIPMAP, MIPVOLUMEMAP, MIPCUBEMAP - and neither POW2 nor SQUAREONLY
    m.w32(p + 60, 0x0001ec45);
    m.w32(p + 64, 0x03030700); m.w32(p + 68, 0x03030300); m.w32(p + 72, 0x03030300);   // filter caps
    m.w32(p + 76, 0x3f); m.w32(p + 80, 0x3f);   // address caps
    m.w32(p + 84, 0x1f);             // LineCaps
    m.w32(p + 88, 8192); m.w32(p + 92, 8192);   // MaxTextureWidth, MaxTextureHeight
    m.w32(p + 96, 2048);             // MaxVolumeExtent
    m.w32(p + 100, 8192); m.w32(p + 104, 8192);   // MaxTextureRepeat, MaxTextureAspectRatio
    m.w32(p + 108, 16);              // MaxAnisotropy
    f32(112, 1e10f);                 // MaxVertexW
    f32(116, -1e8f); f32(120, -1e8f); f32(124, 1e8f); f32(128, 1e8f);   // guard band
    m.w32(p + 136, 0x1ff);           // StencilCaps
    m.w32(p + 140, 0x00180008);      // FVFCaps: 8 texture coordinates, PSIZE, DONOTSTRIPELEMENTS
    m.w32(p + 144, 0x03ffffff);      // TextureOpCaps
    m.w32(p + 148, 8); m.w32(p + 152, 8);   // MaxTextureBlendStages, MaxSimultaneousTextures
    m.w32(p + 156, 0x17b);           // VertexProcessingCaps
    m.w32(p + 160, 8); m.w32(p + 164, 6);   // MaxActiveLights, MaxUserClipPlanes
    m.w32(p + 168, 4); m.w32(p + 172, 0);   // MaxVertexBlendMatrices, MaxVertexBlendMatrixIndex
    f32(176, 64.f);                  // MaxPointSize
    m.w32(p + 180, 0xffffff); m.w32(p + 184, 0xffffff);   // MaxPrimitiveCount, MaxVertexIndex
    m.w32(p + 188, 16); m.w32(p + 192, 255);   // MaxStreams, MaxStreamStride
    m.w32(p + 196, 0xfffe0000);      // VertexShaderVersion: none (as the engine has always seen)
    m.w32(p + 200, 256);             // MaxVertexShaderConst
    m.w32(p + 204, 0xffff0000);      // PixelShaderVersion: none
    f32(208, 1.f);                   // PixelShader1xMaxValue
    m.w32(p + 232, 1);               // NumberOfAdaptersInGroup
    m.w32(p + 236, 0x30f);           // DeclTypes
    m.w32(p + 240, 1);               // NumSimultaneousRTs
    m.w32(p + 244, 0x03000300);      // StretchRectFilterCaps
}

// the device CreateDevice made: what a resource's GetDevice hands back
uint32_t gDevice = 0;

// A surface's pixels as host memory: a texture level's store, or a plain surface's memory in
// the 4 GB. Fills w/h/format/pitch; null if the surface is not one we hold.
uint8_t* surfacePixels(uint32_t surf, uint32_t& w, uint32_t& h, uint32_t& fmt, uint32_t& pitch, ComInfo*& owner) {
    auto it = gObjs.find(surf);
    if (it == gObjs.end()) return nullptr;
    ComInfo& ci = it->second;
    w = ci.width; h = ci.height; fmt = ci.format;
    auto pt = ci.parent ? gObjs.find(ci.parent) : gObjs.end();
    if (pt != gObjs.end()) {
        ComInfo& ti = pt->second;
        const uint32_t n = levelBytes(ti, ci.sub & 31, pitch);
        owner = &ti;
        return levelStore(ti, ci.sub, n).data();
    }
    const uint32_t n = levelBytes(ci, 0, pitch);
    if (!ci.data) ci.data = space().heapAlloc(n ? n : 4);   // (given back on Release)
    owner = &ci;
    return space().base + ci.data;
}

// StretchRect / UpdateSurface between surfaces we hold: a copy, scaled nearest-pixel when the
// rectangles differ (D3DXLoadSurfaceFromSurface uses StretchRect: the garage's paint mode).
// Block-compressed formats only whole blocks at the same size.
bool copySurface(M& m, uint32_t src, uint32_t srcRect, uint32_t dst, uint32_t dstRect, bool point) {
    uint32_t sw, sh, sf, sp, dw, dh, df, dp; ComInfo *so = nullptr, *dO = nullptr;
    uint8_t* S = surfacePixels(src, sw, sh, sf, sp, so);
    uint8_t* D = surfacePixels(dst, dw, dh, df, dp, dO);
    if (!S || !D || sf != df) {
        if (std::getenv("X86_COM_TRACE"))
            std::fprintf(stderr, "[com] copySurface %08x -> %08x refused: %s (formats %x %x, %ux%u -> %ux%u)\n", src, dst,
                         !S ? "source not held" : !D ? "destination not held" : "formats differ", S ? sf : 0, D ? df : 0, S ? sw : 0, S ? sh : 0, D ? dw : 0, D ? dh : 0);
        return false;
    }
    int sl = 0, st = 0, sr = (int)sw, sb = (int)sh;
    if (srcRect) { sl = (int)m.r32(srcRect); st = (int)m.r32(srcRect + 4); sr = (int)m.r32(srcRect + 8); sb = (int)m.r32(srcRect + 12); }
    int dl = 0, dt = 0, dr = (int)dw, db = (int)dh;
    if (dstRect) {
        dl = (int)m.r32(dstRect); dt = (int)m.r32(dstRect + 4);
        if (point) { dr = dl + (sr - sl); db = dt + (sb - st); }   // UpdateSurface: a POINT, the source's size
        else { dr = (int)m.r32(dstRect + 8); db = (int)m.r32(dstRect + 12); }
    } else if (point) { dr = sr - sl; db = sb - st; }
    sl = std::max(sl, 0); st = std::max(st, 0); sr = std::min(sr, (int)sw); sb = std::min(sb, (int)sh);
    dl = std::max(dl, 0); dt = std::max(dt, 0); dr = std::min(dr, (int)dw); db = std::min(db, (int)dh);
    if (sr <= sl || sb <= st || dr <= dl || db <= dt) return true;
    if (isDxt(sf)) {
        if (sr - sl != dr - dl || sb - st != db - dt) return false;
        const uint32_t bs = sf == 0x31545844 ? 8 : 16;
        for (int y = st / 4, yd = dt / 4; y < (sb + 3) / 4; ++y, ++yd)
            std::memcpy(D + yd * dp + (dl / 4) * bs, S + y * sp + (sl / 4) * bs, ((sr - sl + 3) / 4) * bs);
    } else {
        const uint32_t bpp = bytesPerPixel(sf);
        if (!bpp) return false;
        const int w = dr - dl, h = db - dt, swd = sr - sl, sht = sb - st;
        std::vector<uint8_t> tmp;   // the same surface both ways: copy the source first
        const uint8_t* Sx = S;
        if (S == D) { tmp.assign(S, S + sp * sh); Sx = tmp.data(); }
        for (int y = 0; y < h; ++y) {
            const int sy = st + (int)((int64_t)y * sht / h);
            uint8_t* drow = D + (dt + y) * dp + dl * bpp;
            const uint8_t* srow = Sx + sy * sp;
            if (w == swd) { std::memcpy(drow, srow + sl * bpp, (size_t)w * bpp); continue; }
            for (int x = 0; x < w; ++x) std::memcpy(drow + x * bpp, srow + (sl + (int)((int64_t)x * swd / w)) * bpp, bpp);
        }
    }
    dO->gen++;
    return true;
}

// returns true if handled specially; otherwise the default applies
// A DIEFFECT in the engine's memory (32-bit: pointers are 4 bytes) into a JoyEffect. diep: the
// DIEP_* flags saying which fields are meant (the others may hold anything).
bool readEffect(M& m, uint32_t p, uint32_t diep, JoyEffect& e) {
    const uint32_t size = m.r32(p);
    if (size != 0x38 && size != 0x34) return false;   // DIEFFECT (DirectX 6+) or DIEFFECT_DX5
    e.flags = m.r32(p + 4); e.duration = m.r32(p + 8); e.samplePeriod = m.r32(p + 12); e.gain = m.r32(p + 16);
    e.triggerButton = m.r32(p + 20); e.triggerRepeat = m.r32(p + 24);
    e.startDelay = size >= 0x38 ? m.r32(p + 52) : 0;
    const uint32_t n = m.r32(p + 28);
    if (n > 8) return false;
    if (diep & 0x60) {   // DIEP_AXES, DIEP_DIRECTION: cAxes and the arrays
        const uint32_t ax = m.r32(p + 32), dir = m.r32(p + 36);
        if ((diep & 0x20) && ax) for (uint32_t k = 0; k < n; ++k) e.axes.push_back(m.r32(ax + 4 * k));
        if ((diep & 0x40) && dir) for (uint32_t k = 0; k < n; ++k) e.direction.push_back((int32_t)m.r32(dir + 4 * k));
        if ((diep & 0x40) && !(diep & 0x20)) e.axes.resize(n);   // (only the count matters then)
    }
    if (diep & 0x80) {   // DIEP_ENVELOPE (may be null: no envelope)
        const uint32_t env = m.r32(p + 40);
        e.envelope = env != 0;
        if (env) for (int k = 0; k < 5; ++k) e.env[k] = m.r32(env + 4 * k);
    }
    if (diep & 0x100) {   // DIEP_TYPESPECIFICPARAMS: the constant / condition / periodic / ramp structure
        const uint32_t cb = m.r32(p + 44), ts = m.r32(p + 48);
        if (cb > 1024) return false;
        if (cb && ts) e.typeSpecific.assign(m.p(ts), m.p(ts) + cb);
    }
    return true;
}

bool special(M& m, uint32_t self, ComInfo& ci, const Method& me, uint32_t* a) {
    const std::string mn = me.name;
    const std::string& in = ci.iface;
    auto give = [&](uint32_t outp, const char* iface) -> uint32_t {
        const uint32_t o = createLocked(iface);
        if (outp) m.w32(outp, o);
        return o;
    };
    // A surface asked for again (the engine does every frame) is the same object with one more
    // reference, as in D3D9. A new one each time was never freed.
    auto surface = [&](uint32_t outp, uint32_t which) -> uint32_t {
        static std::unordered_map<uint64_t, uint32_t> made;   // (owner, level or kind) -> object; under gMu
        uint32_t& o = made[((uint64_t)self << 32) | which];
        if (!o) o = createLocked("IDirect3DSurface9");
        else gObjs[o].refs++;
        if (outp) m.w32(outp, o);
        return o;
    };
    if (mn == "GetDevice" && !in.compare(0, 9, "IDirect3D")) {
        // D3DXLoadSurfaceFromSurface (painting the car) asks the surface for its device and calls
        // StretchRect on it: the generated table has no out-parameter for GetDevice, so nothing
        // was written and the call went through a null device
        if (a[0] && gDevice) { m.w32(a[0], gDevice); gObjs[gDevice].refs++; m.eax = 0; }
        else m.eax = 0x80004005u;
        return true;
    }
    if (in == "IDirect3D9") {
        if (mn == "GetAdapterCount") { m.eax = 1; return true; }
        if (mn == "GetAdapterModeCount") { m.eax = 4; return true; }
        if (mn == "EnumAdapterModes" || mn == "GetAdapterDisplayMode") {
            const uint32_t mode = mn == "EnumAdapterModes" ? a[3] : a[1];
            const uint32_t idx = mn == "EnumAdapterModes" ? a[2] : 0;
            static const uint32_t W[] = {800, 1024, 1280, 1600}, Hh[] = {600, 768, 1024, 1200};
            m.w32(mode, W[idx & 3]); m.w32(mode + 4, Hh[idx & 3]); m.w32(mode + 8, 60); m.w32(mode + 12, 22);
            m.eax = 0; return true;
        }
        if (mn == "GetDeviceCaps") { fillCaps(m, a[2]); m.eax = 0; return true; }
        if (mn == "GetAdapterIdentifier") { std::memset(m.p(a[2]), 0, 1100); std::strcpy((char*)m.p(a[2]), "slrr"); m.eax = 0; return true; }
        if (mn == "CreateDevice") {
            const uint32_t dev = give(a[5], "IDirect3DDevice9");
            gDevice = dev;
            // remember the back buffer size from the present parameters
            gObjs[dev].width = m.r32(a[4]); gObjs[dev].height = m.r32(a[4] + 4);
            m.eax = 0; return true;
        }
    }
    if (in == "IDirect3DDevice9") {
        if (mn == "GetDeviceCaps") { fillCaps(m, a[0]); m.eax = 0; return true; }
        if (mn == "StretchRect" || mn == "UpdateSurface") {
            // StretchRect(src, srcRect, dst, dstRect, filter); UpdateSurface(src, srcRect, dst, dstPoint)
            m.eax = copySurface(m, a[0], a[1], a[2], a[3], mn == "UpdateSurface") ? 0 : 0x8876086cu;   // D3DERR_INVALIDCALL
            return true;
        }
        if (mn == "GetAvailableTextureMem") { m.eax = 512u << 20; return true; }
        if (mn == "GetDirect3D") { give(a[0], "IDirect3D9"); m.eax = 0; return true; }
        if (mn == "GetDisplayMode") { m.w32(a[1], ci.width ? ci.width : 800); m.w32(a[1] + 4, ci.height ? ci.height : 600); m.w32(a[1] + 8, 60); m.w32(a[1] + 12, 22); m.eax = 0; return true; }
        if (mn == "CreateTexture" || mn == "CreateCubeTexture") {
            const bool cube = mn == "CreateCubeTexture";
            const uint32_t t = give(cube ? a[5] : a[6], cube ? "IDirect3DCubeTexture9" : "IDirect3DTexture9");
            ComInfo& ti = gObjs[t];
            ti.width = a[0]; ti.height = cube ? a[0] : a[1];
            ti.levels = cube ? a[1] : a[2]; ti.format = cube ? a[3] : a[4];
            ti.usage = cube ? a[2] : a[3]; ti.pool = cube ? a[4] : a[5];
#ifdef _WIN32
            // X86_TEX_STACK=1: the host's stack at every texture made (tools/hostprof.py's names for the addresses)
            static const bool texStack = std::getenv("X86_TEX_STACK") != nullptr;
            if (texStack) {
                void* pc[24]; const int n = RtlCaptureStackBackTrace(0, 24, pc, nullptr);
                std::string line;
                char b[24];
                for (int i = 0; i < n; ++i) { std::snprintf(b, sizeof b, " %llx", (unsigned long long)((char*)pc[i] - (char*)GetModuleHandleA(nullptr))); line += b; }
                std::fprintf(stderr, "[texstack] %ux%u levels %u usage %u format %u pool %u:%s\n", ti.width, ti.height, ti.levels, ti.usage, ti.format, ti.pool, line.c_str());
            }
#endif
            if (!ti.levels) { uint32_t l = 1, s = ti.width > ti.height ? ti.width : ti.height; while (s > 1) { s >>= 1; ++l; } ti.levels = l; }
            m.eax = 0; return true;
        }
        if (mn == "CreateVertexBuffer" || mn == "CreateIndexBuffer") {
            const bool vb = mn[6] == 'V';
            const uint32_t b = give(vb ? a[4] : a[4], vb ? "IDirect3DVertexBuffer9" : "IDirect3DIndexBuffer9");
            ComInfo& bi = gObjs[b];
            bi.bytes = a[0]; bi.format = vb ? a[2] : a[2];   // FVF / index format
            // Buffers stay in the engine's 4 GB: the engine keeps the
            // pointer Lock gave it and reads its meshes through it after the
            // Unlock (the city's geometry disappeared when they moved out).
            bi.data = space().heapAlloc(a[0] ? a[0] : 4);
            m.eax = 0; return true;
        }
        if (mn == "CreateRenderTarget" || mn == "CreateDepthStencilSurface" || mn == "CreateOffscreenPlainSurface") {
            const int outIdx = mn == "CreateOffscreenPlainSurface" ? 4 : 6;
            const uint32_t s = give(a[outIdx], "IDirect3DSurface9");
            gObjs[s].width = a[0]; gObjs[s].height = a[1]; gObjs[s].format = a[2];
            m.eax = 0; return true;
        }
        if (mn == "GetBackBuffer" || mn == "GetRenderTarget" || mn == "GetDepthStencilSurface" || mn == "GetFrontBufferData") {
            const int outIdx = mn == "GetBackBuffer" ? 3 : mn == "GetRenderTarget" ? 1 : 0;
            if (mn == "GetFrontBufferData") { m.eax = 0; return true; }
            const uint32_t s = surface(a[outIdx], 0x10000u + (uint32_t)outIdx);
            gObjs[s].width = ci.width; gObjs[s].height = ci.height; gObjs[s].format = 22;
            m.eax = 0; return true;
        }
        if (mn == "TestCooperativeLevel" || mn == "Reset") { m.eax = 0; return true; }
    }
    if (in == "IDirect3DTexture9" || in == "IDirect3DCubeTexture9") {
        const bool cube = in == "IDirect3DCubeTexture9";
        if (mn == "GetLevelCount") { m.eax = ci.levels; return true; }
        if (mn == "GetLevelDesc") {
            const uint32_t lv = a[0], d = a[1]; uint32_t pitch;
            levelBytes(ci, lv, pitch);
            std::memset(m.p(d), 0, 32);
            // Format, Type (a surface), Usage and Pool as the texture was made: the decal stamp
            // (0x4F2800) only draws into a texture in the default pool (its render-target copy of
            // the part's skin) and returned at once while every texture said managed
            m.w32(d, ci.format); m.w32(d + 4, 1); m.w32(d + 8, ci.usage); m.w32(d + 12, ci.pool);
            m.w32(d + 24, (ci.width >> lv) ? ci.width >> lv : 1); m.w32(d + 28, (ci.height >> lv) ? ci.height >> lv : 1);
            m.eax = 0; return true;
        }
        // A default-pool texture that is not dynamic (a render target) cannot be locked in
        // Direct3D 9: the call fails, and D3DX copies into it with StretchRect instead. Its
        // pixels are GL's, so a lock here would write memory nobody reads back.
        if ((mn == "LockRect") && ci.pool == 0 && !(ci.usage & 0x200)) { m.eax = 0x8876086cu; return true; }   // D3DERR_INVALIDCALL
        if (mn == "LockRect") {
            // (level, out, rect, flags) / (face, level, out, rect, flags)
            const uint32_t face = cube ? a[0] : 0, lv = cube ? a[1] : a[0], out = cube ? a[2] : a[1], rect = cube ? a[3] : a[2];
            const uint32_t key = face * 32 + lv;
            uint32_t pitch; const uint32_t n = levelBytes(ci, lv, pitch);
            uint32_t lo, hi; rectSpan(m, ci, rect, pitch, n, lo, hi);
            const uint32_t win = lockWindow(ci, levelStore(ci, key, n), key, lo, hi);
            m.w32(out, pitch); m.w32(out + 4, win + rectOffset(m, ci, rect, pitch));
            ci.gen++;
            m.eax = 0; return true;
        }
        if (mn == "UnlockRect") {
            const uint32_t key = cube ? a[0] * 32 + a[1] : a[0];
            auto st = ci.hostLevels.find(key);
            if (st != ci.hostLevels.end()) unlockWindow(ci, st->second, key);
            ci.gen++; m.eax = 0; return true;
        }
        if (mn == "AddDirtyRect") { ci.gen++; m.eax = 0; return true; }
        if (mn == "GetSurfaceLevel" || mn == "GetCubeMapSurface") {
            const uint32_t lv = cube ? a[1] : a[0];
            const uint32_t s = surface(cube ? a[2] : a[1], (cube ? a[0] * 32 : 0) + lv);
            gObjs[s].width = (ci.width >> lv) ? ci.width >> lv : 1; gObjs[s].height = (ci.height >> lv) ? ci.height >> lv : 1;
            gObjs[s].format = ci.format;
            gObjs[s].parent = self; gObjs[s].sub = (cube ? a[0] * 32 : 0) + lv;
            m.eax = 0; return true;
        }
    }
    if (in == "IDirect3DSurface9") {
        if (mn == "GetDesc") {
            const uint32_t d = a[0]; std::memset(m.p(d), 0, 32);
            m.w32(d, ci.format); m.w32(d + 4, 1); m.w32(d + 24, ci.width); m.w32(d + 28, ci.height);
            if (ci.parent) { auto pt = gObjs.find(ci.parent); if (pt != gObjs.end()) { m.w32(d + 8, pt->second.usage); m.w32(d + 12, pt->second.pool); } }
            m.eax = 0; return true;
        }
        if (mn == "LockRect") {
            // a texture's level: the texture's own memory for that level
            auto pt = ci.parent ? gObjs.find(ci.parent) : gObjs.end();
            if (pt != gObjs.end() && pt->second.pool == 0 && !(pt->second.usage & 0x200)) { m.eax = 0x8876086cu; return true; }   // (as above)
            if (pt != gObjs.end()) {
                ComInfo& ti = pt->second;
                uint32_t pitch; const uint32_t n = levelBytes(ti, ci.sub & 31, pitch);
                uint32_t lo, hi; rectSpan(m, ti, a[1], pitch, n, lo, hi);
                const uint32_t win = lockWindow(ti, levelStore(ti, ci.sub, n), ci.sub, lo, hi);
                ti.gen++;
                m.w32(a[0], pitch); m.w32(a[0] + 4, win + rectOffset(m, ti, a[1], pitch));
                m.eax = 0; return true;
            }
            uint32_t pitch; const uint32_t n = levelBytes(ci, 0, pitch);
            if (!ci.data) ci.data = space().heapAlloc(n ? n : 4);   // (given back on Release)
            ci.gen++;
            m.w32(a[0], pitch); m.w32(a[0] + 4, ci.data + rectOffset(m, ci, a[1], pitch));
            m.eax = 0; return true;
        }
        if (mn == "UnlockRect") {
            auto pt = ci.parent ? gObjs.find(ci.parent) : gObjs.end();
            if (pt != gObjs.end()) {
                ComInfo& ti = pt->second;
                auto st = ti.hostLevels.find(ci.sub);
                if (st != ti.hostLevels.end()) unlockWindow(ti, st->second, ci.sub);
                ti.gen++;
            }
            ci.gen++; m.eax = 0; return true;
        }
        if (mn == "GetDC") { m.w32(a[0], 0x2000); m.eax = 0; return true; }
    }
    if (in == "IDirect3DVertexBuffer9" || in == "IDirect3DIndexBuffer9") {
        if (mn == "Lock") {
            // Lock(offset, size, ppData, flags): size 0 is the whole buffer
            const uint32_t off = std::min(a[0], ci.bytes), n = a[1] ? std::min(a[1], ci.bytes - off) : ci.bytes - off;
            ci.dirtyLo = std::min(ci.dirtyLo, off); ci.dirtyHi = std::max(ci.dirtyHi, off + n);
            ci.lockOr |= a[3]; ci.lockAnd &= a[3];
            m.w32(a[2], ci.data + off); ci.gen++; m.eax = 0; return true;
        }
        if (mn == "Unlock") { ci.gen++; m.eax = 0; return true; }
        if (mn == "GetDesc") {
            const uint32_t d = a[0]; std::memset(m.p(d), 0, 24);
            m.w32(d, in[9] == 'V' ? 100 : ci.format); m.w32(d + 4, in[9] == 'V' ? 2 : 3);
            m.w32(d + 16, ci.bytes); if (in[9] == 'V') m.w32(d + 20, ci.format);
            m.eax = 0; return true;
        }
    }
    if (in == "IDirectSound" || in == "IDirectSound8") {
        if (mn == "CreateSoundBuffer") {
            const uint32_t d = a[0];
            const uint32_t b = give(a[1], "IDirectSoundBuffer");
            ComInfo& bi = gObjs[b];
            bi.bytes = m.r32(d + 8); bi.format = m.r32(d + 4);   // dwBufferBytes, dwFlags
            bi.data = 1;   // has memory (x86dsound's, in the host)
            const uint32_t wfx = m.r32(d + 16);
            dsCreate(b, bi.bytes, bi.format, wfx ? m.p(wfx) : nullptr);
            m.eax = 0; return true;
        }
        if (mn == "DuplicateSoundBuffer") {
            auto o = gObjs.find(a[0]);
            const uint32_t b = give(a[1], "IDirectSoundBuffer");
            if (o != gObjs.end()) { gObjs[b].data = o->second.data; gObjs[b].bytes = o->second.bytes; gObjs[b].format = o->second.format; }
            dsDuplicate(b, a[0]);
            m.eax = 0; return true;
        }
        if (mn == "GetCaps") {
            // DSCAPS. The engine plays at most (free 3D static buffers if it uses 3D hardware) + (free
            // mixing static buffers if it uses mixing hardware) sounds at once, and 4 when both are
            // 0, as they are on every sound card since Windows Vista (no hardware buffers). So it was 4:
            // an engine's samples, the exhaust, a skid and the rest fought over 4 voices. The host's
            // mixer has no such limit: it now reports SLRR_SOUND_VOICES (default 64, the engine's own
            // table of voices) mixing buffers and still no 3D hardware, so the engine keeps doing
            // positional sound itself as before (config Sound_Mix_HW / Sound_3D_HW 0/1 still win).
            static const uint32_t voices = [] {
                const char* e = std::getenv("SLRR_SOUND_VOICES");
                int v = e ? std::atoi(e) : 64;
                return (uint32_t)(v < 4 ? 4 : v > 64 ? 64 : v);
            }();
            std::memset(m.p(a[0]), 0, 96);
            m.w32(a[0], 96);
            m.w32(a[0] + 4, 0x0F1Fu);          // primary and secondary mono/stereo 8/16-bit, continuous rate
            m.w32(a[0] + 8, 100); m.w32(a[0] + 12, 200000);   // secondary sample rates
            m.w32(a[0] + 16, 1);               // primary buffers
            for (uint32_t o = 0x14; o <= 0x28; o += 4) m.w32(a[0] + o, voices);   // hardware mixing: max and free, all/static/streaming
            m.eax = 0; return true;
        }
    }
    if (in == "IDirectSoundBuffer" || in == "IDirectSoundBuffer8" || in == "IDirectSound3DBuffer") {
        const uint32_t buf = in == "IDirectSound3DBuffer" ? ci.parent : self;
        if (mn == "Lock") {
            // (offset, bytes, ptr1, len1, ptr2, len2, flags): a region past
            // the end wraps to the start as the second part
            // The memory is the host's: the locked part is copied into a
            // window in the engine's 4 GB and back at Unlock.
            auto bo = gObjs.find(buf);
            ComInfo& bi = bo != gObjs.end() ? bo->second : ci;
            uint32_t total = 0;
            uint8_t* hostMem = dsMemory(buf, &total);
            const uint32_t n = (a[6] & 2) || !a[1] ? bi.bytes : (a[1] > bi.bytes ? bi.bytes : a[1]);
            const uint32_t start = bi.bytes ? a[0] % bi.bytes : 0;
            const uint32_t first = start + n > bi.bytes ? bi.bytes - start : n;
            ComInfo::LockWin& L = bi.locks[0];
            if (!L.win) L.win = space().heapAlloc(bi.bytes ? bi.bytes : 64);
            if (hostMem && total >= bi.bytes) {
                std::memcpy(space().base + L.win + start, hostMem + start, first);
                if (first < n) std::memcpy(space().base + L.win, hostMem, n - first);
            }
            if (a[2]) m.w32(a[2], L.win + start);
            if (a[3]) m.w32(a[3], first);
            if (a[4]) m.w32(a[4], first < n ? L.win : 0);
            if (a[5]) m.w32(a[5], n - first);
            m.eax = 0; return true;
        }
        if (mn == "Unlock") {
            // (ptr1, len1, ptr2, len2): what the engine wrote goes to the host's memory
            auto bo = gObjs.find(buf);
            ComInfo& bi = bo != gObjs.end() ? bo->second : ci;
            auto lw = bi.locks.find(0);
            if (lw != bi.locks.end()) {
                uint32_t total = 0;
                uint8_t* hostMem = dsMemory(buf, &total);
                const uint32_t win = lw->second.win;
                for (int k = 0; k < 2; ++k) {
                    const uint32_t p = a[2 * k], len = a[2 * k + 1];
                    if (hostMem && p >= win && len && p - win + len <= total) std::memcpy(hostMem + (p - win), space().base + p, len);
                }
                space().heapFree(win);
                bi.locks.erase(lw);
            }
            m.eax = 0; return true;
        }
        if (mn == "GetFormat") { if (a[0] && a[1] >= 18) { std::memset(m.p(a[0]), 0, 18); m.w16(a[0], 1); m.w16(a[0] + 2, 2); m.w32(a[0] + 4, 44100); m.w32(a[0] + 8, 176400); m.w16(a[0] + 12, 4); m.w16(a[0] + 14, 16); } if (a[2]) m.w32(a[2], 18); m.eax = 0; return true; }
        if (dsMethod(m, buf, false, me.name, a)) return true;
    }
    if (in == "IDirectSound3DListener") {
        if (dsMethod(m, 0, true, me.name, a)) return true;
    }
    if (in == "IDirectInput8A") {
        if (mn == "CreateDevice") {
            // (rguid, lplpDirectInputDevice, pUnkOuter): a controller's instance GUID, or the system keyboard/mouse
            int joy = -1;
            if (gJoy && a[0]) {
                const auto devs = gJoy->devices();
                for (size_t i = 0; i < devs.size(); ++i) if (!std::memcmp(m.p(a[0]), devs[i].guidInstance, 16)) { joy = (int)i; break; }
            }
            const uint32_t o = give(a[1], "IDirectInputDevice8A");
            gObjs[o].joy = joy;
            if (joy >= 0) std::fprintf(stderr, "[input] the game opened controller %d\n", joy);
            m.eax = 0; return true;
        }
        if (mn == "EnumDevices") { m.eax = 0; return true; }   // (answered in dispatch: it calls back into the engine)
    }
    if (in == "IDirectInputDevice8A" && ci.joy >= 0 && gJoy) {
        // a game controller: the real one's answers
        const int j = ci.joy;
        if (mn == "SetDataFormat") { ci.format = a[0] ? m.r32(a[0] + 12) : 0; m.eax = (uint32_t)gJoy->open(j, ci.format); return true; }
        if (mn == "GetCapabilities") {
            uint32_t fl = 0, ty = 0, ax = 0, bt = 0, pv = 0;
            const long r = gJoy->caps(j, &fl, &ty, &ax, &bt, &pv);
            if (a[0] && r >= 0) {
                m.w32(a[0] + 4, fl); m.w32(a[0] + 8, ty); m.w32(a[0] + 12, ax); m.w32(a[0] + 16, bt); m.w32(a[0] + 20, pv);
                for (int k = 24; k < 0x2c; k += 4) m.w32(a[0] + k, 0);
            }
            m.eax = (uint32_t)r; return true;
        }
        if (mn == "SetProperty" || mn == "GetProperty") {
            const uint32_t hdr = a[1], size = hdr ? m.r32(hdr) : 0;
            m.eax = (uint32_t)(hdr && size >= 16 && size <= 4096 ? gJoy->property(j, mn == "SetProperty", a[0], m.p(hdr), size) : 0x80070057u);
            return true;
        }
        if (mn == "Acquire") { m.eax = (uint32_t)gJoy->acquire(j, true); return true; }
        if (mn == "Unacquire") { m.eax = (uint32_t)gJoy->acquire(j, false); return true; }
        if (mn == "Poll") { m.eax = (uint32_t)gJoy->poll(j); return true; }
        if (mn == "GetDeviceState") {
            std::memset(m.p(a[1]), 0, a[0]);
            m.eax = (uint32_t)gJoy->state(j, m.p(a[1]), a[0]);
            return true;
        }
        if (mn == "GetDeviceData") { if (a[2]) m.w32(a[2], 0); m.eax = 0; return true; }   // (controllers are read by state)
        if (mn == "CreateEffect") {
            // (rguid, lpeff, ppdeff, punkOuter): the effect made on the real controller, and an
            // IDirectInputEffect for the engine that stands for it
            if (a[2]) m.w32(a[2], 0);
            JoyEffect e;
            const bool have = a[1] != 0;
            if (have && !readEffect(m, a[1], 0x3ff, e)) { m.eax = 0x80070057u; return true; }   // E_INVALIDARG
            long hr = 0;
            const int id = a[0] ? gJoy->createEffect(j, m.p(a[0]), have ? &e : nullptr, &hr) : -1;
            if (id < 0) { m.eax = (uint32_t)(hr < 0 ? hr : 0x80004001); return true; }
            const uint32_t o = give(a[2], "IDirectInputEffect");
            gObjs[o].joy = j; gObjs[o].effect = id;
            m.eax = (uint32_t)hr; return true;
        }
        if (mn == "EnumObjects") { m.eax = 0; return true; }   // (answered in dispatch)
    }
    if (in == "IDirectInputEffect" && ci.effect >= 0 && gJoy) {
        const int e = ci.effect;
        if (mn == "SetParameters") {
            // (lpeff, dwFlags): only what dwFlags names is read
            JoyEffect p;
            if (!a[0] || !readEffect(m, a[0], a[1], p)) { m.eax = 0x80070057u; return true; }
            m.eax = (uint32_t)gJoy->effectSet(e, p, a[1]); return true;
        }
        if (mn == "Start") { m.eax = (uint32_t)gJoy->effectStart(e, a[0], a[1]); return true; }
        if (mn == "Stop") { m.eax = (uint32_t)gJoy->effectStop(e); return true; }
        if (mn == "GetEffectStatus") { uint32_t st = 0; m.eax = (uint32_t)gJoy->effectStatus(e, &st); if (a[0]) m.w32(a[0], st); return true; }
        if (mn == "Download") { m.eax = (uint32_t)gJoy->effectLoad(e, true); return true; }
        if (mn == "Unload") { m.eax = (uint32_t)gJoy->effectLoad(e, false); return true; }
        if (mn == "GetParameters" || mn == "Escape" || mn == "Initialize") { m.eax = 0x80004001u; return true; }   // E_NOTIMPL
    }
    if (in == "IDirectInputDevice8A") {
        // ci.format: the device's data size, from its data format
        if (mn == "SetDataFormat") { ci.format = a[0] ? m.r32(a[0] + 12) : 0; m.eax = 0; return true; }
        if (mn == "GetDeviceState") {
            std::memset(m.p(a[1]), 0, a[0]);
            if (gInput) gInput->state(ci.format == 256 ? 0 : (ci.format == 16 || ci.format == 20) ? 1 : 2, m.p(a[1]), a[0]);
            if (gObserver) gObserver(m, self, ci, me.name, a);
            m.eax = 0; return true;
        }
        if (mn == "GetDeviceData") {
            // (cbObjectData, rgdod, pdwInOut, dwFlags)
            const uint32_t max = a[2] ? m.r32(a[2]) : 0;
            uint32_t n = 0;
            if (gInput && max && a[1] && !(a[3] & 1)) n = gInput->events(ci.format == 256 ? 0 : (ci.format == 16 || ci.format == 20) ? 1 : 2, m.p(a[1]), max, a[0]);
            if (a[2]) m.w32(a[2], n);
            m.eax = 0; return true;
        }
    }
    return false;
}

// Most calls (the device's state setters and draws, every frame) are none
// of special()'s business; deciding that once per method saves dozens of
// string compares a call.
bool maySpecial(const Iface& ifc, const Method& me) {
    if (!std::strncmp(ifc.name, "IDirectSound", 12)) return true;   // dsMethod looks at every call
    static const char* const kNames[] = {"AddDirtyRect","CreateCubeTexture","CreateDepthStencilSurface","CreateDevice","CreateIndexBuffer",
        "CreateOffscreenPlainSurface","CreateRenderTarget","CreateSoundBuffer","CreateTexture","CreateVertexBuffer","DuplicateSoundBuffer",
        "EnumAdapterModes","EnumDevices","GetAdapterCount","GetAdapterDisplayMode","GetAdapterIdentifier","GetAdapterModeCount",
        "GetAvailableTextureMem","GetBackBuffer","GetCaps","GetCubeMapSurface","GetDC","GetDepthStencilSurface","GetDesc","GetDevice","GetDeviceCaps",
        "GetDeviceData","GetDeviceState","GetDirect3D","GetDisplayMode","GetFormat","GetFrontBufferData","GetLevelCount","GetLevelDesc",
        "GetRenderTarget","GetSurfaceLevel","Lock","LockRect","Reset","SetDataFormat","StretchRect","TestCooperativeLevel","Unlock","UnlockRect",
        "UpdateSurface","Acquire","Unacquire","Poll","SetProperty","GetProperty","GetCapabilities","CreateEffect","EnumObjects",
        "SetParameters","Start","Stop","GetEffectStatus","Download","Unload","GetParameters","Escape","Initialize"};
    for (const char* n : kNames) if (!std::strcmp(n, me.name)) return true;
    return false;
}

// A callback of the engine's (stdcall, two arguments: the structure and its reference), with the
// structure in the engine's memory below the stack it is called on. Returns what it returned.
uint32_t callBack(M& m, uint32_t fn, const void* data, uint32_t size, uint32_t ref) {
    const uint32_t esp0 = m.esp;
    const uint32_t buf = (esp0 - 0x100 - size) & ~15u;
    std::memcpy(m.p(buf), data, size);
    m.esp = buf - 16;
    m.push(ref); m.push(buf);
    m.esp -= 4; m.w32(m.esp, 0); m.site = 0;   // (the return address: none, the call returns here)
    m.icall(fn);
    const uint32_t r = m.eax;
    m.esp = esp0;
    return r;
}
void putStr(uint8_t* d, const std::string& s, size_t n) { std::memset(d, 0, n); std::memcpy(d, s.data(), std::min(s.size(), n - 1)); }
// IDirectInput8A::EnumDevices(devType, callback, ref, flags) and IDirectInputDevice8A::EnumObjects
// (callback, ref, flags) for the controllers: each one, as a DIDEVICEINSTANCEA / DIDEVICEOBJECTINSTANCEA.
bool enumInput(M& m, uint32_t self, const Iface& ifc, const Method& me, const uint32_t* a) {
    if (!std::strcmp(me.name, "EnumDevices") && !std::strcmp(ifc.name, "IDirectInput8A")) {
        const uint32_t type = a[0] & 0xff, cb = a[1], ref = a[2];
        // DI8DEVCLASS_ALL (0) or GAMECTRL (4), or a controller type (DI8DEVTYPE_JOYSTICK .. FLIGHT, 0x14-0x19)
        if (!(type == 0 || type == 4 || (type >= 0x14 && type <= 0x19)) || !cb) { m.eax = 0; return true; }
        static bool told = false;
        if (!told) { told = true; std::fprintf(stderr, "[input] the game looks for controllers (%zu)\n", gJoy->devices().size()); }
        for (const JoyInfo& d : gJoy->devices()) {
            if (type >= 0x14 && (d.devType & 0xff) != type) continue;
            uint8_t di[0x244] = {0};
            uint32_t sz = 0x244; std::memcpy(di, &sz, 4);
            std::memcpy(di + 4, d.guidInstance, 16); std::memcpy(di + 0x14, d.guidProduct, 16);
            std::memcpy(di + 0x24, &d.devType, 4);
            putStr(di + 0x28, d.name, 260); putStr(di + 0x12c, d.product, 260);
            if (!callBack(m, cb, di, sizeof di, ref)) break;   // DIENUM_STOP
        }
        m.eax = 0; return true;
    }
    if (!std::strcmp(me.name, "EnumObjects") && !std::strcmp(ifc.name, "IDirectInputDevice8A")) {
        int joy = -1;
        { ComGuard lk(gMu); auto it = gObjs.find(self); if (it != gObjs.end()) joy = it->second.joy; }
        if (joy < 0) return false;   // the keyboard or the mouse: as before
        const uint32_t cb = a[0], ref = a[1], flags = a[2];
        if (cb)
            for (const JoyObject& o : gJoy->objects(joy, flags)) {
                uint8_t oi[0x13c] = {0};
                uint32_t sz = 0x13c; std::memcpy(oi, &sz, 4);
                std::memcpy(oi + 4, o.guidType, 16);
                std::memcpy(oi + 0x14, &o.ofs, 4); std::memcpy(oi + 0x18, &o.type, 4); std::memcpy(oi + 0x1c, &o.flags, 4);
                putStr(oi + 0x20, o.name, 260);
                std::memcpy(oi + 0x130, &o.usagePage, 2); std::memcpy(oi + 0x132, &o.usage, 2);
                if (!callBack(m, cb, oi, sizeof oi, ref)) break;
            }
        m.eax = 0; return true;
    }
    return false;
}

void dispatch(M& m, int ti) {
    const Thunk t = gThunks[ti];
    const Iface& ifc = kIfaces[t.iface];
    const Method& me = ifc.methods[t.method];
    // what each thunk's method is, worked out from its name once (strcmp on every call of every
    // D3D method was a few percent of a frame): bit 0 has effects, 2 AddRef, 4 Release, 8 QueryInterface
    static std::vector<signed char> kindOf;
    if ((size_t)ti >= kindOf.size()) kindOf.resize(gThunks.size() > (size_t)ti ? gThunks.size() : (size_t)ti + 1, -1);
    if (kindOf[ti] < 0) {
        int k = 0;
        if (std::strncmp(me.name, "Get", 3) || !std::strcmp(me.name, "GetDeviceData") || !std::strcmp(me.name, "GetDeviceState")) k |= 1;
        if (!std::strcmp(me.name, "AddRef")) k |= 2;
        else if (!std::strcmp(me.name, "Release")) k |= 4;
        else if (!std::strcmp(me.name, "QueryInterface")) k |= 8;
        kindOf[ti] = (signed char)k;
    }
    const int kind = kindOf[ti];
    // A side-by-side check (x86verify) would make the call twice and can only put engine memory
    // back: a draw, a present or a buffer filled would happen twice. It gives up, and the call
    // runs once. Queries are left alone, except the input ones that drain a buffer.
    if ((kind & 1) && verifyEffect()) {
        // a rewrite under check makes a call the translation did not: not made (it would happen
        // twice, or with the rewrite's wrong arguments); the check reports the difference
        m.eax = 0;
        m.esp += 4 + 4 + 4u * (uint32_t)me.nargs;
        return;
    }
    const uint32_t self = m.r32(m.esp + 4);
    uint32_t a[16] = {0};
    for (int k = 0; k < me.nargs && k < 16; ++k) a[k] = m.r32(m.esp + 8 + 4 * k);
    // The enumerations call back into the engine (which then calls more methods): outside the lock.
    if (gJoy && ifc.name[7] == 'I' && (!std::strcmp(me.name, "EnumDevices") || !std::strcmp(me.name, "EnumObjects"))) {
        if (enumInput(m, self, ifc, me, a)) { m.esp += 4 + 4 + 4u * (uint32_t)me.nargs; return; }
    }
    ComInfo* ciP = nullptr;
    {
        ComGuard lk(gMu);
        static ComInfo dummy;
        ComInfo* const found = findLocked(self);
        ComInfo& ci = found ? *found : dummy;
        // X86_COM_TRACE=1: every call; X86_COM_TRACE=a|b|...: the calls whose "Iface::Method"
        // contains one of them, with the object, the arguments and what it returned
        static const char* traceSpec = std::getenv("X86_COM_TRACE");
        static const bool trace = traceSpec && !std::strcmp(traceSpec, "1");
        static std::vector<signed char> traced;
        if ((size_t)ti >= traced.size()) traced.resize(gThunks.size() > (size_t)ti ? gThunks.size() : (size_t)ti + 1, -1);
        if (traced[ti] < 0) {
            traced[ti] = 0;
            if (traceSpec && !trace) {
                const std::string full = std::string(ifc.name) + "::" + me.name, spec = traceSpec;
                for (size_t b = 0; b <= spec.size();) {
                    size_t e = spec.find('|', b); if (e == std::string::npos) e = spec.size();
                    if (e > b && full.find(spec.substr(b, e - b)) != std::string::npos) traced[ti] = 1;
                    b = e + 1;
                }
            }
        }
        // X86_COM_TRACE_ARM=1: the trace starts at the first StretchRect (the paint mode's first copy)
        // (X86_COM_TRACE_ARM=Method: from the first call of that method instead)
        static const char* armOn = std::getenv("X86_COM_TRACE_ARM");
        static const bool arm = armOn != nullptr;
        static const std::string armName = armOn && std::strlen(armOn) > 1 ? armOn : "StretchRect";
        static int armSeen = 0;
        if (arm && !gComTraceArmed && armName == me.name) {
            // SetRenderTarget: the first one into a texture level (the engine sets the back buffer every frame)
            ComInfo* sc = armName == "SetRenderTarget" && a[1] ? findLocked(a[1]) : nullptr;
            ComInfo* tc = sc && sc->parent ? findLocked(sc->parent) : nullptr;
            if (armName != "SetRenderTarget" || (tc && tc->width == 256)) gComTraceArmed = true;
            (void)armSeen;
        }
        if (arm && !gComTraceArmed) traced[ti] = traced[ti] == 1 ? 2 : traced[ti];
        else if (traced[ti] == 2) traced[ti] = 1;
        struct After { M& m; bool on; const char* i; const char* n; uint32_t self; uint32_t* a; int na; uint32_t sp;
            ~After() { if (!on) return; std::fprintf(stderr, "[com] %s::%s %08x (", i, n, self);
                for (int k = 0; k < na && k < 8; ++k) std::fprintf(stderr, k ? " %x" : "%x", a[k]);
                std::fprintf(stderr, ") -> %x\n", m.eax);
                // X86_COM_TRACE_STACK=N: and the code addresses among the first N stack words (who called)
                static const int depth = std::getenv("X86_COM_TRACE_STACK") ? std::atoi(std::getenv("X86_COM_TRACE_STACK")) : 0;
                if (depth > 0) { std::fprintf(stderr, "[com]   stack:");
                    for (int k = 0; k < depth; ++k) { const uint32_t v = m.r32(sp + 4u * (uint32_t)k);
                        if (v >= 0x401000u && v < 0x5f0000u) std::fprintf(stderr, " %x@%d", v, k); }
                    std::fprintf(stderr, "\n"); } } } after{m, traced[ti] == 1, ifc.name, me.name, self, a, me.nargs, m.esp};
        static std::vector<signed char> may;   // per thunk: -1 not known yet
        if ((size_t)ti >= may.size()) may.resize(gThunks.size() > (size_t)ti ? gThunks.size() : (size_t)ti + 1, -1);
        if (may[ti] < 0) may[ti] = maySpecial(ifc, me) ? 1 : 0;
        if (trace && (!arm || gComTraceArmed)) std::fprintf(stderr, "[com] %s::%s\n", ifc.name, me.name);
        m.eax = 0;
        if (kind & 2) m.eax = ++ci.refs;
        else if (kind & 4) {
            m.eax = ci.refs ? --ci.refs : 0;
            if (!ci.refs && ci.effect >= 0 && gJoy) { gJoy->effectRelease(ci.effect); ci.effect = -1; }   // the controller's effect
            // a plain surface's pixels, in the engine's 4 GB: every stroke of the paint mode makes one
            // the size of the skin (they were never given back: 4 MB a stroke at 1024)
            if (!ci.refs && ci.data && !ci.parent && ci.iface == "IDirect3DSurface9") { space().heapFree(ci.data); ci.data = 0; }
            if (!ci.refs && (!ci.hostLevels.empty() || !ci.host.empty())) {
                // gone: give its memory back (and any window still open)
                for (auto& l : ci.locks) space().heapFree(l.second.win);
                ci.locks.clear();
                std::vector<uint8_t>().swap(ci.host);
                ci.hostLevels.clear();
                ci.gen++;
            }
        }
        else if (kind & 8) {
            // a different interface gets its own object (DirectSound's 3D
            // buffer and listener); anything else is the same object
            const uint32_t iid = a[0] ? m.r32(a[0]) : 0;
            const char* other = iid == 0x279afa86u ? "IDirectSound3DBuffer" : iid == 0x279afa84u ? "IDirectSound3DListener"
                              : iid == 0x6825a449u ? "IDirectSoundBuffer8" : nullptr;
            if (other && ci.iface != other) {
                const uint32_t o = createLocked(other);
                gObjs[o].data = ci.data; gObjs[o].bytes = ci.bytes; gObjs[o].parent = self;
                if (a[1]) m.w32(a[1], o);
            } else {
                if (a[1]) m.w32(a[1], self);
                ci.refs++;
            }
        } else if (!may[ti] || !special(m, self, ci, me, a)) {
            // default: succeed; interface out-parameters get a new object
            const char* o = me.outs;
            while (o && *o) {
                int k = std::atoi(o);
                const char* c = std::strchr(o, ':');
                if (!c) break;
                const char* e = std::strchr(c, ' ');
                std::string nm(c + 1, e ? (size_t)(e - c - 1) : std::strlen(c + 1));
                if (k < me.nargs && a[k]) m.w32(a[k], createLocked(nm.c_str()));
                o = e ? e + 1 : nullptr;
            }
            if (!std::strcmp(me.ret, "ULONG") || !std::strcmp(me.ret, "UINT")) m.eax = 0;
        }
        ciP = &ci;
    }
    // outside the lock: an observer may look other objects up (comInfo)
    if (gObserver && ifc.name[8] == 'D') gObserver(m, self, *ciP, me.name, a);
    m.esp += 4 + 4 + 4u * (uint32_t)me.nargs;   // return address, this, arguments (stdcall)
}
} // namespace

uint32_t comCreate(const char* iface) {
    std::lock_guard<ComMutex> lk(gMu);
    return createLocked(iface);
}
ComInfo* comInfo(uint32_t obj) {
    std::lock_guard<ComMutex> lk(gMu);
    return findLocked(obj);
}
void setComObserver(ComObserver f) { gObserver = f; }
void setInputProvider(InputProvider* p) { gInput = p; }
void setJoyProvider(JoyProvider* p) { gJoy = p; }
void joyShutdown() { if (gJoy) gJoy->shutdown(); }
uint32_t comLevelBytes(const ComInfo& ci, uint32_t level, uint32_t* pitch) { uint32_t p; const uint32_t n = levelBytes(ci, level, p); if (pitch) *pitch = p; return n; }
bool comGrowTexture(uint32_t tex, uint32_t side, uint32_t& w, uint32_t& h) {
    ComGuard lk(gMu);
    ComInfo* t = findLocked(tex);
    if (!t || t->iface != "IDirect3DTexture9" || t->pool == 0 || (t->usage & 1) || (t->format != 21 && t->format != 22) || !t->locks.empty()) return false;
    const uint32_t ow = t->width, oh = t->height, big = ow > oh ? ow : oh;
    if (big < 16 || big >= side || side % big || (ow & (ow - 1)) || (oh & (oh - 1))) return false;
    const uint32_t k = side / big, nw = ow * k, nh = oh * k;
    uint32_t pitch; const uint32_t n = levelBytes(*t, 0, pitch);
    const std::vector<uint8_t> old = levelStore(*t, 0, n);
    std::vector<uint8_t> now((size_t)nw * nh * 4);
    uint32_t first; std::memcpy(&first, old.data(), 4);
    bool flat = true;
    for (size_t i = 4; i < n && flat; i += 4) flat = !std::memcmp(&old[i], &first, 4);
    if (flat) { uint32_t* o = (uint32_t*)now.data(); for (size_t i = 0; i < (size_t)nw * nh; ++i) o[i] = first; }
    else {
        const int strips = 16;
        parallelFor(strips, [&](int s) {
            for (uint32_t y = nh * s / strips; y < nh * (s + 1) / strips; ++y) {
                // in 1/(2k) of an old pixel, from the middle of its first
                const int py = (int)(2 * y + 1) - (int)k, y0 = py < 0 ? 0 : py / (int)(2 * k), y1 = std::min<int>(y0 + 1, (int)oh - 1), fy = py < 0 ? 0 : py % (int)(2 * k);
                const uint8_t* a = &old[(size_t)y0 * pitch]; const uint8_t* b = &old[(size_t)y1 * pitch];
                uint8_t* o = &now[(size_t)y * nw * 4];
                for (uint32_t x = 0; x < nw; ++x, o += 4) {
                    const int px = (int)(2 * x + 1) - (int)k, x0 = px < 0 ? 0 : px / (int)(2 * k), x1 = std::min<int>(x0 + 1, (int)ow - 1), fx = px < 0 ? 0 : px % (int)(2 * k);
                    const int K = 2 * (int)k;
                    for (int c = 0; c < 4; ++c)
                        o[c] = (uint8_t)(((a[x0 * 4 + c] * (K - fx) + a[x1 * 4 + c] * fx) * (K - fy) + (b[x0 * 4 + c] * (K - fx) + b[x1 * 4 + c] * fx) * fy + K * K / 2) / (K * K));
                }
            }
        });
    }
    t->width = w = nw; t->height = h = nh; t->levels = 1;
    t->hostLevels.clear();
    t->hostLevels[0] = std::move(now);
    t->gen++;
    return true;
}
const uint8_t* comLevelHost(uint32_t tex, uint32_t sub, uint32_t* pitch) {
    std::lock_guard<ComMutex> lk(gMu);
    auto it = gObjs.find(tex);
    if (it == gObjs.end()) return nullptr;
    ComInfo& ti = it->second;
    uint32_t p; const uint32_t n = levelBytes(ti, sub & 31, p);
    if (pitch) *pitch = p;
    return levelStore(ti, sub, n).data();
}
uint32_t comLevelMemory(uint32_t tex, uint32_t sub, uint32_t* pitch) {
    std::lock_guard<ComMutex> lk(gMu);
    auto it = gObjs.find(tex);
    if (it == gObjs.end()) return 0;
    ComInfo& ti = it->second;
    uint32_t p; const uint32_t n = levelBytes(ti, sub & 31, p);
    if (pitch) *pitch = p;
    auto l = ti.levelData.find(sub);
    if (l != ti.levelData.end()) return l->second;
    return ti.levelData[sub] = space().alloc(n ? n : 4);
}

bool comThunk(M& m, uint32_t target) {
    if (target < kThunkBase || target >= kThunkBase + 16u * 65536u) return false;
    const uint32_t i = (target - kThunkBase) / 16u;
    if (i >= gThunks.size()) return false;
    dispatch(m, (int)i);
    return true;
}

// Imports that create COM objects.
bool comImport(M& m, const char* name) {
    auto arg = [&](int i) { return m.r32(m.esp + 4 + 4 * i); };
    auto done = [&](uint32_t ret, int nargs) { m.eax = ret; m.esp += 4 + 4 * nargs; return true; };
    if (!std::strcmp(name, "Direct3DCreate9")) return done(comCreate("IDirect3D9"), 1);
    if (!std::strcmp(name, "DirectInput8Create")) { if (arg(3)) m.w32(arg(3), comCreate("IDirectInput8A")); return done(0, 5); }
    if (!std::strcmp(name, "ord1")) { if (arg(1)) m.w32(arg(1), comCreate("IDirectSound")); return done(0, 3); }   // DSOUND!DirectSoundCreate
    if (!std::strcmp(name, "CoCreateInstance")) { if (arg(4)) m.w32(arg(4), 0); return done(0x80040154u, 5); }   // REGDB_E_CLASSNOTREG
    return false;
}

} // namespace x86
} // namespace slrr
