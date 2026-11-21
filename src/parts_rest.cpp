#include <cstdlib>
#include <functional>
// The last natives shipped script actually references: the rest of Part,
// WheelRef, and the odd single call on GameRef / Navigator / GameType /
// ParticleSystem.
#include "vm.h"
#include "node.h"
#include "rpk.h"
#include <map>
#include <cstdio>
#include <string>
#include <vector>

namespace slrr {

static void setVecFields(Obj* o, const float* p) {
    if (!o || !o->cls) return;
    static const char* n[3] = {"x", "y", "z"};
    for (int i = 0; i < 3; i++) {
        auto it = o->cls->fieldSlot.find(n[i]);
        if (it != o->cls->fieldSlot.end() && (size_t)it->second < o->fields.size())
            o->fields[it->second] = Value::ofFlt(p[i]);
    }
}
static bool readVec(Value v, float* out) {
    if (v.t != VT::Obj || !v.o || !v.o->cls) return false;
    static const char* n[3] = {"x", "y", "z"};
    for (int i = 0; i < 3; i++) {
        auto it = v.o->cls->fieldSlot.find(n[i]);
        if (it == v.o->cls->fieldSlot.end()) return false;
        if ((size_t)it->second >= v.o->fields.size()) return false;
        out[i] = v.o->fields[it->second].asF();
    }
    return true;
}

// ------------------------------------------------------------- WheelRef
//
// These write into the WheelState the rest of the wheel natives already share,
// so a value set here is the one the tyre model and the chassis read.

static void installWheelRest(VM& vm) {
    const std::string W = "java.game.parts.WheelRef.";

    vm.registerNative(W + "setPos(Ljava.lang.Vector3;)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = wheelStateOf(self);
            if (w && !a.empty()) readVec(a[0], w->hubPoint);
            return Value::nil();
        });
    vm.registerNative(W + "getPos()Ljava.lang.Vector3;",
        [](VM& v, Value self, std::vector<Value>&) {
            WheelState* w = wheelStateOf(self);
            Class* c = v.find("java.lang.Vector3");
            if (!c) return Value::nil();
            Obj* o = v.alloc(c);
            const float zero[3] = {0, 0, 0};
            setVecFields(o, w ? w->hubPoint : zero);
            return Value::ofObj(o);
        });
    vm.registerNative(W + "setDrive(F)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = wheelStateOf(self);
            if (w && !a.empty()) w->drive = a[0].asF();
            return Value::nil();
        });
    vm.registerNative(W + "setHBrake(F)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = wheelStateOf(self);
            if (w && !a.empty()) w->hbrake = a[0].asF();
            return Value::nil();
        });
    // The single-argument form; the two-argument setDamping(FF) is already
    // implemented in wheel.cpp and writes the bound/rebound pair. This one
    // sets both to the same value, which is what a single damping figure
    // means.
    vm.registerNative(W + "setDamping(F)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = wheelStateOf(self);
            if (w && !a.empty()) { w->dampBound = a[0].asF(); w->dampRebound = a[0].asF(); }
            return Value::nil();
        });
}

// ----------------------------------------------------------------- Part
//
// Slot bookkeeping. A part has numbered slots, each able to hold a child part
// and carry a damage string.

// Named apart from natives_core.cpp's PartState on purpose. Both were called
// slrr::PartState, in different translation units, with different members -
// an ODR violation. The linker keeps one destructor and runs it over the
// other's memory, so the first time a part object was handed to a scene
// native the free() landed on a garbage pointer. Anonymous namespace as well,
// so a third one cannot collide.
namespace {
struct PartSlotState : NativePayload {
    std::vector<int> slotId;
    std::vector<std::string> slotDamage;
    int meshId = 0, carId = 0;
    int flapState = 0;
    void grow(size_t n) {
        if (slotId.size() <= n) slotId.resize(n + 1, 0);
        if (slotDamage.size() <= n) slotDamage.resize(n + 1);
    }
};
PartSlotState* part(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    PartSlotState* p = self.o->get<PartSlotState>();
    if (!p) { auto np = std::make_shared<PartSlotState>(); p = np.get(); self.o->attach(np); }
    return p;
}
}  // namespace

