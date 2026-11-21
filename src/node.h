// The one scene-graph payload.
//
// ResourceRef and everything that extends it - GameRef, RenderRef, SfxRef,
// PhysicsRef, ParticleSystem - are all handles onto the same kind of thing: a
// node with a resource id, a parent, children, a transform, flags and a load
// state. So one payload models all of them.
//
// It has to be ONE. An Obj carries a single `native` pointer, and the helper
// that fetches a payload replaces it whenever the type does not match, so two
// rival models of the same object silently wipe each other: the resource id
// that ResourceRef.set(I) stored vanished the moment any scene native touched
// the same handle, and the parent that create() recorded vanished on the next
// id() call. That is why the UI toolkit ran to completion and still produced
// an empty scene graph - every node it built was detached again before anyone
// could look.
#pragma once
#include "vm.h"
#include <cstdint>
#include <string>
#include <cmath>
#include <vector>

namespace slrr {

struct NodeState : NativePayload {
    uint32_t ridPack = 0, ridId = 0;
    // GII_CAR_DRIVETYPE (52) for a car: 0 none, 1 AWD, 2 FWD, 3 RWD, set
    // from the assembled car's driven wheels.
    int carDriveType = 0;
    // Which pack's entry this handle names, when that is known. A script
    // resource id's high half does not identify a pack, so a handle produced
    // by walking the resource tree records its pack here rather than leaving
    // the entry to be guessed by id.
    const void* ownerPack = nullptr;          // const RpkPack*
    // The assembly file a kind-8 entry names, when it has one. A car entry's
    // record carries two lines - the script class and the .cfg:
    //     script cars\racers\Baiern_data\scripts\Baiern_CoupeSport.class
    //     native car cars\racers\Baiern_data\scripts\_main_CoupeSport.cfg
    // and the .cfg is what the host's car assembly reads, so recording it
    // here is what connects a script-side car to real geometry.
    std::string nativeFile;
    std::string nativeKind;                   // "car", "part", ...

    // A trigger volume, when this handle is one. java.game.Trigger builds its
    // GameRef with a DESCRIPTOR STRING as the third constructor argument:
    //     "<x>,<y>,<z>,0,0,0,sphere,<r>"
    //     "<x>,<y>,<z>,0,0,0,box,<sx>,<sy>,<sz>"
    // and its four-argument form delegates with r = 20, so City.startRace's
    // `new Trigger(map, null, raceFinish, "dayrace_finish_trigger")` is a
    // 20 m sphere on the finish line.
    enum class Vol { None, Sphere, Box };
    Vol   vol = Vol::None;
    float volPos[3]  = {0, 0, 0};
    float volSize[3] = {0, 0, 0};             // radius in [0] for a sphere
    bool inside(const float p[3]) const {
        if (vol == Vol::Sphere) {
            const float dx = p[0]-volPos[0], dy = p[1]-volPos[1],
                        dz = p[2]-volPos[2];
            return dx*dx + dy*dy + dz*dz <= volSize[0] * volSize[0];
        }
        if (vol == Vol::Box) {
            for (int k = 0; k < 3; k++)
                if (std::fabs(p[k] - volPos[k]) > volSize[k]) return false;
            return true;
        }
        return false;
    }
    // The engine's handle for this object, unique per instance and what
    // ResourceRef.id() returns. It is NOT the resource id: the corpus passes
    // id() around as the name of a live object -
    //     brain.command("camera " + cam.id())
    //     controller.command("controllable " + player.car.id())
    //     brain.queueEvent(null, EVENT_COMMAND, "AI_race " + p + " " + rival.car.id())
    // - and two cars of the same model have to be distinguishable, so a
    // resource id cannot serve. Returning the rid gave every object built
    // without a resource (both demo bots' cars among them) the id 0, so the
    // demo told each brain to race car 0.
    uint32_t handle = nextHandle();
    // Live-object handles live in their own range, above every resource id
    // (pack << 16 | entry, pack < 0x4000), so an int that comes back into
    // `new GameRef(id)` can be told apart from a resource id - Part.addPart
    // does exactly that with getCar() and getParentID().
    static constexpr uint32_t kHandleBase = 0x40000000u;
    static uint32_t nextHandle() {
        static uint32_t n = kHandleBase;
        return ++n;
    }
    // `new GameRef(handle)`: a second script handle onto a live object. Every
    // native on it acts on that object (nodeOf follows this).
    Obj*  proxy = nullptr;
    int   type = 0;
    Obj*  parent = nullptr;
    std::vector<Obj*> children;
    size_t childCursor = 0;
    float pos[3]   = {0, 0, 0};
    float ypr[3]   = {0, 0, 0};
    float vel[3]   = {0, 0, 0};
    float angvel[3] = {0, 0, 0};
    float scale[3] = {1, 1, 1};
    int   flags = 0;
    int   colour = static_cast<int>(0xFFFFFFFF);
    int   typeId = 0;
    int   align = 2;      // java.render.Text's ALIGN_LEFT
    int   lightDiffuse = 0, lightAmbient = 0, lightSpecular = 0;
    bool  lightSet = false;
    bool  loaded = false, cached = false, destroyed = false;
    bool  assigned = false;            // has it been given a resource at all
    bool  instantiated = false;        // built in the world by create()
    bool  activeCollision = false;
    bool  isStatic = false;
    // A UI HIT BOX. `PhysicsRef.createBox(parent, w, h, d, name)` is how every
    // gadget gets something the cursor can land on, and Group's own comment
    // says what happens next:
    //
    //     //Input.cursor.addHandler( this ); ez nem kell, a physicsinstanceok
    //     //  automatikusan kuldenek uzenetek a szulonek!
    //
    // "not needed - the physics instances send messages to the PARENT by
    // themselves". So the box is hit-tested, and the EVENT_CURSOR goes to the
    // script instance of the node it hangs under, which is the Group.
    bool  hitBox = false;
    std::string name;
    // RectangleTemplate builds a button background by DUPLICATING a stock
    // render object and then swapping its parts:
    //     dub.duplicate(defType);
    //     dub.changeResource(defTexture, tex);
    //     newMsh.duplicate(defMesh);  newMsh.scaleMesh(width, height, 1);
    //     dub.changeResource(defMesh, newMsh);
    // so the size and the skin of every button live in those substitutions,
    // not in the object the id names. Recording them is what lets a backend
    // draw the rectangle at the size the Style asked for.
    struct Subst {
        uint32_t fromPack = 0, fromId = 0, toPack = 0, toId = 0;
        float scale[3] = {1, 1, 1};
        const void* toOwner = nullptr;    // const RpkPack* the replacement lives in
    };
    std::vector<Subst> subst;

