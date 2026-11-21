// SLRR virtual machine: class table, object model and TREE interpreter.
#pragma once
#include "tufa.h"
#include "pacejka.h"
#include <cstdio>
#include <functional>
#include <map>
#include <typeinfo>
#include <set>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace slrr {

struct Class;
struct Obj;
struct Arr;

enum class VT : uint8_t { Nil, Int, Flt, Str, Obj, Arr, Rid, Cls };

// An lvalue descriptor rides along with a value, so a node that may be either
// read or assigned (field, local, array element) needs evaluating only once.
struct LV {
    enum K : uint8_t { None, Local, Field, Static, Elem } k = None;
    int32_t idx = 0;
    Obj*    obj = nullptr;
    Class*  cls = nullptr;
    Arr*    arr = nullptr;
    // The declared type of what this lvalue names - 'I', 'F', 'Z', 'L'... -
    // or 0 when unknown. The compiler emits no conversion on assignment
    // (`int pprestige = prestige*PRESTIGE_SCALE;` is a float multiply
    // stored straight into an int local), so the store itself converts.
    char    ty = 0;
};

struct Value {
    VT t = VT::Nil;
    int32_t i = 0;
    float   f = 0.f;
    Obj*    o = nullptr;
    Arr*    a = nullptr;
    Class*  c = nullptr;
    const std::string* s = nullptr;
    uint32_t ridPack = 0, ridId = 0;
    // Which pack a Rid literal's LOW half belongs to. A script resource id is
    // two u32s and the high half is not a pack index (0x00a6 appears in three
    // different car packs); the low half is an entry id in THE PACK THAT OWNS
    // THE CLASS the literal is written in. Confirmed on all nine car makers:
    //
    //   java.game.cars.Baiern_VT  <- cars/racers/Baiern.rpk entry Baiern_VT
    //       its `new VehicleModel(00a9:0006, VS_DEMO)`
    //       -> Baiern.rpk entry 0x0006 = Baiern_CoupeSport (kind 8)
    //   java.game.cars.Ishima_VT  <- cars/racers/Enula.rpk
    //       the SAME literal 00a6:0006 -> Enula.rpk 0x0006 = Ishima_Enula_WRY
    //
    // so the pack is resolved where the literal is pushed, while the running
    // method still says which class it is in, and carried on the value.
    const void* ridOwner = nullptr;           // const RpkPack*
    LV lv;

    static Value ofInt(int32_t v)  { Value x; x.t = VT::Int; x.i = v; return x; }
    static Value ofFlt(float v)    { Value x; x.t = VT::Flt; x.f = v; return x; }
    static Value ofStr(const std::string* v) { Value x; x.t = VT::Str; x.s = v; return x; }
    static Value ofObj(Obj* v)     { Value x; x.t = VT::Obj; x.o = v; return x; }
    static Value ofArr(Arr* v)     { Value x; x.t = VT::Arr; x.a = v; return x; }
    static Value ofCls(Class* v)   { Value x; x.t = VT::Cls; x.c = v; return x; }
    static Value nil()             { return Value(); }

    float   asF() const { return (t == VT::Int || t == VT::Rid) ? static_cast<float>(i) : f; }
    int32_t asI() const { return t == VT::Flt ? static_cast<int32_t>(f) : i; }
    bool truthy() const;
    bool isNum() const { return t == VT::Int || t == VT::Flt; }
};

// A script object may carry host-side state: engine handle classes such as
// WheelRef are backed by a real struct the natives read and write.
struct NativePayload {
    virtual ~NativePayload() = default;
    // The script objects this payload holds on to, for the collector: an
    // object held only by a payload (a part's car, a sound table's
    // resources) must stay alive. Overridden by every payload that holds one.
    virtual void refs(std::vector<Obj*>&) const {}
};

struct Obj {
    Class* cls = nullptr;
    std::vector<Value> fields;
    // Collector state (gc.cpp). gcPin counts Object.disableGC() calls; a
    // pinned object is never collected. `dead` is set instead of freeing in
    // the verification mode (SLRR_GC=dry), where touching one is reported.
    bool gcMark = false, gcFinalized = false, dead = false;
    int  gcPin = 0;

