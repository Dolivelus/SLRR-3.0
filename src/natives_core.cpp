// Host implementations of the engine natives that can be implemented without
// a renderer, audio stack or real physics world: maths, strings, vectors,
// file I/O, the part/chassis data model, resource handles, and RawEdit.
//
// Registered after the generated defaults, so these override them.
#include "vm.h"
#include "vmsched.h"
#include "audio.h"
#include "node.h"
#include "rpk.h"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

namespace slrr {

// MethanolFuel's physics multipliers live in wheel.cpp; RawEdit reaches them.
extern float gSlictionMult, gStiffnessMult, gFrictionMult, gMaxLoadMult;
extern float gRollResMult, gLoadSmoothMul, gFrictnXMult;

// ------------------------------------------------------------ host state

// The chassis a part should see through getCarRef() when nothing else set
// one. Only the car builder uses this, and only while it is reading fitment.
static Obj* gDefaultCarRef = nullptr;

// The pack half the host gives resource handles it materialises from the pack
// tree: kSynthPackBase + the pack's index in the resource database. Above any
// script CONS index (those run to ~0x0600) and below the live-handle range
// (0x40000000 up): an id at or above that is taken for a live object, and a
// first try at 0x7000 sent every catalog purchase there to be looked up as a
// handle and come back as entry 0.
static const uint32_t kSynthPackBase = 0x3000;

// A node's resource TYPE as an int that `new GameRef(id)` turns back into the
// same entry: the synthetic pack half when its pack is known.
uint32_t resourceTypeId(const NodeState* n) {
    if (!n) return 0;
    if (n->ownerPack) {
        const auto& packs = resourceDB().packs();
        const RpkPack* op = static_cast<const RpkPack*>(n->ownerPack);
        if (!packs.empty() && op >= &packs[0] && op < &packs[0] + packs.size())
            return ((kSynthPackBase + (uint32_t)(op - &packs[0])) << 16) | (n->ridId & 0xFFFF);
    }
    return n->rid();
}

struct PartState : NativePayload {
    int   wheelID = 0;
    // A part nobody has worn is whole: getWear/getTear are fractions of new
    // (CarInfo prints them as percentages). Zero showed every part the
    // generator did not touch - the chassis among them - as 0% and $0.
    float wear = 1.f, tear = 1.f, maxWear = 1e9f;
    int   texture = 0, mesh = 0, renderType = 0;
    Obj*  carRef = nullptr;
    std::vector<Obj*> slots;
    std::vector<int>  slotIDs;
    void refs(std::vector<Obj*>& out) const override {
        out.push_back(carRef);
        out.insert(out.end(), slots.begin(), slots.end());
    }
};
// The paint a part was given by setTexture (a cars.rpk colour entry id), or
// 0. The --game scene renderer reads the chassis's to colour a car.
int partTextureOf(Obj* o) {
    if (!o) return 0;
    PartState* p = o->get<PartState>();
    return p ? p->texture : 0;
}

// Colours the Painter sprayed on (Painter.paintPart), by the part's real
// object, as 0xRRGGBB with bit 24 set when present. The scene renderer
// tints the part's painted surfaces with it.
static std::unordered_map<Obj*, uint32_t>& sprayed() { static std::unordered_map<Obj*, uint32_t> m; return m; }
void setPartPaint(Obj* o, uint32_t argb) {
    if (!o) return;
    Obj* r = nodeReal(o); if (!r) r = o;
    sprayed()[r] = (argb & 0xFFFFFFu) | 0x1000000u;
}
uint32_t partPaintOf(Obj* o) {
    if (!o) return 0;
    Obj* r = nodeReal(o); if (!r) r = o;
    auto it = sprayed().find(r);
    return it == sprayed().end() ? 0 : it->second;
}


static Obj* gLastSfxChassis = nullptr;      // the chassis whose tables were last asked for
struct ChassisState : NativePayload {
    float mass = 1200.f, mileage = 0.f;
    bool  geoSet = false;     // chassisSetGeometry has filled the figures below
    float cm[3]  = {0.f, 0.3f, 0.f};
    float mn[3]  = {-0.85f, 0.f, -2.1f};
    float mx[3]  = { 0.85f, 1.4f, 2.1f};
    std::vector<Obj*> wheels;
    int forceUpdates = 0;
    // One SfxTable per sound slot, created on demand. The engine reaches these
    // through its resource system (vtable dispatch on a 0xA0000000 handle at
    // 0x00442210), which this host does not model; what IS decodable there is
    // the guard, a `jl` on the index that returns null, so that is reproduced.
    std::vector<Obj*> sfxTables;
    void refs(std::vector<Obj*>& out) const override {
        out.insert(out.end(), wheels.begin(), wheels.end());
        out.insert(out.end(), sfxTables.begin(), sfxTables.end());
    }
    float sfxExhaustMinVol = 0.f;
    std::vector<float> indexedData;
};


// PhysicsRef used to carry a payload of its own. It cannot: an Obj holds ONE
// native pointer and the fetch helper REPLACES it when the type does not
// match, so a PhysicsRef that was given a PhysState lost it the moment
// anything called the ResourceRef half of its interface - and Gadget does
// exactly that, every frame, through `g.phy.id()`. NodeState already carries
// pos, ypr, vel and angvel, so PhysicsRef uses the one payload like every
// other handle.

// Where a path a script hands over really is. The engine runs with the game
// folder as its working directory and Windows separators; the host is run
// from anywhere. Without this every save/... path resolved against the
// host's own directory: the options file was never found, and a career saved
// from one launcher was invisible to another.
static std::string gScriptRoot;
void setScriptRoot(const std::string& root) { gScriptRoot = root; }
std::string scriptPath(const std::string& in, bool forWrite) {
    std::string p = in;
    for (char& c : p) if (c == '\\') c = '/';
    const bool absolute = !p.empty() && (p[0] == '/' || (p.size() > 1 && p[1] == ':'));
    if (gScriptRoot.empty() || absolute) return p;
    std::string full = gScriptRoot + "/" + p;
    struct stat st;
    if (stat(full.c_str(), &st) == 0) return full;
    const std::string ci = resolveCaseInsensitive(gScriptRoot, p);
    if (!ci.empty() && stat(ci.c_str(), &st) == 0) return ci;
    if (forWrite) {
        // The folders on the way, as the engine's own writer makes them.
        for (size_t q = gScriptRoot.size() + 1; q < full.size(); q++)
            if (full[q] == '/') {
                const std::string dir = full.substr(0, q);
#ifdef _WIN32
                _mkdir(dir.c_str());
#else
                mkdir(dir.c_str(), 0755);
#endif
            }
    }
    return full;
}

struct FileState : NativePayload {
    FILE* fp = nullptr;
    std::string path;
    bool writing = false;
    // The engine's files end as they begin, with a fixed frame: twelve
    // bytes, 0, 0, 8 (the length of the header they close). Both
    // save/game/options and active_control_set carry it.
    void finish() {
        if (!fp) return;
        if (writing) {
            const int32_t tail[3] = {0, 0, 8};
            std::fwrite(tail, 4, 3, fp);
        }
        std::fclose(fp);
        fp = nullptr;
    }
    ~FileState() override { finish(); }
};

// natives_sys.cpp implements readString/write(String) and needs the same
// FILE*. Exposing an accessor keeps the FileState layout in one place.
FILE* coreFileHandle(Value self);

template <typename T>
static T* payload(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    return self.o->get<T>();
}

// The engine (table 0) and exhaust (table 2) samples of a car. `car` may be
// the chassis object or its scene node; failing both, the chassis whose
// tables a script last filled - in the career that is the player's car.
bool sfxTableRows(Obj* table, std::vector<EngineSample>& out);
bool chassisOwnEngineSamples(Obj* car, std::vector<EngineSample>& idle,
                             std::vector<EngineSample>& load, float& exhaustMin) {
    ChassisState* c = nullptr;
    for (Obj* o : {car, car ? nodeReal(car) : nullptr}) {
        if (!o) continue;
        ChassisState* t = o->get<ChassisState>();
        if (t && !t->sfxTables.empty()) { c = t; break; }
    }
    if (!c) return false;
    if (c->sfxTables.size() > 0) sfxTableRows(c->sfxTables[0], idle);
    if (c->sfxTables.size() > 2) sfxTableRows(c->sfxTables[2], load);
    exhaustMin = c->sfxExhaustMinVol;
    return !idle.empty() || !load.empty();
}

bool chassisEngineSamples(Obj* car, std::vector<EngineSample>& idle,
                          std::vector<EngineSample>& load, float& exhaustMin) {
    ChassisState* c = nullptr;
    for (Obj* o : {car, car ? nodeReal(car) : nullptr, gLastSfxChassis}) {
        if (!o) continue;
        ChassisState* t = o->get<ChassisState>();
        if (t && !t->sfxTables.empty()) { c = t; break; }
    }
    if (!c) return false;
    if (c->sfxTables.size() > 0) sfxTableRows(c->sfxTables[0], idle);
    if (c->sfxTables.size() > 2) sfxTableRows(c->sfxTables[2], load);
    exhaustMin = c->sfxExhaustMinVol;
    return !idle.empty() || !load.empty();
}

FILE* coreFileHandle(Value self) {
    FileState* f = payload<FileState>(self);
    return f ? f->fp : nullptr;
}

// Attach state on first use, so scripts can allocate these classes freely.
template <typename T>
static T* ensure(VM&, Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    T* p = self.o->get<T>();
    if (!p) {
        auto sp = std::make_shared<T>();
        p = sp.get();
        self.o->attach(sp);
    }
    return p;
}

// A part reached through a proxy handle (`new GameRef(part.id())`, or the
// Vehicle's alias of its chassis) is the same part: its wear, tear and
// texture live on the real object. Keeping a second PartState on the proxy
// is why the chassis read 0% wear and $0 - the dealer's generator wrote
// desc.wear to one object and CarInfo read another.
static PartState* partStateOf(VM& v, Value self) {
    if (self.t == VT::Obj && self.o) {
        Obj* r = nodeReal(self.o);
        if (r && r != self.o) self = Value::ofObj(r);
    }
    return ensure<PartState>(v, self);
}

// ------------------------------------------------------- small helpers

static float fieldF(Obj* o, const char* n) {
    if (!o) return 0.f;
    auto it = o->cls->fieldSlot.find(n);
    if (it == o->cls->fieldSlot.end()) return 0.f;
    return o->fields[it->second].asF();
}
static void setFieldF(Obj* o, const char* n, float v) {
    if (!o) return;
    auto it = o->cls->fieldSlot.find(n);
    if (it == o->cls->fieldSlot.end()) return;
    o->fields[it->second] = Value::ofFlt(v);
}

static Obj* makeVec3(VM& vm, float x, float y, float z) {
    Class* c = vm.find("java.lang.Vector3");
    if (!c) return nullptr;
    Obj* o = vm.alloc(c);
    setFieldF(o, "x", x); setFieldF(o, "y", y); setFieldF(o, "z", z);
    return o;
}
static Obj* makeYpr(VM& vm, float y, float p, float r) {
    Class* c = vm.find("java.lang.Ypr");
    if (!c) return nullptr;
    Obj* o = vm.alloc(c);
    setFieldF(o, "y", y); setFieldF(o, "p", p); setFieldF(o, "r", r);
    return o;
}

static double nowSeconds() {
    using namespace std::chrono;
    static const auto t0 = steady_clock::now();
    return duration<double>(steady_clock::now() - t0).count();
}

// --------------------------------------------- RawEdit backing store
//
// A real address->value map seeded with the values read out of Slrr_GI.exe's
// .data, so a script that tunes physics through RawEdit changes the host's
// behaviour exactly as it changes the game's.

struct RawSlot { uint32_t addr; float* live; float seed; };

static std::vector<RawSlot>& rawSlots() {
    static std::vector<RawSlot> v = {
        {0x617FC4, &gFrictnXMult,   1.0f},   // WheelFriction_XMult
        {0x617FC8, &gSlictionMult,  1.0f},   // WheelSilictionMult
        {0x618000, &gStiffnessMult, 0.7f},   // WheelStiffnessMult
        {0x618004, &gRollResMult,   1.0f},   // WheelRollResMult
        {0x61800C, &gMaxLoadMult,   0.8f},   // WheelMaxLoadMult
        {0x618010, &gLoadSmoothMul, 1.0f},   // WheelLoadSmoothMult
        {0x618710, &gFrictionMult,  0.8f},   // WheelFrictionMult
    };
    return v;
}

// The store holds RAW 32-BIT WORDS, not floats.
//
// getI and getF read the same four bytes in the real engine - they
// reinterpret, they do not convert. Storing floats and casting in getI made
// `cfg_mem_texture_max` read as 0 instead of 1048576000, and would have made
// setF-then-getI return a converted number rather than the bit pattern. That
// distinction is not academic: 0x3E800000 is both 0.25f and 1048576000, and
// this engine genuinely uses some config words as ints and others as floats.
static inline uint32_t f2b(float f) {
    uint32_t u; std::memcpy(&u, &f, 4); return u;
}
static inline float b2f(uint32_t u) {
    float f; std::memcpy(&f, &u, 4); return f;
}

static std::map<uint32_t, uint32_t>& rawStore() {
    static std::map<uint32_t, uint32_t> m;
    static bool init = false;
    if (!init) {
        init = true;
        auto F = [&](uint32_t a, float v) { m[a] = f2b(v); };
        auto I = [&](uint32_t a, uint32_t v) { m[a] = v; };
        // values read from the real .data section
        F(0x0060E010, 0.020f);   // physics nominal step, 50 Hz
        F(0x0060E020, 11.0f);    // WheelGroundFeedbackFactor
        F(0x0060E024, 2.3f);     // WheelBreakeFactor
        F(0x0060E028, 5.0f);     // cfg_engine_inertia_factor
        F(0x006186E4, -9.8067f); // Gravity
        F(0x006186EC, 0.8f); F(0x006186F0, 0.8f);
        F(0x006186F4, 1.2f); F(0x006186F8, 1.2f);
        F(0x006186FC, 1.0f); F(0x00618700, 1.0f);
        F(0x00618014, 1.0f); F(0x00618018, 1.0f); F(0x0061801C, 1.0f);
        F(0x00618020, 1.0f); F(0x00618024, 1.0f); F(0x00618028, 3.86f);
        F(0x0061802C, 1.0f); F(0x00618034, 0.5f);
        F(0x00618008, 1.0f);
        // Memory pools - INTEGERS in bytes, confirmed by reading them out of
        // the running engine through RawEdit (1048576000 = exactly 1000 MiB).
        I(0x00618D4C, 1048576000u);  // cfg_mem_vertex_max
        I(0x00618D50, 0u);           // cfg_mem_vertex_min
        I(0x00618D54, 1048576000u);  // cfg_mem_texture_max
        I(0x00618D58, 0u);           // cfg_mem_texture_min
        I(0x00618D5C, 1000u);        // cfg_mem_instance_max
        I(0x00618D60, 0u);           // cfg_mem_instance_min
        I(0x00618D64, 1048576000u);  // cfg_mem_sound_max
        I(0x00618D68, 0u);           // cfg_mem_sound_min
        I(0x00618D6C, 20u);          // resource_loadrate
        for (auto& s : rawSlots()) m[s.addr] = f2b(s.seed);
    }
    return m;
}

// The word a script last wrote through RawEdit (or the .data seed), for host
// checks such as --tyremod. Returns false if the address was never touched.
bool rawEditPeek(uint32_t addr, uint32_t* word) {
    auto& m = rawStore();
    auto it = m.find(addr);
    if (it == m.end()) return false;
    *word = it->second;
    return true;
}

static void rawSync(uint32_t addr, float v) {
    for (auto& s : rawSlots())
        if (s.addr == addr) { *s.live = v; return; }
}

// ------------------------------------------------------------ install

// Chassis.getWheel is the most-referenced native in the whole corpus - 113 of
// the 1,692 shipped classes name it - and the wheel list was never populated,
// so it returned null to every one of them. The engine's chassis gets its
// wheels when the car is assembled from parts; with no part assembly here, the
// host creates them on first request.
//
// Four is not a guess at a default: every SLRR chassis is a four-wheeler, and
// Chassis.UpdateCamber indexes exactly 0..3, treating 0 and 1 as the front
// axle. Index order is therefore front-left, front-right, rear-left,
// rear-right, and WheelState::id carries the index so a wheel knows which it
// is without being asked.
static void ensureWheels(VM& v, ChassisState* c) {
    if (!c || !c->wheels.empty()) return;
    Class* wc = v.find("java.game.parts.WheelRef");
    if (!wc) return;
    for (int i = 0; i < 4; i++) {
        Obj* o = v.alloc(wc);
        auto st = std::make_shared<WheelState>();
        st->id = i;
        o->attach(st);
        c->wheels.push_back(o);
    }
}

// The garage's view of an assembled car. The engine fills a chassis's
// centre of mass, bounding box and wheel positions when it builds the car
// from its parts; here the host's own assembly (src/car.cpp) knows them, and
// the scene pass hands them over so CarInfo's "Car information" page reads
// real numbers - track, wheelbase, clearance, weight split - instead of the
// placeholder box. Only fills what physics has not: a wheel the suspension
// has already placed (setHub) or sized (setRadius) keeps its own values.
void chassisSetGeometry(VM& v, Obj* chassis, const float cm[3], const float mn[3],
                        const float mx[3], const float wp[4][3], const float r[4], float mass) {
    if (!chassis) return;
    ChassisState* c = chassis->get<ChassisState>();
    if (!c) { auto sp = std::make_shared<ChassisState>(); c = sp.get(); chassis->attach(sp); }
    if (!c->geoSet && mass > 1.f) c->mass = mass;
    c->geoSet = true;
    for (int k = 0; k < 3; k++) { c->cm[k] = cm[k]; c->mn[k] = mn[k]; c->mx[k] = mx[k]; }
    ensureWheels(v, c);
    for (size_t i = 0; i < c->wheels.size() && i < 4; i++) {
        WheelState* w = c->wheels[i] ? c->wheels[i]->get<WheelState>() : nullptr;
        if (!w) continue;
        if (!w->hubSet) for (int k = 0; k < 3; k++) w->hubPoint[k] = wp[i][k];
        if (w->radius <= 0.f) w->radius = r[i];
    }
}

void installCoreNatives(VM& vm) {
    vm.gcAddRoots([](std::vector<Obj*>& objs, std::vector<const Value*>&) {
        objs.push_back(gDefaultCarRef);
        objs.push_back(gLastSfxChassis);
        for (auto& kv : sprayed()) objs.push_back(kv.first);
    });
    // ---- java.lang.Math -------------------------------------------------
    vm.registerNative("java.lang.Math.sqrt(F)F",
        [](VM&, Value, std::vector<Value>& a) {
            float x = a.empty() ? 0.f : a[0].asF();
            // No guard. The engine at 0x0047C85C is `fld; fsqrt; ret` with
            // no check at all, so a negative operand yields the QNaN
            // indefinite value. Returning 0 instead - which this host used to
            // do - diverges exactly where it matters: a NaN propagates through
            // the physics and a 0 silently does not. Differential testing
            // against the running engine caught it.
            return Value::ofFlt(std::sqrt(x));
        });
    // SLRR's RNG is the MSVC CRT generator, recovered by seeding the running
    // engine and fitting the output - 12 samples across two seeds, exact:
    //
    //     state = state*214013 + 2531011      (mod 2^32)
    //     rand  = (state >> 16) & 0x7FFF
    //     random() = (float)rand / 32767.0f
    //
    // The divisor is RAND_MAX, NOT RAND_MAX+1, so random() can return exactly
    // 1.0 - which makes `arr[(int)(random()*n)]` an out-of-bounds read about
    // once in 32768 calls. No shipped script does that, but a mod might.
    //
    // This host previously used std::rand(), whose sequence AND range differ
    // (glibc RAND_MAX is 2^31-1), so nothing random matched the game at all.
    vm.registerNative("java.lang.Math.random()F",
        [](VM& v, Value, std::vector<Value>&) {
            v.randState = v.randState * 214013u + 2531011u;
            const uint32_t r = (v.randState >> 16) & 0x7FFF;
            return Value::ofFlt((float)r / 32767.0f);
        });
    vm.registerNative("java.lang.Math.randomize()V",
        [](VM& v, Value, std::vector<Value>&) {
            // Seeds from the clock in the engine; a fixed value here keeps
            // runs reproducible, which is the point of having a host.
            v.randState = v.randSeed;
            return Value::nil();
        });
    vm.registerNative("java.lang.Math.setrandseed(I)V",
        [](VM& v, Value, std::vector<Value>& a) {
            v.randState = a.empty() ? 0u : (uint32_t)a[0].asI();
            return Value::nil();
        });

    // ---- java.lang.String ----------------------------------------------
    vm.registerNative("java.lang.String.length()I",
        [](VM&, Value self, std::vector<Value>&) {
            return Value::ofInt(self.s ? (int32_t)self.s->size() : 0);
        });
    vm.registerNative("java.lang.String.intValue()I",
        [](VM&, Value self, std::vector<Value>&) {
            return Value::ofInt(self.s ? std::atoi(self.s->c_str()) : 0);
        });
    vm.registerNative("java.lang.String.floatValue()F",
        [](VM&, Value self, std::vector<Value>&) {
            return Value::ofFlt(self.s ? (float)std::atof(self.s->c_str()) : 0.f);
        });
    // append(int) appends the CHARACTER with that code, not its digits.
    // Measured: "abc".append(42) -> "abc*", and 42 is '*'. This host used to
    // produce "abc42", the vanilla-Java-shaped guess. Exactly the trap in
    // "even stuff that's in SL's String.java, not all that is vanilla".
    vm.registerNative("java.lang.String.append(I)Ljava.lang.String;",
        [](VM& v, Value self, std::vector<Value>& a) {
            std::string s = self.s ? *self.s : std::string();
            const int code = a.empty() ? 0 : a[0].asI();
            // Backspace is an APPEND in this API. StringInput.key() sends
            // every key the same way - `inputString.append( ascii )`, with
            // the comment "normal keys (incl backspace)" - so the native is
            // where 8 has to mean "take one off the end".
            if (code == 8) { if (!s.empty()) s.pop_back(); }
            else if (code > 0 && code < 256) s += (char)code;
            return Value::ofStr(v.intern(s));
        });
    // token(i, sep): the i'th separator-delimited field
    // The corpus declares ONLY the two-argument form. An earlier version of
    // this host implemented `toString(F)` - a signature SLRR does not have -
    // so the overload that 32 classes actually call sat as a null-returning
    // stub while a function nothing calls was implemented. Shipped format
    // strings look like "   %1.0f degrees" and "%1.3f".
    vm.registerNative(
        "java.lang.Float.toString(FLjava.lang.String;)Ljava.lang.String;",
        [](VM& v, Value, std::vector<Value>& a) {
            const float x = a.empty() ? 0.f : a[0].asF();
            const std::string fmt =
                (a.size() > 1 && a[1].t == VT::Str && a[1].s) ? *a[1].s : "%g";
            // Only a single float conversion is handed to snprintf. %s or %n,
            // or a second conversion, would read arguments that do not exist.
            int convs = 0;
            bool safe = true;
            for (size_t i = 0; i + 1 < fmt.size(); i++) {
                if (fmt[i] != '%') continue;
                if (fmt[i + 1] == '%') { i++; continue; }
                size_t j = i + 1;
                while (j < fmt.size() &&
                       (std::isdigit((unsigned char)fmt[j]) || fmt[j] == '.' ||
                        fmt[j] == '-' || fmt[j] == '+' || fmt[j] == ' ' ||
                        fmt[j] == '#')) j++;
                if (j >= fmt.size() || !std::strchr("fFeEgG", fmt[j]))
                    safe = false;
                convs++;
            }
            char buf[256];
            if (!safe || convs != 1)
                std::snprintf(buf, sizeof buf, "%g", (double)x);
            else
                std::snprintf(buf, sizeof buf, fmt.c_str(), (double)x);
            return Value::ofStr(v.intern(buf));
        });
    // Ypr -> Vector3. The engine builds a rotation matrix (0x00482020 calls
    // through 0x551C70 and 0x54ECD0), so the convention was MEASURED from the
    // running engine rather than read out of the matrix code:
    //
    //   yaw 0,   pitch 0    -> ( 0,      0,      -1)
    //   yaw 90,  pitch 0    -> (-1,      0,       0)
    //   yaw 0,   pitch 90   -> ( 0,      1,       0)
    //   yaw 45,  pitch 30   -> (-0.6124, 0.5,    -0.6124)
    //
    // which is x = -sin(yaw)cos(pitch), y = sin(pitch),
    //          z = -cos(yaw)cos(pitch).
    // Forward at rest is -Z. Roll does not affect a direction vector.
    vm.registerNative("java.lang.Vector3.<init>(Ljava.lang.Ypr;)",
        [](VM&, Value self, std::vector<Value>& a) {
            if (self.t != VT::Obj || !self.o || a.empty() ||
                a[0].t != VT::Obj || !a[0].o) return Value::nil();
            Obj* src = a[0].o;
            auto rd = [&](const char* f) -> float {
                if (!src->cls) return 0.f;
                auto it = src->cls->fieldSlot.find(f);
                return it == src->cls->fieldSlot.end()
                     ? 0.f : src->fields[it->second].asF();
            };
            const float yaw = rd("y"), pitch = rd("p");
            const float cp = std::cos(pitch);
            const float out[3] = { -std::sin(yaw) * cp,
                                    std::sin(pitch),
                                   -std::cos(yaw) * cp };
            const char* fn[3] = {"x", "y", "z"};
            for (int i = 0; i < 3; i++) {
                auto it = self.o->cls->fieldSlot.find(fn[i]);
                if (it != self.o->cls->fieldSlot.end())
                    self.o->fields[it->second] = Value::ofFlt(out[i]);
            }
            return Value::nil();
        });

    // Vector3 -> Ypr, the inverse, also measured from the running engine:
    //   (0,0,-1)              -> yaw  0.00000, pitch 0.00000
    //   (-1,0,0)              -> yaw  1.57080, pitch 0.00000
    //   (-0.6124,0.5,-0.6124) -> yaw  0.78540, pitch 0.52360
    // i.e. yaw = atan2(-x,-z), pitch = asin(y), roll = 0.
    //
    // The input is normalised first. That was NOT measured - every probe used
    // a unit vector - but asin of a magnitude above 1 is NaN, so some
    // normalisation has to happen and this is the only sensible one.
    vm.registerNative("java.lang.Ypr.<init>(Ljava.lang.Vector3;)",
        [](VM&, Value self, std::vector<Value>& a) {
            if (self.t != VT::Obj || !self.o || a.empty() ||
                a[0].t != VT::Obj || !a[0].o) return Value::nil();
            Obj* src = a[0].o;
            auto rd = [&](const char* f) -> float {
                if (!src->cls) return 0.f;
                auto it = src->cls->fieldSlot.find(f);
                return it == src->cls->fieldSlot.end()
                     ? 0.f : src->fields[it->second].asF();
            };
            float x = rd("x"), y = rd("y"), z = rd("z");
            const float len = std::sqrt(x*x + y*y + z*z);
            if (len > 0.f) { x /= len; y /= len; z /= len; }
            if (y > 1.f) y = 1.f;
            if (y < -1.f) y = -1.f;
            const float out[3] = { std::atan2(-x, -z), std::asin(y), 0.f };
            const char* fn[3] = {"y", "p", "r"};
            for (int i = 0; i < 3; i++) {
                auto it = self.o->cls->fieldSlot.find(fn[i]);
                if (it != self.o->cls->fieldSlot.end())
                    self.o->fields[it->second] = Value::ofFlt(out[i]);
            }
            return Value::nil();
        });

    // Integer.toHexString returns "0x" + 8 zero-padded lowercase hex digits.
    // Measured: toHexString(48879) -> "0x0000beef". Java returns "beef", so a
    // vanilla-shaped implementation is wrong twice over.
    vm.registerNative("java.lang.Integer.toHexString(I)Ljava.lang.String;",
        [](VM& v, Value, std::vector<Value>& a) {
            char buf[32];
            std::snprintf(buf, sizeof buf, "0x%08x",
                          (unsigned)(a.empty() ? 0 : a[0].asI()));
            return Value::ofStr(v.intern(buf));
        });

    // Ypr.mul(other): compose two rotations, mutating `this`.
    //
    // Convention solved from measurements against the running engine, not
    // read from the matrix code:
    //
    //     R(ypr)   = Ry(yaw) * Rx(pitch) * Rz(roll)
    //     a.mul(b) = R_b * R_a            -- "apply a, then b"
    //
    // Checked against four cases: A.mul(B), B.mul(A) (which differ, so the
    // order is pinned), A.mul(identity) = A, and yaw .3 . yaw .4 = yaw .7.
    //
    // The first attempt used 90-degree angles, which is exactly where Euler
    // forms go degenerate and could not distinguish orderings at all.
    //
    // Extraction back to Euler, from the product M:
    //     pitch = asin(-M[1][2])
    //     yaw   = atan2(M[0][2], M[2][2])
    //     roll  = atan2(M[1][0], M[1][1])
    vm.registerNative("java.lang.Ypr.mul(Ljava.lang.Ypr;)V",
        [](VM&, Value self, std::vector<Value>& a) {
            if (self.t != VT::Obj || !self.o || !self.o->cls ||
                a.empty() || a[0].t != VT::Obj || !a[0].o) return Value::nil();
            auto rd = [](Obj* o, const char* f) -> float {
                if (!o || !o->cls) return 0.f;
                auto it = o->cls->fieldSlot.find(f);
                return it == o->cls->fieldSlot.end()
                     ? 0.f : o->fields[it->second].asF();
            };
            auto mat = [](float y, float p, float r, float M[3][3]) {
                const float cy = std::cos(y), sy = std::sin(y);
                const float cp = std::cos(p), sp = std::sin(p);
                const float cr = std::cos(r), sr = std::sin(r);
                M[0][0] = cy*cr + sy*sp*sr;  M[0][1] = -cy*sr + sy*sp*cr;  M[0][2] = sy*cp;
                M[1][0] = cp*sr;             M[1][1] = cp*cr;              M[1][2] = -sp;
                M[2][0] = -sy*cr + cy*sp*sr; M[2][1] = sy*sr + cy*sp*cr;   M[2][2] = cy*cp;
            };
            float A[3][3], B[3][3], P[3][3];
            mat(rd(self.o,"y"), rd(self.o,"p"), rd(self.o,"r"), A);
            mat(rd(a[0].o,"y"), rd(a[0].o,"p"), rd(a[0].o,"r"), B);
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++) {
                    float v = 0.f;
                    for (int k = 0; k < 3; k++) v += B[i][k] * A[k][j];
                    P[i][j] = v;
                }
            float sp = -P[1][2];
            if (sp > 1.f) sp = 1.f;
            if (sp < -1.f) sp = -1.f;
            const float out[3] = { std::atan2(P[0][2], P[2][2]),
                                   std::asin(sp),
                                   std::atan2(P[1][0], P[1][1]) };
            const char* fn[3] = {"y", "p", "r"};
            for (int i = 0; i < 3; i++) {
                auto it = self.o->cls->fieldSlot.find(fn[i]);
                if (it != self.o->cls->fieldSlot.end())
                    self.o->fields[it->second] = Value::ofFlt(out[i]);
            }
            return Value::nil();
        });

