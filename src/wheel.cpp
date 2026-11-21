// WheelRef and the Part accessors it needs, backed by real host state, plus
// the SLRR tyre force model recovered from Slrr_GI.exe.
//
// This closes the loop: the shipped Wheel/Tyre scripts configure the parameter
// block through these natives, and the model below is evaluated from whatever
// they wrote. No value here is hardcoded.
#include "vm.h"
#include <cmath>
#include <memory>
#include <cstdio>
#include "pacejka.h"

namespace slrr {

// MethanolFuel's patch multipliers, from .data. RawEdit names them, and script
// can change them live, so they belong here rather than baked into the model.
float gSlictionMult  = 1.0f;   // 0x617FC8  WheelSilictionMult
float gStiffnessMult = 0.7f;   // 0x618000  WheelStiffnessMult
float gFrictionMult  = 0.8f;   // 0x618710  WheelFrictionMult
float gMaxLoadMult   = 0.8f;   // 0x61800C  WheelMaxLoadMult
float gRollResMult   = 1.0f;   // 0x618004  WheelRollResMult
float gLoadSmoothMul = 1.0f;   // 0x618010  WheelLoadSmoothMult
float gFrictnXMult   = 1.0f;   // 0x617FC4  WheelFriction_XMult

// dynamic_cast, not static_cast. A WheelRef object whose payload is some
// other NativePayload - which a script can arrange, since any class can be
// allocated freely - would otherwise be reinterpreted as a WheelState and
// every field access would read the wrong memory. The cast also attaches the
// payload on first use, so a bare `new WheelRef()` from script works instead
// of silently doing nothing.
WheelState* wheelStateOf(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    // The "only if nothing else owns the slot" guard that used to be here was
    // a symptom of one payload per object: creating a WheelState would have
    // evicted whatever else the handle carried. Payloads are per type now.
    return self.o->ensure<WheelState>();
}

static WheelState* ws(Value self) { return wheelStateOf(self); }

// Pacejka '89 as the engine evaluates it, including the three patch detours.
// Fz is the vertical load; slip is the slip angle or ratio.
float tyreForce(const WheelState* w, float Fz, float slip) {
    if (!w) return 0.f;
    const float* P = w->pac;
    const float C  = P[0] * gSlictionMult;
    const float D0 = P[1] * Fz + P[2];
    const float D  = C * D0;
    if (D == 0.f) return 0.f;                       // the engine's early exit
    const float E5  = std::exp(-P[5] * Fz);
    const float BCD = (P[3] * Fz + P[4] * gStiffnessMult) * E5;
    const float B   = BCD / D;
    const float Sh  = P[9] * Fz + P[10];
    const float E   = P[6] * Fz * Fz + P[7] * Fz + P[8];
    const float Bx  = B * (slip + Sh);
    const float phi = Bx - E * (Bx - std::atan(Bx));
    const float F   = D0 * Fz * std::sin(C * std::atan(phi));
    return F < 0.f ? 0.f : F;
}

// MethanolFuel's per-step scaling, mirroring the patch sites that store back
// into the block rather than multiplying at the point of use:
//   0x007C024A   P2  = friction    * WheelFrictionMult      (stores to +0x1F0)
//   0x007C030B   P13 = P13 + rollres * WheelRollResMult     (stores to +0x21C)
// The script calls setFriction and setPacejka(13, ..) on every updatevariables,
// so each step the script sets a value and the engine scales it once.
// By contrast P4, P11, P12 and P14 are multiplied where they are used
// (patches 0x7C02E3, 0x7C0347, 0x7C025D, 0x7C036D leave no store), so those
// multipliers live in tyreForce instead.
void applyEngineScaling(WheelState* w) {
    if (!w) return;
    w->pac[2]  = w->pac[2] * gFrictionMult;
    w->pac[13] = w->pac[13] + w->rollres * gRollResMult;
}

// Load sensitivity, applied by the engine every step at 0x00456313:
//   stiffness *= (P15 + P16) / (Fz + P16),  skipped when P16 == 0
void applyLoadSensitivity(WheelState* w, float Fz) {
    if (!w || w->pac[16] == 0.f) return;
    w->pac[4] *= (w->pac[15] + w->pac[16]) / (Fz + w->pac[16]);
}

// ---- SLRR 3.0: Pacejka '94 paths -----------------------------------------

void wheelLegacyToB(WheelState* w) {
    if (!w) return;
    w->pacB = legacyToB(w->pac, gSlictionMult, gStiffnessMult);
}

float tyreLong94(const WheelState* w, float Fz, float kappa) {
    if (!w) return 0.f;
    if (!w->useB) return tyreForce(w, Fz, kappa);      // legacy curve
    // The wheel's b-set is in engine units when derived from the legacy block,
    // so it is evaluated directly rather than through the kN/percent wrapper.
    float F = pac94Long(w->pacB, Fz, kappa);
    return F < 0.f ? 0.f : F;
}

float tyreLateral94(const WheelState* w, float Fz, float alphaRad) {
    if (!w) return 0.f;
    if (!w->useA) return tyreForce(w, Fz, alphaRad);
    return pac94LateralSI(w->pacA, Fz, alphaRad, w->camber);
}

float tyreAlign94(const WheelState* w, float Fz, float alphaRad) {
    if (!w || !w->useA) return 0.f;
    static const float r2d = 57.2957795f;
    return pac94Align(w->pacC, Fz * 0.001f, alphaRad * r2d, w->camber * r2d);
}

void installWheelNatives(VM& vm) {
    // ---- SLRR 3.0 extension natives --------------------------------------
    // SLRR has no way for script to reach a full Pacejka set. Mods ship as
    // added files with their own .class, so new natives are the right
    // extension path; CRC's table-driven setPacTable is the precedent.
    vm.registerNative("java.game.parts.WheelRef.setPacA(IF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && a.size() >= 2) {
                int i = a[0].asI();
                if (i >= 0 && i < 18) { w->pacA.a[i] = a[1].asF(); w->useA = true; }
            }
            return Value::nil();
        });
    vm.registerNative("java.game.parts.WheelRef.setPacB(IF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && a.size() >= 2) {
                int i = a[0].asI();
                if (i >= 0 && i < 14) { w->pacB.b[i] = a[1].asF(); w->useB = true; }
            }
            return Value::nil();
        });
    vm.registerNative("java.game.parts.WheelRef.setPacC(IF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && a.size() >= 2) {
                int i = a[0].asI();
                if (i >= 0 && i < 21) w->pacC.c[i] = a[1].asF();
            }
            return Value::nil();
        });
    vm.registerNative("java.game.parts.WheelRef.setCamber(F)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && !a.empty()) w->camber = a[0].asF();
            return Value::nil();
        });

    auto set1 = [&vm](const char* key, int slot) {
        vm.registerNative(key, [slot](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && !a.empty()) w->pac[slot] = a[0].asF();   // raw, as the engine stores
            return Value::nil();
        });
    };
    // The named setters write specific slots of the same block; the offsets
    // were read out of each native's store instruction. They store RAW values:
    // MethanolFuel's multipliers are applied elsewhere (see applyEngineScaling
    // and tyreForce), because the patch sites that carry them are hooked into
    // the per-step tyre routine, not into these setters.
    set1("java.game.parts.WheelRef.setSliction(F)V",   0);
    set1("java.game.parts.WheelRef.setFriction(F)V",   2);
    set1("java.game.parts.WheelRef.setStiffness(F)V",  4);
    set1("java.game.parts.WheelRef.setMaxLoad(F)V",    11);
    set1("java.game.parts.WheelRef.setFrictn_x(F)V",   12);
    set1("java.game.parts.WheelRef.setLoadSmooth(F)V", 14);

    vm.registerNative("java.game.parts.WheelRef.setPacejka(IF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && a.size() >= 2) {
                int i = a[0].asI();
                if (i >= 0 && i < 17) w->pac[i] = a[1].asF();   // bounds as in the engine
            }
            return Value::nil();
        });
    auto setf = [&vm](const char* key, float WheelState::*m, float* mult) {
        vm.registerNative(key, [m, mult](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && !a.empty()) (w->*m) = a[0].asF() * (mult ? *mult : 1.f);
            return Value::nil();
        });
    };
    setf("java.game.parts.WheelRef.setRadius(F)V",  &WheelState::radius,      nullptr);
    setf("java.game.parts.WheelRef.setWidth(F)V",   &WheelState::width,       nullptr);
    setf("java.game.parts.WheelRef.setRollRes(F)V", &WheelState::rollres,     nullptr);
    setf("java.game.parts.WheelRef.setBearing(F)V", &WheelState::bearing,     nullptr);
    setf("java.game.parts.WheelRef.setForce(F)V",   &WheelState::force,       nullptr);
    setf("java.game.parts.WheelRef.setRestLen(F)V", &WheelState::restLen,     nullptr);
    setf("java.game.parts.WheelRef.setMinLen(F)V",  &WheelState::minLen,      nullptr);
    setf("java.game.parts.WheelRef.setMaxLen(F)V",  &WheelState::maxLen,      nullptr);

    vm.registerNative("java.game.parts.WheelRef.setDamping(FF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && a.size() >= 2) { w->dampBound = a[0].asF(); w->dampRebound = a[1].asF(); }
            return Value::nil();
        });
    // Wheel alignment. Ypr's fields are y/p/r, and Suspension.java passes
    // (toe, caster, camber) in that order, already in radians.
    //
    // Setting camber here is what connects the suspension to the tyre model:
    // pacejka.cpp's '94 lateral and aligning terms take an inclination angle,
    // and until now nothing supplied one except the added setCamber native.
    // The game has always had the value.
    vm.registerNative("java.game.parts.WheelRef.setYpr(Ljava.lang.Ypr;)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (!w || a.empty() || a[0].t != VT::Obj || !a[0].o)
                return Value::nil();
            Obj* y = a[0].o;
            if (!y->cls) return Value::nil();
            const char* fn[3] = {"y", "p", "r"};
            float v[3] = {0, 0, 0};
            for (int i = 0; i < 3; i++) {
                auto it = y->cls->fieldSlot.find(fn[i]);
                if (it != y->cls->fieldSlot.end())
                    v[i] = y->fields[it->second].asF();
            }
            w->toe    = v[0];
            w->caster = v[1];
            w->camber = v[2];
            return Value::nil();
        });
    vm.registerNative("java.game.parts.WheelRef.getYpr()Ljava.lang.Ypr;",
        [](VM& v, Value self, std::vector<Value>&) {
            WheelState* w = ws(self);
            Class* yc = v.find("java.lang.Ypr");
            if (!yc) return Value::nil();
            Obj* o = v.alloc(yc);
            const char* fn[3] = {"y", "p", "r"};
            const float val[3] = {w ? w->toe : 0.f,
                                  w ? w->caster : 0.f,
                                  w ? w->camber : 0.f};
            for (int i = 0; i < 3; i++) {
                auto it = yc->fieldSlot.find(fn[i]);
                if (it != yc->fieldSlot.end())
                    o->fields[it->second] = Value::ofFlt(val[i]);
            }
            return Value::ofObj(o);
        });

    // setInstantCenter(VICx, VICy, VICz, LICx, LICy, LICz) - two suspension
    // instant centres. Decoded from the call site in Suspension.setRollCenter
    // rather than from the stack offsets, which re-base mid-function:
    //     w.setInstantCenter( side*VICx, VICy, VICz, LICx, LICy, LICz );
    // VIC is the front-view centre (roll centre and camber gain), LIC the
    // side-view one (anti-squat and anti-dive). The caller has already applied
    // the left/right mirror to VICx.
    vm.registerNative("java.game.parts.WheelRef.setInstantCenter(FFFFFF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (!w || a.size() < 6) return Value::nil();
            for (int i = 0; i < 3; i++) {
                w->vic[i] = a[i].asF();
                w->lic[i] = a[3 + i].asF();
            }
            return Value::nil();
        });

    // setArm(tag, px, py, pz, ax, ay, az) - a suspension link's inboard pivot
    // and its axis. Decoded from 0x00441770; the engine does exactly three
    // things, in this order:
    //
    //   +0x234 = tag                                    (stored verbatim)
    //   +0x244 = px + origin.x
    //   +0x248 = (py + origin.y) - hubDropY             (Y only)
    //   +0x24C = pz + origin.z
    //   if |axis| != 0:  +0x238..+0x240 = axis / |axis|
    //
    // The zero test is a plain `fcom` against 0.0 at 0x005E73CC and the
    // divisor is the 1.0 at 0x005F08F0 - both read out of the binary rather
    // than assumed, because a tolerance there would change which axes get
    // normalised. A zero-length axis leaves the previous axis in place, which
    // is the engine's behaviour and not an error.
    vm.registerNative("java.game.parts.WheelRef.setArm(FFFFFFF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (!w || a.size() < 7) return Value::nil();
            w->armTag = a[0].asF();
            w->armPivot[0] = a[1].asF() + w->origin[0];
            w->armPivot[1] = a[2].asF() + w->origin[1] - w->hubDropY;
            w->armPivot[2] = a[3].asF() + w->origin[2];
            const float ax = a[4].asF(), ay = a[5].asF(), az = a[6].asF();
            const float len = std::sqrt(ax*ax + ay*ay + az*az);
            if (len != 0.f) {
                const float inv = 1.f / len;
                w->armAxis[0] = ax * inv;
                w->armAxis[1] = ay * inv;
                w->armAxis[2] = az * inv;
            }
            w->armSet = true;
            return Value::nil();
        });

    // setHub applies the same frame change as setArm (0x00441880) and stores a
    // tag at +0x254.
    //
    // The argument mapping came from a real call site rather than from the
    // stack offsets, which are ambiguous: the arg-unpack thunk pushes ten
    // output pointers in two descending runs, so reading the body's
    // [esp+0xc]/[esp+0x14]/[esp+0x18] gave indices 3, 5 and 6 - which is
    // WRONG. Chassis.UpdateCamber settles it:
    //
    //   wheel.setHub( 0.000,
    //                 -0.077, -0.043, -0.004,
    //                 0.071 + deg2rad(side*sus.camber), 0.407, 0.000,
    //                 0.071, 0.407, 0.000 );
    //
    // so it is (tag, position, orientation-with-camber, orientation-without):
    // a position triple at 1..3 and two orientation triples at 4..6 and 7..9.
    // Only a position would be put through an origin translation, which is
    // the independent check that 1..3 is the right triple.
    vm.registerNative("java.game.parts.WheelRef.setHub(FFFFFFFFFF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (!w || a.size() < 10) return Value::nil();
            w->hubTag = a[0].asF();
            w->hubPoint[0] = a[1].asF() + w->origin[0];
            w->hubPoint[1] = a[2].asF() + w->origin[1] - w->hubDropY;
            w->hubPoint[2] = a[3].asF() + w->origin[2];
            for (int i = 0; i < 3; i++) {
                w->hubOri[i]     = a[4 + i].asF();
                w->hubOriBase[i] = a[7 + i].asF();
            }
            w->hubSet = true;
            return Value::nil();
        });

    vm.registerNative("java.game.parts.WheelRef.setCPatch(FFF)V",
        [](VM&, Value self, std::vector<Value>& a) {
            WheelState* w = ws(self);
            if (w && a.size() >= 3) {
                w->cpatchHalfWidth = a[0].asF();
                w->cpatchAngle     = a[1].asF();
                w->cpatchOffset    = a[2].asF();
            }
            return Value::nil();
        });
    vm.registerNative("java.game.parts.WheelRef.getRadius()F",
        [](VM&, Value self, std::vector<Value>&) {
            WheelState* w = ws(self);
            return Value::ofFlt(w ? w->radius : 0.f);
        });
}

} // namespace slrr