    struct Line { float a[3]; float b[3]; int colour; float width; };
    std::vector<Line> lines;
    // GameRef.command() strings, newest last (capped). A native camera is
    // driven entirely by these: "render <vp> ...", "move <id> <pos> <dist>",
    // "look <id> <pos> ...".
    std::vector<std::string> commands;
    // The object this handle was bound to by GameRef.create(): a Vehicle
    // and the chassis it built are one engine object, so moving the
    // Vehicle moves the car that is drawn.
    Obj*  alias = nullptr;
    void  syncAlias() {
        if (!alias) return;
        if (NodeState* t = alias->get<NodeState>())
            for (int k = 0; k < 3; k++) { t->pos[k] = pos[k]; t->ypr[k] = ypr[k]; }
    }
    int   routePlots = 0;

    // Scripts handle resource ids as one int. The pack half is the high word.
    uint32_t rid() const { return (ridPack << 16) | (ridId & 0xFFFFu); }
    // ResourceRef.id() is ONE accessor over two kinds of handle, and which
    // it answers depends on whether this handle has been instantiated in the
    // world:
    //
    //   a live object  -> its own handle, because the corpus uses id() as the
    //                     name of a specific object ("camera " + cam.id(),
    //                     "AI_race " + p + " " + rival.car.id()) and two cars
    //                     of the same model have to be distinguishable;
    //   a bare resource -> its resource id, because that is the only identity
    //                     it has, and the corpus feeds it straight back into
    //                     a constructor that wants one:
    //                         if (res == null) res = new GameRef(Trigger.DEFAULT);
    //                         trigger = new GameRef(world, res.id(), desc, name);
    //                     where `res` is never created in the world.
    uint32_t id() const { return instantiated ? handle : rid(); }
    void setId(uint32_t v) {
        ridPack = v >> 16;
        ridId   = v & 0xFFFFu;
        assigned = true;
    }
    void refs(std::vector<Obj*>& out) const override {
        out.push_back(proxy); out.push_back(parent); out.push_back(alias);
        out.insert(out.end(), children.begin(), children.end());
    }
};

// Fetch (creating on first use) the node payload of a handle. A proxy
// handle answers with the object it stands for.
NodeState* nodeOf(Value self);
// The object a handle really is (follows `proxy`).
Obj* nodeReal(Obj* o);
// A live object by its handle, searched from the world-tree root.
Obj* nodeByHandle(VM& vm, uint32_t handle);
void nodeIndexHandle(Obj* o);   // register o's handle for nodeByHandle

// Read a trigger/geometry descriptor onto a node (see NodeState::vol):
//     "<x>,<y>,<z>,0,0,0,sphere,<r>"
//     "<x>,<y>,<z>,0,0,0,box,<sx>,<sy>,<sz>"
// Anything else (a car's "0,0,0,0,0,0", say) leaves the node untouched.
bool nodeParseVolume(NodeState& n, const std::string& desc);

// Attach `child` to `parent`, detaching it from wherever it was.
void nodeReparent(Obj* child, Obj* parent);
// The car the host itself drives (nullptr: none), for Vehicle.getSpeedSquare.
void hostSetDrivenCar(const float* pos, float speed);

// The single world-tree root, created on demand.
Obj* nodeWTRoot(VM& vm);

// A java.render.Viewport. `active` is the engine's whole notion of UI
// visibility: Osd.show() activates its viewport, Osd.hide() deactivates it,
// and only active viewports are rendered.
// A java.render.Camera. Its pose is the NodeState on the same object
// (Camera extends RenderRef, so setMatrix lands there).
struct CameraState : NativePayload {
    bool created = false, active = false, destroyed = false;
    std::vector<float> params;          // pri, halfAov, dmin, dmax, ...
    Obj* parent = nullptr;              // the scene it looks at
    Obj* viewport = nullptr;
    void refs(std::vector<Obj*>& out) const override { out.push_back(parent); out.push_back(viewport); }
};
// Every camera ever created, in creation order (render.cpp).
std::vector<Obj*>& cameraRegistry();
// Every GameRef that has been told "render <viewport> ..." - the engine's
// own cameras (GameRef.RID_CAMERA, system:0x33), which the garage and the
// dealers use instead of java.render.Camera.
std::vector<Obj*>& renderCameraRegistry();
// Record a GameRef.command() string on its node.
void nodeRecordCommand(Obj* o, const std::string& text);

struct ViewportState : NativePayload {
    float left = 0, top = 0, width = 1, height = 1;
    int   flags = 0;
    // The first argument of `new Viewport( pri, ... )`. The engine renders
    // active viewports in this order, each one completely, which is what
    // puts a dialog - panel AND text - over the menu behind it.
    int   priority = 0;
    bool  active = false;
    bool  destroyed = false;
};

} // namespace slrr
