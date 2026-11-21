// The remaining native groups: Controller, Sound, SfxRef, PhysicsRef and the
// stragglers.
//
// Controller is the one with real structure behind it. Its API is exactly what
// save/controls/active_control_set serialises:
//
//     user_Add(axis, device, key, f0..f3)        one binding row
//     user_SetAxisSmooth(axis, f0..f4)           one row of the trailing block
//
// so the binding table here is the same shape as the file, and a control set
// read off disk can be replayed through it.
#include "vm.h"
#include "node.h"
#include "rpk.h"
#include "audio.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace slrr {

// ----------------------------------------------------------- Controller

struct Binding { int axis, device, key; float f[4]; };
struct Smooth  { int axis; float f[5]; bool set = false; };

struct ControllerState {
    std::vector<Binding> bindings;
    std::vector<Smooth>  smooth;
    std::vector<std::pair<int,float>> speed, force;   // axis -> value
    std::vector<std::pair<int,float>> axisVal;
};
static ControllerState& ctrl() { static ControllerState c; return c; }

size_t controllerBindingCount() { return ctrl().bindings.size(); }

// The host's own hand on the axes. The engine drives the car from these:
// `user_GetAxisVal` is native, nothing in the 1,685-class corpus reads it,
// and the script's whole part in driving is `controllable <carId>`. So this
// is where a keyboard belongs - written in here, read back out through the
// same native the engine would call.
void controllerSetAxis(int axis, float v) {
    for (auto& p : ctrl().axisVal) if (p.first == axis) { p.second = v; return; }
    ctrl().axisVal.emplace_back(axis, v);
}
float controllerGetAxis(int axis) {
    for (const auto& p : ctrl().axisVal) if (p.first == axis) return p.second;
    return 0.f;
}
// The smoothing the control set asked for on an axis, if it asked for any.
// `Input.setAxisSmooth(world, axis, a, b, c, d)` is how a key press becomes
// an analogue value; without a record the axis is taken as instant.
// Every key bound to an axis, as the control set has it.
size_t controllerAxisKeys(int axis, int* key, int* device, float f0[], float f1[],
                          float f2[], float f3[], size_t max) {
    size_t n = 0;
    for (const auto& b : ctrl().bindings) {
        if (b.axis != axis || n >= max) continue;
        if (key) key[n] = b.key;
        if (device) device[n] = b.device;
        if (f0) f0[n] = b.f[0];
        if (f1) f1[n] = b.f[1];
        if (f2) f2[n] = b.f[2];
        if (f3) f3[n] = b.f[3];
        n++;
    }
    return n;
}

bool controllerSmoothFor(int axis, float out[5]) {
    for (const auto& e : ctrl().smooth)
        if (e.axis == axis && e.set) {
            for (int i = 0; i < 5; i++) out[i] = e.f[i];
            return true;
        }
    return false;
}
size_t controllerSmoothCount()  { return ctrl().smooth.size(); }
void   controllerReset()        { ctrl() = ControllerState(); }