static void installPartRest(VM& vm) {
    const std::string P = "java.game.parts.Part.";

    vm.registerNative(P + "getSlotID(I)I",
        [](VM&, Value self, std::vector<Value>& a) {
            PartSlotState* p = part(self);
            if (!p || a.empty()) return Value::ofInt(0);
            const int i = a[0].asI();
            if (i < 0 || (size_t)i >= p->slotId.size()) return Value::ofInt(0);
            return Value::ofInt(p->slotId[(size_t)i]);
        });
    vm.registerNative(P + "setSlotDamage(ILjava.lang.String;)V",
        [](VM&, Value self, std::vector<Value>& a) {
            PartSlotState* p = part(self);
            if (p && a.size() >= 2 && a[0].asI() >= 0) {
                const size_t i = (size_t)a[0].asI();
                p->grow(i);
                p->slotDamage[i] = a[1].s ? *a[1].s : std::string();
            }
            return Value::nil();
        });
    vm.registerNative(P + "getSlotDamage(I)Ljava.lang.String;",
        [](VM& v, Value self, std::vector<Value>& a) {
            PartSlotState* p = part(self);
            if (!p || a.empty()) return Value::ofStr(v.intern(""));
            const int i = a[0].asI();
            if (i < 0 || (size_t)i >= p->slotDamage.size())
                return Value::ofStr(v.intern(""));
            return Value::ofStr(v.intern(p->slotDamage[(size_t)i]));
        });
    vm.registerNative(P + "getMesh()I", [](VM&, Value self, std::vector<Value>&) {
        PartSlotState* p = part(self); return Value::ofInt(p ? p->meshId : 0); });
    vm.registerNative(P + "getCar()I", [](VM&, Value self, std::vector<Value>&) {
        PartSlotState* p = part(self); return Value::ofInt(p ? p->carId : 0); });
    // A flap (bonnet, boot, door) toggles between closed and open and reports
    // the state it ends in.
    vm.registerNative(P + "flap(I)I", [](VM&, Value self, std::vector<Value>& a) {
        PartSlotState* p = part(self);
        if (!p) return Value::ofInt(0);
        if (!a.empty()) p->flapState = a[0].asI() != 0 ? 1 : 0;
        return Value::ofInt(p->flapState); });

    // install_OK answers "may this part go in that slot", returning an int
    // array. Whether a given part fits depends on the compatibility data this
    // host does not model, so it returns an EMPTY array rather than either a
    // yes that could install nonsense or a no that would block everything.
    // A caller that reads a result finds none; one that checks the length
    // takes its "unknown" path.
    vm.registerNative(
        P + "install_OK(Ljava.util.resource.GameRef;ILjava.util.resource.GameRef;ILjava.lang.Vector3;)[I",
        [](VM& v, Value self, std::vector<Value>& a) { return partInstallOK(v, self, a); });
}

// --------------------------------------------------- the single stragglers