    // Host-side state, ONE ENTRY PER TYPE. This used to be a single
    // shared_ptr, and twenty payload types competed for it: a
    // java.game.parts.bodypart.Chassis is both a part and a scene node, a
    // java.render.Group is both a GameType and a scene node, and whichever
    // native touched the handle last wiped what the other had stored. The
    // chassis of a demo car lost its resource entry 68 times in one run that
    // way. Fetching is a linear scan over a handful of entries.
    std::vector<std::shared_ptr<NativePayload>> payloads;

    template <class T> T* get() const {
        for (const auto& p : payloads)
            if (T* t = dynamic_cast<T*>(p.get())) return t;
        return nullptr;
    }
    // Attach `p`, replacing an existing payload of the same dynamic type.
    void attach(std::shared_ptr<NativePayload> p) {
        if (!p) return;
        for (auto& e : payloads)
            if (e && typeid(*e) == typeid(*p)) { e = std::move(p); return; }
        payloads.push_back(std::move(p));
    }
    template <class T> T* ensure() {
        if (T* t = get<T>()) return t;
        auto sp = std::make_shared<T>();
        T* raw = sp.get();
        payloads.push_back(std::move(sp));
        return raw;
    }
};

// The wheel parameter block the engine keeps at wheel+0x1E8, plus the geometry
// the named setters write elsewhere in the struct.
struct WheelState : NativePayload {
    float pac[17] = {0};              // setPacejka index space, 0..16
    float radius = 0, width = 0;      // +0x5C/+0x60, +0x1D4
    float rollres = 0, bearing = 0;   // +0x74, +0xF0
    float cpatchHalfWidth = 0, cpatchAngle = 0, cpatchOffset = 0;  // +0x84..
    float force = 0, dampBound = 0, dampRebound = 0;               // +0x44, +0x48/+0x4C
    float restLen = 0, minLen = 0, maxLen = 0;                     // +0x50, +0x58, +0x54
    int   id = 0;

    // Suspension pickup geometry, from setArm/setHub. Both natives apply the
    // same frame change, decoded at 0x00441770 and 0x00441880: the script
    // passes a point in chassis space, the engine adds the wheel's origin
    // (+0x78/+0x7C/+0x80) and then subtracts (+0x38 + +0x3C) from Y only.
    //
    // No WheelRef native writes +0x38 or +0x3C, so the engine sets them when
    // the chassis mounts the wheel. Only their SUM is observable from script,
    // so it is modelled as one field rather than inventing a split.
    float origin[3] = {0, 0, 0};     // +0x78/+0x7C/+0x80
    float hubDropY  = 0.f;           // +0x38 + +0x3C
    float drive = 0.f, hbrake = 0.f;  // setDrive / setHBrake
    float steer = 0.f, brake = 0.f;   // setSteer / setBrake
    float armTag    = 0.f;           // +0x234, stored verbatim
    float armPivot[3] = {0, 0, 0};   // +0x244/+0x248/+0x24C
    float armAxis[3]  = {0, 0, 0};   // +0x238/+0x23C/+0x240, unit length
    bool  armSet = false;
    float hubTag = 0.f;              // +0x254
    float hubPoint[3] = {0, 0, 0};
    // Two orientation triples: the first carries the camber contribution, the
    // second is the same axis without it. Chassis.UpdateCamber passes
    // 0.071+deg2rad(camber) then a bare 0.071, which is what identifies them.
    float hubOri[3]     = {0, 0, 0};
    float hubOriBase[3] = {0, 0, 0};
    bool  hubSet = false;

    // Wheel alignment, from setYpr. Suspension.setSuspensionGeometry passes
    //     new Ypr( side*toe*DEG2RAD, caster*DEG2RAD, side*camber*DEG2RAD )
    // so yaw is toe, pitch is caster and roll is camber, all in RADIANS, with
    // toe and camber mirrored by side (+1 left, -1 right) and caster not.
    //
    // This matters more than it looks: camber is NOT missing from SLRR. It is
    // missing from the TYRE MODEL - the 17-float Pacejka block has no
    // inclination-angle term - but the suspension has carried it all along as
    // a wheel orientation. So wiring camber into the '94 evaluation needs no
    // new native; it needs the value that is already here to reach the force
    // calculation. `camber` above is that link.
    float toe = 0.f, caster = 0.f;      // radians

