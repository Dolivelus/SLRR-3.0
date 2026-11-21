// The script-facing renderer boundary.
//
// These classes block 101 dependent classes between them, more than everything
// else still missing put together. But most of the boundary is NOT drawing:
// Viewport is rectangle arithmetic, Camera/Animation/ParticleSystem are state
// machines, GfxEngine is mode enumeration and flags. Implementing them as real
// state with real geometry lets that script run, and leaves actual
// rasterisation to a backend that can read the state later - the same
// arrangement already used for SfxTable, fog and traffic.
//
// Where a value genuinely cannot be known without a renderer (a projection
// inverse, font metrics) this returns the engine's own no-result rather than
// inventing a number. Those two are measurable in-game with the GameLogic
// probe and are marked below.
#include "vm.h"
#include "node.h"
#include <cctype>
#include <memory>
#include <map>
#include <set>
#include <sys/stat.h>
#include "uirender.h"
#include "rpk.h"
#include "skeleton.h"
#include "vmsched.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace slrr {

int uiFontPixels(const std::string& fontName) {
    std::string n = fontName;
    for (char& c : n) c = (char)std::tolower((unsigned char)c);
    // Text.getFontSize, entry for entry.
    if (n == "slii24") return 24;
    if (n == "slii17") return 15;
    if (n == "slii11") return 10;
    if (n == "simple40") return 40;
    if (n == "simple20") return 20;
    if (n == "sl14") return 14;
    if (n == "sl28") return 28;
    if (n == "console10") return 10;
    if (n == "console5") return 7;
    return 20;
}


// ------------------------------------------------------------- helpers

// A static float off java.render.Osd - SCALE_3D and friends.
static float osdStaticF(VM& vm, const char* name, float dflt) {
    Class* c = vm.find("java.render.Osd");
    if (!c) return dflt;
    vm.runStaticInit(c);
    auto it = c->statics.find(name);
    return it == c->statics.end() ? dflt : it->second.asF();
}

static float cfgF(VM& vm, const char* name, float dflt) {
    Class* c = vm.find("java.util.Config");
    if (!c) return dflt;
    vm.runStaticInit(c);
    auto it = c->statics.find(name);
    return it == c->statics.end() ? dflt : it->second.asF();
}

static void setF(Obj* o, const char* n, float f) {
    if (!o || !o->cls) return;
    auto it = o->cls->fieldSlot.find(n);
    if (it != o->cls->fieldSlot.end() && (size_t)it->second < o->fields.size())
        o->fields[it->second] = Value::ofFlt(f);
}

static void setV(Obj* o, const char* n, Value v) {
    if (!o || !o->cls) return;
    auto it = o->cls->fieldSlot.find(n);
    if (it != o->cls->fieldSlot.end() && (size_t)it->second < o->fields.size())
        o->fields[it->second] = v;
}

static Value getV(Obj* o, const char* n) {
    if (!o || !o->cls) return Value::nil();
    auto it = o->cls->fieldSlot.find(n);
    if (it == o->cls->fieldSlot.end() || (size_t)it->second >= o->fields.size())
        return Value::nil();
    return o->fields[it->second];
}

static Obj* makeVec(VM& vm, float x, float y, float z) {
    Class* c = vm.find("java.lang.Vector3");
    if (!c) return nullptr;
    Obj* o = vm.alloc(c);
    setF(o, "x", x); setF(o, "y", y); setF(o, "z", z);
    return o;
}

template <typename T>
static T* ensure(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    T* p = self.o->get<T>();
    if (!p) { auto np = std::make_shared<T>(); p = np.get(); self.o->attach(np); }
    return p;
}

// ------------------------------------------------------------- Viewport
//
// The rectangle is in NORMALISED screen coordinates. Catalog.java builds one
// as
//     new Viewport( 12, 0.53, 0.205, 0.45, 0.40 )
// - flags 12 is RENDERFLAG_CLEARDEPTH|RENDERFLAG_CLEARTARGET, and both
// 0.53+0.45 and 0.205+0.40 stay inside 1.0, which is what fixes the argument
// order as (left, top, width, height) and the units as fractions.
//
// Aspect needs the pixel shape, which is why Viewport.class references
// java.util.Config's video_x / video_y (800 x 600 in this install).

// ViewportState lives in node.h: the painter needs `active` to know which
// Osds the engine would actually be drawing.