static void installStragglers(VM& vm) {
    // GameRef.create builds a game object and hands back the GameType that
    // drives it. With no object model behind it the honest answer is null;
    // the create_native form, which returns nothing and is the one the shipped
    // parts actually use, is implemented in scene.cpp.
    // create(parent, resource, type, name): the engine's RESOURCE-TO-SCRIPT
    // binding, and the one call that turns a pack entry into a live object.
    // A kind-8 entry's record is a single line naming its implementation:
    //
    //     Baiern_VT  ->  script cars\racers\Baiern_data\scripts\Baiern_VT.class
    //
    // and 1546 entries across the install carry one, naming 1497 distinct
    // classes - every car, every engine, every suspension part. The engine
    // instantiates that class and hands it back, which is what
    //
    //     vehicleTypes[i] = (VehicleType) g.create(null, kids[i], null,
    //                                              "VehicleType");
    //     vehicleTypes[i].init();
    //
    // in GameLogic.initVehicleTypes relies on, and what java.game.Catalog
    // uses to enumerate the parts shop. Returning null left vehicleTypes
    // full of nulls, so getVehicleType(mask) answered null for every mask
    // and the demo's two bots were built with cars that had no model.
    //
    // The class is matched on the record's BASENAME, because the record's
    // path (cars\racers\Baiern_data\scripts\) is where the file sits on
    // disk and bears no relation to the class's package (java.game.cars).
    vm.registerNative("java.util.resource.GameRef.create"
                      "(Ljava.util.resource.GameRef;Ljava.util.resource.GameRef;"
                      "Ljava.lang.String;Ljava.lang.String;)Ljava.lang.GameType;",
        [](VM& v, Value self, std::vector<Value>& a) -> Value {
            // create() is called ON a handle and configures THAT handle as
            // well as returning the instance it built - the same work
            // create_native does, which is the void form of this call. Two
            // callers depend on the self half:
            //     Vehicle(parent, rid, ...)   { chassis = create(parent, ...); }
            //     GameRef(parent, rid, desc, name) { create(parent, new GameRef(rid),
            //                                                desc, name); }
            // the first so the Vehicle handle counts as a live object (and so
            // car.id() names it), the second so a Trigger's handle gets the
            // volume out of its descriptor.
            if (NodeState* sn = nodeOf(self)) {
                sn->instantiated = true;
                if (a.size() >= 4 && a[3].t == VT::Str && a[3].s
                    && !a[3].s->empty())
                    sn->name = *a[3].s;
                if (a.size() >= 3 && a[2].t == VT::Str && a[2].s)
                    nodeParseVolume(*sn, *a[2].s);
                if (self.t == VT::Obj && !a.empty() && a[0].t == VT::Obj
                    && a[0].o)
                    nodeReparent(self.o, a[0].o);
            }
            if (a.size() < 2) return Value::nil();
            // The entry behind the resource handle.
            const RpkPack* pk = nullptr;
            const RpkEntry* en = nullptr;
            ResourceDB& db = resourceDB();
            if (const NodeState* rn = nodeOf(a[1])) {
                if (rn->ownerPack) {
                    pk = static_cast<const RpkPack*>(rn->ownerPack);
                    en = pk->byId(rn->ridId);
                } else if (rn->ridId) {
                    // No recorded pack: accept only an unambiguous id.
                    for (const RpkPack& p : db.packs())
                        if (const RpkEntry* e = p.byId(rn->ridId)) {
                            if (en) { en = nullptr; pk = nullptr; break; }
                            en = e; pk = &p;
                        }
                }
            }
            if (getenv("SLRR_CREATE_TRACE"))
                std::printf("[create4] entry %s id %04x script=\"%s\"\n",
                            en ? en->name.c_str() : "(none)", en ? en->id : 0,
                            en ? en->value("script").c_str() : "");
            if (!en) return Value::nil();
            // "script <path>\<Name>.class"
            std::string sc = en->value("script");
            if (sc.empty()) return Value::nil();
            size_t cut = sc.find_last_of("\\/");
            std::string base = (cut == std::string::npos) ? sc : sc.substr(cut + 1);
            if (base.size() > 6 && base.compare(base.size() - 6, 6, ".class") == 0)
                base.resize(base.size() - 6);
            if (base.empty()) return Value::nil();
            // Loaded classes are keyed by their full dotted name; the record
            // gives only the last component, so index it once.
            static std::map<std::string, Class*> byBase;
            static bool built = false;
            if (!built) {
                built = true;
                for (const std::string& cn : v.classNames()) {
                    const size_t dot = cn.rfind('.');
                    const std::string lastPart =
                        (dot == std::string::npos) ? cn : cn.substr(dot + 1);
                    if (!byBase.count(lastPart)) byBase[lastPart] = v.find(cn);
                }
            }
            // Some entries name the class outright ("script
            // java.game.parts.accessories.stock_Battery_black"): no path,
            // no .class. Taking its last component as a base name never
            // matched, so the stock battery was never created and every
            // car failed isDriveable ("the car is missing a battery").
            Class* c = nullptr;
            if (sc.find_first_of("\\/") == std::string::npos && sc.find('.') != std::string::npos)
                c = v.find(sc);
            if (!c) {
                auto it = byBase.find(base);
                if (it == byBase.end() || !it->second) return Value::nil();
                c = it->second;
            }
            v.runStaticInit(c);
            Obj* o = v.alloc(c);
            v.runFieldInit(c, o);
            // The constructors these classes carry take one int - the engine
            // handle - and ignore it beyond passing nothing to super().
            std::vector<Value> ctorArgs{ Value::ofInt((int)en->id) };
            if (Method* m = v.resolve(c, "<init>", "(I)"))
                v.invoke(m, Value::ofObj(o), ctorArgs);
            else {
                std::vector<Value> none;
                if (Method* m0 = v.resolveByArgs(c, "<init>", none))
                    v.invoke(m0, Value::ofObj(o), none);
            }
            if (getenv("SLRR_CREATE_TRACE")) {
                auto fs = c->fieldSlot.find("MapName");
                if (c->name.find("Track") != std::string::npos)
                    std::printf("[create4]   class %s, %zu field slots, MapName %s\n", c->name.c_str(), c->fieldSlot.size(),
                                fs == c->fieldSlot.end() ? "absent" : "present");
                if (fs != c->fieldSlot.end())
                    std::printf("[create4]   %s MapName slot %d t%d \"%s\" (fields %zu)\n", c->name.c_str(), (int)fs->second,
                                (int)o->fields[fs->second].t,
                                o->fields[fs->second].t == VT::Str && o->fields[fs->second].s ? o->fields[fs->second].s->c_str() : "",
                                c->mod.fields.size());
            }
            // The handle is stamped AFTER the constructor, not before: the
            // ctor chain ends in GameType.<init>() -> createNativeInstance(),
            // and attaching a payload there replaces whatever this handle
            // already carried, so an entry recorded first was wiped and the
            // chassis came back with rid 0.
            if (NodeState* n = nodeOf(Value::ofObj(o))) {
                n->ridId = en->id;
                n->ridPack = 0;
                n->ownerPack = pk;
                n->assigned = true;
                // A live object now: its id() is its handle, which is what
                // Part.addPart feeds back through `new GameRef(this.id())`.
                n->instantiated = true;
                n->type = en->kind();
                n->name = en->name;
                // "native <kind> <path>" - for a car entry, its .cfg.
                const std::string nat = en->value("native");
                if (!nat.empty()) {
                    const size_t sp = nat.find_first_of(" \t");
                    if (sp != std::string::npos) {
                        n->nativeKind = nat.substr(0, sp);
                        size_t v = sp;
                        while (v < nat.size() && (nat[v] == ' ' || nat[v] == '\t')) v++;
                        n->nativeFile = nat.substr(v);
                    } else {
                        n->nativeKind = nat;
                    }
                }
            }
            if (!a.empty() && a[0].t == VT::Obj && a[0].o)
                nodeReparent(o, a[0].o);
            if (self.t == VT::Obj && self.o && self.o != o)
                if (NodeState* sn = nodeOf(self)) sn->alias = o;
            return Value::ofObj(o);
        });

    // createNativeInstance(parent, rid, type, name): the rid-taking form of
    // create_native, and the one java.util.resource.Dummy uses -
    //     Dummy(GameRef parent) {
    //         createNativeInstance(parent, GameRef.RID_DUMMY, null, "dummy");
    //     }
    // which java.render.Group extends. It was a no-op, so a Group was a live
    // object that sat outside the scene graph: every node the UI toolkit
    // parented to its group became unreachable from the world-tree root and
    // nothing drew. That stayed hidden only while Vector.addElement was
    // broken, because Osd.beginGroup returns `groups.size() - 1` and a
    // size that never grew returned -1, so there was no group to parent to.
    vm.registerNative("java.lang.GameType.createNativeInstance"
                      "(Ljava.util.resource.GameRef;ILjava.lang.String;Ljava.lang.String;)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            NodeState* n = nodeOf(self);
            if (n) {
                if (a.size() >= 2) {
                    if (a[1].t == VT::Rid) {
                        n->ridPack = a[1].ridPack; n->ridId = a[1].ridId;
                        n->assigned = true;
                    } else if (a[1].asI()) {
                        n->setId((uint32_t)a[1].asI());
                    }
                }
                if (a.size() >= 4 && a[3].t == VT::Str && a[3].s)
                    n->name = *a[3].s;
                if (a.size() >= 3 && a[2].t == VT::Str && a[2].s)
                    nodeParseVolume(*n, *a[2].s);
                n->instantiated = true;
            }
            if (self.t == VT::Obj) {
                Obj* parent = (!a.empty() && a[0].t == VT::Obj) ? a[0].o : nullptr;
                nodeReparent(self.o, parent ? parent : nodeWTRoot(v));
            }
            return Value::nil();
        });

    vm.registerNative("java.game.Navigator.updateNavigator"
                      "(Ljava.util.resource.GameRef;I)V",
        // The engine's half of the GPS. The sheet is the world at 1:100 and
        // Track.animate moves the camera over it; nothing is needed here yet.
        [](VM&, Value self, std::vector<Value>& a) {
            if (self.t != VT::Obj || !self.o || !self.o->cls || a.empty()) return Value::nil();
            auto field = [&](const char* nm) -> Value {
                auto it = self.o->cls->fieldSlot.find(nm);
                if (it == self.o->cls->fieldSlot.end() || (size_t)it->second >= self.o->fields.size())
                    return Value::nil();
                return self.o->fields[it->second];
            };
            const Value cam = field("cam");
            NodeState* cn = (cam.t == VT::Obj && cam.o) ? cam.o->get<NodeState>() : nullptr;
            if (getenv("SLRR_NAV_TRACE"))
                std::printf("[nav] cam %p real %p target %p mode %d\n", (void*)cam.o, (void*)(cam.o ? nodeReal(cam.o) : nullptr),
                            (void*)(a[0].t == VT::Obj ? a[0].o : nullptr), a.size() > 1 ? a[1].asI() : -1);
            NodeState* tn = (a[0].t == VT::Obj && a[0].o && nodeReal(a[0].o)) ? nodeReal(a[0].o)->get<NodeState>() : nullptr;
            if (getenv("SLRR_NAV_TRACE"))
                std::printf("[nav]   cn %p tn %p cls %s pos %.1f %.1f %.1f\n", (void*)cn, (void*)tn,
                            a[0].o && a[0].o->cls ? a[0].o->cls->name.c_str() : "?", tn ? tn->pos[0] : 0.f, tn ? tn->pos[1] : 0.f, tn ? tn->pos[2] : 0.f);
            if (!cn || !tn) return Value::nil();
            // Track.animate places the camera itself (per Config.gpsMode);
            // what is left here is the engine keeping its markers current.
            (void)cn; (void)tn;
            return Value::nil();
        });

    // ParticleSystem.init is in render.cpp with the rest of the class.

    // File.write(ResourceRef): a resource id is a u32 in the same container
    // the other write overloads produce - see readResID, which reads one back
    // and remaps it through the file's fixup table.
    vm.registerNative("java.io.File.write(Ljava.util.resource.ResourceRef;)I",
        [](VM&, Value self, std::vector<Value>& a) {
            FILE* fp = coreFileHandle(self);
            if (!fp) return Value::ofInt(0);
            uint32_t id = 0;
            if (!a.empty()) {
                if (a[0].t == VT::Rid) id = (a[0].ridPack << 16) | (a[0].ridId & 0xFFFF);
                else if (a[0].t == VT::Obj && a[0].o) id = 0;   // unassigned handle
            }
            const size_t n = std::fwrite(&id, 1, 4, fp);
            return Value::ofInt(static_cast<int32_t>(n));
        });
}

