// The resource / scene-graph layer: ResourceRef and the handles that extend it.
//
//   ResourceRef  <- GameRef, RenderRef, SfxRef, PhysicsRef
//   RenderRef    <- ParticleSystem
//
// Because it is one inheritance chain, a single payload models all of them: a
// node with a resource id, a parent, children, a transform, flags and a load
// state. That is what most of these natives actually manipulate - parenting,
// moving and lifecycle - rather than anything that draws.
//
// What genuinely needs data this host does not have (bone lookups, the
// per-GII_ info queries) returns the engine's no-result instead of a number
// that would look plausible and be wrong.
#include "vm.h"
#include "skeleton.h"
#include "node.h"
#include "ground.h"
#include "rpk.h"
#include <map>
#include "scx.h"
#include "car.h"
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>
#include <unordered_map>
#include <set>
#include <functional>

namespace slrr {

SunFlare& sceneSunFlareRef() { static SunFlare f; return f; }


static bool readVec3(Value v, float* out) {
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

static bool readYpr(Value v, float* out) {
    if (v.t != VT::Obj || !v.o || !v.o->cls) return false;
    static const char* n[3] = {"y", "p", "r"};
    for (int i = 0; i < 3; i++) {
        auto it = v.o->cls->fieldSlot.find(n[i]);
        if (it == v.o->cls->fieldSlot.end()) return false;
        if ((size_t)it->second >= v.o->fields.size()) return false;
        out[i] = v.o->fields[it->second].asF();
    }
    return true;
}

static void setFieldF(Obj* o, const char* n, float f) {
    if (!o || !o->cls) return;
    auto it = o->cls->fieldSlot.find(n);
    if (it != o->cls->fieldSlot.end() && (size_t)it->second < o->fields.size())
        o->fields[it->second] = Value::ofFlt(f);
}

static Obj* makeVec(VM& vm, const float* p) {
    Class* c = vm.find("java.lang.Vector3");
    if (!c) return nullptr;
    Obj* o = vm.alloc(c);
    setFieldF(o, "x", p[0]); setFieldF(o, "y", p[1]); setFieldF(o, "z", p[2]);
    return o;
}

// The world tree root. One per run, created on demand - getWTRoot must hand
// back the SAME object every time or scripts that compare against it, or walk
// up to it, never terminate.
bool nodeParseVolume(NodeState& n, const std::string& desc) {
    std::vector<std::string> f;
    std::string cur;
    for (char ch : desc) {
        if (ch == ',') { f.push_back(cur); cur.clear(); }
        else cur.push_back(ch);
    }
    f.push_back(cur);
    // Every descriptor opens with the instance pose: x,y,z,yaw,pitch,roll.
    // The garage's camera is built from exactly that -
    //     cameraPos.x + ", 1.7, " + cameraPos.z + "," + cameraOri + ", 0x13, ..."
    if (f.size() >= 6) {
        bool numeric = true;
        float v6[6];
        for (int k = 0; k < 6 && numeric; k++) {
            char* e = nullptr;
            const char* c0 = f[(size_t)k].c_str();
            v6[k] = std::strtof(c0, &e);
            while (e && (*e == ' ' || *e == '\t')) e++;
            if (e == c0 || (e && *e)) numeric = false;
        }
        if (numeric) {
            for (int k = 0; k < 3; k++) { n.pos[k] = v6[k]; n.ypr[k] = v6[3 + k]; }
        }
    }
    // x,y,z then three orientation fields, then the shape name.
    if (f.size() < 8) return false;
    if (f[6] != "sphere" && f[6] != "box") return false;
    for (int k = 0; k < 3; k++) n.volPos[k] = (float)atof(f[(size_t)k].c_str());
    if (f[6] == "sphere") {
        n.vol = NodeState::Vol::Sphere;
        n.volSize[0] = (float)atof(f[7].c_str());
        return true;
    }
    if (f.size() < 10) return false;
    n.vol = NodeState::Vol::Box;
    for (int k = 0; k < 3; k++)
        n.volSize[k] = (float)atof(f[(size_t)(7 + k)].c_str());
    return true;
}

Obj* nodeReal(Obj* o) {
    for (int guard = 0; o && guard < 8; guard++) {
        NodeState* n = o->get<NodeState>();
        if (!n || !n->proxy || n->proxy == o) break;
        o = n->proxy;
    }
    return o;
}

// Every node payload ever created, by handle. Objects are never freed (the
// VM's heap only grows), so raw pointers stay valid. The scene tree alone is
// not enough: a GroundRef map is a root of its own, outside the world tree,
// and the dealer's cars hang under it.
static std::unordered_map<uint32_t, Obj*>& handleIndex() {
    static std::unordered_map<uint32_t, Obj*> m;
    return m;
}

// Make a node findable by its handle even off the world tree (the garage's
// car hangs under its GroundRef map): cursor events hand scripts the handle.
void nodeIndexHandle(Obj* o) {
    NodeState* n = o ? o->get<NodeState>() : nullptr;
    if (n) handleIndex()[n->handle] = o;
}

Obj* nodeByHandle(VM& vm, uint32_t h) {
    if (h <= NodeState::kHandleBase) return nullptr;
    auto hi = handleIndex().find(h);
    if (hi != handleIndex().end()) return hi->second;
    Obj* hit = nullptr;
    std::vector<std::pair<Obj*, int>> st{{nodeWTRoot(vm), 0}};
    while (!st.empty() && !hit) {
        auto [o, d] = st.back(); st.pop_back();
        NodeState* n = o ? o->get<NodeState>() : nullptr;
        if (!n || d > 64) continue;
        if (n->handle == h && !n->proxy) { hit = o; break; }
        for (Obj* c : n->children) st.push_back({c, d + 1});
    }
    return hit;
}

NodeState* nodeOf(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    NodeState* raw = self.o->get<NodeState>();
    if (raw && raw->proxy && raw->proxy != self.o)
        return nodeReal(self.o)->ensure<NodeState>();
    if (!raw) {
        raw = self.o->ensure<NodeState>();
        handleIndex()[raw->handle] = self.o;
        return raw;
    }
    // One payload PER TYPE: a node state no longer evicts the part state or
    // the game-type state on the same handle, which is what used to cost a
    // chassis its resource entry the moment any part native touched it.
    return self.o->ensure<NodeState>();
}

static Obj* g_wtroot = nullptr;
static Obj* wtRoot(VM& vm) {
    if (!g_wtroot) {
        Class* c = vm.find("java.util.resource.ResourceRef");
        if (!c) return nullptr;
        g_wtroot = vm.alloc(c);
        NodeState* n = nodeOf(Value::ofObj(g_wtroot));
        if (n) { n->name = "WORLDTREEROOT"; n->assigned = true; n->loaded = true; }
    }
    return g_wtroot;
}

Obj* nodeWTRoot(VM& vm) { return wtRoot(vm); }

static void reparent(Obj* child, Obj* parent) {
    child = nodeReal(child);
    parent = nodeReal(parent);
    if (!child || child == parent) return;
    NodeState* c = nodeOf(Value::ofObj(child));
    if (!c) return;
    if (getenv("SLRR_PARENT_TRACE")) {
        NodeState* pp = parent ? nodeOf(Value::ofObj(parent)) : nullptr;
        std::printf("[parent] %-22s(%s) -> %s(%s) rid %04x:%04x gp=%s\n",
                    c->name.empty() ? "?" : c->name.c_str(),
                    child->cls ? child->cls->name.c_str() : "?",
                    !parent ? "(none)"
                            : (pp && !pp->name.empty() ? pp->name.c_str() : "?"),
                    parent && parent->cls ? parent->cls->name.c_str() : "-",
                    pp ? pp->ridPack : 0, pp ? pp->ridId : 0,
                    (pp && pp->parent) ? "yes" : "no");
    }
    if (c->parent) {
        NodeState* old = nodeOf(Value::ofObj(c->parent));
        if (old) old->children.erase(
            std::remove(old->children.begin(), old->children.end(), child),
            old->children.end());
    }
    c->parent = parent;
    if (parent) {
        NodeState* p = nodeOf(Value::ofObj(parent));
        if (p && std::find(p->children.begin(), p->children.end(), child)
                 == p->children.end())
            p->children.push_back(child);
    }
}

void nodeReparent(Obj* child, Obj* parent) { reparent(child, parent); }

// --------------------------------------------------------- ResourceRef

static void installResourceRef(VM& vm) {
    const std::string R = "java.util.resource.ResourceRef.";

    vm.registerNative(R + "newNative()V", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s); if (n) n->destroyed = false; return Value::nil(); });
    vm.registerNative(R + "deleteNative()V", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s); if (n) { n->destroyed = true; n->loaded = false; }
        return Value::nil(); });
    vm.registerNative(R + "load()V", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s); if (n) n->loaded = true; return Value::nil(); });
    vm.registerNative(R + "unload()V", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s); if (n) n->loaded = false; return Value::nil(); });
    vm.registerNative(R + "cache()V", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s); if (n) n->cached = true; return Value::nil(); });
    vm.registerNative(R + "precache()V", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s); if (n) n->cached = true; return Value::nil(); });
    vm.registerNative(R + "destroy()V", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s);
        if (n) { n->destroyed = true; n->loaded = false; }
        if (s.t == VT::Obj) reparent(s.o, nullptr);
        return Value::nil(); });

    // set / duplicate copy the referenced resource between handles. The
    // difference the engine draws between them is not decoded; both are
    // modelled as "this handle now refers to what that one refers to", which
    // is what the name and the single-argument shape imply.
    auto copyFrom = [](VM&, Value s, std::vector<Value>& a) {
        NodeState* d = nodeOf(s);
        if (!d || a.empty()) return Value::nil();
        NodeState* srcn = (a[0].t == VT::Obj && a[0].o)
            ? a[0].o->get<NodeState>() : nullptr;
        // set() from a LIVE object makes this a second handle onto it:
        // Vehicle(Part chassis) is `set(chassis_)`, and the Vehicle then has
        // to move, parent and report as that chassis does.
        if (srcn && srcn->instantiated && s.t == VT::Obj && s.o
            && nodeReal(a[0].o) != s.o) {
            s.o->ensure<NodeState>()->proxy = nodeReal(a[0].o);
            return Value::nil();
        }
        if (srcn) {
            d->ridPack = srcn->ridPack; d->ridId = srcn->ridId;
            d->name = srcn->name; d->assigned = srcn->assigned;
            if (srcn->ownerPack) d->ownerPack = srcn->ownerPack;
            d->loaded = srcn->loaded;
        } else if (a[0].t == VT::Rid) {
            d->ridPack = a[0].ridPack; d->ridId = a[0].ridId; d->assigned = true;
            if (a[0].s && !a[0].s->empty()) d->ownerPack = resourceDB().pack(*a[0].s);
        }
        return Value::nil();
    };
    vm.registerNative(R + "set(Ljava.util.resource.ResourceRef;)V", copyFrom);
    vm.registerNative(R + "duplicate(Ljava.util.resource.ResourceRef;)V", copyFrom);

    vm.registerNative(R + "getParent()Ljava.util.resource.ResourceRef;",
        [](VM&, Value s, std::vector<Value>&) {
            NodeState* n = nodeOf(s);
            return (n && n->parent) ? Value::ofObj(n->parent) : Value::nil();
        });
    vm.registerNative(R + "getWTRoot()Ljava.util.resource.ResourceRef;",
        [](VM& v, Value, std::vector<Value>&) {
            Obj* r = wtRoot(v);
            return r ? Value::ofObj(r) : Value::nil();
        });
    vm.registerNative(R + "scaleMesh(FFF)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n && a.size() >= 3)
                for (int i = 0; i < 3; i++) n->scale[i] = a[i].asF();
            return Value::nil();
        });
    // These build a resource from another plus a name. Recorded, since there
    // is no texture or sound backend to hand it to.
    auto make = [](VM&, Value s, std::vector<Value>& a) {
        NodeState* n = nodeOf(s);
        if (n && a.size() >= 2 && a[1].s) { n->name = *a[1].s; n->assigned = true; }
        return Value::nil();
    };
    vm.registerNative(R + "makeTexture(Ljava.util.resource.ResourceRef;Ljava.lang.String;)V", make);
    vm.registerNative(R + "makeSound(Ljava.util.resource.ResourceRef;Ljava.lang.String;)V", make);
}