static void installViewport(VM& vm) {
    const std::string V = "java.render.Viewport.";

    auto setRect = [](ViewportState* v, std::vector<Value>& a, size_t base) {
        if (!v || a.size() < base + 4) return;
        v->left   = a[base + 0].asF();
        v->top    = a[base + 1].asF();
        v->width  = a[base + 2].asF();
        v->height = a[base + 3].asF();
    };

    vm.registerNative(V + "create(IFFFF)V",
        [setRect](VM&, Value self, std::vector<Value>& a) {
            ViewportState* v = ensure<ViewportState>(self);
            if (v && !a.empty()) { v->flags = a[0].asI(); v->priority = a[0].asI(); }
            setRect(v, a, 1);
            // A viewport is a live engine object: its id() is its handle.
            // Engine cameras are pointed at one with `render <vp.id()> ...`,
            // and with id() 0 every such camera drew across the whole screen.
            if (NodeState* n = nodeOf(self)) { n->instantiated = true; n->assigned = true; }
            return Value::nil();
        });
    vm.registerNative(V + "resize(FFFF)V",
        [setRect](VM&, Value self, std::vector<Value>& a) {
            setRect(ensure<ViewportState>(self), a, 0);
            return Value::nil();
        });
    vm.registerNative(V + "activate(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            ViewportState* v = ensure<ViewportState>(self);
            if (v) { v->active = true; if (!a.empty()) v->flags = a[0].asI(); }
            return Value::nil();
        });
    vm.registerNative(V + "deactivate()V",
        [](VM&, Value self, std::vector<Value>&) {
            ViewportState* v = ensure<ViewportState>(self);
            if (v) v->active = false;
            return Value::nil();
        });
    vm.registerNative(V + "destroy()V",
        [](VM&, Value self, std::vector<Value>&) {
            ViewportState* v = ensure<ViewportState>(self);
            if (v) { v->active = false; v->destroyed = true; }
            return Value::nil();
        });

    auto get = [](float ViewportState::*m) {
        return [m](VM&, Value self, std::vector<Value>&) {
            ViewportState* v = ensure<ViewportState>(self);
            return Value::ofFlt(v ? v->*m : 0.f);
        };
    };
    vm.registerNative(V + "getLeft()F",   get(&ViewportState::left));
    vm.registerNative(V + "getTop()F",    get(&ViewportState::top));
    vm.registerNative(V + "getWidth()F",  get(&ViewportState::width));
    vm.registerNative(V + "getHeight()F", get(&ViewportState::height));

    vm.registerNative(V + "getAspect()F",
        [](VM& v, Value self, std::vector<Value>&) {
            ViewportState* s = ensure<ViewportState>(self);
            if (!s || s->height == 0.f) return Value::ofFlt(0.f);
            const float vx = cfgF(v, "video_x", 800.f);
            const float vy = cfgF(v, "video_y", 600.f);
            // normalised rect -> pixels -> ratio
            const float pw = s->width * vx, ph = s->height * vy;
            return Value::ofFlt(ph != 0.f ? pw / ph : 0.f);
        });

    // unproject needs the camera's projection, which this host does not model.
    // The engine returns an object; with no projection the honest answer is
    // null rather than an invented ray. Measurable in-game with the GameLogic
    // probe if it is ever needed.
    vm.registerNative(V + "unproject(Ljava.lang.Vector3;I)Ljava.lang.Vector3;",
        [](VM&, Value, std::vector<Value>&) { return Value::nil(); });
}

// --------------------------------------------------------------- Camera

std::vector<Obj*>& cameraRegistry() {
    static std::vector<Obj*> v;
    return v;
}
std::vector<Obj*>& renderCameraRegistry() {
    static std::vector<Obj*> v;
    return v;
}
void nodeRecordCommand(Obj* o, const std::string& text) {
    o = nodeReal(o);
    if (!o) return;
    NodeState* n = o->ensure<NodeState>();
    n->commands.push_back(text);
    if (n->commands.size() > 48) n->commands.erase(n->commands.begin());
    if (text.compare(0, 7, "render ") == 0) {
        auto& r = renderCameraRegistry();
        if (std::find(r.begin(), r.end(), o) == r.end()) r.push_back(o);
    }
}