    vm.registerNative("java.lang.String.token(ILjava.lang.String;)Ljava.lang.String;",
        [](VM& v, Value self, std::vector<Value>& a) {
            if (!self.s || a.size() < 2 || !a[1].s) return Value::nil();
            const std::string& s = *self.s;
            const std::string& sep = *a[1].s;
            // The second argument is a SET OF DELIMITER CHARACTERS, not a
            // separator string. String.java settles it:
            //
            //     public String token( int n ){ return token( n, " \t\n" ); }
            //
            // - space, tab OR newline, the strtok convention. Searching for
            // the three of them as one literal sequence found nothing in any
            // real string, so every call returned token 0 whatever index it
            // was asked for, and `param.token(3).intValue()` came back 0.
            // That is silent: a null String gives 0, 0 matches no object, and
            // the handler simply does nothing. It is why no button could be
            // clicked even once the hit boxes existed, and the same hole sat
            // under every multi-token event parameter in the corpus.
            //
            // Runs of delimiters collapse rather than yielding empty tokens,
            // which is also strtok's behaviour and keeps a double space from
            // shifting every index after it.
            const int want = a[0].asI();
            int idx = 0;
            size_t p = 0;
            while (p < s.size()) {
                if (sep.find(s[p]) != std::string::npos) { p++; continue; }
                const size_t q = sep.empty() ? std::string::npos
                                             : s.find_first_of(sep, p);
                const std::string tok =
                    s.substr(p, q == std::string::npos ? std::string::npos : q - p);
                if (idx == want) return Value::ofStr(v.intern(tok));
                idx++;
                if (q == std::string::npos) break;
                p = q;
            }
            return Value::nil();
        });
    // The engine frees the string's buffer here (0x00486190). Strings are
    // the collector's to free in this host (gc.cpp sweeps the string pool),
    // so there is nothing left for this to do.
    vm.registerNative("java.lang.String.finalize()V",
        [](VM&, Value, std::vector<Value>&) { return Value::nil(); });