static void installController(VM& vm) {
    const std::string C = "java.io.Controller.";

    vm.registerNative(C + "user_Add(IIIFFFF)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 7) return Value::ofInt(-1);
            Binding b{};
            b.axis = a[0].asI(); b.device = a[1].asI(); b.key = a[2].asI();
            for (int i = 0; i < 4; i++) b.f[i] = a[3 + i].asF();
            ctrl().bindings.push_back(b);
            if (getenv("SLRR_CTRL_TRACE"))
                std::printf("[ctrl] bind axis %d device %d key %d  f %.3f %.3f %.3f %.3f\n",
                            b.axis, b.device, b.key, b.f[0], b.f[1], b.f[2], b.f[3]);
            return Value::ofInt((int)ctrl().bindings.size() - 1);
        });
    vm.registerNative(C + "user_Del(III)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 3) return Value::ofInt(0);
            const int ax = a[0].asI(), dv = a[1].asI(), k = a[2].asI();
            auto& v = ctrl().bindings;
            const size_t before = v.size();
            v.erase(std::remove_if(v.begin(), v.end(), [&](const Binding& b) {
                        return b.axis == ax && b.device == dv && b.key == k; }),
                    v.end());
            return Value::ofInt((int)(before - v.size()));
        });
    vm.registerNative(C + "user_Reset()V",
        [](VM&, Value, std::vector<Value>&) { controllerReset(); return Value::nil(); });

    // The axis value with no physical device attached is the rest position.
    // A bound-but-unpressed key reads the same, so 0 is the correct answer
    // here rather than a missing one.
    vm.registerNative(C + "user_GetAxisVal(I)F",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty()) return Value::ofFlt(0.f);
            const int ax = a[0].asI();
            for (auto& p : ctrl().axisVal) if (p.first == ax) return Value::ofFlt(p.second);
            return Value::ofFlt(0.f);
        });

    vm.registerNative(C + "user_SetAxisSmooth(IFFFFF)I",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 6) return Value::ofInt(0);
            Smooth s{}; s.axis = a[0].asI(); s.set = true;
            for (int i = 0; i < 5; i++) s.f[i] = a[1 + i].asF();
            for (auto& e : ctrl().smooth)
                if (e.axis == s.axis) { e = s; return Value::ofInt(1); }
            ctrl().smooth.push_back(s);
            return Value::ofInt(1);
        });
    auto setPair = [](std::vector<std::pair<int,float>>& tbl) {
        return [&tbl](VM&, Value, std::vector<Value>& a) {
            if (a.size() < 2) return Value::nil();
            const int ax = a[0].asI();
            for (auto& p : tbl) if (p.first == ax) { p.second = a[1].asF(); return Value::nil(); }
            tbl.push_back({ax, a[1].asF()});
            return Value::nil();
        };
    };
    vm.registerNative(C + "user_SetAxisSpeed(IF)V", setPair(ctrl().speed));
    vm.registerNative(C + "user_SetAxisForce(IFF)V", setPair(ctrl().force));
}

// ---------------------------------------------------------------- Sound

struct SoundState {
    float volume[8] = {1,1,1,1,1,1,1,1};
    int   track = 0, musicSet = 0;
    bool  debugDump = false;
};
static SoundState& snd() { static SoundState s; return s; }
int soundTrack() { return snd().track; }

static void installSound(VM& vm) {
    const std::string S = "java.sound.Sound.";
    vm.registerNative(S + "setVolume(IF)V", [](VM&, Value, std::vector<Value>& a) {
        if (getenv("SLRR_SFX_TRACE")) std::printf("[sfx] setVolume %d %.2f\n", a.empty() ? -1 : a[0].asI(), a.size() > 1 ? a[1].asF() : 0.f);
        if (a.size() >= 2) {
            int ch = a[0].asI();
            if (ch >= 0 && ch < 8) {
                float v = a[1].asF();
                snd().volume[ch] = v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
                audioSetChannelVolume(ch, snd().volume[ch]);
            }
        }
        return Value::nil(); });
    vm.registerNative(S + "getVolume(I)F", [](VM&, Value, std::vector<Value>& a) {
        const int ch = a.empty() ? 0 : a[0].asI();
        return Value::ofFlt((ch >= 0 && ch < 8) ? snd().volume[ch] : 0.f); });
    vm.registerNative(S + "nextTrack()V", [](VM&, Value, std::vector<Value>&) {
        snd().track++; audioMusicNext(); return Value::nil(); });
    vm.registerNative(S + "prevTrack()V", [](VM&, Value, std::vector<Value>&) {
        if (snd().track > 0) snd().track--;
        audioMusicPrev(); return Value::nil(); });
    vm.registerNative(S + "changeMusicSet(I)V", [](VM&, Value, std::vector<Value>& a) {
        if (getenv("SLRR_SFX_TRACE")) std::printf("[sfx] changeMusicSet %d\n", a.empty() ? -1 : a[0].asI());
        if (!a.empty()) { snd().musicSet = a[0].asI(); snd().track = 0; audioMusicSet(a[0].asI()); }
        return Value::nil(); });
    vm.registerNative(S + "enableDebugDump(Ljava.util.resource.ResourceRef;)I",
        // The exe (0x00487F00) reads its argument and returns 0: there is no
        // dump behind it in the shipped engine.
        [](VM&, Value, std::vector<Value>&) {
            snd().debugDump = true; return Value::ofInt(0); });
}

// --------------------------------------------------------------- SfxRef
//
// nplay returns a voice handle the script later passes to stop(). Handing back
// a distinct id per call and honouring stop() on it is the part that matters;
// there is no mixer behind it.