// ------------------------------------------------------------- GameRef

static void installGameRef(VM& vm) {
    const std::string G = "java.util.resource.GameRef.";

    vm.registerNative(G + "setPos(Ljava.lang.Vector3;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n && !a.empty()) { readVec3(a[0], n->pos); n->syncAlias(); }
            return Value::nil();
        });
    vm.registerNative(G + "setMatrix(Ljava.lang.Vector3;Ljava.lang.Ypr;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n && a.size() >= 2) { readVec3(a[0], n->pos); readYpr(a[1], n->ypr); n->syncAlias(); }
            if (n && getenv("SLRR_NAV_TRACE") && n->ypr[1] < -1.5f)
                std::printf("[nav] setMatrix %p -> %.2f %.2f %.2f / %.2f %.2f %.2f\n", (void*)n, n->pos[0], n->pos[1], n->pos[2], n->ypr[0], n->ypr[1], n->ypr[2]);
            return Value::nil();
        });
    vm.registerNative(
        G + "setState(Ljava.lang.Vector3;Ljava.lang.Ypr;Ljava.lang.Vector3;Ljava.lang.Vector3;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n && a.size() >= 4) {
                readVec3(a[0], n->pos);  readYpr(a[1], n->ypr);
                readVec3(a[2], n->vel);  readVec3(a[3], n->angvel);
            }
            return Value::nil();
        });
    vm.registerNative(G + "setParent(Ljava.util.resource.ResourceRef;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            if (s.t == VT::Obj) {
                Obj* np = (!a.empty() && a[0].t == VT::Obj) ? a[0].o : nullptr;
                reparent(s.o, np);
                // A Vehicle and the chassis its create() built are one engine
                // object: Garage.lockCar's setParent(map) has to bring the
                // car that is drawn, not only the handle.
                Obj* me = nodeReal(s.o);
                NodeState* n = me ? me->get<NodeState>() : nullptr;
                if (n && n->alias) reparent(n->alias, np);
            }
            return Value::nil();
        });
    // setFlags: GameRef's flag block is EVENT_* for the event mask plus four
    // node flags - TC_ACTIVE 1, TC_PASSIVE 2, WORLDTREEROOT 16,
    // WORLDTREELEAF 64. WORLDTREEROOT says this node sits at the top of the
    // world tree, and java.render.Group is where it matters:
    //     Group(Osd osd) { super(osd, GameRef.WORLDTREEROOT); ... }
    // The Osd is passed only as the owner; the flag is what puts the group in
    // the world. Without honouring it the group hung off the Osd, which is
    // not itself in the tree, so every UI node the toolkit parented to a
    // group was unreachable from the root and nothing drew.
    vm.registerNative(G + "setFlags(I)V", [](VM& v, Value s, std::vector<Value>& a) {
        NodeState* n = nodeOf(s);
        if (n && !a.empty()) {
            n->flags |= a[0].asI();
            if ((a[0].asI() & 16) && s.t == VT::Obj) reparent(s.o, wtRoot(v));
        }
        return Value::nil(); });
    vm.registerNative(G + "clearFlags(I)V", [](VM&, Value s, std::vector<Value>& a) {
        NodeState* n = nodeOf(s); if (n && !a.empty()) n->flags &= ~a[0].asI();
        return Value::nil(); });
    vm.registerNative(G + "getFlags()I", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s); return Value::ofInt(n ? n->flags : 0); });
    vm.registerNative(G + "isEmpty()I", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s);
        return Value::ofInt((!n || !n->assigned || n->destroyed) ? 1 : 0); });
    vm.registerNative(G + "setActiveCollision()V",
        [](VM&, Value s, std::vector<Value>&) {
            NodeState* n = nodeOf(s); if (n) n->activeCollision = true;
            return Value::nil(); });

    // create / create_native instantiate a game object under a parent. The
    // handle is marked assigned and parented; what the engine builds behind it
    // is not modelled.
    vm.registerNative(
        G + "create_native(Ljava.util.resource.GameRef;Ljava.util.resource.GameRef;Ljava.lang.String;Ljava.lang.String;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n) {
                n->assigned = true;
                n->instantiated = true;
                if (a.size() >= 4 && a[3].s) n->name = *a[3].s;
                if (a.size() >= 3 && a[2].t == VT::Str && a[2].s)
                    nodeParseVolume(*n, *a[2].s);
            }
            if (s.t == VT::Obj && !a.empty() && a[0].t == VT::Obj)
                reparent(s.o, a[0].o);
            return Value::nil();
        });

    // getInfo answers a GII_* query. The GII_ space is wide (position,
    // velocity, damage, category, render instance...) and what each returns is
    // not decoded, so this reports "no information" rather than a number a
    // script would act on. A caller that branches on it therefore takes its
    // absent path instead of a wrong one.
    //
    // Three are answered, each from what the host does know:
    //   GII_CATEGORY (7)  GIR_CAT_PART for a part, GIR_CAT_VEHICLE for a car,
    //                     from the entry's `native` kind. The Garage drags and
    //                     right-click-looks only at these two.
    //   GII_SIZE (11)     the part's size, scaled to frame it in a slot. An inventory
    //                     slot puts its camera at (0, size, size)/100, so 0 put
    //                     the camera inside the part and the slot drew nothing.
    // Everything else stays "no information".
    auto info = [](VM& v, Value self, std::vector<Value>& a) {
        if (a.empty()) return Value::ofInt(0);
        const int q = a[0].asI();
        NodeState* n = nodeOf(self);
        if (getenv("SLRR_INFO_TRACE"))
            std::printf("[info] q %d on %s kind '%s'\n", q,
                        self.t == VT::Obj && self.o && self.o->cls ? self.o->cls->name.c_str() : "?",
                        n ? n->nativeKind.c_str() : "-");
        if (!n) return Value::ofInt(0);
        auto gtConst = [&](const char* nm, int dflt) {
            if (Class* c = v.find("java.lang.GameType")) {
                auto it = c->statics.find(nm);
                if (it != c->statics.end()) return it->second.asI();
            }
            return dflt;
        };
        // GII_TYPE (6): the resource type the object was made from.
        // InventoryItem_Part.copyToInventory files a bought part by it
        // (`inv.addItem(getPart().getInfo(GII_TYPE))`), and the catalog
        // takes the current car's pack from its high half.
        if (q == gtConst("GII_TYPE", 6) && n->ridId) return Value::ofInt((int32_t)resourceTypeId(n));
        if (q == 7) {
            if (n->nativeKind == "part") return Value::ofInt(gtConst("GIR_CAT_PART", 9));
            if (n->nativeKind == "car") return Value::ofInt(gtConst("GIR_CAT_VEHICLE", 5));
            return Value::ofInt(0);
        }
        if (q == 52) {
            // Asked of the Vehicle; the figure lives on its chassis node.
            if (n->nativeKind != "car" && self.t == VT::Obj && self.o && self.o->cls) {
                auto fs = self.o->cls->fieldSlot.find("chassis");
                if (fs != self.o->cls->fieldSlot.end()) {
                    NodeState* cn = nodeOf(self.o->fields[fs->second]);
                    if (cn) return Value::ofInt(cn->carDriveType);
                }
            }
            return Value::ofInt(n->nativeKind == "car" ? n->carDriveType : 0);
        }
        if (q == 11 && n->ownerPack && n->nativeKind == "part") {
            static std::map<std::pair<const void*, uint32_t>, int> sizes;
            const auto key = std::make_pair(n->ownerPack, n->ridId);
            auto it = sizes.find(key);
            if (it == sizes.end()) {
                int cm = 0;
                CarPiece pc;
                if (partPiece(resourceDB(), *static_cast<const RpkPack*>(n->ownerPack),
                              n->ridId, inputRoot(), pc)) {
                    ScxFile sf; std::string e;
                    if (loadScx(pc.meshPath, sf, &e)) {
                        float lo[3], hi[3];
                        sf.bounds(lo, hi);
                        float ext = 0.f;
                        for (int k = 0; k < 3; k++) ext = std::max(ext, hi[k] - lo[k]);
                        // The unit is not recovered. The slot camera sits
                        // at (0, s, s) with s = GII_SIZE/100 and a 110-degree
                        // view; the shipped slots show a bumper filling the
                        // slot, which puts s near a quarter of the part's
                        // longest extent in metres. So: extent x 25.
                        cm = (int)(ext * 45.f + 0.5f);
                        // ...but never so close that the camera, at s*sqrt2
                        // from the centre, sits inside the part or within the
                        // 0.1 near plane of it. A round part (a rim, 0.42 m
                        // across) came out at 19 cm: the slot camera was
                        // inside the rim's own sphere, the catalog showed
                        // half a rim and the garage bin none at all.
                        float r2 = 0.f;
                        for (int k = 0; k < 3; k++) r2 += 0.25f * (hi[k] - lo[k]) * (hi[k] - lo[k]);
                        const int minCm = (int)((std::sqrt(r2) + 0.12f) / 1.41421f * 100.f + 0.5f);
                        cm = std::max(cm, minCm);
                    }
                }
                if (getenv("SLRR_INFO_TRACE"))
                    std::printf("[info] size of %s: %d cm\n", n->name.c_str(), cm);
                it = sizes.emplace(key, cm).first;
            }
            return Value::ofInt(it->second);
        }
        return Value::ofInt(0);
    };
    vm.registerNative(G + "getInfo(II)I", info);
    vm.registerNative(G + "getInfo(ILjava.lang.String;)I", info);
}