// "install <a> <carID> <b> <targetPartID> <c>" - Part.addPart's way of
// fitting a part it has just created:
//     Part part = xa.create(new GameRef(rootID), new GameRef(id), "", name);
//     xa.command("install 0 " + carID + " 0 " + this.id() + " 0");
//     int succeeded = (xa.getParentID() != rootID);
// The engine moves the part under its new host and calls the host's
// addpart(ref), which puts it in `attachedParts` - the list currentPrice,
// getCondition and every part-tree walk in Part.java recurse through. Not
// modelling it left every script-built car a bare chassis: the dealer
// priced each one at $0.
// The script class a RESOURCE handle's entry names (`script ...\Name.class`),
// or null. GameRef.isScripted answers from this for handles that are not live
// objects: the catalog walks the parts tree asking each entry
// isScripted("java.game.parts.Part"), and GameLogic.MWM_Items_Scan asks every
// chassis entry isScripted() to fill the vehicle catalog.
Class* scriptClassOfEntry(VM& v, Value handle) {
    const NodeState* rn = nodeOf(handle);
    if (!rn) return nullptr;
    const RpkPack* pk = nullptr;
    const RpkEntry* en = nullptr;
    ResourceDB& db = resourceDB();
    if (rn->ownerPack) {
        pk = static_cast<const RpkPack*>(rn->ownerPack);
        // The recorded pack is authoritative; the rid's high half is a
        // script CONS index, not this pack's dependency slot.
        en = pk->byId(rn->ridId);
    } else if (rn->ridId) {
        for (const RpkPack& p : db.packs())
            if (const RpkEntry* e = p.byId(rn->ridId)) {
                if (en) { en = nullptr; break; }
                en = e;
            }
    }
    if (!en) return nullptr;
    return scriptClassOfRpkEntry(v, *en);
}