static void installCamera(VM& vm) {
    const std::string C = "java.render.Camera.";
    vm.registerNative(
        C + "create(Ljava.util.resource.ResourceRef;Ljava.render.Viewport;IFFFFFII)V",
        [](VM&, Value self, std::vector<Value>& a) {
            CameraState* c = ensure<CameraState>(self);
            if (c) {
                if (!c->created) cameraRegistry().push_back(self.o);
                c->created = true;
                c->params.clear();
                for (size_t i = 2; i < a.size(); i++) c->params.push_back(a[i].asF());
                // create(parent, vp, pri, halfAov, dmin, dmax, ...): the
                // parent is the SCENE this camera looks at - MainMenu hangs
                // its backdrop car and sun under a Dummy and points bgCam
                // at that Dummy - and the viewport is where it shows.
                c->parent = (a.size() > 0 && a[0].t == VT::Obj) ? a[0].o : nullptr;
                c->viewport = (a.size() > 1 && a[1].t == VT::Obj) ? a[1].o : nullptr;
                // A camera draws from creation; activate/deactivate only
                // move it between viewports.
                c->active = true;
            }
            return Value::nil();
        });
    vm.registerNative(C + "activate(Ljava.render.Viewport;I)V",
        [](VM&, Value self, std::vector<Value>&) {
            CameraState* c = ensure<CameraState>(self);
            if (c) c->active = true;
            return Value::nil();
        });
    vm.registerNative(C + "deactivate(Ljava.render.Viewport;)V",
        [](VM&, Value self, std::vector<Value>&) {
            CameraState* c = ensure<CameraState>(self);
            if (c) c->active = false;
            return Value::nil();
        });
    vm.registerNative(C + "destroy()V",
        [](VM&, Value self, std::vector<Value>&) {
            CameraState* c = ensure<CameraState>(self);
            if (c) { c->active = false; c->destroyed = true; }
            return Value::nil();
        });
}

// ----------------------------------------------------------------- Text

struct TextState : NativePayload {
    float x = 0, y = 0;
    int   colour = 0xFFFFFFFF, align = 0;
    bool  created = false;
    int   updates = 0;
};

// java.render.Text is not a node. It is a pair of fields - the string and a
// `renderinst` RenderRef - and its create() native is what allocates that
// RenderRef; Text.finalize() calls destroy() on it, which is the proof it is
// the native's job to put one there. Without it every label the UI toolkit
// built left no trace in the scene graph at all.
//
//   create(ResourceRef parent, ResourceRef font, float x, float y)
//
// so the instance hangs under `parent` and draws with `font`.
static Obj* textRenderInst(VM& vm, Value self, std::vector<Value>& a) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    Obj* ri = nullptr;
    Value cur = getV(self.o, "renderinst");
    if (cur.t == VT::Obj && cur.o) {
        ri = cur.o;
    } else {
        Class* rc = vm.find("java.util.resource.RenderRef");
        if (!rc) return nullptr;
        ri = vm.alloc(rc);
        setV(self.o, "renderinst", Value::ofObj(ri));
    }
    NodeState* n = nodeOf(Value::ofObj(ri));
    if (!n) return ri;
    // The font resource is what this instance renders with.
    if (a.size() >= 2 && a[1].t == VT::Obj && a[1].o) {
        if (NodeState* f = a[1].o->get<NodeState>()) {
            n->ridPack = f->ridPack; n->ridId = f->ridId; n->assigned = true;
        }
    } else if (a.size() >= 2 && a[1].t == VT::Rid) {
        n->ridPack = a[1].ridPack; n->ridId = a[1].ridId; n->assigned = true;
    }
    // UI space runs y-DOWN: Osd.createHeader puts its label at y = -0.98 and
    // that is the top of the screen. The engine's own
    //     convertTextCoordinates(x, y, z) -> (x * .., -(y * ..), z/1000)
    // negates y when it turns a UI coordinate into a node position, so node
    // space is y-up and a Text's raw coordinate has to be flipped the same
    // way to sit in it.
    // ...and it is the ENGINE that scales, not the script. `createText`
    // hands a Text its raw UI coordinate while a Rectangle gets one already
    // through `convertTextCoordinates`:
    //
    //     Vector3 convertTextCoordinates( float x, float y, int pri )
    //     { return new Vector3( x*SCALE_3D*vpAspect*vpWidth,
    //                          -y*SCALE_3D*vpHeight, pri/1000.0 ); }
    //
    // so Text.create, a native, has to apply the same factors or the labels
    // and the boxes they sit in are laid out on two different rulers. They
    // were: with SCALE_3D = 1.469 a menu's rows came out 0.176 apart for the
    // rectangles and 0.12 for the labels, which is the half-row offset the
    // options menu has been drawing with.
    if (a.size() >= 4) {
        float sc = osdStaticF(vm, "SCALE_3D", 1.469f);
        float vpW = 1.f, vpH = 1.f, vpA = 1.3333333f;
        // The Osd owns the viewport figures. A Text hangs under a Group and
        // a Group names its Osd, which is the chain the toolkit itself uses.
        if (!a.empty() && a[0].t == VT::Obj && a[0].o) {
            Value osd = getV(a[0].o, "osd");
            if (osd.t != VT::Obj || !osd.o) osd = a[0];
            if (osd.t == VT::Obj && osd.o) {
                const Value w = getV(osd.o, "vpWidth");
                const Value h = getV(osd.o, "vpHeight");
                const Value as = getV(osd.o, "vpAspect");
                if (w.t == VT::Flt || w.t == VT::Int) vpW = w.asF();
                if (h.t == VT::Flt || h.t == VT::Int) vpH = h.asF();
                if (as.t == VT::Flt || as.t == VT::Int) vpA = as.asF();
            }
        }
        if (!(vpW > 1e-4f)) vpW = 1.f;
        if (!(vpH > 1e-4f)) vpH = 1.f;
        if (!(vpA > 1e-4f)) vpA = 1.3333333f;
        n->pos[0] =  a[2].asF() * sc * vpA * vpW;
        n->pos[1] = -a[3].asF() * sc * vpH;
    }
    Obj* parent = (!a.empty() && a[0].t == VT::Obj) ? a[0].o : nullptr;
    nodeReparent(ri, parent ? parent : nodeWTRoot(vm));
    return ri;
}