// ----------------------------------------------------------- RenderRef

static void installRenderRef(VM& vm) {
    const std::string R = "java.util.resource.RenderRef.";

    // create(parent, resource, bone): the FIRST argument is where this node
    // hangs, the SECOND is what it instantiates. The two were swapped here,
    // so every node the UI toolkit built was parented to the resource id it
    // was made from instead of to its group, and nothing was reachable from
    // the world-tree root.
    //
    // The roles come straight out of the shipped script. Osd.createObject:
    //     GameRef g = (GameRef) groups.lastElement();
    //     RenderRef r = new RenderRef(g, rid, null);
    // and RenderRef.create(ResourceRef, int, String), which is the only
    // caller of the native form:
    //     create(p0, new RenderRef(p1), p2)
    // with RenderRef.<init>(int) -> ResourceRef.set(id). So p0 is a node and
    // p1 is a bare resource id wrapped in a handle to carry it.
    vm.registerNative(
        R + "create(Ljava.util.resource.ResourceRef;Ljava.util.resource.RenderRef;Ljava.lang.String;)V",
        [](VM& v, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (!n) return Value::nil();
            if (a.size() >= 3 && a[2].s && !a[2].s->empty()) n->name = *a[2].s;
            // The resource this node instantiates.
            if (a.size() >= 2) {
                if (a[1].t == VT::Obj && a[1].o) {
                    if (NodeState* r = a[1].o->get<NodeState>()) {
                        n->ridPack = r->ridPack; n->ridId = r->ridId;
                        n->assigned = r->assigned;
                        if (r->ownerPack) n->ownerPack = r->ownerPack;
                        if (n->name.empty()) n->name = r->name;
                        // An instance inherits whatever the template swapped
                        // in, which is where its size and skin come from.
                        n->subst = r->subst;
                        for (int k = 0; k < 3; k++) n->scale[k] = r->scale[k];
                        // And its light: MainMenu calls setLight on the
                        // TYPE (`suntype`) and then instances it into the
                        // backdrop scene as bgSun.
                        if (r->lightSet) {
                            n->lightDiffuse = r->lightDiffuse;
                            n->lightAmbient = r->lightAmbient;
                            n->lightSpecular = r->lightSpecular;
                            n->lightSet = true;
                        }
                    }
                } else if (a[1].t == VT::Rid) {
                    n->ridPack = a[1].ridPack; n->ridId = a[1].ridId;
                    n->assigned = true;
                    if (a[1].s && !a[1].s->empty())
                        n->ownerPack = resourceDB().pack(*a[1].s);
                } else if (a[1].t == VT::Int) {
                    n->setId((uint32_t)a[1].asI());
                }
            }
            // Where it hangs. A node created without an explicit parent goes
            // into the world, which is what makes it reachable at all.
            n->instantiated = true;
            if (s.t == VT::Obj) {
                Obj* parent = (!a.empty() && a[0].t == VT::Obj) ? a[0].o : nullptr;
                reparent(s.o, parent ? parent : wtRoot(v));
            }
            return Value::nil();
        });
    vm.registerNative(R + "setMatrix(Ljava.lang.Vector3;Ljava.lang.Ypr;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n && a.size() >= 2) { readVec3(a[0], n->pos); readYpr(a[1], n->ypr); }
            if (n && getenv("SLRR_NAV_TRACE") && n->ypr[1] < -1.5f)
                std::printf("[nav] R.setMatrix %p -> %.2f %.2f %.2f / %.2f %.2f %.2f\n", (void*)n, n->pos[0], n->pos[1], n->pos[2], n->ypr[0], n->ypr[1], n->ypr[2]);
            return Value::nil();
        });
    vm.registerNative(
        R + "setMatrix(ILjava.util.resource.ResourceRef;Ljava.lang.Vector3;Ljava.lang.Ypr;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n && a.size() >= 4) { readVec3(a[2], n->pos); readYpr(a[3], n->ypr); }
            return Value::nil();
        });
    vm.registerNative(R + "getPos()Ljava.lang.Vector3;",
        [](VM& v, Value s, std::vector<Value>&) {
            NodeState* n = nodeOf(s);
            if (!n) return Value::nil();
            Obj* o = makeVec(v, n->pos);
            return o ? Value::ofObj(o) : Value::nil();
        });
    vm.registerNative(R + "setColor(I)V", [](VM&, Value s, std::vector<Value>& a) {
        NodeState* n = nodeOf(s); if (n && !a.empty()) n->colour = a[0].asI();
        return Value::nil(); });

    vm.registerNative(R + "setType(Ljava.util.resource.ResourceRef;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            NodeState* t = (!a.empty() && a[0].t == VT::Obj && a[0].o)
                ? a[0].o->get<NodeState>() : nullptr;
            if (n && t) n->typeId = (int)t->ridId;
            return Value::nil(); });
    vm.registerNative(R + "getTypeID()I", [](VM&, Value s, std::vector<Value>&) {
        NodeState* n = nodeOf(s); return Value::ofInt(n ? n->typeId : 0); });

    // Debug line geometry: recorded, so a backend can draw it and so a test
    // can count it.
    vm.registerNative(R + "lineCreate(Ljava.util.resource.ResourceRef;Ljava.util.resource.ResourceRef;)I",
        [](VM&, Value s, std::vector<Value>&) {
            NodeState* n = nodeOf(s);
            if (n) { n->lines.clear(); n->assigned = true; }
            return Value::ofInt(1);
        });
    vm.registerNative(R + "lineAdd(Ljava.lang.Vector3;Ljava.lang.Vector3;IF)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n && a.size() >= 4) {
                NodeState::Line L{};
                readVec3(a[0], L.a); readVec3(a[1], L.b);
                L.colour = a[2].asI(); L.width = a[3].asF();
                n->lines.push_back(L);
            }
            return Value::nil();
        });
    vm.registerNative(
        R + "plotRoute(Ljava.util.resource.ResourceRef;Ljava.util.resource.ResourceRef;IFLjava.lang.Vector3;)I",
        // plotRoute(parent, lineType, colour, width, scale): the last route
        // routed, as a line under `parent`, every point multiplied by
        // `scale` - the GPS and RaceSetup's map draw the world at 1:100 and
        // pass (0.01, 0, 0.01). Returns the number of segments.
        [](VM& v, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (!n) return Value::ofInt(0);
            n->routePlots++;
            if (a.size() >= 1 && a[0].t == VT::Obj && a[0].o && s.t == VT::Obj && s.o) {
                Obj* parent = a[0].o;
                NodeState* pn = parent->get<NodeState>();
                if (pn && n->parent != parent) {
                    if (n->parent)
                        if (NodeState* op = n->parent->get<NodeState>()) {
                            auto& ch = op->children;
                            ch.erase(std::remove(ch.begin(), ch.end(), s.o), ch.end());
                        }
                    n->parent = parent;
                    pn->children.push_back(s.o);
                }
            }
            const int colour = a.size() > 2 ? a[2].asI() : (int)0xFFFF0000;
            const float width = a.size() > 3 ? a[3].asF() : 1.f;
            float sc[3] = {1, 1, 1};
            if (a.size() > 4) readVec3(a[4], sc);
            const auto& r = groundLastRouteRef();
            n->lines.clear();
            n->assigned = true;
            n->destroyed = false;
            const float wsc = std::max(std::fabs(sc[0]), std::fabs(sc[2]));
            for (size_t i = 1; i < r.size(); i++) {
                NodeState::Line L{};
                L.a[0] = r[i-1].x * sc[0]; L.a[1] = r[i-1].y * sc[1] + 0.0015f; L.a[2] = r[i-1].z * sc[2];
                L.b[0] = r[i].x * sc[0];   L.b[1] = r[i].y * sc[1] + 0.0015f;   L.b[2] = r[i].z * sc[2];
                L.colour = colour;
                L.width = width * (wsc > 0.f ? wsc : 1.f);
                n->lines.push_back(L);
            }
            (void)v;
            return Value::ofInt((int)n->lines.size());
        });
    vm.registerNative(R + "changeResource(Ljava.util.resource.ResourceRef;Ljava.util.resource.ResourceRef;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (!n) return Value::nil();
            n->assigned = true;
            if (a.size() < 2) return Value::nil();
            NodeState::Subst sub;
            if (NodeState* from = nodeOf(a[0])) {
                sub.fromPack = from->ridPack; sub.fromId = from->ridId;
            }
            if (NodeState* to = nodeOf(a[1])) {
                sub.toPack = to->ridPack; sub.toId = to->ridId;
                sub.toOwner = to->ownerPack;
                for (int k = 0; k < 3; k++) sub.scale[k] = to->scale[k];
            }
            n->subst.push_back(sub);
            return Value::nil(); });
    // setLight(diffuse, ambient, specular), each a packed colour. The scene's
    // own schedule drives this: java.game.Scene.addSceneElements(config)
    // calls it once per time-of-day configuration.
    vm.registerNative(R + "setLight(III)V",
        [](VM&, Value s, std::vector<Value>& a) {
            NodeState* n = nodeOf(s);
            if (n && a.size() >= 3) {
                n->lightDiffuse  = a[0].asI();
                n->lightAmbient  = a[1].asI();
                n->lightSpecular = a[2].asI();
                n->lightSet = true;
            }
            return Value::nil(); });
    // setFlare(texture, colour, glowMin, glowMax, flareCount, rayCount) on
    // the scene's sun: Scene.addSceneElements sets it for each time of day
    // ("nappali szin, glowminsize, glowmaxsize, flarecount, raycount"). The
    // city renderer draws the sun's glow and its lens ghosts from it.
    vm.registerNative(R + "setFlare(Ljava.util.resource.ResourceRef;IFFII)V",
        [](VM&, Value, std::vector<Value>& a) {
            SunFlare& f = sceneSunFlareRef();
            f.set = true;
            if (a.size() > 1) f.colour = (uint32_t)a[1].asI();
            if (a.size() > 2) f.glowMin = a[2].asF();
            if (a.size() > 3) f.glowMax = a[3].asF();
            if (a.size() > 4) f.flares = a[4].asI();
            if (a.size() > 5) f.rays = a[5].asI();
            return Value::nil();
        });

    // The bone's index in the skeleton the render object names (its
    // `skeleton` row, a .skl). -1 when it has none or no bone is called that;
    // 0 is a valid index (the first bone listed, not the root).
    vm.registerNative(R + "getBoneId(Ljava.lang.String;)I",
        [](VM&, Value self, std::vector<Value>& a) {
            const Skeleton* sk = renderSkeleton(self);
            if (!sk || a.empty() || !a[0].s) return Value::ofInt(-1);
            return Value::ofInt(sk->find(*a[0].s));
        });
}