// The rpk entry behind a sound reference (its record names the .wav).
const RpkEntry* sfxEntryOf(Obj* o) {
    if (!o) return nullptr;
    Obj* r = nodeReal(o);
    NodeState* n = r ? r->get<NodeState>() : nullptr;
    if (!n) n = o->get<NodeState>();
    if (!n || !n->ownerPack) return nullptr;
    const RpkPack* in = nullptr;
    return resourceDB().resolve(*static_cast<const RpkPack*>(n->ownerPack), n->ridId, &in);
}
struct SfxState { int next = 1; std::vector<int> playing; };
static SfxState& sfx() { static SfxState s; return s; }
size_t sfxPlayingCount() { return sfx().playing.size(); }

static void installSfxRef(VM& vm) {
    const std::string S = "java.util.resource.SfxRef.";
    vm.registerNative(S + "nplay(Ljava.lang.Vector3;FFFII)I",
        [](VM&, Value self, std::vector<Value>& a) {
            if (getenv("SLRR_SFX_TRACE")) {
                const RpkEntry* e = self.t == VT::Obj ? sfxEntryOf(self.o) : nullptr;
                float p[3] = {0, 0, 0};
                const bool hasPos = !a.empty() && a[0].t == VT::Obj && a[0].o;
                if (hasPos && a[0].o->cls) {
                    static const char* nm[3] = {"x", "y", "z"};
                    for (int k = 0; k < 3; k++) {
                        auto fi = a[0].o->cls->fieldSlot.find(nm[k]);
                        if (fi != a[0].o->cls->fieldSlot.end() && (size_t)fi->second < a[0].o->fields.size())
                            p[k] = a[0].o->fields[fi->second].asF();
                    }
                }
                std::string body = e ? e->body : "";
                for (char& c : body) if (c == '\n' || c == '\r') c = '|';
                std::printf("[sfx] nplay %s pos %s %.1f %.1f %.1f  f %.3f %.3f %.3f  i %d %d  {%s}\n",
                            e ? e->name.c_str() : "?", hasPos ? "at" : "none", p[0], p[1], p[2],
                            a.size() > 1 ? a[1].asF() : 0.f, a.size() > 2 ? a[2].asF() : 0.f, a.size() > 3 ? a[3].asF() : 0.f,
                            a.size() > 4 ? a[4].asI() : 0, a.size() > 5 ? a[5].asI() : 0, body.c_str());
            }
            // nplay(pos, range, volume, pitch, flags, ?): pos null = not
            // placed in the world; flags bit 0 = SFX_LOOP. The id it
            // returns is what stop() takes.
            int id = 0;
            if (const RpkEntry* e = self.t == VT::Obj ? sfxEntryOf(self.o) : nullptr) {
                const std::string file = e->sourceFile();
                if (!file.empty()) {
                    float p[3] = {0, 0, 0};
                    const bool placed = !a.empty() && a[0].t == VT::Obj && a[0].o && a[0].o->cls;
                    if (placed) {
                        static const char* nm[3] = {"x", "y", "z"};
                        for (int k = 0; k < 3; k++) {
                            auto fi = a[0].o->cls->fieldSlot.find(nm[k]);
                            if (fi != a[0].o->cls->fieldSlot.end() && (size_t)fi->second < a[0].o->fields.size())
                                p[k] = a[0].o->fields[fi->second].asF();
                        }
                    }
                    const float vol = a.size() > 2 ? a[2].asF() : 1.f;
                    const float pitch = a.size() > 3 ? a[3].asF() : 1.f;
                    const bool loop = a.size() > 4 && (a[4].asI() & 1);
                    id = audioPlay(file, vol, pitch > 0.f ? pitch : 1.f, loop, kAudioEffects,
                                   placed ? p : nullptr, a.size() > 1 ? a[1].asF() : 0.f);
                }
            }
            // Something has to come back that stop() can be handed.
            if (!id) id = 0x40000000 + sfx().next++;
            sfx().playing.push_back(id);
            return Value::ofInt(id); });
    vm.registerNative(S + "stop(I)V", [](VM&, Value, std::vector<Value>& a) {
        if (getenv("SLRR_SFX_TRACE")) std::printf("[sfx] stop %d\n", a.empty() ? -1 : a[0].asI());
        if (!a.empty()) {
            const int id = a[0].asI();
            audioStop(id);
            auto& v = sfx().playing;
            v.erase(std::remove(v.begin(), v.end(), id), v.end());
        }
        return Value::nil(); });
}