static void installText(VM& vm) {
    const std::string T = "java.render.Text.";
    vm.registerNative(
        T + "create(Ljava.util.resource.ResourceRef;Ljava.util.resource.ResourceRef;FF)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            TextState* t = ensure<TextState>(self);
            if (t) {
                t->created = true;
                if (a.size() >= 4) { t->x = a[2].asF(); t->y = a[3].asF(); }
            }
            textRenderInst(v, self, a);
            return Value::nil();
        });
    vm.registerNative(T + "setPos(FF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            TextState* t = ensure<TextState>(self);
            if (t && a.size() >= 2) { t->x = a[0].asF(); t->y = a[1].asF(); }
            if (self.t == VT::Obj && a.size() >= 2) {
                Value ri = getV(self.o, "renderinst");
                if (NodeState* n = nodeOf(ri)) {
                    n->pos[0] = a[0].asF(); n->pos[1] = -a[1].asF();
                }
            }
            return Value::nil();
        });
    vm.registerNative(T + "getPos()Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>&) {
            TextState* t = ensure<TextState>(self);
            Obj* o = makeVec(v, t ? t->x : 0.f, t ? t->y : 0.f, 0.f);
            return o ? Value::ofObj(o) : Value::nil();
        });
    vm.registerNative(T + "changeColor(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            TextState* t = ensure<TextState>(self);
            if (t && !a.empty()) t->colour = a[0].asI();
            if (self.t == VT::Obj && !a.empty())
                if (NodeState* n = nodeOf(getV(self.o, "renderinst")))
                    n->colour = a[0].asI();
            return Value::nil();
        });
    vm.registerNative(T + "changeAlign(I)V",
        [](VM&, Value self, std::vector<Value>& a) {
            TextState* t = ensure<TextState>(self);
            if (t && !a.empty()) t->align = a[0].asI();
            if (self.t == VT::Obj && !a.empty())
                if (NodeState* n = nodeOf(getV(self.o, "renderinst")))
                    n->align = a[0].asI();
            return Value::nil();
        });
    vm.registerNative(T + "update()V",
        [](VM&, Value self, std::vector<Value>&) {
            TextState* t = ensure<TextState>(self);
            if (t) t->updates++;
            if (self.t == VT::Obj) {
                Value s = getV(self.o, "text");
                if (NodeState* n = nodeOf(getV(self.o, "renderinst")))
                    n->name = (s.t == VT::Str && s.s) ? *s.s : std::string();
            }
            return Value::nil();
        });

    // Needs the real font's glyph advances, which live in a resource this host
    // does not read. Returning an invented width would quietly corrupt any
    // layout built on it, so this returns 0 and is left as a known gap. It is
    // directly measurable in-game: call it from the GameLogic probe with a
    // known string and font and dump the result.
    // Text.getWidthPixels(str, font): the string's width in screen pixels at
    // the font's nominal size. The font is a 256-cell glyph atlas whose
    // cells carry their own advance, so this is measured, not invented: the
    // advances summed, times the one pixels-per-unit scale every font is
    // drawn at (kUiFontPxPerUnit). Zero here meant TextBox never
    // wrapped - every dialog body ran off the right edge on one line.
    vm.registerNative(
        T + "getWidthPixels(Ljava.lang.String;Ljava.util.resource.ResourceRef;)F",
        [](VM& v, Value, std::vector<Value>& a) {
            if (a.size() < 2 || a[0].t != VT::Str || !a[0].s) return Value::ofFlt(0.f);
            NodeState* fn = nodeOf(a[1]);
            if (!fn || !fn->ridId) return Value::ofFlt(0.f);
            static std::map<uint32_t, std::unique_ptr<UiResource>> fonts;
            auto it = fonts.find(fn->ridId);
            if (it == fonts.end()) {
                std::unique_ptr<UiResource> r(new UiResource);
                std::string e;
                if (!loadUiResource(inputRoot(), inputRoot() + "/frontend.rpk",
                                    fn->ridId, 0, *r, &e) || !r->isAtlas
                    || r->lineHeight <= 0.f)
                    r.reset();
                it = fonts.emplace(fn->ridId, std::move(r)).first;
            }
            if (!it->second) return Value::ofFlt(0.f);
            const UiResource& r = *it->second;
            return Value::ofFlt(uiResTextWidth(r, *a[0].s) * kUiFontPxPerUnit * uiFontGrow(v));
        });
}