// PhysicsRef shares this payload (it extends ResourceRef), so its velocity
// queries read the state setState() wrote.
void physicsVelocityOf(Value self, bool angular, float* out) {
    NodeState* n = nodeOf(self);
    if (!n) { out[0] = out[1] = out[2] = 0.f; return; }
    const float* src = angular ? n->angvel : n->vel;
    for (int i = 0; i < 3; i++) out[i] = src[i];
}

// Test hooks.
int sceneChildCount(Value v) {
    NodeState* n = nodeOf(v);
    return n ? (int)n->children.size() : -1;
}
int sceneLineCount(Value v) {
    NodeState* n = nodeOf(v);
    return n ? (int)n->lines.size() : -1;
}

namespace {
void walkNode(Obj* o, int depth, std::vector<SceneNode>& out) {
    if (!o) return;
    NodeState* n = o->get<NodeState>();
    if (!n) return;
    SceneNode s;
    s.depth = depth;
    s.ridPack = n->ridPack;
    s.ridId = n->ridId;
    s.assigned = n->assigned;
    for (int k = 0; k < 3; k++) {
        s.pos[k] = n->pos[k];
        s.ypr[k] = n->ypr[k];
        s.scale[k] = n->scale[k];
    }
    s.flags = n->flags;
    s.colour = n->colour;
    s.typeId = n->typeId;
    s.align = n->align;
    s.name = n->name;
    s.cls = o->cls ? o->cls->name : std::string();
    for (const NodeState::Subst& k : n->subst) {
        SceneSubst t;
        t.fromPack = k.fromPack; t.fromId = k.fromId;
        t.toPack = k.toPack;     t.toId = k.toId;
        t.toOwner = k.toOwner;
        for (int j = 0; j < 3; j++) t.scale[j] = k.scale[j];
        s.subst.push_back(t);
    }
    s.obj = o;
    s.ownerPack = n->ownerPack;
    out.push_back(std::move(s));
    for (Obj* c : n->children) walkNode(c, depth + 1, out);
}
} // namespace

static Obj* fieldObj(Obj* o, const char* name) {
    if (!o || !o->cls) return nullptr;
    auto it = o->cls->fieldSlot.find(name);
    if (it == o->cls->fieldSlot.end()
        || (size_t)it->second >= o->fields.size()) return nullptr;
    const Value& v = o->fields[it->second];
    return v.t == VT::Obj ? v.o : nullptr;
}

bool uiNodeVisible(VM& vm, Obj* node) {
    (void)vm;
    // WORLDTREELEAF (0x40) on an ancestor: the engine treats that node as a
    // leaf and never descends into it. This is how ONE Osd shows one page at
    // a time - Group.deactivate() is
    //     active = 0; clearEventMask( EVENT_CURSOR ); setFlags( WORLDTREELEAF );
    // and Osd.hideGroup(n) is just that. The main menu, its options pages,
    // the driver list and the key bindings are all groups of one Osd, and
    // without this they draw on top of each other.
    {
        NodeState* n = node ? node->get<NodeState>() : nullptr;
        Obj* up = n ? n->parent : nullptr;
        for (int hop = 0; up && hop < 16; hop++) {
            NodeState* pn = up->get<NodeState>();
            if (!pn) break;
            if (pn->flags & 0x40) return false;
            up = pn->parent;
        }
    }
    Obj* osd = nullptr;
    Obj* at = node;
    for (int hop = 0; at && hop < 10 && !osd; hop++) {
        // A Group carries `osd`; an Osd carries `vp` itself.
        if (Obj* o = fieldObj(at, "osd")) osd = o;
        else if (fieldObj(at, "vp")) osd = at;
        else {
            NodeState* n = at->get<NodeState>();
            at = n ? n->parent : nullptr;
        }
    }
    if (!osd) return true;                  // world geometry: not an Osd's
    Obj* vp = fieldObj(osd, "vp");
    if (!vp) return true;
    const ViewportState* v = vp->get<ViewportState>();
    return !v || (v->active && !v->destroyed);
}