    // The two suspension instant centres, from
    //     setInstantCenter( side*VICx, VICy, VICz, LICx, LICy, LICz )
    // VIC is the front-view instant centre (roll centre, camber gain), LIC the
    // side-view one (anti-squat, anti-dive). Suspension.java defaults both to
    // 10000, which places them at effective infinity - so STOCK SLRR RUNS WITH
    // SUSPENSION GEOMETRY DISABLED: no camber gain, no anti-squat, no anti-dive.
    float vic[3] = {10000.f, 10000.f, 0.f};
    float lic[3] = {0.f, 10000.f, 10000.f};

    // SLRR 3.0 additions: full Pacejka '94 sets and the inclination angle the
    // legacy model has no way to express. Unused while useA/useB are false,
    // so legacy behaviour is bit-identical until a script opts in.
    PacA pacA;
    PacB pacB;
    PacC pacC;
    float camber = 0.f;          // radians
    bool  useA = false, useB = false;
};
struct Arr { std::string elem; std::vector<Value> v; bool gcMark = false, dead = false; };

struct Method {
    const Module* mod = nullptr;
    Class*  owner = nullptr;
    std::string name, desc;
    uint32_t tree = NOTREE, nlocals = 0;
    bool isStatic = false, isNative = false;
    // The descriptor's parameter list, parsed once. resolveByArgs scores every
    // same-arity overload on every unresolved call, and re-splitting the
    // descriptor there made it the hottest thing in the interpreter: booting
    // the game spent minutes inside descParams allocating the same little
    // strings over and over.
    mutable std::vector<std::string> params;
    mutable bool paramsReady = false;
    // The native behind this method, found once. invoke() used to build
    // "owner.name+desc" and hash it on EVERY call, which made the string
    // build and the hash the hottest pair in the whole host - the engine's
    // own boot could not finish inside two minutes because of it.
    mutable const void* nativeFn = nullptr;      // const NativeFn*
    mutable bool nativeLooked = false;
    mutable int8_t saveWalk = -1;        // 1: Part.save (writes the part tree), 0: not, -1: unknown
    mutable int8_t dynoWalk = -1;        // 1: Part.fillDynoData (the slot fan-out), 0: not, -1: unknown
    mutable bool nativeMissing = false;
    mutable std::string nativeStubKey;           // non-empty if it is a stub
};

struct Class {
    Module mod;
    Class* super = nullptr;
    std::string name;
    // flat instance layout: (name) -> slot. Inherited fields come first.
    std::unordered_map<std::string, int> fieldSlot;
    std::vector<std::string> fieldOrder;
    // Per slot: 'I' for an integer field, 'F' for a float, 0 for a reference.
    // A primitive field has to START at zero, not null: java.util.Vector's
    // elementCount is an `int` with no initialiser, and `elementCount == 0`
    // compared null against 0, came out false, and made isEmpty() permanently
    // false - so every `while (!v.isEmpty()) v.removeElementAt(0)` in the
    // corpus was an infinite loop.
    std::vector<char> fieldPrim;
    std::unordered_map<std::string, Value> statics;
    std::vector<Method> methods;                 // declared here only
    bool initialised = false;
};

using NativeFn = std::function<Value(class VM&, Value self, std::vector<Value>&)>;

class VM {
public:
    void loadTree(const std::string& root);      // every .class under root
    void link();                                 // layouts + hierarchy
    Class* find(const std::string& name);
    // The pack whose entry names `cls` in a `script` record, or null. Built
    // once from every entry that carries one - 1546 across the install.
    const void* packOwningClass(const std::string& cls);

    // Resolve a method by walking the superclass chain.
    Method* resolve(Class* c, const std::string& name, const std::string& desc);
    Method* resolveByName(Class* c, const std::string& name, size_t argc);
    // Overload selection from runtime argument types. A `new` site carries
    // only the type, not the constructor descriptor, and 11 corpus classes
    // have same-arity <init> overloads.
    Method* resolveByArgs(Class* c, const std::string& name,
                          const std::vector<Value>& args);
    int scoreArg(const std::string& param, const Value& v);

    Obj* alloc(Class* c);
    // Arrays were never allocated anywhere: arrheap existed but nothing used
    // it, and the interpreter recorded the new[] marker without acting on it,
    // so script could not create an array at all.
    Arr* allocArr(const std::string& elem, size_t n);
    bool isSubclassOf(Class* c, const std::string& name);
    void runStaticInit(Class* c);                // static field initialisers
    void runFieldInit(Class* c, Obj* o);         // instance field initialisers