float uiFontGrow(VM& vm) {
    const float vy = cfgF(vm, "video_y", 600.f);
    return vy > 768.f ? vy / 768.f : 1.f;
}

// ------------------------------------------------------------ GfxEngine

struct GfxState {
    uint32_t envPack = 0, envId = 0;
    const void* envOwner = nullptr;      // const RpkPack*, when known
    bool  envSet = false;
    bool  playingVideo = false;
    std::string videoName;
    long long flushes = 0, forced = 0;
    int   modeW = 0, modeH = 0, modeDepth = 0;
    std::string lastPrintScreen;
};
static GfxState& gfx() { static GfxState g; return g; }

const GfxState* gfxState() { return &gfx(); }
bool     gfxEnvSet()  { return gfx().envSet; }
uint32_t gfxEnvPack() { return gfx().envPack; }
uint32_t gfxEnvId()   { return gfx().envId; }
const void* gfxEnvOwner() { return gfx().envOwner; }
long long gfxFlushCount() { return gfx().flushes; }
bool gfxPlayingVideo() { return gfx().playingVideo; }

static void installGfx(VM& vm) {
    const std::string G = "java.render.GfxEngine.";

    // The display modes: the ones the options screen offers (its own twenty
    // plus the wide modes the host adds), and the running one if it is not
    // among them. currDisplayMode is the index of Config's video_x x video_y.
    struct Mode { int w, h; };
    static const Mode kModes[] = {
        {640,480},{800,600},{1024,768},{1152,864},{1280,720},{1280,768},{1280,800},{1280,960},
        {1280,1024},{1360,768},{1366,768},{1440,900},{1600,900},{1600,1200},{1680,1050},
        {1920,1080},{1920,1200},{2560,1080},{2560,1440},{2560,1600},{3440,1440},{3840,2160}};
    static const int kModeCount = (int)(sizeof kModes / sizeof kModes[0]);
    auto modeAt = [](VM& v, int i, int& w, int& h) {
        if (i >= 0 && i < kModeCount) { w = kModes[i].w; h = kModes[i].h; return true; }
        if (i == kModeCount) { w = (int)cfgF(v, "video_x", 800.f); h = (int)cfgF(v, "video_y", 600.f); return true; }
        return false;
    };
    auto running = [](VM& v) {
        const int w = (int)cfgF(v, "video_x", 800.f), h = (int)cfgF(v, "video_y", 600.f);
        for (int i = 0; i < kModeCount; i++) if (kModes[i].w == w && kModes[i].h == h) return i;
        return kModeCount;                          // the extra entry
    };
    vm.registerNative(G + "numDisplayModes()I",
        [running](VM& v, Value, std::vector<Value>&) {
            return Value::ofInt(running(v) == kModeCount ? kModeCount + 1 : kModeCount); });
    vm.registerNative(G + "currDisplayMode()I",
        [running](VM& v, Value, std::vector<Value>&) { return Value::ofInt(running(v)); });
    vm.registerNative(G + "displayModeName(I)Ljava.lang.String;",
        [modeAt](VM& v, Value, std::vector<Value>& a) {
            int w = 0, h = 0;
            if (!modeAt(v, a.empty() ? 0 : a[0].asI(), w, h)) return Value::nil();
            char buf[64];
            std::snprintf(buf, sizeof buf, "%dx%d %dbit", w, h, (int)cfgF(v, "video_depth", 32.f));
            return Value::ofStr(v.intern(buf));
        });
    vm.registerNative(G + "changeVideoMode(III)V",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() >= 3) {
                gfx().modeW = a[0].asI();
                gfx().modeH = a[1].asI();
                gfx().modeDepth = a[2].asI();
            }
            return Value::nil();
        });
    // forceRendering (0x0047C1D0) runs the frame loop seven times on the
    // spot - LoadingDialog.show calls it so the dialog is on screen before
    // the load that follows blocks. flush (0x0047C2D0) does the same, then
    // sweeps the resource lists and three caches. The host draws and presents
    // a frame of what is there now (once: seven identical frames show nothing
    // more). It keeps no resident cache across scenes for a sweep to free.
    // On a script thread the frame is drawn by giving up the rest of this
    // frame: the task resumes on the next tick, after the frame loop has
    // drawn what the script set up. (Drawing from the task's own OS thread
    // would put GL calls on a thread the context is not current on.)
    vm.registerNative(G + "flush()V",
        [](VM& v, Value, std::vector<Value>&) {
            gfx().flushes++;
            if (getenv("SLRR_GFX_TRACE"))
                std::fprintf(stderr, "[gfx] flush #%d (%s)\n", (int)gfx().flushes,
                             schedOf(v).onTask() ? "script thread" : "main thread");
            if (schedOf(v).onTask()) schedOf(v).taskYield(); else hostForceRender();
            return Value::nil(); });
    vm.registerNative(G + "forceRendering()V",
        [](VM& v, Value, std::vector<Value>&) {
            gfx().forced++;
            if (getenv("SLRR_GFX_TRACE"))
                std::fprintf(stderr, "[gfx] forceRendering #%d (%s)\n", (int)gfx().forced,
                             schedOf(v).onTask() ? "script thread: yields a frame" : "main thread: draws now");
            if (schedOf(v).onTask()) schedOf(v).taskYield(); else hostForceRender();
            return Value::nil(); });
    // The menus open Data\Fmv\Prime.avi as a background (MainMenuDialog,
    // CarSelect, TrackSelect, DriverSelect). This install does not ship it -
    // Data\Fmv holds only Thumbs.db - and the host has no AVI decoder, so
    // the honest answer is the one the engine gives for a file it cannot
    // open: 0, and nothing playing. Claiming 1 left isPlayingVideo saying a
    // video ran that never did.
    vm.registerNative(G + "openVideo(Ljava.lang.String;II)I",
        [](VM&, Value, std::vector<Value>& a) {
            gfx().playingVideo = false;
            gfx().videoName = !a.empty() && a[0].s ? *a[0].s : std::string();
            static std::set<std::string> told;
            if (!gfx().videoName.empty() && told.insert(gfx().videoName).second) {
                struct stat st;
                const std::string path = scriptPath(gfx().videoName, false);
                std::printf("[video] %s: %s\n", gfx().videoName.c_str(),
                            stat(path.c_str(), &st) == 0 ? "present, but this host has no AVI decoder"
                                                         : "not in the install");
            }
            return Value::ofInt(0);
        });
    vm.registerNative(G + "closeVideo()V",
        [](VM&, Value, std::vector<Value>&) {
            gfx().playingVideo = false; gfx().videoName.clear();
            return Value::nil();
        });
    vm.registerNative(G + "isPlayingVideo()I",
        [](VM&, Value, std::vector<Value>&) {
            return Value::ofInt(gfx().playingVideo ? 1 : 0);
        });
    vm.registerNative(G + "printScreen(Ljava.lang.String;)V",
        [](VM&, Value, std::vector<Value>& a) {
            // Records the request; there is no framebuffer to capture.
            if (!a.empty() && a[0].s) gfx().lastPrintScreen = *a[0].s;
            return Value::nil();
        });
    // The environment every reflective surface sees. Scene.addSceneElements
    // sets it per time-of-day config, which is the whole answer to where a
    // reflection map comes from: the sky decides.
    vm.registerNative(G + "setGlobalEnvmap(Ljava.util.resource.ResourceRef;)V",
        [](VM&, Value, std::vector<Value>& a) {
            if (!a.empty()) {
                if (NodeState* n = nodeOf(a[0])) {
                    gfx().envPack = n->ridPack;
                    gfx().envId   = n->ridId;
                    gfx().envOwner = n->ownerPack;
                    gfx().envSet  = true;
                }
            }
            return Value::nil(); });
}