const ViewportState* uiNodeViewport(VM& vm, Obj* node) {
    (void)vm;
    Obj* osd = nullptr;
    Obj* at = node;
    for (int hop = 0; at && hop < 10 && !osd; hop++) {
        if (Obj* o = fieldObj(at, "osd")) osd = o;
        else if (fieldObj(at, "vp")) osd = at;
        else {
            NodeState* n = at->get<NodeState>();
            at = n ? n->parent : nullptr;
        }
    }
    Obj* vp = osd ? fieldObj(osd, "vp") : nullptr;
    return vp ? vp->get<ViewportState>() : nullptr;
}

int uiNodeLayer(VM& vm, Obj* node) {
    (void)vm;
    Obj* osd = nullptr;
    Obj* at = node;
    for (int hop = 0; at && hop < 10 && !osd; hop++) {
        if (Obj* o = fieldObj(at, "osd")) osd = o;
        else if (fieldObj(at, "vp")) osd = at;
        else {
            NodeState* n = at->get<NodeState>();
            at = n ? n->parent : nullptr;
        }
    }
    Obj* vp = osd ? fieldObj(osd, "vp") : nullptr;
    const ViewportState* v = vp ? vp->get<ViewportState>() : nullptr;
    return v ? v->priority : 0;
}

void sceneSnapshot(VM& vm, std::vector<SceneNode>& out) {
    out.clear();
    walkNode(wtRoot(vm), 0, out);
}

// Part.partOnSlot(slotID): the part fitted on this part's slot of that
// number. The engine knows from the mount it made; here a fitted part is a
// child of its host in the tree (install reparents it), and the child's own
// cfg says which host slot it mates with - `attach <hostRes> <hostSlot>`,
// the same line the car assembly places pieces by. Block.isDynoable asks
// for slot 14 (the alternator) and every engine page depends on the answer.
// The car a part is fitted to: up the tree to the first Chassis.
Obj* sceneCarOf(VM& vm, Value self) {
    NodeState* n = nodeOf(self);
    for (int d = 0; n && d < 64; d++) {
        Obj* p = n->parent;
        if (!p) break;
        Obj* r = nodeReal(p);
        if (!r) r = p;
        if (r->cls && vm.isSubclassOf(r->cls, "java.game.parts.bodypart.Chassis")) return r;
        n = p->get<NodeState>();
    }
    return nullptr;
}

// A part's slots, from its cfg. Chassis.updatevariables walks
// getSlots()/getSlotID(i)/partOnSlot(id) to find the engine block, and the
// shop and mechanic screens walk them too. A node with no native cfg keeps
// the previous answer (the payload-backed ones the physics harnesses fill).
static const CarCfg* nodeCfg(NodeState* n) {
    static std::map<std::pair<const void*, uint32_t>, std::shared_ptr<CarCfg>> cfgs;
    if (!n || !n->ownerPack) return nullptr;
    const auto key = std::make_pair(n->ownerPack, n->ridId);
    auto it = cfgs.find(key);
    if (it == cfgs.end()) {
        auto c = std::make_shared<CarCfg>();
        if (!partCfgOf(resourceDB(), *static_cast<const RpkPack*>(n->ownerPack),
                       n->ridId, inputRoot(), *c)) c.reset();
        it = cfgs.emplace(key, c).first;
    }
    return it->second.get();
}

// What is fitted on slot `want` of this part, and which of ITS slots it mates
// through. A mate is declared on either side:
//   the other part's slot says `attach <thisRes> <want>`  (a hood, `0x06 601`),
//   or this part's slot `want` says `attach <otherRes> <otherSlot>` (the
//   Duhen crankshaft's slot 2: `attach 0x00070045 8`, a Baiern flywheel;
//   the chassis's slot 401: `attach 0x0007009B 99`, the D18V block).
// Several hosts can share one part (the camshaft belt is fitted by the head
// and sits on the crankshaft's slot 4), so the search covers the whole car.
// A car node's own rid is the car entry while its parts name the chassis
// part entry, so a car host matches on the slot alone.
static void resolveSlot(VM& vm, Value self, int want, Obj*& part, int& other) {
    part = nullptr; other = -1;
    NodeState* hn = nodeOf(self);
    if (getenv("SLRR_SLOT_TRACE") && want >= 101 && want <= 104)
        std::fprintf(stderr, "[slot] enter want %d hn %p %s kind '%s' kids %zu\n", want, (void*)hn,
                     hn ? hn->name.c_str() : "-", hn ? hn->nativeKind.c_str() : "", hn ? hn->children.size() : 0);
    if (!hn || want < 0) return;
    const bool hostIsCar = hn->nativeKind == "car";
    Obj* selfReal = self.t == VT::Obj ? nodeReal(self.o) : nullptr;
    auto realOf = [](Obj* o) { Obj* r = nodeReal(o); return r ? r : o; };
    // Does `ref`, as written in a cfg of a part from `declPack`, name node
    // `n`? Ids in a cfg are pack-relative (the high half is the dependency
    // slot), so the low half alone matches entries of OTHER packs too: the
    // Einvagen exhaust system's slot 2 names its muffler 0x47 and found the
    // GTK supercharger, 0x0047 of another pack, closing a loop the dyno walk
    // (Part.fillDynoData) then went round until the call depth ran out.
    // A slot can also name a whole FAMILY: the SunStrip's wheel slots
    // 101-104 say `attach 0x00040200 1`, parts.rpk's rims folder, and any
    // rim whose type chain leads there fits. Without that the chassis found
    // nothing on its wheel slots and isDriveable said "there are no wheels
    // on the car".
    auto names = [&vm](const void* declPack, uint32_t ref, NodeState* n, Obj* cand = nullptr) -> bool {
        const bool sameId = (ref & 0xFFFF) == (n->ridId & 0xFFFF);
        if (!declPack || !n->ownerPack) return sameId;
        ResourceDB& db = resourceDB();
        const RpkPack* tp = nullptr;
        const RpkEntry* te = db.resolve(*static_cast<const RpkPack*>(declPack), ref, &tp);
        if (!te || !tp) return sameId;
        if (sameId && tp == n->ownerPack) return true;
        const RpkPack* cp = static_cast<const RpkPack*>(n->ownerPack);
        const RpkEntry* ce = cp->byId(n->ridId & 0xFFFF);
        for (int up = 0; ce && up < 6; up++) {
            if (!ce->typeId) break;
            const RpkPack* np = nullptr;
            const RpkEntry* ne = db.resolve(*cp, ce->typeId, &np);
            if (!ne || !np || ne == ce) break;
            if (np == tp && ne->id == te->id) return true;
            cp = np; ce = ne;
        }
        // ...or a base CLASS: `attach 0x00040200` is parts.rpk's "Wheel",
        // the script class every rim extends, while a rim's resource type
        // chain goes through the catalog folders instead.
        if (cand && cand->cls)
            if (Class* want = scriptClassOfRpkEntry(vm, *te))
                for (Class* k = cand->cls->super; k; k = k->super)
                    if (k == want) return true;
        return false;
    };
    // Does `ref` name a car entry of the same pack as car node `n`? Part
    // cfgs are shared across a pack's models, so they name its FIRST car
    // (the Duhen seat says `attach 0x00000006 901`; the 1.8 DVC is entry 7).
    auto namesCarOfPack = [](const void* declPack, uint32_t ref, NodeState* n) -> bool {
        if (!declPack || !n->ownerPack) return false;
        const RpkPack* tp = nullptr;
        const RpkEntry* te = resourceDB().resolve(*static_cast<const RpkPack*>(declPack), ref, &tp);
        if (!te || tp != n->ownerPack) return false;
        return te->value("native").compare(0, 3, "car") == 0;
    };
    // (a) the other part's slot names this one: `attach <thisRes> <want>`.
    auto declaredBy = [&](NodeState* n, bool child) -> int {
        const CarCfg* cc = nodeCfg(n);
        if (!cc) return -1;
        for (const CarSlot& s : cc->slots)
            for (size_t k = 0; k < s.attach.size(); k++) {
                const int hs = k < s.hostSlot.size() ? s.hostSlot[k] : s.id;
                if (hs != want) continue;
                if (names(n->ownerPack, s.attach[k], hn, selfReal) || (hostIsCar && child)) return s.id;
            }
        return -1;
    };
    // (b) this part's own slot `want` names the other: `attach <otherRes> <otherSlot>`.
    std::vector<std::pair<uint32_t, int>> ids;
    if (const CarCfg* mine = nodeCfg(hn))
        for (const CarSlot& s : mine->slots)
            if (s.id == want)
                for (size_t k = 0; k < s.attach.size(); k++)
                    ids.emplace_back(s.attach[k], k < s.hostSlot.size() ? s.hostSlot[k] : s.id);
    auto matches = [&](Obj* o, bool child) -> bool {
        NodeState* n = o ? o->get<NodeState>() : nullptr;
        if (!n || n == hn || realOf(o) == selfReal) return false;
        const int sid = declaredBy(n, child);
        if (sid >= 0) { part = realOf(o); other = sid; return true; }
        for (const auto& id : ids)
            if (names(hn->ownerPack, id.first, n, realOf(o))) { part = realOf(o); other = id.second; return true; }
        // The mirror of the car-host shortcut above: this part hangs
        // directly off a CAR node, and its slot names the chassis part entry
        // (the SunStrip's FL seat: `attach 0x00000006 901`), which is not the
        // car entry the node carries. The part it is bolted to is the car.
        // Without this every seat answered slotIDOnSlot(1) = -1 and
        // Vehicle.isDriveable said "there's no driver's seat installed".
        // Only for a slot the car really has, and whose own attach list
        // takes this part's pack (the SunStrip slot 901 lists the seat
        // family 0x0004007D) - a quarterpanel's slot 99 names a part, not
        // the chassis, and must not resolve to the car.
        if (!child && !ids.empty() && hn->parent == o && n->nativeKind == "car")
            if (const CarCfg* cc = nodeCfg(n))
                for (const auto& id : ids)
                    if (namesCarOfPack(hn->ownerPack, id.first, n))
                        for (const CarSlot& cs : cc->slots)
                            if (cs.id == id.second) { part = realOf(o); other = id.second; return true; }
        return false;
    };
    // Tree neighbours first - children, then the part this one hangs off -
    // so a mate is the instance actually bolted here. A car-wide search that
    // ran first could answer with the twin of a part (the other camshaft,
    // another piston), and fillDynoData then walked in a circle until the
    // call depth ran out.
    static const bool slotTrace = getenv("SLRR_SLOT_TRACE") != nullptr;
    static const int slotWant = getenv("SLRR_SLOT_WANT") ? atoi(getenv("SLRR_SLOT_WANT")) : -1;
    auto trace = [&](const char* how) {
        if (!slotTrace || (slotWant >= 0 && want != slotWant)) return;
        if (!part && slotWant >= 0)
            for (Obj* c : hn->children) if (NodeState* cn = c ? c->get<NodeState>() : nullptr)
                std::fprintf(stderr, "[slot]    child %s(%04x) %s\n", cn->name.c_str(), cn->ridId & 0xFFFF,
                             c->cls ? c->cls->name.c_str() : "?");
        NodeState* pn = part ? part->get<NodeState>() : nullptr;
        std::fprintf(stderr, "[slot] %s(%04x) slot %d -> %s(%04x) slot %d via %s\n", hn->name.c_str(), hn->ridId & 0xFFFF, want,
                     pn ? pn->name.c_str() : "-", pn ? pn->ridId & 0xFFFF : 0, other, how);
    };
    {
        // Several children can fit one slot when the slot names a family
        // (four rims under the SunStrip's 101..104). Take the one whose rank
        // among the fitting children matches this slot's rank among the
        // host's slots with the same attach list - parts go on in slot order.
        std::vector<std::pair<Obj*, int>> fit;
        for (Obj* c : hn->children) {
            Obj* sp = part; int so = other;
            if (matches(c, true)) fit.push_back({part, other});
            part = sp; other = so;
        }
        if (!fit.empty()) {
            size_t pick = 0;
            if (fit.size() > 1)
                if (const CarCfg* mine = nodeCfg(hn)) {
                    const CarSlot* ws = nullptr;
                    for (const CarSlot& cs : mine->slots) if (cs.id == want) { ws = &cs; break; }
                    if (ws && !ws->attach.empty()) {
                        size_t rank = 0;
                        for (const CarSlot& cs : mine->slots) {
                            if (&cs == ws) break;
                            if (cs.attach == ws->attach) rank++;
                        }
                        if (rank < fit.size()) pick = rank;
                    }
                }
            part = fit[pick].first; other = fit[pick].second;
            trace("child"); return;
        }
    }
    if (hn->parent && matches(hn->parent, false)) { trace("parent"); return; }
    // Then anywhere in the car: a part can mate with several hosts, and the
    // camshaft belt fitted by the head sits on the crankshaft's slot 4.
    Obj* car = sceneCarOf(vm, self);
    if (!car && hostIsCar) car = self.o;
    if (!car) { trace("no car"); return; }
    std::function<void(Obj*, int)> walk = [&](Obj* o, int d) {
        NodeState* n = o ? o->get<NodeState>() : nullptr;
        if (!n || part || d > 16) return;
        if (d > 0 && matches(o, false)) return;
        for (Obj* c : n->children) walk(c, d + 1);
    };
    walk(car, 0);
    trace(part ? "car" : "nothing");
}