    Value invoke(Method* m, Value self, std::vector<Value>& args);
    // A field initialiser tree has no lvalue node: its target is the field
    // that owns the tree, passed here.
    struct InitTarget {
        Obj* obj = nullptr; int slot = -1;
        Class* cls = nullptr; const std::string* name = nullptr;
    };
    Value exec(const Module& mod, const Tree& t, Value self, Class* owner,
               std::vector<Value>& locals, const InitTarget* init = nullptr);

    void registerNative(const std::string& key, NativeFn fn,
                        const char* file = __builtin_FILE(), int line = __builtin_LINE());
    // Register `fn` in FRONT of whatever is already there, and call the old
    // implementation afterwards, returning its value. For a hook that only
    // wants to observe a native it does not own: the bot brain has to notice
    // a BOTBRAIN being created, but GameRef.create is also the engine's
    // resource-to-script binding, and replacing it outright threw that away.
    void chainNative(const std::string& key, NativeFn fn,
                     const char* file = __builtin_FILE(), int line = __builtin_LINE());
    // Call a native by its full signature, bypassing method resolution. Needed
    // for SLRR 3.0's added natives: resolveByName only finds methods the
    // shipped .class declares, and an added native is only reachable from
    // script once a mod ships a class file declaring it. This lets the host
    // exercise one before that declaration exists.
    Value callNative(const std::string& key, Value self,
                     std::vector<Value>& args);
    bool hasNative(const std::string& key) const {
        return natives.count(key) != 0 && !stubs.count(key);
    }
    // A stub is a type-correct default. registerNative on the same key
    // replaces it and clears the stub mark, so coverage can be reported.
    void registerStub(const std::string& key, Value def,
                      const char* file = __builtin_FILE(), int line = __builtin_LINE());
    // Where each native was registered (file:line; a chained hook adds its
    // own after a '+'), for the --natives report.
    std::unordered_map<std::string, std::string> nativeOrigin;
    void dumpStubHits() const;
    size_t stubCount() const { return stubs.size(); }
    std::vector<std::string> stubNames() const {
        return std::vector<std::string>(stubs.begin(), stubs.end());
    }
    size_t implementedCount() const { return natives.size() - stubs.size(); }
    const std::map<std::string,int>& stubsHit() const { return stubHits; }
    const std::string* intern(const std::string& s);
    // SLRR's RNG state. The MSVC CRT generator - see Math.random in
    // natives_core.cpp. Held on the VM so a host run is reproducible.
    uint32_t randState = 1u;
    // What Math.randomize() resets randState to. The engine seeds from the
    // clock there; this host uses a fixed value so runs are reproducible, and
    // the value is settable so a harness can vary one. It matters more than
    // it looks: randomize() is called from every car part's addStockParts,
    // so assembling a car re-seeds the generator, and anything the scripts
    // roll afterwards - the demo's crossing, its two racers and their cars -
    // follows from this number alone.
    uint32_t randSeed = 1u;

    size_t classCount() const { return classes.size(); }
    std::vector<std::string> classNames() const {
        std::vector<std::string> v;
        v.reserve(classes.size());
        for (const auto& kv : classes) v.push_back(kv.first);
        return v;
    }
    size_t nativeMisses() const { return missing.size(); }
    const std::map<std::string, int>& misses() const { return missing; }
    // For the --natives report: the registry and its remaining nil stubs.
    const std::unordered_map<std::string, NativeFn>& nativeMap() const { return natives; }
    const std::set<std::string>& stubSet() const { return stubs; }
    const std::unordered_map<std::string, std::unique_ptr<Class>>& classMap() const { return classes; }
    long long nodesExecuted = 0;
    long long budget = 0;             // 0 = unlimited; else abort past this
    bool budgetHit = false;
    std::map<uint32_t,int> unknownOps;
    // Script can recurse without bound (a getter that reaches a field through
    // itself, a constructor that rebuilds the thing it is inside). The native
    // stack is the only thing stopping it, and it stops it by dying, so the
    // interpreter counts its own frames instead.
    int callDepth = 0;
    int maxDepth = 512;
    bool depthHit = false;
    std::vector<std::string> callStack;   // only kept when tracing
    bool traceCalls = false;
    // A hook the host can set to observe or REPLACE a call. Returning true
    // short-circuits the invoke with `result`. Engine parts announce their
    // sub-parts by calling addPart(), so reading a car's full fitment means
    // catching those calls rather than letting them build real game objects.
    std::function<bool(Method*, Value, std::vector<Value>&, Value&)> callHook;
    // A method-scoped op trace. Set to a substring of "Class.namedesc"; the
    // interpreter then dumps every node of the matching frame. The whole-VM
    // trace (SLRR_TRACE=3) is unusable here because the toolkit runs tens of
    // millions of nodes before the frame of interest is reached.
    std::string opTraceMatch;
    // Instance calls made on a null receiver, by method. The engine would
    // fault; this host declines the call and records it, so a script bug or a
    // host gap shows up as a line in a report instead of a silent hang.
    std::map<std::string, int> nilRecv;
    // The method each active exec() frame is running, for diagnostics
    // (SLRR_PROGRESS); exec() itself only ever sees a Tree.
    std::vector<const Method*> methodStack;
    int opTraceFrame = 0;
    int opTraceDepth = 0;

private:
    std::unordered_map<std::string, std::unique_ptr<Class>> classes;
    std::unordered_map<std::string, NativeFn> natives;
    std::map<std::string, int> missing;
    std::set<std::string> stubs;
    std::map<std::string, int> stubHits;
public:
    std::map<uint32_t,int> storeForms;