// ----------------------------------------------- Animation, ParticleSystem

// An animation resource (kind 19, a .matrixdata) bound to a render
// object. Its position runs on the script clock while it plays: pos0 at
// the moment of the last change, plus elapsed sim time times the speed;
// a loop wraps at the clip's length and a single play stops at its end.
struct AnimState : NativePayload {
    Obj*  render = nullptr;
    void refs(std::vector<Obj*>& out) const override { out.push_back(render); }
    const AnimClip* clip = nullptr;
    Rig   rig;                         // when the render object has a skeleton
    bool  playing = false, looping = false, paused = false;
    float pos0 = 0.f, speed = 1.f, fade = 0.f;
    double t0 = 0.0;
    float length() const { return clip ? clip->duration : 0.f; }
    float at(double now) {
        if (!playing || paused) return pos0;
        float p = pos0 + (float)(now - t0) * speed;
        const float len = length();
        if (len > 0.f) {
            if (looping) { p = std::fmod(p, len); if (p < 0.f) p += len; }
            else if (p >= len || p < 0.f) {
                p = std::min(len, std::max(0.f, p));
                playing = false; pos0 = p;
            }
        }
        return p;
    }
    // Fold the running time into pos0 before changing anything.
    void settle(double now) { pos0 = at(now); t0 = now; }
};