static void installPartOnSlot(VM& vm) {
    {
        const std::string kS = "java.game.parts.Part.getSlots()I";
        const std::string kI = "java.game.parts.Part.getSlotID(I)I";
        NativeFn oldS, oldI;
        auto fs = vm.nativeMap().find(kS); if (fs != vm.nativeMap().end()) oldS = fs->second;
        auto fi = vm.nativeMap().find(kI); if (fi != vm.nativeMap().end()) oldI = fi->second;
        vm.registerNative(kS, [oldS](VM& v, Value self, std::vector<Value>& a) {
            if (const CarCfg* c = nodeCfg(nodeOf(self))) return Value::ofInt((int)c->slots.size());
            return oldS ? oldS(v, self, a) : Value::ofInt(0);
        });
        vm.registerNative(kI, [oldI](VM& v, Value self, std::vector<Value>& a) {
            if (const CarCfg* c = nodeCfg(nodeOf(self))) {
                const int i = a.empty() ? -1 : a[0].asI();
                // getSlotID(-1): the slot this part hangs from its PARENT by.
                // Part.save and Part.fillDynoData both start with it and skip
                // that slot when they walk the others - it is how they treat
                // the part graph as a tree. Answering 0 sent save() from the
                // chassis to a part and straight back up to the chassis, for
                // ever, the first time a save file could actually be opened.
                if (i == -1) {
                    NodeState* me = nodeOf(self);
                    Obj* parent = me ? me->parent : nullptr;
                    if (parent)
                        for (const auto& sl : c->slots) {
                            Obj* other = nullptr; int otherSlot = -1;
                            resolveSlot(v, self, sl.id, other, otherSlot);
                            if (other && (other == parent || nodeReal(other) == nodeReal(parent)))
                                return Value::ofInt(sl.id);
                        }
                    return Value::ofInt(0);
                }
                return Value::ofInt(i >= 0 && (size_t)i < c->slots.size() ? c->slots[(size_t)i].id : 0);
            }
            return oldI ? oldI(v, self, a) : Value::ofInt(0);
        });
    }
    vm.registerNative("java.game.parts.Part.partOnSlot(I)Ljava.game.parts.Part;",
        [](VM& v, Value self, std::vector<Value>& a) {
            Obj* part = nullptr; int other = -1;
            resolveSlot(v, self, a.empty() ? -1 : a[0].asI(), part, other);
            if (partSaveActive() && part && (partSaveSeen(part) || partSaveSeen(nodeReal(part))))
                return Value::nil();
            if (getenv("SLRR_POS_TRACE")) {
                NodeState* hn = nodeOf(self);
                if (hn && !a.empty() && a[0].asI() >= 100 && a[0].asI() <= 110)
                    std::fprintf(stderr, "[pos] %s partOnSlot(t%d i%d f%g) -> %s\n", hn->name.c_str(),
                                 a.empty() ? -1 : (int)a[0].t, a.empty() ? 0 : a[0].i, a.empty() ? 0.f : a[0].f,
                                 part && part->cls ? part->cls->name.c_str() : "nil");
            }
            return part ? Value::ofObj(part) : Value::nil();
        });
    // The slot on the OTHER side of a mate. Part.getDynoData passes it down
    // as the child's parentSlot, and the child skips that slot when it fans
    // out - so a wrong answer here walks straight back up into the parent
    // and the dyno fill never ends.
    {
        const std::string kO = "java.game.parts.Part.slotIDOnSlot(I)I";
        NativeFn oldO;
        auto fo = vm.nativeMap().find(kO); if (fo != vm.nativeMap().end()) oldO = fo->second;
        vm.registerNative(kO, [oldO](VM& v, Value self, std::vector<Value>& a) {
            if (!nodeCfg(nodeOf(self))) return oldO ? oldO(v, self, a) : Value::ofInt(-1);
            Obj* part = nullptr; int other = -1;
            resolveSlot(v, self, a.empty() ? -1 : a[0].asI(), part, other);
            if (partSaveActive())           // see VM::invoke: a part is saved once
                return Value::ofInt(part && !partSaveSeen(part) && !partSaveSeen(nodeReal(part)) ? other : 0);
            return Value::ofInt(part ? other : -1);
        });
    }
}