    // ---- the collector (gc.cpp) -------------------------------------
    // Mark and sweep over the script heap: objects, arrays and strings.
    // Roots: class statics; every interpreter frame's locals, evaluation
    // stack and arguments (registered as they run); every thread's C++
    // stack, conservatively; objects with a native payload (scene nodes,
    // resources, parts - the host holds those) and what their payloads
    // hold; and whatever host registries report through gcAddRoots. An
    // unreachable object whose class has a script finalize() gets it called
    // once and is freed the next time round, as the engine destroys objects
    // (0x00408560 calls "finalize" before releasing the fields).
    struct GcStats {
        long long runs = 0, freedObjects = 0, freedArrays = 0, freedStrings = 0, finalized = 0;
        long long deadTouches = 0, resurrected = 0;
        double lastMs = 0;
        size_t lastLive = 0;
    } gcStats;
    using GcRootFn = std::function<void(std::vector<Obj*>&, std::vector<const Value*>&)>;
    void gcAddRoots(GcRootFn fn) { gcRoots.push_back(std::move(fn)); }
    // Collect now. Must be called where no host code holds an object in a
    // heap container it has not reported (the frame loop's top, or a
    // script's own System.gc()). Returns what was freed.
    long long gc(const char* why);
    // At a safe point: collect if enough has been allocated since the last
    // time (SLRR_GC=off disables, SLRR_GC=dry verifies without freeing,
    // SLRR_GC_EVERY=n forces every n calls).
    void gcSafePoint();
    size_t gcAllocated = 0;              // objects + arrays + strings since the last collection
    void gcDeadTouch(const char* what, const Obj* o);
    bool gcDry() const;
    size_t heapObjects() const { return heap.size(); }
    size_t heapArrays() const { return arrheap.size(); }
    size_t heapStrings() const { return strpool.size(); }
private:
    std::vector<GcRootFn> gcRoots;
    std::vector<std::unique_ptr<Obj>> heap;
    std::vector<std::unique_ptr<Arr>> arrheap;
    std::vector<std::unique_ptr<std::string>> strpool;
    void buildLayout(Class* c);
};

bool     gfxEnvSet();
uint32_t gfxEnvPack();
uint32_t gfxEnvId();
// The pack setGlobalEnvmap's resource came from (const RpkPack*), or null.
const void* gfxEnvOwner();

void installNatives(VM& vm);
void installWheelNatives(VM& vm);
void installGeneratedDefaults(VM& vm);
void installCoreNatives(VM& vm);
void installTyreNatives(VM& vm);
void installSysNatives(VM& vm);
void installAxleTyreNatives(VM& vm);
void installGroundNatives(VM& vm);
void installRenderNatives(VM& vm);
void installSceneNatives(VM& vm);
void installDynoNatives(VM& vm);
void installMiscNatives(VM& vm);
void installPartRestNatives(VM& vm);
void installRestNatives(VM& vm);