static double animNow(VM& vm) { return schedOf(vm).now(); }

static void installAnimation(VM& vm) {
    const std::string A = "java.util.resource.Animation.";
    vm.registerNative(A + "<init>(Ljava.util.resource.RenderRef;Ljava.util.resource.ResourceRef;)",
        [](VM& v, Value s, std::vector<Value>& a) {
            AnimState* st = ensure<AnimState>(s);
            if (!st) return Value::nil();
            st->render = a.size() > 0 && a[0].t == VT::Obj ? a[0].o : nullptr;
            const RpkEntry* e = a.size() > 1 ? resourceEntryOf(a[1]) : nullptr;
            const std::string src = e ? e->sourceFile() : std::string();
            if (!src.empty()) st->clip = animClipCached(scriptPath(src, false));
            if (st->clip && st->render)
                if (const Skeleton* sk = renderSkeleton(Value::ofObj(st->render)))
                    st->rig.bind(sk, st->clip);
            st->t0 = animNow(v);
            if (getenv("SLRR_ANIM_TRACE"))
                std::fprintf(stderr, "[anim] new %s: clip %s (%.2f s), rig %s\n",
                             src.c_str(), st->clip ? "loaded" : "missing", st->length(),
                             st->rig.skel ? "bound" : "none");
            return Value::nil();
        });
    vm.registerNative(A + "play()V", [](VM& v, Value s, std::vector<Value>&) {
        AnimState* a = ensure<AnimState>(s);
        if (a) {
            const double now = animNow(v);
            if (!a->playing) a->pos0 = 0.f;      // a finished or new play starts over
            else a->settle(now);
            a->t0 = now; a->playing = true; a->paused = false; a->looping = false;
        }
        return Value::nil(); });
    vm.registerNative(A + "loopPlay()V", [](VM& v, Value s, std::vector<Value>&) {
        AnimState* a = ensure<AnimState>(s);
        if (a) {
            const double now = animNow(v);
            if (a->playing) a->settle(now);
            a->t0 = now; a->playing = true; a->paused = false; a->looping = true;
        }
        return Value::nil(); });
    vm.registerNative(A + "pause()V", [](VM& v, Value s, std::vector<Value>&) {
        AnimState* a = ensure<AnimState>(s);
        if (a) { a->settle(animNow(v)); a->paused = true; }
        return Value::nil(); });
    vm.registerNative(A + "seek(F)V", [](VM& v, Value s, std::vector<Value>& x) {
        AnimState* a = ensure<AnimState>(s);
        if (a && !x.empty()) {
            float p = x[0].asF();
            const float len = a->length();
            if (len > 0.f) p = a->looping ? std::fmod(std::fmod(p, len) + len, len)
                                          : std::min(len, std::max(0.f, p));
            a->pos0 = p; a->t0 = animNow(v);
        }
        return Value::nil(); });
    vm.registerNative(A + "getPos()F", [](VM& v, Value s, std::vector<Value>&) {
        AnimState* a = ensure<AnimState>(s);
        return Value::ofFlt(a ? a->at(animNow(v)) : 0.f); });
    vm.registerNative(A + "setSpeed(F)V", [](VM& v, Value s, std::vector<Value>& x) {
        AnimState* a = ensure<AnimState>(s);
        if (a && !x.empty()) { a->settle(animNow(v)); a->speed = x[0].asF(); }
        return Value::nil(); });
    vm.registerNative(A + "setFade(F)V", [](VM&, Value s, std::vector<Value>& x) {
        AnimState* a = ensure<AnimState>(s);
        if (a && !x.empty()) a->fade = x[0].asF();
        return Value::nil(); });
    vm.registerNative(A + "finalize()V", [](VM& v, Value s, std::vector<Value>&) {
        AnimState* a = ensure<AnimState>(s);
        if (a) { a->settle(animNow(v)); a->playing = false; }
        return Value::nil(); });
}