// Where `install` really mounts a part. Part.addPart names the CAR as the
// target - the chassis's addStockParts adds the window and the mirror
// alongside the door - and the engine finds the slot the part's cfg mates
// with: FL_window.cfg says `attach 0x000000D4 6`, the FL door's slot 6. So the
// window and the mirror hang off the door, and taking the door off takes
// them with it, into the inventory in one piece. Returns the target itself
// when nothing under it is named (the door's own `attach 0x06 5` names the
// chassis part entry, which is the car).
// Part.install_OK(car, 0, outPart, 0, pos) -> int[] or null: may this part
// go on that car, and where. The inventory and the garage's drag-and-drop
// ask it before they say "install": a non-null answer is {this part's slot,
// the host's slot}, `outPart` is left pointing at the host part, and the
// script then runs its own installCheck(host, slots) for the finer rules.
// The mating is the part's own cfg: `attach <hostRes> <hostSlot>` on each of
// its slots, the host found under the car by that resource, and the host's
// slot has to be empty. A part with no attach lines mates by equal slot id.
Value partInstallOK(VM& v, Value self, std::vector<Value>& a) {
    Obj* part = self.t == VT::Obj ? nodeReal(self.o) : nullptr;
    NodeState* pn = part ? part->get<NodeState>() : nullptr;
    const CarCfg* pc = nodeCfg(pn);
    if (!pc || a.empty() || a[0].t != VT::Obj || !a[0].o) return Value::nil();
    Obj* car = nodeReal(a[0].o);
    std::vector<Obj*> roots{car};
    if (car && car->cls) {
        auto hf = car->cls->fieldSlot.find("chassis");
        if (hf != car->cls->fieldSlot.end() && (size_t)hf->second < car->fields.size()) {
            const Value& hv = car->fields[hf->second];
            if (hv.t == VT::Obj && hv.o) roots.push_back(nodeReal(hv.o));
        }
    }
    auto slotFree = [&](Obj* host, int slot) {
        Obj* other = nullptr; int otherSlot = -1;
        resolveSlot(v, Value::ofObj(host), slot, other, otherSlot);
        return other == nullptr || nodeReal(other) == part;
    };
    auto hostHasSlot = [&](NodeState* hn, int slot) {
        const CarCfg* hc = nodeCfg(hn);
        if (!hc) return false;
        for (const CarSlot& hs : hc->slots) if (hs.id == slot) return true;
        return false;
    };
    Obj* host = nullptr; int mine = -1, theirs = -1;
    std::set<Obj*> seen;
    std::function<void(Obj*, int)> walk = [&](Obj* o, int d) {
        NodeState* n = o ? o->get<NodeState>() : nullptr;
        if (!n || host || d > 24 || !seen.insert(o).second) return;
        if (nodeReal(o) != part && n != pn) {
            for (const CarSlot& sl : pc->slots) {
                if (host) break;
                if (!sl.attach.empty()) {
                    for (size_t k = 0; k < sl.attach.size() && !host; k++) {
                        const uint32_t at = sl.attach[k];
                        if ((at & 0xFFFF) != (n->ridId & 0xFFFF)) continue;
                        if ((at >> 16) == 0 && n->ownerPack != pn->ownerPack) continue;
                        const int hs = k < sl.hostSlot.size() ? sl.hostSlot[k] : sl.id;
                        if (!hostHasSlot(n, hs) || !slotFree(o, hs)) continue;
                        host = o; mine = sl.id; theirs = hs;
                    }
                }
            }
        }
        for (Obj* c : n->children) walk(c, d + 1);
    };
    for (Obj* r : roots) walk(r, 0);
    if (!host) {
        // No attach lines at all: the same slot number free on some part.
        bool anyAttach = false;
        for (const CarSlot& sl : pc->slots) if (!sl.attach.empty()) anyAttach = true;
        if (!anyAttach) {
            seen.clear();
            std::function<void(Obj*, int)> walk2 = [&](Obj* o, int d) {
                NodeState* n = o ? o->get<NodeState>() : nullptr;
                if (!n || host || d > 24 || !seen.insert(o).second) return;
                if (nodeReal(o) != part && n != pn)
                    for (const CarSlot& sl : pc->slots)
                        if (!host && hostHasSlot(n, sl.id) && slotFree(o, sl.id)) { host = o; mine = theirs = sl.id; }
                for (Obj* c : n->children) walk2(c, d + 1);
            };
            for (Obj* r : roots) walk2(r, 0);
        }
    }
    if (getenv("SLRR_INSTALL_TRACE"))
        std::printf("[install_OK] %s -> %s slot %d/%d\n", pn->name.c_str(),
                    host ? host->get<NodeState>()->name.c_str() : "(no place)", mine, theirs);
    if (!host) return Value::nil();
    if (a.size() > 2 && a[2].t == VT::Obj && a[2].o)
        if (NodeState* xn = a[2].o->get<NodeState>()) { xn->proxy = host; xn->assigned = true; }
    Arr* arr = v.allocArr("I", 2);
    if (!arr) return Value::nil();
    arr->v[0] = Value::ofInt(mine);
    arr->v[1] = Value::ofInt(theirs);
    return Value::ofArr(arr);
}

Obj* installMountHost(VM&, Obj* part, Obj* target) {
    NodeState* pn = part ? part->get<NodeState>() : nullptr;
    NodeState* tn = target ? target->get<NodeState>() : nullptr;
    const CarCfg* pc = nodeCfg(pn);
    if (!pc || !tn) return target;
    std::vector<uint32_t> ats;
    for (const CarSlot& sl : pc->slots) for (uint32_t a : sl.attach) ats.push_back(a);
    if (ats.empty()) return target;
    auto names = [&](NodeState* n) {
        for (uint32_t a : ats) {
            if ((a & 0xFFFF) != (n->ridId & 0xFFFF)) continue;
            // A zero high half is this part's own pack.
            if ((a >> 16) == 0 && n->ownerPack != pn->ownerPack) continue;
            return true;
        }
        return false;
    };
    if (names(tn)) return target;
    Obj* hit = nullptr;
    std::function<void(Obj*, int)> walk = [&](Obj* o, int d) {
        NodeState* n = o ? o->get<NodeState>() : nullptr;
        if (!n || hit || d > 16 || o == part) return;
        if (d > 0 && n != pn && names(n)) { hit = o; return; }
        for (Obj* c : n->children) walk(c, d + 1);
    };
    walk(target, 0);
    return hit ? hit : target;
}