// A script notification: "call owner.handler(target, event, name) when
// target raises one of mask". Registered by GameType.addNotification.
struct Notification {
    Obj* owner = nullptr;
    Obj* target = nullptr;
    int  mask = 0;
    std::string handler;
    std::set<unsigned> inside;      // movers currently in the volume
};
std::vector<Notification>& gameNotifications();
void gameClearNotifications();

// Something that can enter a trigger volume.
struct TriggerMover { unsigned id; const float* pos; };
// Fire TRIGGER_ON/OFF for every volume a mover crossed into or out of.
int gameTriggerStep(VM& vm, const std::vector<TriggerMover>& movers);

// ---- the cursor ---------------------------------------------------------
// UI hit boxes, made by PhysicsRef.createBox, and the cursor events the
// toolkit expects on them. See rest.cpp.
void   gameRegisterHitBox(Obj* o);
void   gameClearHitBoxes();
void   gameClearHitBoxes();
size_t gameHitBoxCount();
size_t gameLiveHitBoxCount(VM& vm);
bool   gameHitBoxWithCommand(VM& vm, int want, float* outX, float* outY);
Obj*   gameHitBoxAt(VM& vm, float x, float y);
int    gameEventMaskOf(Obj* o);
void   gameKeyPush(int ascii, int scan);
void   gameKeyFrame();
bool gameExitRequested();
// The collector's view of a thread: its interpreter frames (vectors of
// values registered while they run) and its C++ stack, scanned
// conservatively from where it last parked (or the collector's own frame)
// to where it began.
void gcThreadBegin(void* stackBase);       // at a thread's entry (and main's)
void gcThreadEnd();
void gcThreadPark();                        // before a thread blocks: spill registers, note the stack
void gcThreadUnpark();
struct GcFrame {
    GcFrame(std::vector<Value>* a, std::vector<Value>* b = nullptr);
    ~GcFrame();
    std::vector<Value>* v[2];
};
// The script compiler, in the host (compile_host.cpp).
bool compileJavaFile(VM& vm, const std::string& javaPath, std::string* outPath, std::string& err);
int  compileAllUnder(VM& vm, const std::string& dir);
int  compileTestDemo(VM& vm, const std::string& root, const char* filter, bool verbose);
// What System.syncGameTime last set: the engine's clock and the two lighting
// flags the exe derives from it.
struct HostClock {
    bool synced = false;
    int  secs = 0;                 // seconds of the day
    bool nightMaterials = false;   // "_uvw" night materials lit
    bool vehicleLights = false;    // cars light up
    long long syncs = 0;
};
extern HostClock gHostClock;
// System.setLdPriority / isLoadingReset, as the exe keeps them.
struct HostLoader { float slice = 0.1f; bool front = false; long long resets = 0; };
extern HostLoader gHostLoader;
// System.setMeasure: metres in the speed unit (1000 km, 1600 miles).
extern float gHostMeasure;
// GfxEngine.forceRendering / flush: the host draws a frame now.
void setHostForceRender(std::function<void()> fn);
void hostForceRender();
void hostSetDrivenHorn(bool pressed);      // natives_sys.cpp: Vehicle.getHorn for the driven car
void hostClearHorn();                      // ... and the script's "sethorn 0"                  // natives_sys.cpp: System.exit was called
void hostSetCursor(float x, float yTop);   // natives_sys.cpp: MouseCursor.getPos
std::string& gameTypedHistory();   // natives_sys.cpp: recent typed chars (cheat words)
const std::vector<Obj*>& uiHitBoxList();
int    gameCursorEvent(VM& vm, float x, float y, int ec);
int    gameCursorClickAsync(VM& vm, float x, float y);
int    gameWorldCursorEvent(VM& vm, Obj* source, const std::string& param);
Obj*   sceneCarOf(VM& vm, Value self);
void   installPartTreeNatives(VM& vm);
Obj*   installMountHost(VM& vm, Obj* part, Obj* target);  // scene.cpp
Value  partInstallOK(VM& vm, Value self, std::vector<Value>& a);   // scene.cpp: Part.install_OK
Class* scriptClassOfEntry(VM& v, Value handle);
uint32_t resourceTypeId(const struct NodeState* n);
struct RpkPack; struct RpkEntry;
uint16_t mwFolderId(int layout, int column);  // scene.cpp
struct RpkEntry;
Class* scriptClassOfRpkEntry(VM& v, const RpkEntry& entry);   // parts_rest.cpp
std::vector<std::pair<const RpkPack*, const RpkEntry*>> mwEngineFolderKids(VM& vm, uint32_t folderId);  // scene.cpp       // natives_core.cpp          // parts_rest.cpp   // scene.cpp: the Chassis up the part tree
void   chassisSetGeometry(VM& v, Obj* chassis, const float cm[3], const float mn[3],
                          const float mx[3], const float wp[4][3], const float r[4], float mass);