    // ---- java.lang.Integer / Float -------------------------------------
    vm.registerNative("java.lang.Integer.toString(I)Ljava.lang.String;",
        [](VM& v, Value, std::vector<Value>& a) {
            return Value::ofStr(v.intern(std::to_string(a.empty() ? 0 : a[0].asI())));
        });

    // ---- java.lang.Vector3 ---------------------------------------------
    vm.registerNative("java.lang.Vector3.length()F",
        [](VM&, Value self, std::vector<Value>&) {
            Obj* o = self.o;
            float x = fieldF(o,"x"), y = fieldF(o,"y"), z = fieldF(o,"z");
            return Value::ofFlt(std::sqrt(x*x + y*y + z*z));
        });
    vm.registerNative("java.lang.Vector3.distance(Ljava.lang.Vector3;)F",
        [](VM&, Value self, std::vector<Value>& a) {
            if (a.empty() || a[0].t != VT::Obj) return Value::ofFlt(0.f);
            Obj* p = self.o; Obj* q = a[0].o;
            float dx = fieldF(p,"x")-fieldF(q,"x");
            float dy = fieldF(p,"y")-fieldF(q,"y");
            float dz = fieldF(p,"z")-fieldF(q,"z");
            return Value::ofFlt(std::sqrt(dx*dx + dy*dy + dz*dz));
        });
    vm.registerNative("java.lang.Vector3.normalize()V",
        [](VM&, Value self, std::vector<Value>&) {
            Obj* o = self.o;
            float x = fieldF(o,"x"), y = fieldF(o,"y"), z = fieldF(o,"z");
            float L = std::sqrt(x*x + y*y + z*z);
            if (L > 1e-20f) { setFieldF(o,"x",x/L); setFieldF(o,"y",y/L); setFieldF(o,"z",z/L); }
            return Value::nil();
        });
    // rotate by a yaw/pitch/roll triple, ZYX order
    vm.registerNative("java.lang.Vector3.rotate(Ljava.lang.Ypr;)Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>& a) {
            Obj* o = self.o;
            float x = fieldF(o,"x"), y = fieldF(o,"y"), z = fieldF(o,"z");
            float yaw = 0, pit = 0, rol = 0;
            if (!a.empty() && a[0].t == VT::Obj) {
                yaw = fieldF(a[0].o,"y"); pit = fieldF(a[0].o,"p"); rol = fieldF(a[0].o,"r");
            }
            float cy = std::cos(yaw), sy = std::sin(yaw);
            float cp = std::cos(pit), sp = std::sin(pit);
            float cr = std::cos(rol), sr = std::sin(rol);
            // roll about Z, then pitch about X, then yaw about Y
            float x1 =  cr*x - sr*y,  y1 =  sr*x + cr*y,  z1 = z;
            float x2 =  x1,           y2 =  cp*y1 - sp*z1, z2 = sp*y1 + cp*z1;
            float x3 =  cy*x2 + sy*z2, y3 = y2,            z3 = -sy*x2 + cy*z2;
            // IN PLACE, returning `this`.  java.lang.Vector3's arithmetic all
            // mutates the receiver in the shipped code: add/sub/mul are script
            // methods that compile to `this.x += o.x; ...; return this;` (the
            // dump shows `assign 39`, i.e. `+=`), and normalize() is declared
            // ()V.  City.startRace depends on it for the grid slots:
            //     slot = new Vector3(dir);
            //     slot.mul(1.75f);                   <- result DISCARDED
            //     slot.rotate(new Ypr(+-1.57,0,0));  <- result DISCARDED
            //     slot.add(raceStart);               <- result DISCARDED
            // Returning a fresh vector from rotate left `slot` a plain copy of
            // `dir`, so both slots came out equal and the two cars were placed
            // on top of each other.
            setFieldF(o, "x", x3);
            setFieldF(o, "y", y3);
            setFieldF(o, "z", z3);
            (void)v;
            return self;
        });
    // rotate about an arbitrary axis by an angle (Rodrigues)
    vm.registerNative("java.lang.Vector3.rotate(Ljava.lang.Vector3;F)Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>& a) {
            Obj* o = self.o;
            float x = fieldF(o,"x"), y = fieldF(o,"y"), z = fieldF(o,"z");
            // in place, like the Ypr overload above
            if (a.size() < 2 || a[0].t != VT::Obj) return self;
            float ax = fieldF(a[0].o,"x"), ay = fieldF(a[0].o,"y"), az = fieldF(a[0].o,"z");
            float L = std::sqrt(ax*ax + ay*ay + az*az);
            if (L < 1e-20f) return self;
            ax/=L; ay/=L; az/=L;
            float th = a[1].asF(), c = std::cos(th), s = std::sin(th);
            float d = ax*x + ay*y + az*z;
            float cx = ay*z - az*y, cy2 = az*x - ax*z, cz = ax*y - ay*x;
            setFieldF(o, "x", x*c + cx*s  + ax*d*(1-c));
            setFieldF(o, "y", y*c + cy2*s + ay*d*(1-c));
            setFieldF(o, "z", z*c + cz*s  + az*d*(1-c));
            (void)v;
            return self;
        });

    // ---- java.lang.Object ----------------------------------------------
    vm.registerNative("java.lang.Object.hashCode()I",
        [](VM&, Value self, std::vector<Value>&) {
            return Value::ofInt((int32_t)(uintptr_t)self.o);
        });
    vm.registerNative("java.lang.Object.toString()Ljava.lang.String;",
        [](VM& v, Value self, std::vector<Value>&) {
            std::string s = (self.t == VT::Obj && self.o) ? self.o->cls->name : "null";
            return Value::ofStr(v.intern(s));
        });
    for (const char* k : {"java.lang.Object.notify()V", "java.lang.Object.notifyAll()V",
                          "java.lang.Object.wait()V"})
        vm.registerNative(k, [](VM&, Value, std::vector<Value>&) { return Value::nil(); });

    // ---- java.lang.System ----------------------------------------------
    vm.registerNative("java.lang.System.currentTime()F",
        [](VM&, Value, std::vector<Value>&) { return Value::ofFlt((float)nowSeconds()); });
    // Simulation time is the game's own clock - the scheduler's, which the
    // host advances by one tick per frame - not the wall: a scripted run
    // goes faster than real time and a slow frame is still one tick, and
    // race timings measured with it have to agree with the race.
    vm.registerNative("java.lang.System.simTime()F",
        [](VM& v, Value, std::vector<Value>&) { return Value::ofFlt((float)schedOf(v).now()); });
    vm.registerNative("java.lang.System.timeWarp(F)F",
        [](VM&, Value, std::vector<Value>& a) {
            static float warp = 1.f;
            if (!a.empty()) warp = a[0].asF();
            return Value::ofFlt(warp);
        });
    vm.registerNative("java.lang.System.buildNumber()I",
        [](VM&, Value, std::vector<Value>&) { return Value::ofInt(606); });
    vm.registerNative("java.lang.System.isLoading()I",
        [](VM&, Value, std::vector<Value>&) { return Value::ofInt(0); });
    vm.registerNative("java.lang.System.log(Ljava.lang.String;)V",
        [](VM&, Value, std::vector<Value>& a) {
            if (!a.empty() && a[0].s) std::fprintf(stderr, "[script] %s\n", a[0].s->c_str());
            return Value::nil();
        });
    // A collection now (gc.cpp), answering how much it freed. The engine's
    // native runs its own collector (0x00417F80) the same way.
    vm.registerNative("java.lang.System.gc()I",
        [](VM& v, Value, std::vector<Value>&) { return Value::ofInt((int32_t)v.gc("System.gc")); });

    // ---- java.lang.RawEdit ---------------------------------------------
    // Backed by a real store seeded from Slrr_GI.exe's .data, and wired to the
    // live physics multipliers, so script-side tuning works as it does in game.
    vm.registerNative("java.lang.RawEdit.getF(I)F",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty()) return Value::ofFlt(0.f);
            auto& m = rawStore();
            auto it = m.find((uint32_t)a[0].asI());
            return Value::ofFlt(it == m.end() ? 0.f : b2f(it->second));
        });
    vm.registerNative("java.lang.RawEdit.setF(IF)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 2) return Value::ofInt(0);
            uint32_t addr = (uint32_t)a[0].asI();
            rawStore()[addr] = f2b(a[1].asF());
            rawSync(addr, a[1].asF());   // keep the live physics multipliers
            return Value::ofInt((int32_t)addr);
        });
    vm.registerNative("java.lang.RawEdit.getI(I)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty()) return Value::ofInt(0);
            auto& m = rawStore();
            auto it = m.find((uint32_t)a[0].asI());
            return Value::ofInt(it == m.end() ? 0 : (int32_t)it->second);
        });
    vm.registerNative("java.lang.RawEdit.setI(II)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 2) return Value::ofInt(0);
            uint32_t addr = (uint32_t)a[0].asI();
            rawStore()[addr] = (uint32_t)a[1].asI();
            // setI writes the same four bytes getF would read, so a slot
            // backed by a live float must be resynced through the bit
            // pattern, not through the integer value.
            rawSync(addr, b2f((uint32_t)a[1].asI()));
            rawSync(addr, (float)a[1].asI());
            return Value::ofInt((int32_t)addr);
        });

    // ---- java.io.File ---------------------------------------------------
    vm.registerNative("java.io.File.exists(Ljava.lang.String;)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty() || !a[0].s) return Value::ofInt(0);
            struct stat st;
            return Value::ofInt(stat(scriptPath(*a[0].s, false).c_str(), &st) == 0 ? 1 : 0);
        });
    vm.registerNative("java.io.File.open(I)I",
        [](VM& v, Value self, std::vector<Value>& a) {
            FileState* f = ensure<FileState>(v, self);
            if (!f) return Value::ofInt(0);
            // the path lives in the script-side `name` field
            if (self.o) {
                auto it = self.o->cls->fieldSlot.find("name");
                if (it != self.o->cls->fieldSlot.end()) {
                    const Value& nv = self.o->fields[it->second];
                    if (nv.t == VT::Str && nv.s) f->path = *nv.s;
                }
            }
            int mode = a.empty() ? 0 : a[0].asI();
            f->finish();
            f->writing = mode != 0;
            f->fp = std::fopen(scriptPath(f->path, mode != 0).c_str(), mode ? "wb" : "rb");
            // Every file the engine writes starts with the same eight bytes,
            // "SDAT" 00 01 02 00, before the first thing the script wrote:
            // save/game/options has Config.SAVEFILEID at offset 8, and
            // active_control_set its "CTRL" tag there.
            static const unsigned char kSdat[8] = {'S', 'D', 'A', 'T', 0, 1, 2, 0};
            if (f->fp && mode) std::fwrite(kSdat, 1, 8, f->fp);
            else if (f->fp) {
                unsigned char head[8];
                if (std::fread(head, 1, 8, f->fp) != 8 || std::memcmp(head, kSdat, 4) != 0)
                    std::fseek(f->fp, 0, SEEK_SET);     // a file from before this was known
            }
            return Value::ofInt(f->fp ? 1 : 0);
        });
    vm.registerNative("java.io.File.close()V",
        [](VM&, Value self, std::vector<Value>&) {
            FileState* f = payload<FileState>(self);
            if (f) f->finish();
            return Value::nil();
        });
    vm.registerNative("java.io.File.readInt()I",
        [](VM&, Value self, std::vector<Value>&) {
            FileState* f = payload<FileState>(self);
            int32_t v = 0;
            if (f && f->fp) if (std::fread(&v, 4, 1, f->fp) != 1) v = 0;
            return Value::ofInt(v);
        });
    vm.registerNative("java.io.File.readFloat()F",
        [](VM&, Value self, std::vector<Value>&) {
            FileState* f = payload<FileState>(self);
            float v = 0.f;
            if (f && f->fp) if (std::fread(&v, 4, 1, f->fp) != 1) v = 0.f;
            return Value::ofFlt(v);
        });
    vm.registerNative("java.io.File.write(I)I",
        [](VM&, Value self, std::vector<Value>& a) {
            FileState* f = payload<FileState>(self);
            int32_t v = a.empty() ? 0 : a[0].asI();
            if (f && f->fp) std::fwrite(&v, 4, 1, f->fp);
            return Value::ofInt(4);
        });
    vm.registerNative("java.io.File.write(F)I",
        [](VM&, Value self, std::vector<Value>& a) {
            FileState* f = payload<FileState>(self);
            float v = a.empty() ? 0.f : a[0].asF();
            if (f && f->fp) std::fwrite(&v, 4, 1, f->fp);
            return Value::ofInt(4);
        });
    vm.registerNative("java.io.File.delete(Ljava.lang.String;)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty() || !a[0].s) return Value::ofInt(0);
            return Value::ofInt(std::remove(scriptPath(*a[0].s, false).c_str()) == 0 ? 1 : 0);
        });
    vm.registerNative("java.io.File.move(Ljava.lang.String;Ljava.lang.String;)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 2 || !a[0].s || !a[1].s) return Value::ofInt(0);
            return Value::ofInt(std::rename(scriptPath(*a[0].s, false).c_str(), scriptPath(*a[1].s, true).c_str()) == 0 ? 1 : 0);
        });

    // ---- java.game.parts.Part -------------------------------------------
    vm.registerNative("java.game.parts.Part.getWheelID()I",
        [](VM& v, Value self, std::vector<Value>&) {
            PartState* p = partStateOf(v, self);
            return Value::ofInt(p ? p->wheelID : 0);
        });
    vm.registerNative("java.game.parts.Part.partOnSlot(I)Ljava.game.parts.Part;",
        [](VM& v, Value self, std::vector<Value>& a) {
            PartState* p = partStateOf(v, self);
            int i = a.empty() ? 0 : a[0].asI();
            if (!p || i < 0 || (size_t)i >= p->slots.size() || !p->slots[i])
                return Value::nil();
            return Value::ofObj(p->slots[i]);
        });
    vm.registerNative("java.game.parts.Part.getSlots()I",
        [](VM& v, Value self, std::vector<Value>&) {
            PartState* p = partStateOf(v, self);
            return Value::ofInt(p ? (int32_t)p->slots.size() : 0);
        });
    vm.registerNative("java.game.parts.Part.slotIDOnSlot(I)I",
        [](VM& v, Value self, std::vector<Value>& a) {
            PartState* p = partStateOf(v, self);
            int i = a.empty() ? 0 : a[0].asI();
            if (!p || i < 0 || (size_t)i >= p->slotIDs.size()) return Value::ofInt(-1);
            return Value::ofInt(p->slotIDs[i]);
        });
    vm.registerNative("java.game.parts.Part.getWear()F",
        [](VM& v, Value self, std::vector<Value>&) {
            PartState* p = partStateOf(v, self);
            return Value::ofFlt(p ? p->wear : 0.f);
        });
    vm.registerNative("java.game.parts.Part.setWear(F)F",
        [](VM& v, Value self, std::vector<Value>& a) {
            PartState* p = partStateOf(v, self);
            if (p && !a.empty()) p->wear = a[0].asF();
            return Value::ofFlt(p ? p->wear : 0.f);
        });
    vm.registerNative("java.game.parts.Part.getTear()F",
        [](VM& v, Value self, std::vector<Value>&) {
            PartState* p = partStateOf(v, self);
            return Value::ofFlt(p ? p->tear : 0.f);
        });
    vm.registerNative("java.game.parts.Part.setTear(F)F",
        [](VM& v, Value self, std::vector<Value>& a) {
            PartState* p = partStateOf(v, self);
            if (p && !a.empty()) p->tear = a[0].asF();
            return Value::ofFlt(p ? p->tear : 0.f);
        });
    vm.registerNative("java.game.parts.Part.setMaxWear(F)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            PartState* p = partStateOf(v, self);
            if (p && !a.empty()) p->maxWear = a[0].asF();
            return Value::nil();
        });
    vm.registerNative("java.game.parts.Part.getTexture()I",
        [](VM& v, Value self, std::vector<Value>&) {
            PartState* p = partStateOf(v, self);
            return Value::ofInt(p ? p->texture : 0);
        });
    vm.registerNative("java.game.parts.Part.setTexture(I)I",
        [](VM& v, Value self, std::vector<Value>& a) {
            PartState* p = partStateOf(v, self);
            if (p && !a.empty()) p->texture = a[0].asI();
            return Value::ofInt(p ? p->texture : 0);
        });
    vm.registerNative("java.game.parts.Part.getCarRef()Ljava.game.parts.Part;",
        [](VM& v, Value self, std::vector<Value>&) {
            PartState* p = partStateOf(v, self);
            if (p && p->carRef) return Value::ofObj(p->carRef);
            // A part fitted in the scene tree belongs to the car above it.
            if (Obj* car = sceneCarOf(v, self)) return Value::ofObj(car);
            if (getenv("SLRR_INFO_TRACE"))
                std::printf("[info] getCarRef: no car above %s\n", self.o && self.o->cls ? self.o->cls->name.c_str() : "?");
            // Reading a part's fitment means running its addStockParts
            // outside any game, so nothing has wired `the_car` to anything.
            // Every engine part branches on the chassis - make/model - and
            // with a null car every branch falls through, so the host sets a
            // default chassis for the duration.
            if (gDefaultCarRef) return Value::ofObj(gDefaultCarRef);
            return Value::nil();
        });

    // ---- java.game.parts.bodypart.Chassis -------------------------------
    vm.registerNative("java.game.parts.bodypart.Chassis.getMass()F",
        [](VM& v, Value self, std::vector<Value>&) {
            ChassisState* c = ensure<ChassisState>(v, self);
            return Value::ofFlt(c ? c->mass : 0.f);
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.getWheels()I",
        [](VM& v, Value self, std::vector<Value>&) {
            ChassisState* c = ensure<ChassisState>(v, self);
            ensureWheels(v, c);
            return Value::ofInt(c ? (int32_t)c->wheels.size() : 0);
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.getWheel(I)Ljava.game.parts.WheelRef;",
        [](VM& v, Value self, std::vector<Value>& a) {
            ChassisState* c = ensure<ChassisState>(v, self);
            ensureWheels(v, c);
            int i = a.empty() ? 0 : a[0].asI();
            if (!c || i < 0 || (size_t)i >= c->wheels.size()) return Value::nil();
            return Value::ofObj(c->wheels[i]);
        });
    vm.registerNative(
        "java.game.parts.bodypart.Chassis.getSfxTable(I)Ljava.game.parts.SfxTable;",
        [](VM& v, Value self, std::vector<Value>& a) {
            ChassisState* c = ensure<ChassisState>(v, self);
            if (!c) return Value::nil();
            const int i = a.empty() ? 0 : a[0].asI();
            // The engine's `jl` guard: a negative index yields null. A
            // non-negative one gets a table, created on first request, which
            // is why a script can call this before anything is loaded.
            if (i < 0) return Value::nil();
            if (i > 255) return Value::nil();
            Class* tc = v.find("java.game.parts.SfxTable");
            if (!tc) return Value::nil();
            if ((size_t)i >= c->sfxTables.size()) c->sfxTables.resize(i + 1, nullptr);
            if (!c->sfxTables[i]) c->sfxTables[i] = v.alloc(tc);
            gLastSfxChassis = self.o;
            if (getenv("SLRR_SFX_TRACE"))
                std::printf("[sfx] chassis %p getSfxTable(%d) -> %p\n", (void*)self.o, i, (void*)c->sfxTables[i]);
            return Value::ofObj(c->sfxTables[i]);
        });
    vm.registerNative(
        "java.game.parts.bodypart.Chassis.setSfxExhaustMinVol(F)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            ChassisState* c = ensure<ChassisState>(v, self);
            if (c && !a.empty()) c->sfxExhaustMinVol = a[0].asF();
            return Value::nil();
        });
    vm.registerNative(
        "java.game.parts.bodypart.Chassis.getWheelPos(I)Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>& a) {
            ChassisState* c = ensure<ChassisState>(v, self);
            ensureWheels(v, c);
            const int i = a.empty() ? 0 : a[0].asI();
            if (!c || i < 0 || (size_t)i >= c->wheels.size())
                return Value::nil();
            // The position lives in the wheel's own state, set through
            // setArm/setHub; the chassis just indexes to it.
            Obj* w = c->wheels[i];
            WheelState* ws = w ? w->get<WheelState>()
                               : nullptr;
            if (!ws) return Value::ofObj(makeVec3(v, 0, 0, 0));
            return Value::ofObj(makeVec3(v, ws->hubPoint[0],
                                            ws->hubPoint[1],
                                            ws->hubPoint[2]));
        });
    vm.registerNative(
        "java.game.parts.bodypart.Chassis.getWheelDamage(I)Ljava.lang.String;",
        [](VM& v, Value, std::vector<Value>&) {
            // The engine returns a damage-state name. With no damage model
            // here, the honest answer is the undamaged state rather than an
            // invented string a script might switch on.
            return Value::ofStr(v.intern(""));
        });
    vm.registerNative(
        "java.game.parts.bodypart.Chassis.getIndexedData(I)F",
        [](VM& v, Value self, std::vector<Value>& a) {
            ChassisState* c = ensure<ChassisState>(v, self);
            const int i = a.empty() ? 0 : a[0].asI();
            if (!c || i < 0 || (size_t)i >= c->indexedData.size())
                return Value::ofFlt(0.f);
            return Value::ofFlt(c->indexedData[i]);
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.getCM()Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>&) {
            ChassisState* c = ensure<ChassisState>(v, self);
            if (getenv("SLRR_INFO_TRACE")) std::printf("[info] getCM on %p\n", (void*)self.o);
            return Value::ofObj(makeVec3(v, c?c->cm[0]:0, c?c->cm[1]:0, c?c->cm[2]:0));
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.getMin()Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>&) {
            ChassisState* c = ensure<ChassisState>(v, self);
            return Value::ofObj(makeVec3(v, c?c->mn[0]:0, c?c->mn[1]:0, c?c->mn[2]:0));
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.getMax()Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>&) {
            ChassisState* c = ensure<ChassisState>(v, self);
            return Value::ofObj(makeVec3(v, c?c->mx[0]:0, c?c->mx[1]:0, c?c->mx[2]:0));
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.getMileage()F",
        [](VM& v, Value self, std::vector<Value>&) {
            ChassisState* c = ensure<ChassisState>(v, self);
            return Value::ofFlt(c ? c->mileage : 0.f);
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.setMileage(F)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            ChassisState* c = ensure<ChassisState>(v, self);
            if (c && !a.empty()) c->mileage = a[0].asF();
            return Value::nil();
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.forceUpdate()V",
        [](VM& v, Value self, std::vector<Value>&) {
            ChassisState* c = ensure<ChassisState>(v, self);
            if (c) c->forceUpdates++;
            return Value::nil();
        });

    // ---- java.util.resource.ResourceRef ---------------------------------
    vm.registerNative("java.util.resource.ResourceRef.id()I",
        [](VM& v, Value self, std::vector<Value>&) {
            NodeState* r = nodeOf(self);
            return Value::ofInt(r ? (int)r->id() : 0);
        });
    vm.registerNative("java.util.resource.ResourceRef.set(I)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            NodeState* r = nodeOf(self);
            // A resource literal carries BOTH halves as full u32s, and the
            // pack half is what says which pack the entry id belongs to.
            // Collapsing it to asI() threw that away, so every
            //     new ResourceRef(Text.RID_SLII24)
            // produced a handle that named entry 0x25 of nothing in
            // particular.
            if (r && !a.empty()) {
                if (a[0].t == VT::Rid) {
                    r->ridPack = a[0].ridPack;
                    r->ridId   = a[0].ridId;
                    r->assigned = true;
                    // The literal's high half indexes its own module's CONS
                    // table and what it points at is the .rpk PATH the entry
                    // id belongs to (0x009a -> "cars\racers\SuperDuty.rpk"),
                    // so the handle can record its pack outright instead of
                    // leaving the entry to be guessed by id - which is
                    // hopeless, since entry 6 is the first car in all ten car
                    // packs.
                    if (a[0].s && !a[0].s->empty())
                        r->ownerPack = resourceDB().pack(*a[0].s);
                } else {
                    const uint32_t idv = (uint32_t)a[0].asI();
                    if (getenv("SLRR_CREATE_TRACE")) std::printf("[setI] %08x (t%d)\n", idv, (int)a[0].t);
                    Obj* live = (self.t == VT::Obj) ? nodeByHandle(v, idv) : nullptr;
                    if (live && live != self.o)
                        self.o->ensure<NodeState>()->proxy = live;
                    else {
                        r->setId(idv);
                        const uint32_t ph = idv >> 16;
                        const auto& packs = resourceDB().packs();
                        if (ph >= kSynthPackBase && ph - kSynthPackBase < packs.size())
                            r->ownerPack = &packs[ph - kSynthPackBase];
                    }
                }
            }
            return Value::nil();
        });
    vm.registerNative("java.util.resource.ResourceRef.type()I",
        [](VM& v, Value self, std::vector<Value>&) {
            NodeState* r = nodeOf(self);
            return Value::ofInt(r ? r->type : 0);
        });
    vm.registerNative("java.util.resource.ResourceRef.getParentID()I",
        [](VM& v, Value self, std::vector<Value>&) {
            NodeState* r = nodeOf(self);
            if (getenv("SLRR_PARENT_ID_TRACE"))
                std::printf("[parentid] %s r=%p parent=%p id=%u inst=%d\n",
                            self.t == VT::Obj && self.o && self.o->cls ? self.o->cls->name.c_str() : "?",
                            (void*)r, r ? (void*)r->parent : nullptr,
                            (r && r->parent && r->parent->get<NodeState>()) ? r->parent->get<NodeState>()->id() : 0,
                            r ? (int)r->instantiated : -1);
            if (!r || !r->parent) return Value::ofInt(0);
            NodeState* p = r->parent->get<NodeState>();
            return Value::ofInt(p ? (int)p->id() : 0);
        });
    // getFirstChild / getNextChild walk TWO different trees, and which one
    // depends on the handle. A handle that has been built into the scene (it
    // has scene children) walks those. A handle that is only a RESOURCE walks
    // the pack tree, where an entry's `typeId` is its parent link:
    //
    //     ResourceRef[] kids = GameLogic.VEHICLETYPE_ROOT.getChildNodes();
    //     vehicleTypes = new VehicleType[kids.length];
    //
    // VEHICLETYPE_ROOT is cars.rpk entry 0x1000, kind 8, named `vehicle`, and
    // each car's pack contributes one entry under it. Walking only the scene
    // tree returned nothing, so vehicleTypes came out empty, every
    // GameLogic.getVehicleType(mask) returned null, and the demo's two bots
    // were given cars with no model at all.
    //
    // getChildNodes() is script over this pair, so both have to agree on the
    // cursor; the resource children are materialised once into the node's own
    // child list so the cursor walk is the same for both trees.
    auto resourceKids = [](VM& v, Obj* self_obj, NodeState* r) {
        if (!r->children.empty() || !r->rid()) return;
        ResourceDB& db = resourceDB();
        // Which pack the handle's own rid names. A script rid's high half is
        // NOT a pack index - that namespace is still undecoded, and 0x0342
        // alone fits four packs - so the entry is found by id across every
        // pack and the candidates are separated by which one actually HAS
        // children. For VEHICLETYPE_ROOT (id 0x1000) that is decisive:
        //
        //   cars.rpk        kind 8   vehicle         9 children (the *_VT)
        //   particles.rpk   kind 14  waterfall0      0
        //   parts.rpk       kind 8   ShockAbsorber   0
        //   *_Emer.rpk      kind 6   ignition        0
        //
        // (--kids <id> prints that table.) On a tie the largest wins, which
        // is a guess, so it is only taken when one candidate is strictly
        // ahead; otherwise the walk returns nothing rather than a wrong tree.
        const RpkPack* found = nullptr;
        const RpkEntry* self = nullptr;
        size_t bestKids = 0, tied = 0;
        // A handle that already knows its pack (a child materialised by an
        // earlier walk) is that entry and no other. Searching every pack by
        // id sent the catalog's rim folders into an engine pack's entry of
        // the same number - fuel rails on the 16-inch rims page.
        if (r->ownerPack) {
            const RpkPack* op = static_cast<const RpkPack*>(r->ownerPack);
            if (const RpkEntry* e = op->byId(r->ridId)) { found = op; self = e; tied = 1; }
            if (!found) return;
        } else
        for (const RpkPack& p : db.packs()) {
            const RpkEntry* e = p.byId(r->ridId);
            if (!e) continue;
            const size_t n = db.childrenOf(p, r->ridId).size();
            if (!n) continue;
            if (n > bestKids) { bestKids = n; found = &p; self = e; tied = 1; }
            else if (n == bestKids) tied++;
        }
        const bool empty = !found || !self || tied != 1 || db.childrenOf(*found, self->id).empty();
        if (empty) {
            // An MW catalog engine folder with nothing filed under it: its
            // layout's share of the stock category (scene.cpp).
            if (!found || found == resourceDB().pack("parts.rpk")) {
                const auto mw = mwEngineFolderKids(v, r->ridId);
                if (!mw.empty()) {
                    Class* gc = v.find("java.util.resource.GameRef");
                    for (const auto& k : mw) {
                        Obj* o = v.alloc(gc);
                        v.runFieldInit(gc, o);
                        if (NodeState* kn = nodeOf(Value::ofObj(o))) {
                            kn->ridId = k.second->id;
                            kn->ridPack = kSynthPackBase + (uint32_t)(k.first - &db.packs()[0]);
                            kn->assigned = true;
                            kn->name = k.second->name;
                            kn->type = k.second->kind();
                            kn->ownerPack = k.first;
                        }
                        nodeReparent(o, self_obj);
                    }
                }
            }
            return;
        }
        // The kids come back as GameRefs (a ResourceRef subclass), as the
        // engine's handle objects do: GameLogic.MWM_Items_Scan calls
        // isScripted() - a GameRef method - on every element of
        // CHASSIS_ROOT.getChildNodes(), and on a bare ResourceRef the call
        // resolved to nothing, so the vehicle catalog came up empty.
        Class* rc = v.find("java.util.resource.GameRef");
        if (!rc) rc = v.find("java.util.resource.ResourceRef");
        if (!rc) return;
        for (const auto& kid : db.childrenOf(*found, self->id)) {
            Obj* o = v.alloc(rc);
            v.runFieldInit(rc, o);
            if (NodeState* kn = nodeOf(Value::ofObj(o))) {
                kn->ridId = kid.entry->id;
                // The pack half names the kid's OWN pack, so its id() comes
                // back through `new GameRef(id)` to the same entry. Copying
                // the parent literal's half (a script CONS index) made the
                // catalog's InventoryItem_Part(inv, parts.id()) rebuild some
                // other pack's entry 0x2da - every item $0 and no picture.
                kn->ridPack = kSynthPackBase + (uint32_t)(kid.pack - &db.packs()[0]);
                kn->assigned = true;
                kn->name = kid.entry->name;
                kn->type = kid.entry->kind();
                kn->ownerPack = kid.pack;
            }
            nodeReparent(o, self_obj);
        }
    };
    vm.registerNative("java.util.resource.ResourceRef.getFirstChild()Ljava.util.resource.ResourceRef;",
        [resourceKids](VM& v, Value self, std::vector<Value>&) {
            NodeState* r = nodeOf(self);
            if (!r || self.t != VT::Obj) return Value::nil();
            resourceKids(v, self.o, r);
            return r->children.empty() ? Value::nil() : Value::ofObj(r->children[0]);
        });
    // getNextChild is NEXT SIBLING, not a cursor on the parent. The corpus
    // settles it - countChildNodes walks
    //     ResourceRef r = getFirstChild();      // on this
    //     while (r != null) { n++; r = r.getNextChild(); }   // on the CHILD
    // and so does getChildNodes. Advancing a cursor on the receiver instead
    // made the second call ask the first child for ITS children, which it has
    // none of, so every walk in the corpus stopped after one node:
    // GameLogic.initVehicleTypes saw one car type where cars.rpk has nine.
    vm.registerNative("java.util.resource.ResourceRef.getNextChild()Ljava.util.resource.ResourceRef;",
        [](VM&, Value self, std::vector<Value>&) {
            NodeState* r = nodeOf(self);
            if (!r || !r->parent || self.t != VT::Obj) return Value::nil();
            NodeState* p = nodeOf(Value::ofObj(r->parent));
            if (!p) return Value::nil();
            for (size_t i = 0; i < p->children.size(); i++)
                if (p->children[i] == self.o)
                    return (i + 1 < p->children.size())
                             ? Value::ofObj(p->children[i + 1]) : Value::nil();
            return Value::nil();
        });

    // ---- java.util.resource.PhysicsRef ----------------------------------
    vm.registerNative("java.util.resource.PhysicsRef.getPos()Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>&) {
            NodeState* p = ensure<NodeState>(v, self);
            return Value::ofObj(makeVec3(v, p?p->pos[0]:0, p?p->pos[1]:0, p?p->pos[2]:0));
        });
    vm.registerNative("java.util.resource.PhysicsRef.getOri()Ljava.lang.Ypr;",
        [](VM& v, Value self, std::vector<Value>&) {
            NodeState* p = ensure<NodeState>(v, self);
            return Value::ofObj(makeYpr(v, p?p->ypr[0]:0, p?p->ypr[1]:0, p?p->ypr[2]:0));
        });
    vm.registerNative("java.util.resource.PhysicsRef.setMatrix(Ljava.lang.Vector3;Ljava.lang.Ypr;)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            NodeState* p = ensure<NodeState>(v, self);
            if (!p) return Value::nil();
            if (a.size() >= 1 && a[0].t == VT::Obj) {
                p->pos[0] = fieldF(a[0].o,"x"); p->pos[1] = fieldF(a[0].o,"y");
                p->pos[2] = fieldF(a[0].o,"z");
                // A hit box follows the matrix it is given: createBox sizes
                // it and setMatrix puts it where the gadget is.
                for (int k = 0; k < 3; k++) p->volPos[k] = p->pos[k];
            }
            if (a.size() >= 2 && a[1].t == VT::Obj) {
                p->ypr[0] = fieldF(a[1].o,"y"); p->ypr[1] = fieldF(a[1].o,"p");
                p->ypr[2] = fieldF(a[1].o,"r");
            }
            return Value::nil();
        });
}

} // namespace slrr

namespace slrr {
void setPartCarRef(VM& v, Value part, Obj* car) {
    PartState* p = ensure<PartState>(v, part);
    if (p) p->carRef = car;
}
void setDefaultCarRef(Obj* car) { gDefaultCarRef = car; }
}  // namespace slrr