// The script class an entry's `script` line names.
Class* scriptClassOfRpkEntry(VM& v, const RpkEntry& entry) {
    const RpkEntry* en = &entry;
    std::string sc = en->value("script");
    if (sc.empty()) return nullptr;
    const size_t cut = sc.find_last_of("\\/");
    std::string base = (cut == std::string::npos) ? sc : sc.substr(cut + 1);
    if (base.size() > 6 && base.compare(base.size() - 6, 6, ".class") == 0) base.resize(base.size() - 6);
    static std::map<std::string, Class*> byBase;
    if (byBase.empty())
        for (const std::string& cn : v.classNames()) {
            const size_t dot = cn.rfind('.');
            const std::string last = dot == std::string::npos ? cn : cn.substr(dot + 1);
            if (!byBase.count(last)) byBase[last] = v.find(cn);
        }
    if (sc.find_first_of("\\/") == std::string::npos && sc.find('.') != std::string::npos)
        if (Class* c = v.find(sc)) return c;
    auto it = byBase.find(base);
    return it == byBase.end() ? nullptr : it->second;
}

void hostInstallCommand(VM& vm, Obj* self, const std::string& text) {
    unsigned a0 = 0, carId = 0, b0 = 0, target = 0;
    if (std::sscanf(text.c_str(), "install %u %u %u %u", &a0, &carId, &b0, &target) != 4)
        return;
    self = nodeReal(self);
    NodeState* sn = self ? self->get<NodeState>() : nullptr;
    if (!sn) return;
    Obj* part = sn->alias ? sn->alias : self;
    Obj* host = nullptr;
    std::function<void(Obj*, int)> find = [&](Obj* o, int d) {
        NodeState* n = o ? o->get<NodeState>() : nullptr;
        if (!n || host || d > 64) return;
        if (n->handle == target && o != part && o != self) { host = o; return; }
        for (Obj* c : n->children) find(c, d + 1);
    };
    find(nodeWTRoot(vm), 0);
    if (!host) host = nodeByHandle(vm, target);
    if (getenv("SLRR_INSTALL_TRACE"))
        std::printf("[install] %s -> host %s (%u)\n",
                    part && part->cls ? part->cls->name.c_str() : "?",
                    host && host->cls ? host->cls->name.c_str() : "(none)", target);
    if (!host || !host->cls) return;
    if (Obj* m = installMountHost(vm, part, host)) {
        Obj* mr = nodeReal(m);
        if (mr && mr->cls) host = mr; else if (m->cls) host = m;
    }
    if (getenv("SLRR_INSTALL_TRACE"))
        std::printf("[install]   mounted on %s\n", host->cls ? host->cls->name.c_str() : "?");
    nodeReparent(part, host);
    if (self != part) nodeReparent(self, host);
    auto it = host->cls->fieldSlot.find("attachedParts");
    if (it == host->cls->fieldSlot.end() || (size_t)it->second >= host->fields.size()) return;
    const Value vec = host->fields[it->second];
    if (vec.t != VT::Obj || !vec.o || !vec.o->cls) return;
    std::vector<Value> args{ Value::ofObj(part) };
    if (Method* m = vm.resolve(vec.o->cls, "addElement", "(Ljava.lang.Object;)V"))
        vm.invoke(m, vec, args);
}

void installPartRestNatives(VM& vm) {
    installWheelRest(vm);
    installPartRest(vm);
    installStragglers(vm);
}

} // namespace slrr