// The pose an Animation has its render object in right now, for a renderer
// that skins it. False when there is none.
bool animationPose(VM& vm, Obj* anim, std::vector<Xf>& skin) {
    AnimState* a = anim ? anim->get<AnimState>() : nullptr;
    if (!a || !a->rig.skel || !a->clip) return false;
    a->rig.pose(a->at(animNow(vm)), skin);
    return true;
}

struct PsysState : NativePayload {
    bool running = false, permanent = false;
    float freq = 0.f;
    // init(ResourceRef type, RenderRef parent, String name)
    const RpkEntry* type = nullptr;
    Obj*  parent = nullptr;
    std::string name;
    void refs(std::vector<Obj*>& out) const override { out.push_back(parent); }
    std::vector<std::pair<std::string,int>> counters;
};

static void installParticles(VM& vm) {
    const std::string P = "java.util.resource.ParticleSystem.";
    vm.registerNative(P + "init(Ljava.util.resource.ResourceRef;Ljava.util.resource.RenderRef;"
                      "Ljava.lang.String;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            PsysState* p = ensure<PsysState>(s);
            if (!p) return Value::nil();
            p->type = a.size() > 0 ? resourceEntryOf(a[0]) : nullptr;
            p->parent = a.size() > 1 && a[1].t == VT::Obj ? a[1].o : nullptr;
            p->name = a.size() > 2 && a[2].s ? *a[2].s : std::string();
            if (getenv("SLRR_PSYS_TRACE"))
                std::fprintf(stderr, "[psys] init %s type %s parent %p\n", p->name.c_str(),
                             p->type ? p->type->name.c_str() : "?", (void*)p->parent);
            return Value::nil();
        });
    vm.registerNative(P + "stop()V", [](VM&, Value s, std::vector<Value>&) {
        PsysState* p = ensure<PsysState>(s);
        if (p) p->running = false;
        return Value::nil(); });
    vm.registerNative(P + "setFreq(F)V", [](VM&, Value s, std::vector<Value>& a) {
        PsysState* p = ensure<PsysState>(s);
        if (p && !a.empty()) { p->freq = a[0].asF(); p->running = p->freq > 0.f; }
        return Value::nil(); });
    vm.registerNative(P + "modePermanent(I)V", [](VM&, Value s, std::vector<Value>& a) {
        PsysState* p = ensure<PsysState>(s);
        if (p && !a.empty()) p->permanent = a[0].asI() != 0;
        return Value::nil(); });
    vm.registerNative(P + "getCounter(Ljava.lang.String;)I",
        [](VM&, Value s, std::vector<Value>& a) {
            PsysState* p = ensure<PsysState>(s);
            if (!p || a.empty() || !a[0].s) return Value::ofInt(0);
            for (auto& c : p->counters) if (c.first == *a[0].s) return Value::ofInt(c.second);
            return Value::ofInt(0);
        });
    vm.registerNative(P + "delAction(Ljava.lang.String;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            PsysState* p = ensure<PsysState>(s);
            if (p && !a.empty() && a[0].s)
                for (auto it = p->counters.begin(); it != p->counters.end(); )
                    it = (it->first == *a[0].s) ? p->counters.erase(it) : it + 1;
            return Value::nil();
        });
}

void installRenderNatives(VM& vm) {
    vm.gcAddRoots([](std::vector<Obj*>& objs, std::vector<const Value*>&) {
        objs.insert(objs.end(), cameraRegistry().begin(), cameraRegistry().end());
        objs.insert(objs.end(), renderCameraRegistry().begin(), renderCameraRegistry().end());
    });
    installViewport(vm);
    installCamera(vm);
    installText(vm);
    installGfx(vm);
    installAnimation(vm);
    installParticles(vm);
}

} // namespace slrr

namespace slrr {
static std::function<void()>& forceRenderFn() { static std::function<void()> f; return f; }
void setHostForceRender(std::function<void()> fn) { forceRenderFn() = std::move(fn); }
void hostForceRender() {
    static bool busy = false;                 // a frame cannot draw itself
    if (busy || !forceRenderFn()) return;
    busy = true;
    forceRenderFn()();
    busy = false;
}
} // namespace slrr