// ---------------------------------------------------------------------------
// The MW catalog's engine pages. Catalog.osdCommand roots each of the 7 engine
// layouts x 13 categories at its own folder in parts.rpk - I4 & rotary blocks
// 0xab5c "ifourleblock", V8 blocks 0xac5c "veeileblock", ... - and in this
// install no entry in any pack hangs under them: the engine packs still file
// every part under the STOCK categories (the D18V block's parent is 0x2025c).
// So a walk of an MW folder answers with the stock category's parts that fit
// that layout. The layout of a part is its own engine pack's: the blocks there
// say Inline or Vee by class (Block_Inline_OHC / Block_Vee_OHC) and their
// cylinder count by constructor (`cylinders = 6`).
namespace {
struct MwFolder { int layout; int cat; };
// rows: layout 1..7 (I4&rotary, I5&I6, V6, V8, V10, V12, unsorted&V16)
// cols: blocks, crankshafts, rods, pistons, heads, cams, exhaust, intake,
//       fuel, performance, transmissions, clutch&flywheel, misc
const uint16_t kMwIds[7][13] = {
    {0xab5c,0xaa5e,0xab7e,0x0ab6,0xa25d,0xa25f,0xa282,0xa26f,0xa26b,0x0ab4,0xa24b,0xa23c,0x0abe},
    {0xaa5c,0xab5e,0xbb7e,0x0bb6,0xb25d,0xb25f,0xb282,0xb26f,0xb26b,0x0bb4,0xb24b,0xb23c,0x0bbe},
    {0xad5c,0xad5e,0xdb7e,0x0db6,0xd25d,0xd25f,0xd282,0xd26f,0xd26b,0x0db4,0xd24b,0xd23c,0x0dbe},
    {0xac5c,0xac5e,0xcb7e,0x0cb6,0xc25d,0xc25f,0xc282,0xc26f,0xc26b,0x0cb4,0xc24b,0xc23c,0x0cbe},
    {0xae5c,0xae5e,0xeb7e,0x0eb6,0xe25d,0xe25f,0xe282,0xe26f,0xe26b,0x0eb4,0xe24b,0xe23c,0x0ebe},
    {0xaf5c,0xaf5e,0xfb7e,0x0fb6,0xf25d,0xf25f,0xf282,0xf26f,0xf26b,0x0fb4,0xf24b,0xf23c,0x0fbe},
    {0xa05c,0xa05e,0x0b7e,0x00b6,0x025d,0x025f,0x0282,0x026f,0x026b,0x00b4,0x024b,0x023c,0x00be},
};
// The stock parts.rpk categories behind each column.
const std::vector<uint16_t> kStockCats[13] = {
    {0x025c}, {0x025e}, {0x00b7}, {0x00b6}, {0x025d}, {0x025f}, {0x0282}, {0x026f},
    {0x026b, 0x026e, 0x00bc}, {0x0281, 0x0279, 0x00b4, 0x01c1, 0x01bf, 0x00b5},
    {0x023b}, {0x0249, 0x023c}, {0x0012, 0x00be, 0x0252, 0x0010},
};
bool mwFolderOf(uint32_t id, MwFolder& out) {
    for (int l = 0; l < 7; l++)
        for (int c = 0; c < 13; c++)
            if (kMwIds[l][c] == (id & 0xFFFF)) { out.layout = l + 1; out.cat = c; return true; }
    return false;
}
// Cylinders a block class sets in its constructor: `const.int N` just before
// a field.ref ending ".cylindersI".
int ctorCylinders(Class* c) {
    for (Class* k = c; k; k = k->super)
        for (const Method& m : k->methods) {
            if (m.name != "<init>" || m.isNative || m.tree == NOTREE || m.tree >= k->mod.trees.size()) continue;
            const Tree& t = k->mod.trees[m.tree];
            for (size_t i = 0; i < t.nodes.size(); i++) {
                const Node& nd = t.nodes[i];
                if (nd.op != 0x1B || nd.imm >= k->mod.cons.size() || k->mod.cons[nd.imm].k != Const::Ref) continue;
                const Const& rf = k->mod.cons[nd.imm];
                if (rf.b >= k->mod.cons.size() || k->mod.cons[rf.b].k != Const::Nat) continue;
                const std::string* fname = k->mod.str(k->mod.cons[rf.b].a);
                if (!fname || *fname != "cylinders") continue;
                for (size_t j = i; j-- > 0 && j + 6 > i;)
                    if (t.nodes[j].op == 0x0B) return (int)(int32_t)t.nodes[j].imm;
            }
        }
    return 0;
}
// 1..6 for the layouts above, 7 when nothing says. One block entry.
int blockLayout(VM& vm, const RpkPack& p, const RpkEntry& e) {
    std::string sc = e.value("script");
    if (sc.empty()) return 7;
    const size_t cut = sc.find_last_of("\\/");
    std::string base = cut == std::string::npos ? sc : sc.substr(cut + 1);
    if (base.size() > 6) base.resize(base.size() - 6);
    Class* c = nullptr;
    for (const std::string& cn : vm.classNames()) {
        const size_t dot = cn.rfind('.');
        if ((dot == std::string::npos ? cn : cn.substr(dot + 1)) == base) { c = vm.find(cn); break; }
    }
    if (!c) return 7;
    bool vee = false, inl = false, rotary = false;
    for (Class* k = c; k; k = k->super) {
        if (k->name.find("Block_Vee") != std::string::npos) vee = true;
        if (k->name.find("Block_Inline") != std::string::npos) inl = true;
        if (k->name.find("otary") != std::string::npos || k->name.find("Wankel") != std::string::npos) rotary = true;
    }
    const int cyl = ctorCylinders(c);
    int l = 7;
    if (rotary || (cyl > 0 && cyl <= 4)) l = 1;
    else if (inl && (cyl == 5 || cyl == 6)) l = 2;
    else if (vee && cyl == 6) l = 3;
    else if (vee && cyl == 8) l = 4;
    else if (vee && cyl == 10) l = 5;
    else if (vee && cyl == 12) l = 6;
    if (getenv("SLRR_MW_TRACE"))
        std::printf("[mw] %s block %s: %s%s cyl %d -> layout %d\n", p.path.c_str(), e.name.c_str(),
                    vee ? "vee" : inl ? "inline" : "?", rotary ? " rotary" : "", cyl, l);
    return l;
}
// The make an engine part belongs to: its entry name up to the first '_'
// (Baiern_88er_crankshaft, Emer_StreetGT_block).
std::string partMake(const RpkEntry& e) {
    const size_t u = e.name.find('_');
    return u == std::string::npos ? std::string() : e.name.substr(0, u);
}
// Which layout pages a part of this pack goes on. One engine pack can hold
// several families (Baiern_Emer.rpk: the Baiern straight sixes and the Emer
// fours), so a block goes by its own class and every other part by the
// blocks of its make; a part of no listed make (an SL Tuners NOS rail) goes
// with every layout the pack has, and a pack with no block is "unsorted".
std::set<int> partLayouts(VM& vm, const RpkPack& p, const RpkEntry& part) {
    struct PackInfo { std::map<uint32_t, int> blocks; std::map<std::string, std::set<int>> byMake; std::set<int> all; };
    static std::map<const RpkPack*, PackInfo> memo;
    auto it = memo.find(&p);
    if (it == memo.end()) {
        PackInfo pi;
        for (const RpkEntry& e : p.entries) {
            if ((e.typeId & 0xFFFF) != 0x025c || e.value("script").empty()) continue;
            const int l = blockLayout(vm, p, e);
            pi.blocks[e.id] = l;
            pi.byMake[partMake(e)].insert(l);
            pi.all.insert(l);
        }
        if (pi.all.empty()) pi.all.insert(7);
        it = memo.emplace(&p, std::move(pi)).first;
    }
    const PackInfo& pi = it->second;
    auto bi = pi.blocks.find(part.id);
    if (bi != pi.blocks.end()) return {bi->second};
    auto mi = pi.byMake.find(partMake(part));
    if (mi != pi.byMake.end()) return mi->second;
    return pi.all;
}
}  // namespace

std::vector<std::pair<const RpkPack*, const RpkEntry*>> mwEngineFolderKids(VM& vm, uint32_t folderId) {
    std::vector<std::pair<const RpkPack*, const RpkEntry*>> out;
    MwFolder f;
    if (!mwFolderOf(folderId, f)) return out;
    ResourceDB& db = resourceDB();
    const RpkPack* parts = db.pack("parts.rpk");
    if (!parts) return out;
    for (uint16_t cat : kStockCats[f.cat])
        for (const auto& kid : db.childrenOf(*parts, cat)) {
            if (!kid.entry->value("script").size()) continue;      // folders stay out
            if (partLayouts(vm, *kid.pack, *kid.entry).count(f.layout)) out.push_back({kid.pack, kid.entry});
        }
    if (getenv("SLRR_MW_TRACE"))
        std::printf("[mw] folder %04x = layout %d cat %d: %zu parts\n", folderId & 0xFFFF, f.layout, f.cat, out.size());
    return out;
}

// The physics mass of a node's own cfg: the sum of its `body` lines (the
// cfgs' own "# total mass" comment is that sum).
static float cfgBodyMass(NodeState* n) {
    const CarCfg* c = nodeCfg(n);
    if (!c) return 0.f;
    float m = 0.f;
    for (const CarCfg::Body& b : c->bodies) if (b.mass > 0.f) m += b.mass;
    return m;
}

// Chassis.getMass: the engine's rigid body carries the chassis's own bodies
// plus every part fitted under it, so a bare catalog shell weighs less than
// the complete car (the catalog's delivery cost is mass * 5.8, and the
// CHASSIS view prices the shell alone).
static void installChassisMass(VM& vm) {
    const std::string k = "java.game.parts.bodypart.Chassis.getMass()F";
    NativeFn old;
    auto f = vm.nativeMap().find(k); if (f != vm.nativeMap().end()) old = f->second;
    vm.registerNative(k, [old](VM& v, Value self, std::vector<Value>& a) {
        NodeState* root = nodeOf(self);
        float m = 0.f;
        std::set<NodeState*> seen;
        std::function<void(NodeState*, int)> walk = [&](NodeState* n, int d) {
            if (!n || d > 12 || n->destroyed || !seen.insert(n).second) return;
            m += cfgBodyMass(n);
            for (Obj* c : n->children) walk(nodeOf(Value::ofObj(c)), d + 1);
        };
        walk(root, 0);
        if (m > 1.f) return Value::ofFlt(m);
        return old ? old(v, self, a) : Value::ofFlt(0.f);
    });
}

uint16_t mwFolderId(int l, int c) { return (l >= 0 && l < 7 && c >= 0 && c < 13) ? kMwIds[l][c] : 0; }

void installPartTreeNatives(VM& vm) { installPartOnSlot(vm); installChassisMass(vm); }

void installSceneNatives(VM& vm) {
    vm.gcAddRoots([](std::vector<Obj*>& objs, std::vector<const Value*>&) { objs.push_back(g_wtroot); });
    installResourceRef(vm);
    installGameRef(vm);
    installRenderRef(vm);
}

} // namespace slrr

namespace slrr {
// A ResourceRef or RenderRef's own record: the entry the handle was made
// from, through its owning pack; or a synthetic-pack resource id.
const RpkEntry* resourceEntryOf(Value v) {
    if (v.t == VT::Obj && v.o) return sfxEntryOf(v.o);
    if (v.t == VT::Rid) {
        const auto& packs = resourceDB().packs();
        const uint32_t ph = v.ridPack;
        if (ph >= 0x3000u && ph - 0x3000u < packs.size())
            return packs[ph - 0x3000u].byId(v.ridId & 0xFFFFu);
    }
    return nullptr;
}

// The skeleton a render object's record names, loaded once.
const Skeleton* renderSkeleton(Value v) {
    const RpkEntry* e = resourceEntryOf(v);
    if (!e) return nullptr;
    const std::string sk = e->value("skeleton");
    if (sk.empty()) return nullptr;
    return skeletonCached(scriptPath(sk, false));
}
} // namespace slrr