int    gameCursorClick(VM& vm, float x, float y);
// A tap given as a fraction of the window (0,0 top left) turned into a
// click. `scaleX`/`scaleY` are the half-extents of UI node space, which is
// SCALE_3D * the viewport - see uiNodeScale().
int    gameCursorTap(VM& vm, float x01, float y01, float scaleX, float scaleY);
int    gameGadgetCommandAt(VM& vm, float x, float y);
// The half-extents of UI node space for an Osd object, or the defaults when
// there is not one to ask.
void   uiNodeScale(VM& vm, Obj* osd, float& sx, float& sy);
FILE* coreFileHandle(Value self);
// Script paths: relative to the game folder, either separator, any case.
// While a Part.save is on this thread's stack: the parts it has written.
bool partSaveActive();
bool partSaveSeen(Obj* part);
struct RpkEntry;
const RpkEntry* sfxEntryOf(Obj* o);
const RpkEntry* resourceEntryOf(Value v);          // scene.cpp
struct Skeleton; struct Xf;
const Skeleton* renderSkeleton(Value v);            // scene.cpp: its `skeleton` row
bool animationPose(VM& vm, Obj* anim, std::vector<Xf>& skin);   // render.cpp
struct EngineSample;
// The same, from this car's own tables only (no fallback to the last car
// that filled any).
bool chassisOwnEngineSamples(Obj* car, std::vector<EngineSample>& idle,
                             std::vector<EngineSample>& load, float& exhaustMin);
bool chassisEngineSamples(Obj* car, std::vector<EngineSample>& idle,
                          std::vector<EngineSample>& load, float& exhaustMin);
void setScriptRoot(const std::string& root);
std::string scriptPath(const std::string& p, bool forWrite);
void physicsVelocityOf(Value self, bool angular, float* out);
size_t controllerBindingCount();
size_t controllerSmoothCount();
void   controllerReset();
// The axis table the engine drives the car from; see misc.cpp.
void   controllerSetAxis(int axis, float v);
float  controllerGetAxis(int axis);
bool   controllerSmoothFor(int axis, float out[5]);
size_t controllerAxisKeys(int axis, int* key, int* device, float f0[],
                          float f1[], float f2[], float f3[], size_t max);
int    soundTrack();
size_t sfxPlayingCount();
float dynoSample(Value self, float rpm, bool wantHP);
void dynoSetCurve(Value self, float step, const std::vector<float>& torque);
bool dynoCurveOfCar(Obj* chassis, std::vector<float>& torque, float& step);   // dyno.cpp
bool dynoCurveIsModelled(Value self);
size_t dynoCurvePoints(Value self);
int sceneChildCount(Value v);
int sceneLineCount(Value v);

// One node of the world tree, flattened for anything outside the natives
// that wants to look at what script built.
// What a template swapped into an instance: the size and skin of a button
// live here, not in the stock object its resource id names.
struct SceneSubst {
    uint32_t fromPack = 0, fromId = 0, toPack = 0, toId = 0;
    float    scale[3] = {1, 1, 1};
    const void* toOwner = nullptr;
};

struct SceneNode {
    int         depth = 0;
    uint32_t    ridPack = 0, ridId = 0;
    bool        assigned = false;
    float       pos[3] = {0, 0, 0};
    float       ypr[3] = {0, 0, 0};
    float       scale[3] = {1, 1, 1};
    int         flags = 0, colour = -1, typeId = 0, align = 2;
    std::string name;
    std::string cls;
    std::vector<SceneSubst> subst;
    Obj*        obj = nullptr;   // the node itself, for visibility walks
    const void* ownerPack = nullptr;   // const RpkPack* the rid resolved in
};
void sceneSnapshot(VM& vm, std::vector<SceneNode>& out);

