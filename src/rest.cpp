// The natives no shipped class references.
//
// They were left as stubs on the grounds that an unused native is not worth
// inventing. For a MODDING project that reasoning is backwards: a mod can
// declare and call any of these, and a stub that silently returns a default is
// exactly the kind of quiet wrongness this host keeps finding elsewhere. So
// they are implemented where the behaviour is determinable, and where it is
// not they return a value that is identifiably "no answer" rather than a
// plausible one.
#include "vm.h"
#include "hostinput.h"
#include "vmsched.h"
#include "node.h"
#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include <functional>
#include <unordered_map>

namespace slrr {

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

// ----------------------------------------------------------- state blobs

struct ChassisExtra : NativePayload {
    float steerWheel[2] = {0, 0}, steerWheelRadius = 0.f;
    float cooling[3] = {0, 0, 0};
    std::vector<std::string> wheelDamage;
    float buck[4] = {0, 0, 0, 0};
    int   buckA = 0, buckB = 0;
};
struct PaintState : NativePayload { int painted = 0, lastColour = 0; };
struct PartExtra  : NativePayload {
    int renderType = 0, mesh = 0;
    std::vector<int> disabled;
    std::vector<std::pair<int, float[6]>> slotPose;
};

template <typename T> static T* ensure(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    T* p = self.o->get<T>();
    if (!p) { auto np = std::make_shared<T>(); p = np.get(); self.o->attach(np); }
    return p;
}

// ----------------------------------------------------- notifications
//
// Every addNotification the scripts register. Flat vector: there are a few
// dozen at most and they are walked once a frame.
static std::vector<Notification>& notes() {
    static std::vector<Notification> v;
    return v;
}
std::vector<Notification>& gameNotifications() { return notes(); }
void gameClearNotifications() { notes().clear(); }

// Test every trigger volume against the movers and fire EVENT_TRIGGER_ON the
// frame a mover enters one, EVENT_TRIGGER_OFF the frame it leaves. "Inside
// last frame" is per (notification, mover), so a car crossing the line fires
// once rather than every frame it spends in the sphere.
int gameTriggerStep(VM& vm, const std::vector<TriggerMover>& movers) {
    const int ON  = gameEventMaskFor(vm, "TRIGGER_ON");
    const int OFF = gameEventMaskFor(vm, "TRIGGER_OFF");
    int fired = 0;
    for (Notification& n : notes()) {
        if (!n.owner || !n.target || !n.owner->cls) continue;
        if (!(n.mask & (ON | OFF))) continue;
        const NodeState* t = n.target->get<NodeState>();
        if (!t || t->vol == NodeState::Vol::None) continue;
        for (const TriggerMover& m : movers) {
            const bool in = t->inside(m.pos);
            const bool was = n.inside.count(m.id) != 0;
            if (in == was) continue;
            if (in) n.inside.insert(m.id); else n.inside.erase(m.id);
            const int ev = in ? ON : OFF;
            if (!(n.mask & ev)) continue;
            Method* h = vm.resolve(n.owner->cls, n.handler,
                                   "(Ljava.util.resource.GameRef;ILjava.lang.String;)V");
            if (!h) continue;
            // The third argument is the ID OF WHAT ENTERED, as text - not
            // the trigger's own name. City.event_handlerRaceFinish settles
            // it: its first act is
            //     int who = name.token(0).intValue();
            //     if (who == player.car.id()) ...
            // so the string has to carry the car's handle, and passing the
            // trigger's name gave every handler a 0 that matched nobody.
            char idtext[24];
            std::snprintf(idtext, sizeof idtext, "%u", m.id);
            std::vector<Value> args{ Value::ofObj(n.target), Value::ofInt(ev),
                                     Value::ofStr(vm.intern(idtext)) };
            vm.invoke(h, Value::ofObj(n.owner), args);
            fired++;
        }
    }
    return fired;
}

// ----------------------------------------------------- the cursor
//
// Every UI hit box, in creation order. The toolkit makes one per gadget and
// never many, so a flat list walked on a click is the right shape.
static std::vector<Obj*>& hitBoxes() {
    static std::vector<Obj*> v;
    return v;
}
void gameRegisterHitBox(Obj* o) { if (o) hitBoxes().push_back(o); }
void gameClearHitBoxes() { hitBoxes().clear(); }
const std::vector<Obj*>& uiHitBoxList() { return hitBoxes(); }
static bool boxTakesCursor(VM& vm, const NodeState* s) {
    if (!s || !s->parent) return false;
    // A box under a hidden group or a dead viewport catches nothing. The
    // dealer's welcome Dialog went with its state, its viewport destroyed and
    // its Osd never hidden, and its full-screen shield button kept eating
    // every click on the garage's 3D view afterwards.
    if (!uiNodeVisible(vm, s->parent)) return false;
    const int cur = gameEventMaskFor(vm, "CURSOR");
    if (cur == 0) return true;
    const int mask = gameEventMaskOf(s->parent);
    if (mask >= 0 && (mask & cur) == 0) return false;
    // And the Osd above it. Osd.hide() does not touch the Groups: it calls
    // disableControl(), which is `clearEventMask( EVENT_ANY )` on the OSD.
    // Checking only the Group left a dismissed dialog catching clicks.
    if (s->parent->cls) {
        auto it = s->parent->cls->fieldSlot.find("osd");
        if (it != s->parent->cls->fieldSlot.end()
            && (size_t)it->second < s->parent->fields.size()) {
            const Value& ov = s->parent->fields[it->second];
            if (ov.t == VT::Obj && ov.o) {
                const int om = gameEventMaskOf(ov.o);
                if (om >= 0 && (om & cur) == 0) return false;
            }
        }
    }
    return true;
}

size_t gameHitBoxCount() {
    size_t n = 0;
    for (Obj* o : hitBoxes())
        if (const NodeState* s = o ? o->get<NodeState>() : nullptr)
            if (s->hitBox && !s->destroyed) n++;
    return n;
}

// The boxes that would actually take a click right now, which after a dialog
// has been dismissed is fewer than exist.
size_t gameLiveHitBoxCount(VM& vm) {
    size_t n = 0;
    for (Obj* o : hitBoxes()) {
        const NodeState* s = o ? o->get<NodeState>() : nullptr;
        if (!s || !s->hitBox || s->destroyed) continue;
        if (!boxTakesCursor(vm, s)) continue;
        n++;
    }
    return n;
}

// The box under a point, topmost first. A gadget's `pri` rides in z
// (convertTextCoordinates divides it by 1000), so the largest z wins - that
// is what the toolkit's comment "pri: higher overlaps lower" means.
// Whether a box's owning Group still wants cursor events. `Osd.hide()` does
// not destroy anything - it deactivates the Group, and Group.deactivate() is
//     active = 0; clearEventMask( EVENT_CURSOR );
// so the engine simply stops delivering to it. The host has to do the same,
// or a dismissed dialog keeps catching clicks from behind the one on top of
// it: after two dialogs the harness was clicking the first one's buttons.
// A box in full-screen node units. A box's own coordinates are relative to
// its Osd's viewport, so one inside a sub-viewport - every inventory panel is
// an Osd of its own on Viewport(15, top, left, w, h), its button at (0,0) -
// sat at the screen centre for the hit test, and no catalog or inventory item
// could be clicked. The mapping is the painter's (main.cpp): x by the
// viewport's centre and h/w, y by its centre alone.
void gameBoxScreen(VM& vm, Obj* o, const NodeState* s, float& cx, float& cy, float& hx, float& hy) {
    cx = s->volPos[0]; cy = s->volPos[1]; hx = s->volSize[0]; hy = s->volSize[1];
    const ViewportState* vs = s->parent ? uiNodeViewport(vm, s->parent) : nullptr;
    if (!vs) vs = uiNodeViewport(vm, o);
    if (!vs || !(vs->width > 1e-3f) || !(vs->height > 1e-3f)) return;
    if (vs->width > 0.999f && vs->height > 0.999f) return;
    const float sc = 1.469f, asp = 4.f / 3.f;
    const float ox = (vs->left + vs->width * 0.5f) * 2.f - 1.f;
    const float oy = 1.f - (vs->top + vs->height * 0.5f) * 2.f;
    const float k = vs->height / vs->width;
    cx = ox * sc * asp + s->volPos[0] * k;
    cy = oy * sc + s->volPos[1];
    hx = s->volSize[0] * k;
}

Obj* gameHitBoxAt(VM& vm, float x, float y) {
    Obj* best = nullptr;
    float bestZ = -1e30f, bestD = 1e30f;
    for (Obj* o : hitBoxes()) {
        NodeState* s = o ? o->get<NodeState>() : nullptr;
        if (!s || !s->hitBox || s->destroyed) continue;
        if (!boxTakesCursor(vm, s)) continue;
        float bx, by, bhx, bhy;
        gameBoxScreen(vm, o, s, bx, by, bhx, bhy);
        if (std::fabs(x - bx) > bhx) continue;
        if (std::fabs(y - by) > bhy) continue;
        // Ties on z go to the box whose centre is nearest, because the
        // toolkit's menu rows overlap: a Style 0.12 high lands on rows
        // 0.176 apart once the font correction has moved the label, so two
        // boxes cover the gap between them and "first one found" would send
        // every click in a menu to its top item.
        const float dx = (x - bx) / (bhx > 1e-6f ? bhx : 1.f);
        const float dy = (y - by) / (bhy > 1e-6f ? bhy : 1.f);
        const float d2 = dx * dx + dy * dy;
        // Pure depth, and NOT the viewport's priority. It is tempting to rank
        // by viewport the way drawing does, so that a modal dialog's shield
        // covers the menu behind it - and that breaks the main menu itself,
        // whose own shield lives in a higher viewport than its buttons and
        // would swallow every click. The engine picks the nearest box and
        // leaves modality to the script: an Osd that is not at the top of
        // Frontend.inputQueue ignores what it is sent (Osd.isFocused).
        if (s->volPos[2] > bestZ + 1e-6f
            || (std::fabs(s->volPos[2] - bestZ) <= 1e-6f && d2 < bestD)) {
            bestZ = s->volPos[2]; bestD = d2; best = o;
        }
    }
    return best;
}

// Deliver a cursor event to the box's PARENT, which is the Group. Group's
// own comment says why there is no handler registration to look up:
//
//     //Input.cursor.addHandler( this ); ez nem kell, a physicsinstanceok
//     //  automatikusan kuldenek uzenetek a szulonek!
//
// Group.handleEvent then reads the event code out of the param string and
// the box's id out of a token. Which token differs per event - 3 for
// LDOWN/LUP/HOVER/LEAVE, 2 for LCLICK, and LDROP wants three different ids -
// so the string here carries the id in BOTH places. That is shaped to
// satisfy every reader in Group.handleEvent rather than recovered from the
// engine, and it is the one piece of this path that is a guess.
// The cursor over the 3D world: an event to everyone who asked the mouse
// cursor (MouseCursor.addHandler) for EVENT_CURSOR, with the object under it
// as the source. `param` is the engine's own string - "ec cursor dest phy
// moved" for a hover, "ec cursor obj ox oy oz wx wy wz" for a click.
int gameWorldCursorEvent(VM& vm, Obj* source, const std::string& param) {
    const int cursorMask = gameEventMaskFor(vm, "CURSOR");
    int fired = 0;
    // Copy: a handler may add or remove notifications.
    const std::vector<Notification> snap = notes();
    for (const Notification& n : snap) {
        if (!n.owner || !n.owner->cls || !(n.mask & cursorMask)) continue;
        if (n.handler != "handleEvent") continue;
        Method* h = vm.resolve(n.owner->cls, "handleEvent",
                               "(Ljava.util.resource.GameRef;ILjava.lang.String;)V");
        if (!h) continue;
        std::vector<Value> args{ source ? Value::ofObj(source) : Value::nil(),
                                 Value::ofInt(cursorMask),
                                 Value::ofStr(vm.intern(param)) };
        vm.invoke(h, Value::ofObj(n.owner), args);
        fired++;
    }
    return fired;
}

int gameCursorEvent(VM& vm, float x, float y, int ec) {
    Obj* box = gameHitBoxAt(vm, x, y);
    if (!box) return 0;
    NodeState* bs = box->get<NodeState>();
    if (!bs || !bs->parent || !bs->parent->cls) return 0;
    if (getenv("SLRR_UI_TRACE"))
        std::printf("[cur] ec %d box %u parent %s\n", ec, bs->id(),
                    bs->parent->cls ? bs->parent->cls->name.c_str() : "?");
    Method* h = vm.resolve(bs->parent->cls, "handleEvent",
                           "(Ljava.util.resource.GameRef;ILjava.lang.String;)V");
    if (!h) return 0;
    const int cursorMask = gameEventMaskFor(vm, "CURSOR");
    char param[64];
    std::snprintf(param, sizeof param, "%d 0 %u %u 1", ec, bs->id(), bs->id());
    std::vector<Value> args{ Value::ofObj(box), Value::ofInt(cursorMask),
                             Value::ofStr(vm.intern(param)) };
    vm.invoke(h, Value::ofObj(bs->parent), args);
    return 1;
}

// A press and a release at the same point, which is what a tap is. The
// toolkit wants all three: LDOWN arms the gadget, LUP releases it, LCLICK is
// what actually runs the command.
// The command a gadget carries, after the toolkit has had the click.
//
// `Gadget.sendMessage` hands the command to the Osd's `globalHandler`, which
// a Dialog sets to itself. Running a whole Dialog to read one integer would
// be the long way round, so the host asks the Group which gadget was hit -
// through the toolkit's own `findGadget`, so the hit test, the press and the
// release are all still the script's - and reads the `cmd` field off it.
// Returns 0 when nothing was under the cursor or the gadget carries none.
int gameGadgetCommandAt(VM& vm, float x, float y) {
    Obj* box = gameHitBoxAt(vm, x, y);
    if (!box) return 0;
    NodeState* bs = box->get<NodeState>();
    if (!bs || !bs->parent || !bs->parent->cls) return 0;
    Method* fg = vm.resolve(bs->parent->cls, "findGadget",
                            "(I)Ljava.render.osd.Gadget;");
    if (!fg) return 0;
    std::vector<Value> fa{Value::ofInt((int32_t)bs->id())};
    const Value g = vm.invoke(fg, Value::ofObj(bs->parent), fa);
    if (g.t != VT::Obj || !g.o || !g.o->cls) return 0;
    auto it = g.o->cls->fieldSlot.find("cmd");
    if (it == g.o->cls->fieldSlot.end()) return 0;
    return g.o->fields[it->second].asI();
}

// Find the box whose gadget carries a particular command, and give back its
// centre. A harness that wants to press "OK" should press the thing the
// toolkit labelled OK, not a coordinate someone measured off a screenshot.
bool gameHitBoxWithCommand(VM& vm, int want, float* outX, float* outY) {
    // Full-screen boxes first: item panels number their buttons 0..n, and
    // `clickcmd 2` meant the menu's ENGINE, not the third catalog slot.
    for (int panelPass = 0; panelPass < 2; panelPass++)
    for (Obj* o : hitBoxes()) {
        NodeState* s = o ? o->get<NodeState>() : nullptr;
        if (!s || !s->hitBox || s->destroyed) continue;
        float bx, by, bhx, bhy;
        gameBoxScreen(vm, o, s, bx, by, bhx, bhy);
        const bool inPanel = bx != s->volPos[0] || by != s->volPos[1];
        if (inPanel != (panelPass == 1)) continue;
        if (gameGadgetCommandAt(vm, bx, by) != want) continue;
        if (outX) *outX = bx;
        if (outY) *outY = by;
        return true;
    }
    return false;
}

// A click dispatched on a task of its own. This is the shape the running
// game needs: a button's handler may reach Dialog.display(), which blocks
// until the player answers, and a handler called straight from the frame
// loop has nowhere to block - the host cannot return to its own loop from
// halfway down an interpreter stack. On a task it parks, the host draws the
// next frame with the dialog up, and the answer resumes it.
//
// The three events go on ONE task and in order, because that is one tap: the
// toolkit arms the gadget on LDOWN, releases it on LUP, and runs the command
// on LCLICK.
int gameCursorClickAsync(VM& vm, float x, float y) {
    if (schedOf(vm).onTask()) return gameCursorClick(vm, x, y);
    return schedOf(vm).spawnHost([&vm, x, y] {
        gameCursorEvent(vm, x, y, 1);
        gameCursorEvent(vm, x, y, 2);
        gameCursorEvent(vm, x, y, 5);
    }, "cursor click");
}

int gameCursorClick(VM& vm, float x, float y) {
    const int down = gameCursorEvent(vm, x, y, 1);   // EC_LDOWN
    const int up   = gameCursorEvent(vm, x, y, 2);   // EC_LUP
    const int clk  = gameCursorEvent(vm, x, y, 5);   // EC_LCLICK
    return down + up + clk;
}

// UI node space is not NDC. `Osd.convertTextCoordinates` scales a UI
// coordinate by SCALE_3D and the viewport, so a full screen runs to
// +-SCALE_3D*vpHeight down and +-SCALE_3D*vpAspect*vpWidth across. A tap
// arrives as a fraction of the window and has to land in those units.
void uiNodeScale(VM& vm, Obj* osd, float& sx, float& sy) {
    float sc = 1.469f, vpW = 1.f, vpH = 1.f, vpA = 1.3333333f;
    if (Class* c = vm.find("java.render.Osd")) {
        vm.runStaticInit(c);
        auto it = c->statics.find("SCALE_3D");
        if (it != c->statics.end()) sc = it->second.asF();
    }
    auto fld = [&](const char* n, float dflt) -> float {
        if (!osd || !osd->cls) return dflt;
        auto it = osd->cls->fieldSlot.find(n);
        if (it == osd->cls->fieldSlot.end()) return dflt;
        const Value& fv = osd->fields[it->second];
        return (fv.t == VT::Flt || fv.t == VT::Int) ? fv.asF() : dflt;
    };
    vpH = fld("vpHeight", 1.f);
    vpW = fld("vpWidth", 1.f);
    vpA = fld("vpAspect", 1.3333333f);
    if (!(vpH > 1e-4f)) vpH = 1.f;
    if (!(vpW > 1e-4f)) vpW = 1.f;
    if (!(vpA > 1e-4f)) vpA = 1.3333333f;
    sy = sc * vpH;
    sx = sc * vpA * vpW;
}

int gameCursorTap(VM& vm, float x01, float y01, float scaleX, float scaleY) {
    // Window fractions are y-DOWN from the top left; node space is y-up and
    // centred, which is the same flip convertTextCoordinates applies.
    const float x = (x01 * 2.f - 1.f) * scaleX;
    const float y = (1.f - y01 * 2.f) * scaleY;
    return gameCursorClick(vm, x, y);
}

void installRestNatives(VM& vm) {
    vm.gcAddRoots([](std::vector<Obj*>& objs, std::vector<const Value*>&) {
        objs.insert(objs.end(), hitBoxes().begin(), hitBoxes().end());
    });
    auto nop = [](VM&, Value, std::vector<Value>&) { return Value::nil(); };

    // ---- WheelRef: the remaining per-wheel inputs and readbacks -----------
    vm.registerNative("java.game.parts.WheelRef.setSteer(F)V",
        [](VM&, Value s, std::vector<Value>& a) {
            WheelState* w = wheelStateOf(s);
            if (w && !a.empty()) w->steer = a[0].asF();
            return Value::nil(); });
    vm.registerNative("java.game.parts.WheelRef.getSteer()F",
        [](VM&, Value s, std::vector<Value>&) {
            WheelState* w = wheelStateOf(s);
            return Value::ofFlt(w ? w->steer : 0.f); });
    vm.registerNative("java.game.parts.WheelRef.getDrive()F",
        [](VM&, Value s, std::vector<Value>&) {
            WheelState* w = wheelStateOf(s);
            return Value::ofFlt(w ? w->drive : 0.f); });
    vm.registerNative("java.game.parts.WheelRef.setBrake(F)V",
        [](VM&, Value s, std::vector<Value>& a) {
            WheelState* w = wheelStateOf(s);
            if (w && !a.empty()) w->brake = a[0].asF();
            return Value::nil(); });

    // ---- Part ------------------------------------------------------------
    vm.registerNative("java.game.parts.Part.setRenderType(I)I",
        [](VM&, Value s, std::vector<Value>& a) {
            PartExtra* p = ensure<PartExtra>(s);
            const int prev = p ? p->renderType : 0;
            if (p && !a.empty()) p->renderType = a[0].asI();
            return Value::ofInt(prev); });
    vm.registerNative("java.game.parts.Part.getRenderType()I",
        [](VM&, Value s, std::vector<Value>&) {
            PartExtra* p = ensure<PartExtra>(s);
            return Value::ofInt(p ? p->renderType : 0); });
    vm.registerNative("java.game.parts.Part.setMesh(I)I",
        [](VM&, Value s, std::vector<Value>& a) {
            PartExtra* p = ensure<PartExtra>(s);
            const int prev = p ? p->mesh : 0;
            if (p && !a.empty()) p->mesh = a[0].asI();
            return Value::ofInt(prev); });
    vm.registerNative("java.game.parts.Part.disableSlot(II)V",
        [](VM&, Value s, std::vector<Value>& a) {
            PartExtra* p = ensure<PartExtra>(s);
            if (p && !a.empty()) p->disabled.push_back(a[0].asI());
            return Value::nil(); });
    vm.registerNative("java.game.parts.Part.setSlotPos(ILjava.lang.Vector3;Ljava.lang.Ypr;)V", nop);

    // ---- Chassis ---------------------------------------------------------
    vm.registerNative("java.game.parts.bodypart.Chassis.setSteerWheel(FF)V",
        [](VM&, Value s, std::vector<Value>& a) {
            ChassisExtra* c = ensure<ChassisExtra>(s);
            if (c && a.size() >= 2) { c->steerWheel[0] = a[0].asF(); c->steerWheel[1] = a[1].asF(); }
            return Value::nil(); });
    vm.registerNative("java.game.parts.bodypart.Chassis.setSteerWheelRadius(F)V",
        [](VM&, Value s, std::vector<Value>& a) {
            ChassisExtra* c = ensure<ChassisExtra>(s);
            if (c && !a.empty()) c->steerWheelRadius = a[0].asF();
            return Value::nil(); });
    vm.registerNative("java.game.parts.bodypart.Chassis.setCooling(FFF)V",
        [](VM&, Value s, std::vector<Value>& a) {
            ChassisExtra* c = ensure<ChassisExtra>(s);
            if (c && a.size() >= 3) for (int i = 0; i < 3; i++) c->cooling[i] = a[i].asF();
            return Value::nil(); });
    vm.registerNative("java.game.parts.bodypart.Chassis.setWheelDamage(ILjava.lang.String;)V",
        [](VM&, Value s, std::vector<Value>& a) {
            ChassisExtra* c = ensure<ChassisExtra>(s);
            if (c && a.size() >= 2 && a[0].asI() >= 0) {
                const size_t i = (size_t)a[0].asI();
                if (c->wheelDamage.size() <= i) c->wheelDamage.resize(i + 1);
                c->wheelDamage[i] = a[1].s ? *a[1].s : std::string();
            }
            return Value::nil(); });
    vm.registerNative("java.game.parts.bodypart.Chassis.setBuck(IIFFFF)V",
        [](VM&, Value s, std::vector<Value>& a) {
            ChassisExtra* c = ensure<ChassisExtra>(s);
            if (c && a.size() >= 6) {
                c->buckA = a[0].asI(); c->buckB = a[1].asI();
                for (int i = 0; i < 4; i++) c->buck[i] = a[2 + i].asF();
            }
            return Value::nil(); });
    // What setWheelDamage last said about that wheel ("" = intact): the
    // scripts write the state and read it back to draw and price it.
    vm.registerNative("java.game.parts.bodypart.Chassis.getWheelDamage(I)Ljava.lang.String;",
        [](VM& v, Value s, std::vector<Value>& a) {
            ChassisExtra* c = ensure<ChassisExtra>(s);
            const int i = a.empty() ? -1 : a[0].asI();
            if (!c || i < 0 || (size_t)i >= c->wheelDamage.size()) return Value::ofStr(v.intern(""));
            return Value::ofStr(v.intern(c->wheelDamage[(size_t)i]));
        });
    vm.registerNative("java.game.parts.bodypart.Chassis.setHornSFX(Ljava.util.resource.ResourceRef;FI)V", nop);
    vm.registerNative("java.game.parts.bodypart.Chassis.setNitroSFX(Ljava.util.resource.ResourceRef;F)V", nop);

    // Chassis.getTorque is the car-level torque query. It reads the engine's
    // dyno, so it goes through the same curve DynoData holds - which means it
    // inherits that curve's status: exact interpolation over a modelled shape.
    vm.registerNative("java.game.parts.bodypart.Chassis.getTorque(FF)F",
        [](VM&, Value s, std::vector<Value>& a) {
            if (s.t != VT::Obj || !s.o || !s.o->cls) return Value::ofFlt(0.f);
            auto it = s.o->cls->fieldSlot.find("dynodata");
            if (it == s.o->cls->fieldSlot.end()) return Value::ofFlt(0.f);
            if ((size_t)it->second >= s.o->fields.size()) return Value::ofFlt(0.f);
            Value d = s.o->fields[it->second];
            if (d.t != VT::Obj || !d.o) return Value::ofFlt(0.f);
            return Value::ofFlt(dynoSample(d, a.empty() ? -1.f : a[0].asF(), false));
        });

    // getIndexedAddr(offset): in Slrr_GI.exe (0x007C04C2) the address of this
    // car's physics block plus `offset`, for RawEdit to read and write. Here
    // each chassis gets its own 64 KB window in RawEdit's address space
    // (0x40000000 + slot * 0x10000), so what a mod writes through it stays
    // with that car and reads back, and two cars never share a field. Which
    // engine field each offset was is not decoded (no shipped class calls
    // this), so nothing in the host physics reads these yet.
    vm.registerNative("java.game.parts.bodypart.Chassis.getIndexedAddr(I)I",
        [](VM&, Value s, std::vector<Value>& a) {
            static std::map<Obj*, uint32_t> slots;
            if (s.t != VT::Obj || !s.o) return Value::ofInt(0);
            auto it = slots.find(s.o);
            if (it == slots.end()) it = slots.emplace(s.o, (uint32_t)slots.size() + 1u).first;
            const uint32_t off = a.empty() ? 0u : ((uint32_t)a[0].asI() & 0xFFFFu);
            return Value::ofInt((int32_t)(0x40000000u + (it->second & 0x3FFFu) * 0x10000u + off));
        });

    // ---- Input: the same binding concept as java.io.Controller ------------
    vm.registerNative("java.io.Input.mapAxis(Ljava.util.resource.GameRef;IIIFFFF)V",
        [](VM& v, Value, std::vector<Value>& a) {
            if (a.size() >= 8) {
                std::vector<Value> fwd{ a[1], a[2], a[3], a[4], a[5], a[6], a[7] };
                v.callNative("java.io.Controller.user_Add(IIIFFFF)I", Value::nil(), fwd);
            }
            return Value::nil(); });
    vm.registerNative("java.io.Input.setAxisSmooth(Ljava.util.resource.GameRef;IFFFF)V",
        [](VM& v, Value, std::vector<Value>& a) {
            if (a.size() >= 6) {
                std::vector<Value> fwd{ a[1], a[2], a[3], a[4], a[5], Value::ofFlt(0.f) };
                v.callNative("java.io.Controller.user_SetAxisSmooth(IFFFFF)I",
                             Value::nil(), fwd);
            }
            return Value::nil(); });

    // ---- GroundRef: the rest of traffic, water and pedestrians -----------
    vm.registerNative("java.util.resource.GroundRef.setWater(FFF)V", nop);
    vm.registerNative("java.util.resource.GroundRef.setWater(Ljava.lang.Vector3;Ljava.lang.Vector3;FF)V", nop);
    vm.registerNative("java.util.resource.GroundRef.addWaterLimit(Ljava.lang.Vector3;Ljava.lang.Vector3;)V", nop);
    // addTrafficCar, addTrafficN, addTrafficP, remTrafficCar,
    // notifyTrafficCar and setTrafficCarBehaviour are implemented for real in
    // ground.cpp, against the road network and the simulation in traffic.cpp.
    //
    // They used to be forwarded from here to addTrafficP with a NIL position,
    // back when all three were bookkeeping and the position did not matter.
    // That forwarder is registered after installGroundNatives and silently
    // overrode it, so the demo's nine addTraffic calls - 450 cars between
    // them - each spawned exactly one car at the origin and none of them
    // moved. Nothing to do here but leave them alone.

    // addPedestrianType, remPedestrianType, setPedestrianDensityN and
    // pedestrianDistance are implemented in ground.cpp against the walkable
    // mesh in ped.cpp. Registering them here would override those, the same
    // way the traffic forwarders used to.

    // ---- ParticleSystem sources -----------------------------------------
    vm.registerNative("java.util.resource.ParticleSystem.setCounter(Ljava.lang.String;Ljava.lang.Vector3;F)V", nop);
    vm.registerNative("java.util.resource.ParticleSystem.setSource"
                      "(Ljava.lang.String;Ljava.lang.Vector3;FFLjava.lang.Vector3;FFFLjava.lang.String;)V", nop);
    vm.registerNative("java.util.resource.ParticleSystem.setDirectSource"
                      "(Ljava.lang.String;Ljava.lang.Vector3;FFLjava.lang.Vector3;FFFLjava.lang.String;)V", nop);

    // ---- Painter ---------------------------------------------------------
    auto paint = [](VM&, Value s, std::vector<Value>& a) {
        PaintState* p = ensure<PaintState>(s);
        if (p) { p->painted++; if (a.size() > 2) p->lastColour = a[2].asI(); }
        return Value::nil(); };
    vm.registerNative("java.game.Painter.doPaint(Ljava.util.resource.GameRef;IIIFFI)V", paint);
    // paintPart(target, 0xFF000000|colour): the part clicked (MODE_PAINTPART),
    // or, when the target is the car itself, every part on it.
    vm.registerNative("java.game.Painter.paintPart(Ljava.util.resource.GameRef;I)V",
        [paint](VM& v, Value s, std::vector<Value>& a) {
            paint(v, s, a);
            if (a.size() < 2 || a[0].t != VT::Obj || !a[0].o) return Value::nil();
            Obj* t = nodeReal(a[0].o); if (!t) t = a[0].o;
            const uint32_t c = (uint32_t)a[1].asI();
            std::function<void(Obj*, int)> walk = [&](Obj* o, int d) {
                NodeState* n = o ? o->get<NodeState>() : nullptr;
                setPartPaint(o, c);
                if (!n || d > 12) return;
                for (Obj* k : n->children) walk(k, d + 1);
            };
            NodeState* tn = t->get<NodeState>();
            if (tn && tn->nativeKind == "car") walk(t, 0);
            else setPartPaint(t, c);
            if (getenv("SLRR_PAINT_TRACE"))
                std::printf("[paint] part %s (%s kind '%s' rid %x) colour %06x%s\n", tn ? tn->name.c_str() : "?",
                            t->cls ? t->cls->name.c_str() : "?", tn ? tn->nativeKind.c_str() : "", tn ? tn->ridId : 0, c & 0xFFFFFF,
                            tn && tn->nativeKind == "car" ? " (whole car)" : "");
            return Value::nil();
        });
    vm.registerNative("java.game.Painter.xPaint(Ljava.util.resource.GameRef;)V", paint);

    // ---- GameType notifications -----------------------------------------
    //
    // addNotification(target, eventMask, sameMask, [filter,] handlerName):
    // "call <handlerName> on me when <target> raises any of <eventMask>".
    // The handler takes (GameRef source, int event, String name), which is
    // the shape of City.event_handlerRaceFinish and of every other
    // event_handler* in the corpus. Recording these is what lets a trigger
    // volume actually reach script code:
    //
    //     trRaceFinish = new Trigger(map, null, raceFinish,
    //                                "dayrace_finish_trigger");
    //     addNotification(trRaceFinish.trigger, EVENT_TRIGGER_ON, EVENT_SAME,
    //                     null, "event_handlerRaceFinish");
    //
    // and event_handlerRaceFinish is what ends a race and, in the demo, sends
    // the city round for another one.
    auto addNote = [](VM&, Value self, std::vector<Value>& a) {
        if (getenv("SLRR_NOTE_TRACE")) {
            std::printf("[note] self=%s args:", (self.t == VT::Obj && self.o
                        && self.o->cls) ? self.o->cls->name.c_str() : "?");
            for (const Value& v : a)
                std::printf("  t=%d i=%d%s", (int)v.t, v.asI(),
                            (v.t == VT::Str && v.s) ? (" \"" + *v.s + "\"").c_str()
                                                    : "");
            std::printf("\n");
        }
        if (self.t != VT::Obj || !self.o || a.empty()) return Value::nil();
        if (a[0].t != VT::Obj || !a[0].o) return Value::nil();
        Notification n;
        n.owner  = self.o;
        n.target = a[0].o;
        n.mask   = a.size() > 1 ? a[1].asI() : 0;
        // The handler is the LAST string argument, so both overloads work.
        for (size_t i = a.size(); i-- > 1;)
            if (a[i].t == VT::Str && a[i].s && !a[i].s->empty()) {
                n.handler = *a[i].s;
                break;
            }
        // A null handler means the owner's own handleEvent(GameRef, int,
        // String) - MouseCursor.addHandler registers that way, and it is how
        // the Mechanic and the Garage hear the cursor over the car.
        if (n.handler.empty()) n.handler = "handleEvent";
        gameNotifications().push_back(n);
        return Value::nil();
    };
    vm.registerNative("java.lang.GameType.addNotification(Ljava.util.resource.GameRef;IILjava.lang.String;)V", addNote);
    vm.registerNative("java.lang.GameType.addNotification(Ljava.util.resource.GameRef;IILjava.lang.String;Ljava.lang.String;)V", addNote);
    vm.registerNative("java.lang.GameType.remNotification(Ljava.util.resource.GameRef;I)V",
        [](VM&, Value, std::vector<Value>& a) {
            if (a.empty() || a[0].t != VT::Obj || !a[0].o) return Value::nil();
            auto& v = gameNotifications();
            v.erase(std::remove_if(v.begin(), v.end(),
                        [&](const Notification& n) { return n.target == a[0].o; }),
                    v.end());
            return Value::nil();
        });

    // Animation's constructor is in render.cpp with the rest of the class.

    // ---- networking: there is none ---------------------------------------
    // Reporting failure is the truthful answer and the one a caller can act
    // on; claiming success would strand script waiting for a session.
    auto netFail = [](VM&, Value, std::vector<Value>&) { return Value::ofInt(0); };
    vm.registerNative("java.lang.System.netHost()I", netFail);
    vm.registerNative("java.lang.System.netJoin()I", netFail);
    vm.registerNative("java.lang.System.netLeave()I", netFail);

    // ---- the two genuinely unknown ones ----------------------------------
    // Neither is referenced by any shipped class and neither name explains
    // itself. They answer 0 and are listed in the write-up as undecoded
    // rather than quietly given behaviour.
    // The cheat check. GameLogic keeps the cheat words shifted up one letter
    // ("cfhgpsnpofz" is begformoney); the garage's tune button calls this and
    // switches on the index: 0 letmeroc, 1 begformoney (+$100000),
    // 2 fastpromotion, 3 ilikecheating, 4 timemachine. -1 means no word was
    // typed, and the button opens the tuning screen as usual. (Answering 0
    // here ran letmeroc on every press.)
    vm.registerNative("java.game.GameLogic.kismajomCheck([Ljava.lang.String;)I",
        [](VM&, Value, std::vector<Value>& a) {
            std::string& typed = gameTypedHistory();
            if (a.empty() || a[0].t != VT::Arr || !a[0].a) return Value::ofInt(-1);
            const auto& words = a[0].a->v;
            for (size_t i = 0; i < words.size(); i++) {
                if (words[i].t != VT::Str || !words[i].s) continue;
                std::string w = *words[i].s;
                for (char& ch : w) ch = (char)std::tolower((unsigned char)(ch - 1));
                if (!w.empty() && typed.size() >= w.size()
                    && typed.compare(typed.size() - w.size(), w.size(), w) == 0) {
                    typed.clear();
                    return Value::ofInt((int)i);
                }
            }
            return Value::ofInt(-1);
        });
    // CentCur(?) - "centre cursor". Decoded from Slrr_GI.exe (0x00457E1A):
    // it looks up User32's GetWindowRect, takes the game window's rectangle
    // and calls SetCursorPos on its middle. The argument is not used; the
    // answer is SetCursorPos's.
    vm.registerNative("java.lang.RawEdit.CentCur(I)I",
        [](VM&, Value, std::vector<Value>&) { return Value::ofInt(hostInputCenterCursor() ? 1 : 0); });
}

} // namespace slrr