// ----------------------------------------------------------- PhysicsRef
//
// PhysicsRef extends ResourceRef, so it shares the scene node payload and its
// velocity fields - which is where getVel/getAngVel read from.
//
// Worth noting: the engine DECLARES getVel, getAngVel and setStatic native on
// this class but never registers them, so calling one aborts. Implementing
// them here makes the host strictly better behaved than the engine, not
// merely equal to it.

static void installPhysicsRef(VM& vm) {
    const std::string P = "java.util.resource.PhysicsRef.";
    auto mark = [](VM&, Value, std::vector<Value>&) { return Value::nil(); };
    vm.registerNative(P + "create(Ljava.util.resource.ResourceRef;ILjava.lang.String;)V", mark);
    vm.registerNative(P + "createSphere(Ljava.util.resource.ResourceRef;FLjava.lang.String;)V", mark);
    vm.registerNative(P + "setStatic(I)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            NodeState* n = nodeOf(self);
            if (n && !a.empty()) n->isStatic = a[0].asI() != 0;
            return Value::nil();
        });

    // createBox( parent, width, height, depth, name )
    //
    // Every gadget in the toolkit gets one of these and nothing else:
    //     phy.createBox( g, sty.rWidth, sty.rHeight, 0.001, string );
    //     phy.setMatrix( pos, null );
    //
    // It is an INPUT SURFACE, not a physics body - a millimetre deep, sized
    // to the Style, parented to the Group. Group's own comment says what
    // happens to it next:
    //
    //     //Input.cursor.addHandler( this ); ez nem kell, a physicsinstanceok
    //     //  automatikusan kuldenek uzenetek a szulonek!
    //
    // "not needed - the physics instances send the messages to the PARENT by
    // themselves." So the engine hit-tests these boxes and delivers
    // EVENT_CURSOR to the script instance of the node they hang under.
    //
    // Left as the no-op it was, every button in the game was unclickable,
    // and that is exactly what "it boots but there is no input method" looks
    // like from the outside.
    vm.registerNative(P + "createBox(Ljava.util.resource.ResourceRef;FFFLjava.lang.String;)V",
        [](VM& v, Value self, std::vector<Value>& a) {
            NodeState* n = nodeOf(self);
            if (!n) return Value::nil();
            if (!a.empty() && a[0].t == VT::Obj && a[0].o) {
                n->parent = a[0].o;
                if (NodeState* par = a[0].o->get<NodeState>())
                    par->children.push_back(self.o);
            }
            const float w = a.size() > 1 ? a[1].asF() : 0.f;
            const float h = a.size() > 2 ? a[2].asF() : 0.f;
            const float d = a.size() > 3 ? a[3].asF() : 0.f;
            // volSize is a HALF extent, which is how NodeState::inside reads
            // it, and the Style's rWidth/rHeight are full ones.
            n->volSize[0] = std::fabs(w) * 0.5f;
            n->volSize[1] = std::fabs(h) * 0.5f;
            n->volSize[2] = std::fabs(d) * 0.5f;
            n->vol = NodeState::Vol::Box;
            n->hitBox = true;
            // instantiated, so id() answers this box's own handle rather than
            // a resource id - Group.findGadget compares against g.phy.id().
            n->instantiated = true;
            n->assigned = true;
            if (a.size() > 4 && a[4].t == VT::Str && a[4].s) n->name = *a[4].s;
            gameRegisterHitBox(self.o);
            return Value::nil();
        });

    auto vel = [](bool angular) {
        return [angular](VM& v, Value self, std::vector<Value>&) {
            float out[3] = {0, 0, 0};
            physicsVelocityOf(self, angular, out);
            Class* c = v.find("java.lang.Vector3");
            if (!c) return Value::nil();
            Obj* o = v.alloc(c);
            static const char* n[3] = {"x", "y", "z"};
            for (int i = 0; i < 3; i++) {
                auto it = c->fieldSlot.find(n[i]);
                if (it != c->fieldSlot.end() && (size_t)it->second < o->fields.size())
                    o->fields[it->second] = Value::ofFlt(out[i]);
            }
            return Value::ofObj(o);
        };
    };
    vm.registerNative(P + "getVel()Ljava.lang.Vector3;", vel(false));
    vm.registerNative(P + "getVel(Ljava.lang.Vector3;)Ljava.lang.Vector3;", vel(false));
    vm.registerNative(P + "getAngVel()Ljava.lang.Vector3;", vel(true));
}

void installMiscNatives(VM& vm) {
    installController(vm);
    installSound(vm);
    installSfxRef(vm);
    installPhysicsRef(vm);
}

} // namespace slrr