// Whether a UI node would be drawn by the engine right now. The engine only
// renders ACTIVE viewports, and Osd.hide() is `vp.deactivate()`, so a
// dismissed menu's nodes all still exist - visibility lives on the viewport
// and nowhere else. Walks the node's parents to its Group, the Group's `osd`
// field to the Osd, and the Osd's `vp` to the ViewportState. A node with no
// Osd above it is world geometry and is always "visible" here.
bool uiNodeVisible(VM& vm, Obj* node);
// The priority of the viewport a UI node draws in (0 for world geometry).
int  uiNodeLayer(VM& vm, Obj* node);
// The viewport a UI node draws in, or null for world geometry.
const struct ViewportState* uiNodeViewport(VM& vm, Obj* node);
void   gameBoxScreen(VM& vm, Obj* o, const struct NodeState* s, float& cx, float& cy, float& hx, float& hy);
void setInputRoot(const std::string& r);
const std::string& inputRoot();
int partTextureOf(Obj* o);
void setPartPaint(Obj* o, uint32_t argb);   // natives_core.cpp: Painter.paintPart
uint32_t partPaintOf(Obj* o);               // 0, or 0x1RRGGBB
void hostInstallCommand(VM& vm, Obj* self, const std::string& text);
// The pixel size Text.getFontSize gives a frontend font, by entry name.
int uiFontPixels(const std::string& fontName);
// Screen pixels per glyph-mesh unit. Every frontend font is drawn at ONE
// scale - the mesh is already sized to its nominal pixels (slii24's line is
// 4.5 units, slii11's 2.2) - and measuring the shipped build at 800x600
// against the atlases gives 7.4-8.4 px per unit across header, menu and
// version line alike. Calibrated, not recovered.
constexpr float kUiFontPxPerUnit = 7.8f;
// The fonts are bitmaps and Frontend.setFonts has no tier above 1024 x 768,
// so on the original engine every label shrinks as the resolution grows -
// at 1080 lines the text is 70% of its designed size against the boxes it
// sits in. Above 768 lines the host draws (and measures) the glyphs larger
// by this factor, so the screen keeps the proportions it has at 1024 x 768.
float uiFontGrow(VM& vm);

// --- game-loop dispatch (natives_sys.cpp) --------------------------------
// Fire due timers and the per-frame control/drive/animate hooks on every
// GameType the host has seen. Returns how many script entry points ran.
int  dispatchGameEvents(VM& vm, double now, float dt);
// EVENT_* mask bits, read from java.util.resource.GameRef's static finals
// rather than invented. "TIME", "HOTKEY", "CURSOR", "COMMAND", "ANY".
int  gameEventMaskFor(VM& vm, const char* which);
// null when the constants resolved; otherwise why they did not.
const char* gameEventConstsError(VM& vm);
size_t gameTypeCount();
size_t gameTimerTotal();
void gameDumpTimers(double now);

// The WheelState behind a script object, attached on first use. Shared so that
// every native reaching a wheel agrees on this - a dynamic_cast that does not
// create leaves a freshly allocated WheelRef with no payload, and the native
// then silently does nothing, which is how loadTyre came to be a no-op on any
// wheel that had not already been through a setter.
WheelState* wheelStateOf(Value self);
void setTyreDir(const std::string& d);
struct TyreDef;
const TyreDef* getTyre(const std::string& dir, const std::string& key);
bool applyTyre(WheelState* w, const TyreDef* d);
float tyreForce(const WheelState* w, float Fz, float slip);
// Pacejka '94 lateral / longitudinal / aligning from the wheel's own sets,
// in engine units. Falls back to the legacy curve when the set is not enabled.
float tyreLateral94(const WheelState* w, float Fz, float alphaRad);
float tyreLong94   (const WheelState* w, float Fz, float kappa);
float tyreAlign94  (const WheelState* w, float Fz, float alphaRad);
// Build a '94 b-set from the wheel's legacy block. Exact, see pacejka.cpp.
void  wheelLegacyToB(WheelState* w);
void  applyLoadSensitivity(WheelState* w, float Fz);
void  applyEngineScaling(WheelState* w);

// The scene sun's lens flare, as Scene.addSceneElements last set it with
// RenderRef.setFlare (scene.cpp).
struct SunFlare {
    bool set = false;
    uint32_t colour = 0xE4E4E4FFu;    // RRGGBBAA
    float glowMin = 1.f, glowMax = 10.f;
    int flares = 15, rays = 8;
};
SunFlare& sceneSunFlareRef();

} // namespace slrr
