// slrr_vm - load the shipped class corpus and execute a method.
//
//   slrr_vm <corpus-dir> [--validate] [class method [args...]]
#include "vm.h"
#include "vmsched.h"
#include "scene.h"
#include "shadow.h"
#include "hostinput.h"
#include "audio.h"
#include "progress.h"
#include "ground.h"
#include "traffic.h"
#include "ped.h"
#include "spline.h"
#include "drive.h"
#include "damage.h"
#include "window.h"
#include "glrender.h"
#include <thread>
#include "bot.h"
#include "rpk.h"
#include "scx.h"
#include "skeleton.h"
#include "map.h"
#include "rpkwrite.h"
#include "objlib.h"
#include "texture.h"
#include "raster.h"
#include "uirender.h"
#include "car.h"
#include "node.h"
#include "ground.h"
#include <map>
#include <functional>
#include <set>
#include "compat_dirent.h"
#include <sys/stat.h>
#include <cctype>
#include <cstdio>
#include <cmath>
#include <filesystem>
#include <memory>
#include <exception>
#include <csignal>
#include <new>
#ifdef _WIN32
#include <stdlib.h>
extern "C" __declspec(dllimport) unsigned int __stdcall SetErrorMode(unsigned int);
void slrrWinSelfStart(int& argc, char**& argv);   // (windows.h clashes with names here)
#endif
#include <algorithm>
#include <climits>
#include <utility>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include "pacejka.h"
#include "enginehost.h"
#include <vector>

using namespace slrr;

// The live physics multiplier RawEdit writes through; defined in wheel.cpp.
namespace slrr { extern float gSlictionMult; }

static void banner(VM& vm) {
    std::printf("classes loaded : %zu\n", vm.classCount());
    std::printf("natives        : %zu implemented, %zu stubbed (of %zu declared)\n",
                vm.implementedCount(), vm.stubCount(),
                vm.implementedCount() + vm.stubCount());
}

// TyreCalculations.setVars is pure arithmetic with a 54-case switch, if/else
// chains, field writes and one native. Its source ships with the game, so the
// expected values are known independently of this host.
static int validate(VM& vm) {
    const char* CN = "java.game.parts.rgearpart.reciprocatingrgearpart.TyreCalculations";
    Class* c = vm.find(CN);
    if (!c) { std::printf("FAIL: %s not found\n", CN); return 1; }
    vm.runStaticInit(c);
    Obj* o = vm.alloc(c);
    vm.runFieldInit(c, o);

    std::printf("\nfield initialisers (from the .java source):\n");
    const char* want[] = {"tyreWidth","aspectRatio","rimWidth","airPressure",
                          "weightOnWheel","index","vscf","ff","fr"};
    for (const char* f : want) {
        auto it = c->fieldSlot.find(f);
        if (it == c->fieldSlot.end()) { std::printf("  %-14s <missing>\n", f); continue; }
        Value v = o->fields[it->second];
        if (v.t == VT::Flt) std::printf("  %-14s %g\n", f, v.f);
        else                std::printf("  %-14s %d\n", f, v.asI());
    }

    Method* m = vm.resolve(c, "setVars", "(FFFFF)V");
    if (!m) { std::printf("FAIL: setVars not found\n"); return 1; }
    std::vector<Value> args = {
        Value::ofFlt(195.f),  // tyreWidth
        Value::ofFlt(55.f),   // aspectRatio
        Value::ofFlt(6.f),    // rimWidth  (inches, used as rim dia here)
        Value::ofFlt(1.f),    // airPressure
        Value::ofFlt(150.f)   // weightOnWheel
    };
    vm.invoke(m, Value::ofObj(o), args);

    // Expected values come from reference.py, an independent transcription of
    // the shipped TyreCalculations.java computed in float32. Nothing in that
    // reference touches this host or the bytecode.
    struct Expect { const char* name; const char* desc; double want; };
    const Expect gets[] = {
        {"getTyreHeight",        "()F",  96.651176},
        {"getTyreWidth",         "()F", 222.013077},
        {"getContactPatchWidth", "()F", 161.432831},
        {"getContactPatchArea",  "()F", 124.302956},
        {"getStiffnessRate",     "()F",  14.152514},
    };
    std::printf("\nsetVars(195, 55, 6, 1, 150) then:\n");
    std::printf("  %-22s %-14s %-14s %s\n", "method", "host", "reference", "rel.err");
    int bad = 0;
    for (const auto& g : gets) {
        Method* gm = vm.resolve(c, g.name, g.desc);
        std::vector<Value> none;
        Value r = gm ? vm.invoke(gm, Value::ofObj(o), none) : Value::nil();
        double got = r.asF();
        double rel = g.want != 0.0 ? std::fabs(got - g.want) / std::fabs(g.want) : 0.0;
        bool ok = rel < 1e-6;
        if (!ok) bad++;
        std::printf("  %-22s %-14.6f %-14.6f %.2e  %s\n",
                    g.name, got, g.want, rel, ok ? "ok" : "MISMATCH");
    }
    std::printf("\n%s\n", bad == 0
        ? "PASS - the host reproduces the published source to float precision"
        : "FAIL - see mismatches above");
    std::printf("\nnodes executed : %lld\n", vm.nodesExecuted);
    if (vm.nativeMisses()) {
        std::printf("unimplemented natives reached: %zu\n", vm.nativeMisses());
        for (auto& kv : vm.misses())
            std::printf("  %4d  %s\n", kv.second, kv.first.c_str());
    } else {
        std::printf("unimplemented natives reached: none\n");
    }
    return 0;
}

// Execute broadly across the corpus to measure how much of it the interpreter
// can already run: static initialisers, instance field initialisers, and every
// zero-argument method, under a per-method node budget.
static int smoke(VM& vm) {
    size_t nCls = 0, okInit = 0, failInit = 0, nCalled = 0, nBudget = 0;
    std::vector<std::string> classNames;
    for (auto& nm : vm.classNames()) classNames.push_back(nm);
    for (const auto& cn : classNames) {
        Class* c = vm.find(cn);
        if (!c) continue;
        nCls++;
        try {
            vm.runStaticInit(c);
            Obj* o = vm.alloc(c);
            vm.runFieldInit(c, o);
            okInit++;
            for (auto& m : c->methods) {
                if (m.isNative || m.tree == NOTREE) continue;
                if (m.name == "<init>") continue;
                if (m.desc.size() < 2 || m.desc[1] != ')') continue;   // 0 args
                nCalled++;
                vm.budgetHit = false;
                long long before = vm.nodesExecuted;
                vm.budget = before + 200000;
                std::vector<Value> none;
                vm.invoke(&m, Value::ofObj(o), none);
                if (vm.budgetHit) nBudget++;
            }
        } catch (...) {
            failInit++;
        }
    }
    vm.budget = 0;
    std::printf("\n=== corpus smoke test ===\n");
    std::printf("classes visited                : %zu\n", nCls);
    std::printf("initialised without throwing   : %zu\n", okInit);
    std::printf("threw during initialisation    : %zu\n", failInit);
    std::printf("zero-argument methods executed : %zu\n", nCalled);
    std::printf("hit the node budget (loops)    : %zu\n", nBudget);
    std::printf("total nodes executed           : %lld\n", vm.nodesExecuted);
    std::printf("\nunknown opcodes encountered: %zu distinct\n", vm.unknownOps.size());
    for (auto& kv : vm.unknownOps)
        std::printf("   0x%02X  %d\n", kv.first, kv.second);
    std::printf("\nunhandled 0x08 assignment forms: %zu distinct\n", vm.storeForms.size());
    for (auto& kv : vm.storeForms)
        std::printf("   sel %-3u  %d\n", kv.first, kv.second);
    std::printf("\nnatives reached but not registered at all: %zu\n", vm.nativeMisses());
    for (auto& kv : vm.misses())
        std::printf("   %6d  %s\n", kv.second, kv.first.c_str());

    // Which stubs were actually reached. This, not the declared list, is the
    // priority order for implementing the rest.
    std::vector<std::pair<int, std::string>> hot;
    for (auto& kv : vm.stubsHit()) hot.emplace_back(kv.second, kv.first);
    std::sort(hot.begin(), hot.end(),
              [](const std::pair<int,std::string>& a, const std::pair<int,std::string>& b) {
                  return a.first > b.first;
              });
    long long totalStubCalls = 0;
    for (auto& h : hot) totalStubCalls += h.first;
    std::printf("\nstubs actually reached: %zu of %zu, %lld calls\n",
                hot.size(), vm.stubCount(), totalStubCalls);
    std::printf("implement these next, in this order:\n");
    size_t shown = 0;
    for (auto& h : hot) {
        if (shown++ >= 25) { std::printf("   ... and %zu more\n", hot.size() - 25); break; }
        std::printf("   %6d  %s\n", h.first, h.second.c_str());
    }
    return 0;
}

// Vertical slice: let the shipped scripts configure a wheel, then evaluate the
// engine's own tyre model from whatever they wrote.
// --tyremod: run the installed Tyre.class's own SetupTyre for every compound
// through the WheelRef natives and print what reaches the wheel, so the
// physics mod's fit (mods/physics/tools/check_tyremod.py) is checked against
// what the compiled script really writes, not against its own arithmetic.
// One line per compound: compound, then every value the engine reads.
namespace slrr { bool rawEditPeek(uint32_t addr, uint32_t* word); }
static int tyremodDemo(VM& vm) {
    const char* TYRE = "java.game.parts.rgearpart.reciprocatingrgearpart.Tyre";
    Class* tc = vm.find(TYRE);
    Class* wr = vm.find("java.game.parts.WheelRef");
    Class* chc = vm.find("java.game.parts.bodypart.Chassis");
    if (!tc || !wr || !chc) { std::printf("Tyre, WheelRef or Chassis missing\n"); return 1; }
    vm.runStaticInit(tc);
    vm.runStaticInit(chc);
    Obj* chassis = vm.alloc(chc);
    Obj* ref = vm.alloc(wr);
    auto state = std::make_shared<WheelState>();
    ref->attach(state);
    vm.registerNative("java.game.parts.Part.getCarRef()Ljava.game.parts.Part;",
        [chassis](VM&, Value, std::vector<Value>&) { return Value::ofObj(chassis); });
    vm.registerNative("java.game.parts.bodypart.Chassis.getWheel(I)Ljava.game.parts.WheelRef;",
        [ref](VM&, Value, std::vector<Value>&) { return Value::ofObj(ref); });
    vm.registerNative("java.game.parts.Part.getWheelID()I",
        [](VM&, Value, std::vector<Value>&) { return Value::ofInt(0); });
    vm.registerNative("java.game.parts.Part.setMaxWear(F)V",
        [](VM&, Value, std::vector<Value>&) { return Value::nil(); });
    // 205/55 R16 on a 7" rim, 2.2 bar optimum, then run at 2.2 and 1.8 bar
    Method* setup = vm.resolve(tc, "SetupTyre", "(FFFFIF)V");
    Method* infl  = vm.resolve(tc, "SetInflation", "(FI)V");
    if (!setup || !infl) { std::printf("SetupTyre/SetInflation not found\n"); return 1; }
    const float pressures[2] = {2.2f, 1.8f};
    std::printf("# compound bar  P0..P16 (P2 after the engine's 0.8)\n");
    for (int rt = 0; rt < 4; rt++)
        for (float bar : pressures) {
            *state = WheelState();
            Obj* o = vm.alloc(tc);
            vm.runFieldInit(tc, o);
            std::vector<Value> a = {Value::ofFlt(205.f), Value::ofFlt(55.f), Value::ofFlt(16.f),
                                    Value::ofFlt(7.f), Value::ofInt(rt), Value::ofFlt(2.2f)};
            vm.invoke(setup, Value::ofObj(o), a);
            std::vector<Value> b = {Value::ofFlt(bar), Value::ofInt(1)};
            vm.invoke(infl, Value::ofObj(o), b);
            applyEngineScaling(state.get());
            std::printf("%d %.2f", rt, bar);
            for (int i = 0; i < 17; i++) std::printf(" %.9g", state->pac[i]);
            std::printf("\n");
        }
    // the force-feedback aligning block (0x60E0B0), as script left it
    std::printf("ffb");
    for (int i = 0; i < 11; i++) {
        uint32_t w;
        float f = 0.f;
        if (rawEditPeek(0x60E0B0 + 4 * i, &w)) std::memcpy(&f, &w, 4);
        else { std::printf(" -"); continue; }
        std::printf(" %.9g", f);
    }
    std::printf("\n");
    return 0;
}

static int wheelDemo(VM& vm) {
    const char* WHEEL = "java.game.parts.rgearpart.reciprocatingrgearpart.Wheel";
    Class* wc = vm.find(WHEEL);
    Class* wr = vm.find("java.game.parts.WheelRef");
    if (!wc || !wr) { std::printf("Wheel or WheelRef missing\n"); return 1; }

    vm.runStaticInit(wc);
    Obj* wheel = vm.alloc(wc);
    vm.runFieldInit(wc, wheel);

    // the WheelRef the part's getWheel() hands back, with real host state
    Obj* ref = vm.alloc(wr);
    auto state = std::make_shared<WheelState>();
    ref->attach(state);

    // Part.getWheel() is script, not a native: it does
    //     Part p = getCarRef();
    //     if (p instanceof Chassis) return ((Chassis)p).getWheel(getWheelID());
    // so implementing the natives underneath lets that real path run, which
    // exercises instanceof, a cast, and an invoke-by-name on the cast result.
    Class* chc = vm.find("java.game.parts.bodypart.Chassis");
    if (!chc) { std::printf("Chassis missing\n"); return 1; }
    vm.runStaticInit(chc);
    Obj* chassis = vm.alloc(chc);

    vm.registerNative("java.game.parts.Part.getCarRef()Ljava.game.parts.Part;",
        [chassis](VM&, Value, std::vector<Value>&) { return Value::ofObj(chassis); });
    vm.registerNative("java.game.parts.bodypart.Chassis.getWheel(I)Ljava.game.parts.WheelRef;",
        [ref](VM&, Value, std::vector<Value>&) { return Value::ofObj(ref); });
    vm.registerNative("java.game.parts.Part.getWheelID()I",
        [](VM&, Value, std::vector<Value>&) { return Value::ofInt(0); });
    vm.registerNative("java.game.parts.Part.partOnSlot(I)Ljava.game.parts.Part;",
        [](VM&, Value, std::vector<Value>&) { return Value::nil(); });  // no tyre fitted
    vm.registerNative("java.game.parts.Part.setMaxWear(F)V",
        [](VM&, Value, std::vector<Value>&) { return Value::nil(); });

    // R = 17 inch rim, W = 7 inch width, ET = 35 mm offset
    Method* setup = vm.resolve(wc, "SetupWheel", "(FFF)V");
    std::vector<Value> sa = {Value::ofFlt(17.f), Value::ofFlt(7.f), Value::ofFlt(35.f)};
    if (setup) vm.invoke(setup, Value::ofObj(wheel), sa);

    Method* upd = vm.resolve(wc, "updatevariables", "()V");
    std::vector<Value> none;
    if (upd) vm.invoke(upd, Value::ofObj(wheel), none);

    applyEngineScaling(state.get());

    std::printf("\nWheel.SetupWheel(17, 7, 35) then Wheel.updatevariables()\n");
    std::printf("executed out of the shipped .class files; every value below was\n");
    std::printf("written by the game's own script through the WheelRef natives.\n\n");
    std::printf("  parameter block at wheel+0x1E8 (setPacejka index space)\n");
    static const char* slotName[17] = {
        "sliction (C)", "-", "friction (D)", "-", "stiffness (BCD)", "-", "-", "-",
        "-", "-", "-", "max load", "frictn_x", "-", "load smooth",
        "load ref (P15)", "load falloff (P16)"};
    for (int i = 0; i < 17; i++)
        std::printf("    P%-2d  %-20s %g\n", i, slotName[i], state->pac[i]);
    std::printf("\n  geometry: radius %g m   width %g   rollres %g   bearing %g\n",
                state->radius, state->width, state->rollres, state->bearing);

    const float Fz = 4000.f;
    std::printf("\n  tyre force at Fz = %.0f N, from those parameters\n", Fz);
    std::printf("    %-10s %s\n", "slip", "Fy (N)");
    float peak = -1.f, peakAt = 0.f;
    for (float s = 0.f; s <= 0.8001f; s += 0.05f) {
        float F = tyreForce(state.get(), Fz, s);
        std::printf("    %-10.3f %.1f\n", s, F);
    }
    for (float s = 0.f; s < 1.5f; s += 0.0005f) {
        float F = tyreForce(state.get(), Fz, s);
        if (F > peak) { peak = F; peakAt = s; }
    }
    std::printf("\n  peak %.1f N at slip %.4f   (effective mu %.3f)\n",
                peak, peakAt, peak / Fz);
    std::printf("\n  P16 is %g, so load sensitivity is %s\n", state->pac[16],
                state->pac[16] == 0.f ? "disabled by the stock script"
                                      : "active");

    // The load-sensitivity law is the handling-balance knob, and the stock
    // fallback never sets it. It does NOT change peak grip: the peak of a
    // Magic Formula is D/Fz = P2, independent of B. What it changes is
    // cornering stiffness - the force produced at small slip angles - which is
    // what actually decides whether a car understeers or oversteers.
    std::printf("\n  --- load sensitivity: stiffness *= (P15+P16)/(Fz+P16) ---\n");
    std::printf("  Softer tyre (stiffness 12), P15 = 4000 N reference load.\n");
    std::printf("  Lateral force per newton of load, at a small slip of 0.03:\n\n");
    const float p16s[] = {0.f, 8000.f, 2000.f, 500.f};
    std::printf("  %-9s", "Fz (N)");
    for (float p : p16s)
        if (p == 0.f) std::printf("%-14s", "P16=0 (off)");
        else          std::printf("P16=%-10.0f", p);
    std::printf("\n");
    const float probeSlip = 0.03f;
    for (float Fz2 = 1000.f; Fz2 <= 7000.f; Fz2 += 1000.f) {
        std::printf("  %-9.0f", Fz2);
        for (float p16 : p16s) {
            WheelState t = *state;
            t.pac[2]  = 1.0f * 0.8f;
            t.pac[4]  = 12.0f;
            t.pac[15] = 4000.f;
            t.pac[16] = p16;
            applyLoadSensitivity(&t, Fz2);
            float F = tyreForce(&t, Fz2, probeSlip);
            std::printf("%-14.4f", F / Fz2);
        }
        std::printf("\n");
    }
    std::printf("\n  With P16 off the ratio is flat: doubling the load doubles the\n");
    std::printf("  force, so weight transfer is free and the car is neutral.\n");
    std::printf("  With P16 small the ratio falls steeply, so the loaded tyre\n");
    std::printf("  gives back less than its share. Which axle that happens on is\n");
    std::printf("  the difference between understeer and oversteer, and P15/P16\n");
    std::printf("  are the only parameters that control it.\n\n");

    std::printf("nodes executed : %lld\n", vm.nodesExecuted);
    if (vm.nativeMisses()) {
        std::printf("\nnatives still missing on this path:\n");
        for (auto& kv : vm.misses())
            std::printf("   %4d  %s\n", kv.second, kv.first.c_str());
    }
    return 0;
}

// Pacejka '94: prove the legacy form is already '94 longitudinal, then show
// what '94 adds that the legacy block cannot express.
static int pac94Demo(VM& vm) {
    const char* WHEEL = "java.game.parts.rgearpart.reciprocatingrgearpart.Wheel";
    Class* wc = vm.find(WHEEL);
    Class* wr = vm.find("java.game.parts.WheelRef");
    Class* chc = vm.find("java.game.parts.bodypart.Chassis");
    if (!wc || !wr || !chc) { std::printf("classes missing\n"); return 1; }

    vm.runStaticInit(wc);
    Obj* wheel = vm.alloc(wc);
    vm.runFieldInit(wc, wheel);
    Obj* ref = vm.alloc(wr);
    auto st = std::make_shared<WheelState>();
    ref->attach(st);
    vm.runStaticInit(chc);
    Obj* chassis = vm.alloc(chc);
    vm.registerNative("java.game.parts.Part.getCarRef()Ljava.game.parts.Part;",
        [chassis](VM&, Value, std::vector<Value>&) { return Value::ofObj(chassis); });
    vm.registerNative("java.game.parts.bodypart.Chassis.getWheel(I)Ljava.game.parts.WheelRef;",
        [ref](VM&, Value, std::vector<Value>&) { return Value::ofObj(ref); });

    Method* setup = vm.resolve(wc, "SetupWheel", "(FFF)V");
    std::vector<Value> sa = {Value::ofFlt(17.f), Value::ofFlt(7.f), Value::ofFlt(35.f)};
    if (setup) vm.invoke(setup, Value::ofObj(wheel), sa);
    Method* upd = vm.resolve(wc, "updatevariables", "()V");
    std::vector<Value> none;
    if (upd) vm.invoke(upd, Value::ofObj(wheel), none);
    applyEngineScaling(st.get());

    // ---- 1. the legacy block IS a '94 b-set ----------------------------
    WheelState leg = *st;                      // legacy path
    wheelLegacyToB(st.get());
    st->useB = true;                           // '94 path, mapped
    std::printf("\n=== 1. the shipped parameters, read as Pacejka '94 ===\n");
    std::printf("The script wrote the 17-slot block; this is that block mapped to\n");
    std::printf("a '94 b-set. The mapping is algebraic, not a fit.\n\n");
    static const char* bn[14] = {"b0  C shape","b1  peak, load slope","b2  peak, offset",
        "b3  BCD Fz^2","b4  BCD Fz","b5  BCD decay","b6  E Fz^2","b7  E Fz",
        "b8  E offset","b9  Sh load","b10 Sh offset","b11 Sv load","b12 Sv offset",
        "b13 E asymmetry"};
    for (int i = 0; i < 14; i++)
        std::printf("    %-24s %g\n", bn[i], st->pacB.b[i]);

    std::printf("\n    %-9s %-14s %-14s %s\n", "slip", "legacy", "'94 mapped", "rel.err");
    double worst = 0;
    for (float Fz = 500.f; Fz <= 8000.f; Fz += 250.f)
        for (float s = 0.f; s <= 0.6f; s += 0.005f) {
            float L = tyreForce(&leg, Fz, s);
            float N = tyreLong94(st.get(), Fz, s);
            double den = std::fabs(L) > 1e-6 ? std::fabs(L) : 1.0;
            worst = std::fmax(worst, std::fabs(L - N) / den);
        }
    for (float s = 0.f; s <= 0.3001f; s += 0.075f) {
        float L = tyreForce(&leg, 4000.f, s);
        float N = tyreLong94(st.get(), 4000.f, s);
        std::printf("    %-9.3f %-14.4f %-14.4f %.2e\n", s, L, N,
                    L != 0.f ? std::fabs(L-N)/std::fabs(L) : 0.0);
    }
    std::printf("\n    worst relative error, Fz 500..8000 N, slip 0..0.6: %.3e\n", worst);
    std::printf("    %s\n", worst < 1e-5
        ? "EXACT. SLRR is running Pacejka '94 longitudinal already."
        : "not exact");

    // ---- 2. load sensitivity without the hack --------------------------
    std::printf("\n=== 2. load sensitivity: the hack versus the real term ===\n");
    std::printf("The stock data sets b3 = b5 = 0, so grip per newton is flat and\n");
    std::printf("someone added stiffness *= (P15+P16)/(Fz+P16) to compensate.\n");
    std::printf("b5 does the same job properly, and keeps the peak honest.\n\n");
    std::printf("    %-9s %-18s %-18s %s\n", "Fz (N)",
                "stock (b3=b5=0)", "hack P16=2000", "'94 b5=0.00012");
    for (float Fz = 1000.f; Fz <= 7000.f; Fz += 1000.f) {
        // stock
        WheelState s0 = leg; s0.pac[4] = 12.f;
        float f0 = tyreForce(&s0, Fz, 0.03f) / Fz;
        // the hack
        WheelState s1 = leg; s1.pac[4] = 12.f; s1.pac[15] = 4000.f; s1.pac[16] = 2000.f;
        applyLoadSensitivity(&s1, Fz);
        float f1 = tyreForce(&s1, Fz, 0.03f) / Fz;
        // proper b5, normalised so the tyre is unchanged at 4000 N
        WheelState s2 = leg; s2.pac[4] = 12.f;
        wheelLegacyToB(&s2); s2.useB = true;
        migrateB94LoadSensitivity(s2.pacB, 4000.f, 0.00012f);
        float f2 = tyreLong94(&s2, Fz, 0.03f) / Fz;
        std::printf("    %-9.0f %-18.4f %-18.4f %.4f\n", Fz, f0, f1, f2);
    }
    std::printf("\n    All three agree at 4000 N by construction, and both the hack\n");
    std::printf("    and b5 fall away from it. The difference is that b5 is a real\n");
    std::printf("    tyre parameter with published values behind it, while P15/P16\n");
    std::printf("    are a patch invented to stand in for it.\n");
    std::printf("\n    Migration recipe for an existing mod tyre: map the block to a\n");
    std::printf("    b-set, choose b5, then scale b4 by exp(b5*FzRef) so the tyre is\n");
    std::printf("    unchanged at the reference load. No retuning of anything else.\n");

    // ---- 3. what '94 adds ----------------------------------------------
    std::printf("\n=== 3. what the legacy block cannot express ===\n");
    // a published road-tyre set: 195/60 HR15, Fz in kN, slip in degrees
    const float A[18] = {1.3f,-49,1216,1632,11,0.006f,-0.04f,-0.4f,0.003f,
                         -0.002f,0.16f,-11,0.045f,0.17f,-23.5f,0,0,0};
    const float Cc[21] = {2.46f,-2.77f,-2.9f,0,-3.6f,-0.1f,0.0004f,0.22f,-2.31f,
                          3.87f,0.0007f,-0.05f,-0.006f,0.33f,-0.04f,-0.4f,
                          0.092f,0.0114f,0,0,0};
    for (int i = 0; i < 18; i++) st->pacA.a[i] = A[i];
    for (int i = 0; i < 21; i++) st->pacC.c[i] = Cc[i];
    st->useA = true;
    std::printf("Using a published 195/60 HR15 a-set and c-set.\n\n");
    std::printf("  camber, at Fz=4000 N and 4 deg slip:\n");
    for (float g = -4.f; g <= 4.01f; g += 2.f) {
        st->camber = g * 0.0174532925f;
        std::printf("    %+5.1f deg -> Fy %8.1f N\n", g,
                    tyreLateral94(st.get(), 4000.f, 4.f * 0.0174532925f));
    }
    st->camber = 0.f;
    std::printf("\n  aligning moment, which the legacy model has no term for:\n");
    std::printf("    %-10s %-14s %s\n", "slip(deg)", "Fy (N)", "Mz (Nm)");
    for (float d = 0.f; d <= 12.01f; d += 2.f) {
        float r = d * 0.0174532925f;
        std::printf("    %-10.1f %-14.1f %.1f\n", d,
                    tyreLateral94(st.get(), 4000.f, r),
                    tyreAlign94(st.get(), 4000.f, r));
    }
    std::printf("\n    Mz peaks well before Fy and then collapses. That is the\n");
    std::printf("    pneumatic trail shortening as the contact patch saturates, and\n");
    std::printf("    it is what steering feel is made of.\n");

    std::printf("\nnodes executed : %lld\n", vm.nodesExecuted);
    return 0;
}

// Compare the shipped compounds against data-driven ones. The shipped values
// are traced from Tyre.SetupRubber + SetInflation, accounting for the named
// setters overwriting six of the setPacejka calls.
static int compoundsDemo(VM&, const std::string& tyreDir) {
    setTyreDir(tyreDir);
    const float Fz = 4000.f;

    struct Shipped { const char* name; float rigidity, sliction, loadsmooth; };
    const Shipped sh[] = {
        {"street (hard)",     1.000f, 0.695f, 2.500f},
        {"sport (medium)",    0.900f, 0.740f, 2.750f},
        {"supersport (soft)", 0.750f, 0.760f, 3.000f},
        {"drag radial",       0.550f, 0.720f, 2.000f},
    };
    const float slic_mul = 0.6f, fric_mul = 1.4f, par_15_mul = 4.f;
    const float cpw = 160.f, stiffrate = 14.15f;

    std::printf("\n=== shipped compounds, as the engine receives them ===\n");
    std::printf("%-20s %-8s %-9s %-9s %-10s %s\n",
                "compound", "C", "peak mu", "slide mu", "peak slip", "falls?");
    float lo = 1e30f, hi = -1e30f;
    for (const auto& s : sh) {
        float friction = 1.f / s.rigidity;
        friction = (1.3f + (friction - 1.f) * 0.35f) * 1.15f;   // the compression line
        float patch = 0.5f + 0.5f * (cpw / 250.f);
        WheelState w;
        w.pac[0]  = s.sliction * slic_mul * patch;      // setSliction  -> C
        w.pac[2]  = friction * patch * fric_mul * 0.8f; // setFriction  -> D
        w.pac[4]  = 20.f + stiffrate / 5.f;             // setStiffness
        w.pac[8]  = -2.0f;                              // the one surviving write
        w.pac[11] = 30000.f * 0.8f;
        w.pac[14] = -s.loadsmooth;
        w.pac[16] = 500.f;
        w.pac[15] = w.pac[16] * par_15_mul;
        applyLoadSensitivity(&w, Fz);
        float pk = -1e30f, at = 0.f;
        for (float t = 0.f; t <= 6.f; t += 0.0005f) {
            float f = tyreForce(&w, Fz, t);
            if (f > pk) { pk = f; at = t; }
        }
        float slide = tyreForce(&w, Fz, 50.f);
        bool falls = pk > slide * 1.01f;
        lo = std::fmin(lo, pk / Fz); hi = std::fmax(hi, pk / Fz);
        std::printf("%-20s %-8.3f %-9.3f %-9.3f %-10.3f %s\n",
                    s.name, w.pac[0], pk / Fz, slide / Fz, at,
                    falls ? "yes" : "NO");
    }
    std::printf("\nmu spread %.3f .. %.3f (%.0f%%), and not one of them falls.\n",
                lo, hi, (hi/lo - 1.f) * 100.f);
    std::printf("C is far below 1 on all four. For a Magic Formula the tail\n");
    std::printf("tends to D*sin(C*pi/2), so with C < 1 force rises monotonically\n");
    std::printf("and there is no limit to drive past.\n");

    // ---- data-driven ----------------------------------------------------
    const char* keys[] = {"winter","street_hard","sport_medium","semi_slick",
                          "touring_slick","racing_slick","drift","drag_radial"};
    std::printf("\n=== the ladder as tyre data, Pacejka '94 ===\n");
    std::printf("%-20s %-8s %-9s %-9s %-10s %-8s %s\n",
                "compound", "C", "peak mu", "slide mu", "peak deg", "falls?", "N/deg");
    bool any = false;
    lo = 1e30f; hi = -1e30f;
    for (const char* k : keys) {
        const TyreDef* d = getTyre(tyreDir, k);
        if (!d) { std::printf("%-20s  (no %s.tyre found in %s)\n", k, k, tyreDir.c_str()); continue; }
        any = true;
        WheelState w;
        applyTyre(&w, d);
        float pk = -1e30f, at = 0.f;
        for (float deg = 0.f; deg <= 40.f; deg += 0.01f) {
            float f = pac94Lateral(w.pacA, Fz * 0.001f, deg, 0.f);
            if (f > pk) { pk = f; at = deg; }
        }
        float slide = pac94Lateral(w.pacA, Fz * 0.001f, 90.f, 0.f);
        float stiff = (pac94Lateral(w.pacA, Fz*0.001f, 0.05f, 0.f)
                     - pac94Lateral(w.pacA, Fz*0.001f, -0.05f, 0.f)) / 0.1f;
        lo = std::fmin(lo, pk / Fz); hi = std::fmax(hi, pk / Fz);
        std::printf("%-20s %-8.3f %-9.3f %-9.3f %-10.2f %-8s %.0f\n",
                    k, w.pacA.a[0], pk / Fz, slide / Fz, at,
                    pk > slide * 1.01f ? "yes" : "NO", stiff);
    }
    if (!any) {
        std::printf("\nNo .tyre files found. Generate them with tools/tyrefit.py,\n");
        std::printf("or pass the directory: --compounds <dir>\n");
        return 1;
    }
    std::printf("\nmu spread %.3f .. %.3f (%.0f%%), every one peaks and lets go,\n",
                lo, hi, (hi/lo - 1.f) * 100.f);
    std::printf("and cornering stiffness now differs by compound instead of being\n");
    std::printf("fixed by tyre geometry alone.\n");

    std::printf("\n=== load sensitivity, from a1, with no P15/P16 ===\n");
    const TyreDef* d = getTyre(tyreDir, "sport_medium");
    if (d) {
        WheelState w; applyTyre(&w, d);
        std::printf("%-10s %-10s %-10s %s\n", "Fz (kN)", "peak mu", "peak deg", "N/deg");
        for (float fz = 1.f; fz <= 8.01f; fz += 1.f) {
            float pk = -1e30f, at = 0.f;
            for (float deg = 0.f; deg <= 40.f; deg += 0.01f) {
                float f = pac94Lateral(w.pacA, fz, deg, 0.f);
                if (f > pk) { pk = f; at = deg; }
            }
            float st = (pac94Lateral(w.pacA, fz, 0.05f, 0.f)
                      - pac94Lateral(w.pacA, fz, -0.05f, 0.f)) / 0.1f;
            std::printf("%-10.1f %-10.3f %-10.2f %.0f\n", fz, pk/(fz*1000.f), at, st);
        }
        std::printf("\nGrip falls and the peak moves later as load rises, which is what\n");
        std::printf("a real tyre does. Both come out of a1; nothing is bolted on.\n");
    }
    return 0;
}


// ---------------------------------------------------------------- --sys
//
// Exercises the system natives, and in particular CHECKS THE FILE STRING
// FORMAT AGAINST A FILE THE ENGINE ITSELF WROTE. The format was recovered by
// disassembling write(String) at 0x00485FD0 - `repnz scasb` with ecx=-1 then
// `not ecx` yields strlen+1 - so the stored u32 count includes the NUL. That
// is a claim about someone else's binary, so it gets tested rather than
// trusted: save/controls/active_control_set is an engine-written file whose
// device names are stored this way.
static int sysDemo(VM& vm, const std::string& root) {
    std::printf("\n=== system natives ===\n");
    int fails = 0;

    // --- the string format, read back out of engine-written data
    const std::string probe = root + "/save/controls/active_control_set";
    std::FILE* fp = std::fopen(probe.c_str(), "rb");
    if (!fp) {
        std::printf("string format : SKIP (no %s)\n", probe.c_str());
    } else {
        // SDAT header, then CTRL chunk: u32 size, u32 count, then count
        // strings in the File.write(String) encoding.
        char magic[4] = {0};
        if (std::fread(magic, 1, 4, fp) != 4 || std::memcmp(magic, "SDAT", 4)) {
            std::printf("string format : SKIP (not SDAT)\n");
            std::fclose(fp);
        } else {
            // SDAT(4) version(4) CTRL(4) chunksize(4) = 16, then the count,
            // then the strings. Seeking to 20 instead read the first string's
            // length as the count and desynchronised the whole walk.
            std::fseek(fp, 16, SEEK_SET);
            uint32_t n = 0;
            if (std::fread(&n, 4, 1, fp) != 1) n = 0;
            std::printf("device names in %s (%u expected):\n",
                        "save/controls/active_control_set", n);
            uint32_t good = 0;
            for (uint32_t i = 0; i < n && i < 64; i++) {
                uint32_t len = 0;
                if (std::fread(&len, 4, 1, fp) != 1) break;
                if (len == 0 || len > 4096) break;
                std::string buf(len, '\0');
                if (std::fread(&buf[0], 1, len, fp) != len) break;
                // The decisive test: the last byte must be the NUL that the
                // count includes. If the engine stored a bare strlen, this
                // byte would be the first character of the next field.
                const bool nulTerminated = buf[len - 1] == '\0';
                buf.resize(len - 1);
                std::printf("  len=%-3u %-36s %s\n", len, buf.c_str(),
                            nulTerminated ? "ok" : "FAIL: no NUL at len-1");
                if (nulTerminated && buf.size() + 1 == len) good++;
                else fails++;
            }
            std::fclose(fp);
            // Reading nothing is not a pass. An earlier version reported
            // CONFIRMED on 0/12 strings because the loop broke out without
            // recording a failure.
            if (n == 0 || good != n) fails++;
            std::printf("string format : %s (%u/%u strings)\n",
                        (n && good == n)
                            ? "len = strlen+1, NUL included - CONFIRMED"
                            : "MISMATCH", good, n);
        }
    }

    // --- round-trip through the host's own writer and reader
    Class* fc = vm.find("java.io.File");
    if (fc) {
        const char* cases[] = {"", "a", "tyres/street.tyre",
                               "Controller (XBOX 360 For Windows)"};
        std::string tmp = root + "/_slrrvm_strtest.bin";
        std::FILE* w = std::fopen(tmp.c_str(), "wb");
        if (w) {
            for (const char* c : cases) {
                uint32_t len = (uint32_t)std::strlen(c) + 1;
                std::fwrite(&len, 4, 1, w);
                std::fwrite(c, 1, len, w);
            }
            std::fclose(w);
            std::FILE* r = std::fopen(tmp.c_str(), "rb");
            int rt = 0;
            for (const char* c : cases) {
                uint32_t len = 0;
                if (std::fread(&len, 4, 1, r) != 1) break;
                std::string buf(len, '\0');
                if (std::fread(&buf[0], 1, len, r) != len) { fails++; break; }
                size_t z = buf.find('\0');
                if (z != std::string::npos) buf.resize(z);
                if (buf == c) rt++; else fails++;
            }
            std::fclose(r);
            std::remove(tmp.c_str());
            std::printf("round-trip    : %d/%d strings\n", rt, 4);
        }
    }

    // --- FindFile over the corpus itself
    Class* ff = vm.find("java.io.FindFile");
    if (ff) {
        Obj* o = vm.alloc(ff);
        Method* first = vm.resolveByName(ff, "first", 2);
        Method* next  = vm.resolveByName(ff, "next", 0);
        if (first && next) {
            std::vector<Value> a{Value::ofStr(vm.intern(root + "/save/*")),
                                 Value::ofInt(1)};
            Value r = vm.invoke(first, Value::ofObj(o), a);
            int count = 0;
            std::printf("FindFile      : ");
            while (r.t == VT::Str && r.s && count < 16) {
                std::printf("%s%s", count ? ", " : "", r.s->c_str());
                count++;
                std::vector<Value> none;
                r = vm.invoke(next, Value::ofObj(o), none);
            }
            std::printf("%s (%d dirs)\n", count ? "" : "(none)", count);
            if (count == 0) fails++;
        }
    }

    // --- Thread: scheduled, not run-to-completion
    //
    // This check used to assert that isAlive() was 0 immediately after
    // start(), because the old implementation ran run() to completion inside
    // start(). That assertion encoded the limitation rather than the engine's
    // behaviour: in the engine start() returns while the thread is still
    // runnable. Now it must be alive after start() and dead after it has been
    // given the processor and its run() has returned.
    Class* tc = vm.find("java.lang.Thread");
    if (tc) {
        Obj* o = vm.alloc(tc);
        vm.runFieldInit(tc, o);
        Method* st = vm.resolveByName(tc, "start", 0);
        Method* al = vm.resolveByName(tc, "isAlive", 0);
        if (st && al) {
            std::vector<Value> none;
            vm.invoke(st, Value::ofObj(o), none);
            std::vector<Value> none2;
            const int aliveAfterStart = vm.invoke(al, Value::ofObj(o), none2).asI();
            // One slice is enough: a bare java.lang.Thread has no overridden
            // run(), so the task finds nothing to call and finishes at once.
            schedOf(vm).tick(1.0f / 60.0f);
            std::vector<Value> none3;
            const int aliveAfterTick = vm.invoke(al, Value::ofObj(o), none3).asI();
            const bool ok = aliveAfterStart == 1 && aliveAfterTick == 0;
            std::printf("Thread        : isAlive after start=%d, after a slice=%d"
                        "  %s\n", aliveAfterStart, aliveAfterTick,
                        ok ? "ok (scheduled, then reaped)"
                           : "FAIL: expected 1 then 0");
            if (!ok) fails++;
        }
    }

    // --- setArm: axis normalised, and the hub drop applied to Y ONLY
    Class* wr = vm.find("java.game.parts.WheelRef");
    if (wr) {
        Obj* o = vm.alloc(wr);
        Method* sa = vm.resolveByName(wr, "setArm", 7);
        if (!sa) std::printf("setArm        : SKIP (unresolved)\n");
        if (sa) {
            WheelState* w = o->get<WheelState>();
            if (!w) {
                // force the payload into existence through any setter
                Method* sr = vm.resolveByName(wr, "setRadius", 1);
                if (sr) {
                    std::vector<Value> ra{Value::ofFlt(0.3f)};
                    vm.invoke(sr, Value::ofObj(o), ra);
                }
                w = o->get<WheelState>();
            }
            if (!w) std::printf("setArm        : SKIP (no WheelState payload)\n");
            if (w) {
                w->origin[0] = 1.f; w->origin[1] = 2.f; w->origin[2] = 3.f;
                w->hubDropY = 0.5f;
                std::vector<Value> aa{
                    Value::ofFlt(7.f),                       // tag
                    Value::ofFlt(10.f), Value::ofFlt(20.f), Value::ofFlt(30.f),
                    Value::ofFlt(3.f),  Value::ofFlt(0.f),  Value::ofFlt(4.f)};
                vm.invoke(sa, Value::ofObj(o), aa);
                const float alen = std::sqrt(w->armAxis[0]*w->armAxis[0]
                                           + w->armAxis[1]*w->armAxis[1]
                                           + w->armAxis[2]*w->armAxis[2]);
                // (3,0,4) has length 5, so the unit axis is (0.6, 0, 0.8).
                const bool axisOk = std::fabs(alen - 1.f) < 1e-6f
                                 && std::fabs(w->armAxis[0] - 0.6f) < 1e-6f
                                 && std::fabs(w->armAxis[2] - 0.8f) < 1e-6f;
                // X and Z take the origin only; Y also loses hubDropY.
                const bool ptOk = std::fabs(w->armPivot[0] - 11.0f) < 1e-6f
                               && std::fabs(w->armPivot[1] - 21.5f) < 1e-6f
                               && std::fabs(w->armPivot[2] - 33.0f) < 1e-6f;
                std::printf("setArm axis   : (%.3f, %.3f, %.3f) |a|=%.6f %s\n",
                            w->armAxis[0], w->armAxis[1], w->armAxis[2],
                            alen, axisOk ? "ok" : "FAIL");
                std::printf("setArm pivot  : (%.2f, %.2f, %.2f) %s\n",
                            w->armPivot[0], w->armPivot[1], w->armPivot[2],
                            ptOk ? "ok (Y drop applied to Y only)" : "FAIL");
                if (!axisOk) fails++;
                if (!ptOk) fails++;

                // A zero-length axis must leave the previous one alone - the
                // engine skips the whole normalisation block rather than
                // writing zeros or dividing by zero.
                std::vector<Value> za{
                    Value::ofFlt(7.f),
                    Value::ofFlt(0.f), Value::ofFlt(0.f), Value::ofFlt(0.f),
                    Value::ofFlt(0.f), Value::ofFlt(0.f), Value::ofFlt(0.f)};
                vm.invoke(sa, Value::ofObj(o), za);
                const bool kept = std::fabs(w->armAxis[0] - 0.6f) < 1e-6f;
                std::printf("setArm zero   : axis %s\n",
                            kept ? "preserved, no divide by zero - ok"
                                 : "FAIL: clobbered");
                if (!kept) fails++;
            }
        }
    }

    // --- per-axle compounds: front and rear must actually differ
    Class* ch = vm.find("java.game.parts.bodypart.Chassis");
    if (ch) {
        Obj* co = vm.alloc(ch);
        // loadTyreSet is an SLRR 3.0 addition, so the shipped Chassis.class
        // does not declare it and resolveByName cannot find it. It becomes
        // script-callable when a mod ships a Chassis.class declaring
        //     public native int loadTyreSet(String a0);
        // which is the same drag-and-drop route loadTyre takes. Called here
        // through the registry so it can be tested before that exists.
        const char* ltsKey = "java.game.parts.bodypart.Chassis"
                             ".loadTyreSet(Ljava.lang.String;)I";
        const bool lts = vm.hasNative(ltsKey);
        Method* gw  = vm.resolveByName(ch, "getWheel", 1);
        Method* gwc = vm.resolveByName(ch, "getWheels", 0);
        if (!lts) std::printf("axle set      : SKIP (native not registered)\n");
        if (lts && gw && gwc) {
            std::vector<Value> none;
            const int nw = vm.invoke(gwc, Value::ofObj(co), none).asI();
            std::vector<Value> sa{Value::ofStr(
                vm.intern("racer/racer_drift_ken_maeda"))};
            const int n = vm.callNative(ltsKey, Value::ofObj(co), sa).asI();
            std::printf("axle set      : %d of %d wheels loaded\n", n, nw);
            if (n != 4) { fails++; }
            else {
                // Index 0/1 are the front axle and 2/3 the rear - established
                // from Chassis.UpdateCamber, which assigns front camber to
                // exactly 0 and 1.
                //
                // Compare the WHOLE a and b sets, not one coefficient. An
                // earlier version of this test compared a0 alone and reported
                // FAIL on a correct split, because this car's axles share
                // every lateral coefficient and differ only in the
                // longitudinal set - b0 is 1.30 front, 1.35 rear, and b2 is
                // 1450 front, 1400 rear.
                WheelState* axle[2] = {nullptr, nullptr};
                for (int i = 0; i < 4; i += 2) {
                    std::vector<Value> ia{Value::ofInt(i)};
                    Value wv = vm.invoke(gw, Value::ofObj(co), ia);
                    if (wv.t == VT::Obj && wv.o)
                        axle[i / 2] =
                            wv.o->get<WheelState>();
                }
                bool split = false;
                int firstDiff = -1;
                const char* which = "";
                if (axle[0] && axle[1]) {
                    for (int k = 0; k < 18 && !split; k++)
                        if (axle[0]->pacA.a[k] != axle[1]->pacA.a[k]) {
                            split = true; firstDiff = k; which = "a";
                        }
                    for (int k = 0; k < 14 && !split; k++)
                        if (axle[0]->pacB.b[k] != axle[1]->pacB.b[k]) {
                            split = true; firstDiff = k; which = "b";
                        }
                }
                if (split)
                    std::printf("axle split    : ok - %s%d differs, "
                                "front %.4g vs rear %.4g\n",
                                which, firstDiff,
                                which[0] == 'a'
                                    ? axle[0]->pacA.a[firstDiff]
                                    : axle[0]->pacB.b[firstDiff],
                                which[0] == 'a'
                                    ? axle[1]->pacA.a[firstDiff]
                                    : axle[1]->pacB.b[firstDiff]);
                else
                    std::printf("axle split    : FAIL - axles identical\n");
                if (!split) fails++;
            }
        }
    }

    // --- camber reaches the tyre model through setYpr
    //
    // The point of this test: camber was never missing from SLRR, only from
    // its tyre model. Suspension.setSuspensionGeometry has always passed it in
    // as the roll component of a Ypr. If the link is live, setting a Ypr on a
    // wheel changes the lateral force the '94 model produces, with no call to
    // the added setCamber native anywhere.
    Class* wrc = vm.find("java.game.parts.WheelRef");
    Class* yprc = vm.find("java.lang.Ypr");
    if (wrc && yprc) {
        Obj* o = vm.alloc(wrc);
        Method* syp = vm.resolveByName(wrc, "setYpr", 1);
        Method* lt  = vm.resolveByName(wrc, "loadTyre", 1);
        const char* ltKey =
            "java.game.parts.WheelRef.loadTyre(Ljava.lang.String;)I";
        if (syp) {
            std::vector<Value> la{Value::ofStr(
                vm.intern("racer/racer_drift_ken_maeda_front"))};
            if (lt) vm.invoke(lt, Value::ofObj(o), la);
            else    vm.callNative(ltKey, Value::ofObj(o), la);

            WheelState* w = o->get<WheelState>();
            if (!w) { std::printf("camber link   : SKIP (no payload)\n"); }
            else {
                const float Fz = 4000.f, alpha = 0.10f;   // N, rad
                const float flat = pac94LateralSI(w->pacA, Fz, alpha, 0.f);

                // -3 degrees of camber, delivered the way the game does it.
                Obj* y = vm.alloc(yprc);
                const char* fn[3] = {"y", "p", "r"};
                const float vals[3] = {0.f, 0.f, -3.f * 0.01745329252f};
                for (int i = 0; i < 3; i++) {
                    auto it = yprc->fieldSlot.find(fn[i]);
                    if (it != yprc->fieldSlot.end())
                        y->fields[it->second] = Value::ofFlt(vals[i]);
                }
                std::vector<Value> ya{Value::ofObj(y)};
                vm.invoke(syp, Value::ofObj(o), ya);

                const float cambered =
                    pac94LateralSI(w->pacA, Fz, alpha, w->camber);
                const bool stored = std::fabs(w->camber + 0.05236f) < 1e-4f;
                const bool changed = flat != cambered;
                std::printf("camber link   : Ypr.r -> %.5f rad (%.2f deg) %s\n",
                            w->camber, w->camber / 0.01745329252f,
                            stored ? "ok" : "FAIL: not stored");
                std::printf("camber force  : Fy %.1f N upright, %.1f N at "
                            "-3 deg, delta %.1f N %s\n",
                            flat, cambered, cambered - flat,
                            changed ? "ok (reaches the model)"
                                    : "FAIL: no effect");
                if (!stored) fails++;
                if (!changed) fails++;
            }
        }
    }

    // --- overload resolution from runtime argument types
    //
    // A `new` site carries only the type, not the constructor descriptor, and
    // 11 corpus classes have same-arity <init> overloads. Resolving by arity
    // alone picked whichever came first. Vector3 and Ypr each take one
    // argument of the other's type, so they are the sharpest case.
    {
        struct Case { const char* cls; const char* argcls; const char* want; };
        const Case cases[] = {
            {"java.lang.Vector3", "java.lang.Ypr",     "(Ljava.lang.Ypr;)"},
            {"java.lang.Vector3", "java.lang.Vector3", "(Ljava.lang.Vector3;)"},
            {"java.lang.Ypr",     "java.lang.Vector3", "(Ljava.lang.Vector3;)"},
            {"java.lang.Ypr",     "java.lang.Ypr",     "(Ljava.lang.Ypr;)"},
        };
        std::printf("overload resol: ");
        int rbad = 0;
        for (const auto& c : cases) {
            Class* target = vm.find(c.cls);
            Class* ac = vm.find(c.argcls);
            if (!target || !ac) { std::printf("SKIP "); continue; }
            std::vector<Value> a{Value::ofObj(vm.alloc(ac))};
            Method* m = vm.resolveByArgs(target, "<init>", a);
            const bool ok = m && m->desc == c.want;
            if (!ok) rbad++;
            std::printf("%s(%s)->%s%s  ",
                        c.cls + 10, c.argcls + 10,
                        m ? m->desc.c_str() : "none", ok ? "" : " WRONG");
        }
        std::printf("\n                %s\n",
                    rbad == 0 ? "ok - picks by argument type, not arity"
                              : "FAIL");
        fails += rbad;

        // A float literal passed where a String overload also exists.
        Class* fc2 = vm.find("java.lang.Float");
        if (fc2) {
            std::vector<Value> a{Value::ofFlt(1.5f)};
            Method* m = vm.resolveByArgs(fc2, "<init>", a);
            const bool ok = m && m->desc == "(F)";
            std::printf("float vs str  : Float(1.5) -> %s %s\n",
                        m ? m->desc.c_str() : "none", ok ? "ok" : "FAIL");
            if (!ok) fails++;
        }
    }

    // --- Ypr <-> Vector3, the native constructors, against measured engine
    {
        Class* v3c = vm.find("java.lang.Vector3");
        Class* yprc2 = vm.find("java.lang.Ypr");
        if (v3c && yprc2) {
            struct T { float yaw, pitch, x, y, z; };
            const T ts[] = {
                {0.f,        0.f,        0.f,     0.f,  -1.f},
                {1.5707963f, 0.f,       -1.f,     0.f,   0.f},
                {0.f,        1.5707963f, 0.f,     1.f,   0.f},
                {0.7853982f, 0.5235988f,-0.61237f,0.5f, -0.61237f},
            };
            int vbad = 0;
            for (const auto& t : ts) {
                Obj* q = vm.alloc(yprc2);
                const char* yf[3] = {"y","p","r"};
                const float yv[3] = {t.yaw, t.pitch, 0.f};
                for (int i = 0; i < 3; i++) {
                    auto it = yprc2->fieldSlot.find(yf[i]);
                    if (it != yprc2->fieldSlot.end())
                        q->fields[it->second] = Value::ofFlt(yv[i]);
                }
                Obj* d = vm.alloc(v3c);
                std::vector<Value> a{Value::ofObj(q)};
                vm.callNative("java.lang.Vector3.<init>(Ljava.lang.Ypr;)",
                              Value::ofObj(d), a);
                const char* vf[3] = {"x","y","z"};
                const float want[3] = {t.x, t.y, t.z};
                for (int i = 0; i < 3; i++) {
                    auto it = v3c->fieldSlot.find(vf[i]);
                    float got = (it == v3c->fieldSlot.end()) ? 0.f
                              : d->fields[it->second].asF();
                    if (std::fabs(got - want[i]) > 1e-4f) vbad++;
                }
            }
            std::printf("Ypr->Vector3  : %s (4 measured cases)\n",
                        vbad == 0 ? "ok" : "FAIL");
            fails += vbad ? 1 : 0;

            // and back again
            Obj* w = vm.alloc(v3c);
            const char* vf[3] = {"x","y","z"};
            const float wv[3] = {-0.61237f, 0.5f, -0.61237f};
            for (int i = 0; i < 3; i++) {
                auto it = v3c->fieldSlot.find(vf[i]);
                if (it != v3c->fieldSlot.end())
                    w->fields[it->second] = Value::ofFlt(wv[i]);
            }
            Obj* r = vm.alloc(yprc2);
            std::vector<Value> a2{Value::ofObj(w)};
            vm.callNative("java.lang.Ypr.<init>(Ljava.lang.Vector3;)",
                          Value::ofObj(r), a2);
            auto gy = yprc2->fieldSlot.find("y");
            auto gp = yprc2->fieldSlot.find("p");
            float yy = gy == yprc2->fieldSlot.end() ? 0.f : r->fields[gy->second].asF();
            float pp = gp == yprc2->fieldSlot.end() ? 0.f : r->fields[gp->second].asF();
            const bool ok = std::fabs(yy - 0.7854f) < 1e-3f &&
                            std::fabs(pp - 0.5236f) < 1e-3f;
            std::printf("Vector3->Ypr  : yaw %.5f pitch %.5f %s\n",
                        yy, pp, ok ? "ok (engine: 0.78540 / 0.52360)" : "FAIL");
            if (!ok) fails++;
        }
    }

    // --- RawEdit: raw-word semantics and the live physics link
    {
        Class* rec = vm.find("java.lang.RawEdit");
        Method* gf = rec ? vm.resolve(rec, "getF", "(I)F") : nullptr;
        Method* sf = rec ? vm.resolve(rec, "setF", "(IF)I") : nullptr;
        Method* gi = rec ? vm.resolve(rec, "getI", "(I)I") : nullptr;
        if (gf && sf && gi) {
            // getI and getF read the SAME four bytes - they reinterpret, they
            // do not convert. 0x3E800000 is both 0.25f and 1048576000, which
            // is exactly the ambiguity that made cfg_mem_texture_max look like
            // a float 0.25 in an earlier config map.
            const int scratch = 0x00618D54;      // cfg_mem_texture_max
            std::vector<Value> ga{Value::ofInt(scratch)};
            const int asInt = vm.invoke(gi, Value::nil(), ga).asI();
            std::vector<Value> ga2{Value::ofInt(scratch)};
            const float asFlt = vm.invoke(gf, Value::nil(), ga2).asF();
            const bool reint = (asInt == 1048576000) &&
                               (std::fabs(asFlt - 0.25f) < 1e-9f);
            std::printf("RawEdit reint : getI=%d  getF=%g  %s\n",
                        asInt, (double)asFlt,
                        reint ? "ok (same bytes, both readings)" : "FAIL");
            if (!reint) fails++;

            // and the live physics link: writing the sliction multiplier must
            // change the tyre model, not just the map.
            const int addr = 0x617FC8;           // WheelSilictionMult
            std::vector<Value> r0{Value::ofInt(addr)};
            const float before = vm.invoke(gf, Value::nil(), r0).asF();
            std::vector<Value> wa{Value::ofInt(addr), Value::ofFlt(3.5f)};
            vm.invoke(sf, Value::nil(), wa);
            std::vector<Value> r1{Value::ofInt(addr)};
            const float after = vm.invoke(gf, Value::nil(), r1).asF();
            const bool linked = std::fabs(after - 3.5f) < 1e-6f &&
                                std::fabs(slrr::gSlictionMult - 3.5f) < 1e-6f;
            std::printf("RawEdit link  : %.2f -> %.2f, gSlictionMult=%.2f %s\n",
                        before, after, slrr::gSlictionMult,
                        linked ? "ok (reaches the physics)" : "FAIL");
            if (!linked) fails++;
            std::vector<Value> restore{Value::ofInt(addr), Value::ofFlt(before)};
            vm.invoke(sf, Value::nil(), restore);
        }
    }

    std::printf("\n%s\n", fails == 0 ? "PASS" : "FAIL");
    return fails == 0 ? 0 : 1;
}


// ------------------------------------------------------------- --tyrec
//
// End-to-end check of a tyre edit: executes the SHIPPED Tyre class's
// SetupRubber for each compound and reads back the `sliction` field it sets,
// then reports the shape factor C that field produces and whether the tyre
// can break away.
//
// The point is that nothing here is hardcoded from reading the source. The
// numbers come out of whatever Tyre.class currently contains, so after editing
// Tyre.java and recompiling in-game this mode says what actually changed.
//
//   C      = sliction * contact-patch factor   (SetInflation applies the latter)
//   cap    = sin(C*pi/2) for C < 1, else 1     the fraction of D actually reached
//   slide  = sin(C*pi/2)/cap                   asymptote / peak; 1.000 = no breakaway
static int tyrecDemo(VM& vm) {
    Class* tc = vm.find("java.game.parts.rgearpart.reciprocatingrgearpart.Tyre");
    if (!tc) { std::printf("Tyre class not found\n"); return 1; }
    Method* sr = vm.resolveByName(tc, "SetupRubber", 1);
    if (!sr) { std::printf("SetupRubber not resolvable\n"); return 1; }
    auto slot = tc->fieldSlot.find("sliction");
    auto fslot = tc->fieldSlot.find("friction");
    if (slot == tc->fieldSlot.end()) {
        std::printf("no 'sliction' field on Tyre\n"); return 1;
    }

    // SetInflation multiplies sliction by (0.5 + 0.5*cpw/250). At a 160 mm
    // contact patch that is 0.82, which is the figure the shipped setups land
    // on; it is applied here so C is comparable with the in-game value.
    const float cpFactor = 0.5f + 0.5f * (160.f / 250.f);

    // The compound selector compares RT against `final static int` constants
    // (tcSTREET=0, tcSPORT=1, ...). Without running the static initialisers
    // those read 0, so RT=0 matched tcSPORT and every other compound fell
    // through to the default - which looked like three identical compounds.
    vm.runStaticInit(tc);

    const char* names[4] = {"street (hard)", "sport (medium)",
                            "supersport (soft)", "drag radial"};
    std::printf("\n=== Tyre.class, executed ===\n");
    std::printf("contact-patch factor %.3f applied (160 mm patch)\n\n", cpFactor);
    std::printf("%-20s %-10s %-10s %-8s %-8s %s\n",
                "compound", "sliction", "C", "cap", "slide", "breakaway");
    int breaking = 0;
    for (int i = 0; i < 4; i++) {
        Obj* o = vm.alloc(tc);
        vm.runFieldInit(tc, o);
        std::vector<Value> a{Value::ofInt(i)};
        vm.invoke(sr, Value::ofObj(o), a);
        const float sliction = o->fields[slot->second].asF();
        const float fric = (fslot != tc->fieldSlot.end())
                         ? o->fields[fslot->second].asF() : 0.f;
        const float C = sliction * cpFactor;
        const float tail = std::sin(C * 3.14159265f * 0.5f);
        const float cap = (C >= 1.f) ? 1.f : tail;
        const float slide = (C >= 1.f) ? tail / cap : 1.f;
        const bool breaksAway = slide < 0.999f;
        if (breaksAway) breaking++;
        std::printf("%-20s %-10.4f %-10.4f %-8.4f %-8.4f %s\n",
                    names[i], sliction, C, cap, slide,
                    breaksAway ? "yes" : "NO - monotonic");
        (void)fric;
    }
    std::printf("\n%d of 4 compounds break away\n", breaking);
    std::printf("%s\n", breaking == 4
        ? "PASS - every compound peaks and falls"
        : "shipped behaviour: force rises to an asymptote and never drops");
    return 0;
}


// ----------------------------------------------------------- --hostdiff
//
// Prints the host's value for each quantity the in-game differential dump
// records, as "name value" lines, so tools/hostdiff.py can diff the two.
//
// The two code paths are chosen to be unalike: TyreCalculations exercises a
// 54-case switch and loops, Tyre.SetupRubber exercises static-final
// comparisons, an if/else chain and field writes.
static void tcSet(VM& vm, Class* c, Obj* o, float a, float b, float cc,
                  float d, float e) {
    Method* m = vm.resolve(c, "setVars", "(FFFFF)V");
    if (!m) return;
    std::vector<Value> args = {Value::ofFlt(a), Value::ofFlt(b),
                               Value::ofFlt(cc), Value::ofFlt(d),
                               Value::ofFlt(e)};
    vm.invoke(m, Value::ofObj(o), args);
}
static float tcGet(VM& vm, Class* c, Obj* o, const char* name) {
    Method* m = vm.resolve(c, name, "()F");
    if (!m) return 0.f;
    std::vector<Value> none;
    return vm.invoke(m, Value::ofObj(o), none).asF();
}

static int hostdiffDemo(VM& vm) {
    Class* tcc = vm.find(
        "java.game.parts.rgearpart.reciprocatingrgearpart.TyreCalculations");
    if (!tcc) { std::printf("TyreCalculations not found\n"); return 1; }
    vm.runStaticInit(tcc);
    Obj* o = vm.alloc(tcc);
    vm.runFieldInit(tcc, o);

    tcSet(vm, tcc, o, 195.f, 55.f, 6.f, 1.f, 150.f);
    std::printf("getTyreHeight %.6f\n",        tcGet(vm, tcc, o, "getTyreHeight"));
    std::printf("getTyreWidth %.6f\n",         tcGet(vm, tcc, o, "getTyreWidth"));
    std::printf("getContactPatchWidth %.6f\n", tcGet(vm, tcc, o, "getContactPatchWidth"));
    std::printf("getContactPatchArea %.6f\n",  tcGet(vm, tcc, o, "getContactPatchArea"));
    std::printf("getStiffnessRate %.6f\n",     tcGet(vm, tcc, o, "getStiffnessRate"));

    tcSet(vm, tcc, o, 335.f, 30.f, 12.f, 2.f, 420.f);
    std::printf("b_TyreHeight %.6f\n",    tcGet(vm, tcc, o, "getTyreHeight"));
    std::printf("b_TyreWidth %.6f\n",     tcGet(vm, tcc, o, "getTyreWidth"));
    std::printf("b_CPatchWidth %.6f\n",   tcGet(vm, tcc, o, "getContactPatchWidth"));
    std::printf("b_CPatchArea %.6f\n",    tcGet(vm, tcc, o, "getContactPatchArea"));
    std::printf("b_StiffnessRate %.6f\n", tcGet(vm, tcc, o, "getStiffnessRate"));

    tcSet(vm, tcc, o, 135.f, 80.f, 4.f, 0.5f, 60.f);
    std::printf("c_TyreHeight %.6f\n",    tcGet(vm, tcc, o, "getTyreHeight"));
    std::printf("c_CPatchWidth %.6f\n",   tcGet(vm, tcc, o, "getContactPatchWidth"));
    std::printf("c_StiffnessRate %.6f\n", tcGet(vm, tcc, o, "getStiffnessRate"));

    Class* ty = vm.find("java.game.parts.rgearpart.reciprocatingrgearpart.Tyre");
    if (!ty) { std::printf("Tyre not found\n"); return 1; }
    vm.runStaticInit(ty);              // tcSTREET..tcDRAGRADIAL
    Method* sr = vm.resolveByName(ty, "SetupRubber", 1);
    if (!sr) { std::printf("SetupRubber not found\n"); return 1; }
    // Base-class natives, measured against the running engine. FRjhracing's
    // warning was that Invictus condensed these, so java.lang here is not
    // vanilla Java - and three of them were wrong in this host.
    auto callF1 = [&](const char* cls, const char* meth, const char* desc,
                      float arg) -> float {
        Class* c = vm.find(cls);
        if (!c) return 0.f;
        Method* m = vm.resolve(c, meth, desc);
        if (!m) return 0.f;
        std::vector<Value> a{Value::ofFlt(arg)};
        return vm.invoke(m, Value::nil(), a).asF();
    };
    std::printf("m_sqrt2 %.6f\n",   callF1("java.lang.Math","sqrt","(F)F", 2.f));
    std::printf("m_sqrt1e6 %.6f\n", callF1("java.lang.Math","sqrt","(F)F", 1000000.f));
    std::printf("m_sqrtneg %.6f\n", callF1("java.lang.Math","sqrt","(F)F", -4.f));
    std::printf("m_sqrt0 %.6f\n",   callF1("java.lang.Math","sqrt","(F)F", 0.f));

    // RNG: seed, sample, reseed, confirm it repeats.
    {
        Class* mc = vm.find("java.lang.Math");
        Method* ss = mc ? vm.resolve(mc, "setrandseed", "(I)V") : nullptr;
        Method* rr = mc ? vm.resolve(mc, "random", "()F") : nullptr;
        if (ss && rr) {
            const int seeds[2] = {12345, 1};
            const int counts[2] = {8, 4};
            const char* tags[2] = {"rnd_a", "rnd_b"};
            for (int si = 0; si < 2; si++) {
                std::vector<Value> sa{Value::ofInt(seeds[si])};
                vm.invoke(ss, Value::nil(), sa);
                for (int i = 0; i < counts[si]; i++) {
                    std::vector<Value> none;
                    std::printf("%s%d %.9f\n", tags[si], i,
                                vm.invoke(rr, Value::nil(), none).asF());
                }
            }
            std::vector<Value> sa{Value::ofInt(12345)};
            vm.invoke(ss, Value::nil(), sa);
            std::vector<Value> none;
            std::printf("rnd_rep %.9f\n", vm.invoke(rr, Value::nil(), none).asF());
        }
    }

    // Vector3 helpers and the rotate overloads
    Class* v3 = vm.find("java.lang.Vector3");
    Class* yc3 = vm.find("java.lang.Ypr");
    auto mkv = [&](float x, float y, float z) -> Obj* {
        Obj* o = vm.alloc(v3);
        const char* f3[3] = {"x","y","z"};
        const float vv[3] = {x,y,z};
        for (int k = 0; k < 3; k++) {
            auto it = v3->fieldSlot.find(f3[k]);
            if (it != v3->fieldSlot.end()) o->fields[it->second] = Value::ofFlt(vv[k]);
        }
        return o;
    };
    auto rdv = [&](Obj* o, const char* f) -> float {
        auto it = v3->fieldSlot.find(f);
        return it == v3->fieldSlot.end() ? 0.f : o->fields[it->second].asF();
    };
    if (v3 && yc3) {
        Method* len = vm.resolve(v3, "length", "()F");
        if (len) {
            std::vector<Value> n1, n2;
            std::printf("v_length %.6f\n",
                        vm.invoke(len, Value::ofObj(mkv(3,0,4)), n1).asF());
            std::printf("v2_length %.6f\n",
                        vm.invoke(len, Value::ofObj(mkv(1,2,2)), n2).asF());
        }
        Method* dist = vm.resolve(v3, "distance", "(Ljava.lang.Vector3;)F");
        if (dist) {
            std::vector<Value> a{Value::ofObj(mkv(4,6,3))};
            std::printf("v_dist %.6f\n",
                        vm.invoke(dist, Value::ofObj(mkv(1,2,3)), a).asF());
        }
        Method* nrm = vm.resolve(v3, "normalize", "()V");
        if (nrm) {
            Obj* n = mkv(3,0,4);
            std::vector<Value> none;
            vm.invoke(nrm, Value::ofObj(n), none);
            std::printf("v_nx %.6f\n", rdv(n,"x"));
            std::printf("v_nz %.6f\n", rdv(n,"z"));
        }
        Method* rotY = vm.resolve(v3, "rotate",
                       "(Ljava.lang.Ypr;)Ljava.lang.Vector3;");
        if (rotY) {
            Obj* q = vm.alloc(yc3);
            auto it = yc3->fieldSlot.find("y");
            if (it != yc3->fieldSlot.end())
                q->fields[it->second] = Value::ofFlt(1.5707963f);
            std::vector<Value> a{Value::ofObj(q)};
            Value r = vm.invoke(rotY, Value::ofObj(mkv(0,0,-1)), a);
            if (r.t == VT::Obj && r.o) {
                std::printf("rotY_x %.6f\n", rdv(r.o,"x"));
                std::printf("rotY_y %.6f\n", rdv(r.o,"y"));
                std::printf("rotY_z %.6f\n", rdv(r.o,"z"));
            }
        }
        Method* rotA = vm.resolve(v3, "rotate",
                       "(Ljava.lang.Vector3;F)Ljava.lang.Vector3;");
        if (rotA) {
            std::vector<Value> a{Value::ofObj(mkv(0,1,0)),
                                 Value::ofFlt(1.5707963f)};
            Value r = vm.invoke(rotA, Value::ofObj(mkv(0,0,-1)), a);
            if (r.t == VT::Obj && r.o) {
                std::printf("rotA_x %.6f\n", rdv(r.o,"x"));
                std::printf("rotA_y %.6f\n", rdv(r.o,"y"));
                std::printf("rotA_z %.6f\n", rdv(r.o,"z"));
            }
        }
    }

    // RawEdit static values: the host's store is seeded from the real .data,
    // so these are comparable. The *_current counters are runtime-only and
    // are tagged engine-only in the dump instead.
    {
        Class* rec = vm.find("java.lang.RawEdit");
        Method* gi = rec ? vm.resolve(rec, "getI", "(I)I") : nullptr;
        if (gi) {
            struct A { const char* tag; int addr; };
            const A as[] = {{"rw_texmax", 0x618D54}, {"rw_vtxmax", 0x618D4C}};
            for (const auto& x : as) {
                std::vector<Value> a{Value::ofInt(x.addr)};
                std::printf("int:%s %d\n", x.tag,
                            vm.invoke(gi, Value::nil(), a).asI());
            }
        }
        Class* syc = vm.find("java.lang.System");
        Method* bn = syc ? vm.resolve(syc, "buildNumber", "()I") : nullptr;
        if (bn) {
            std::vector<Value> none;
            std::printf("int:rw_build %d\n",
                        vm.invoke(bn, Value::nil(), none).asI());
        }
    }

    // Ypr.mul, against measured engine composition
    if (yc3) {
        Method* mul = vm.resolve(yc3, "mul", "(Ljava.lang.Ypr;)V");
        auto mkq = [&](float y, float p, float r) -> Obj* {
            Obj* o = vm.alloc(yc3);
            const char* f[3] = {"y","p","r"};
            const float v[3] = {y,p,r};
            for (int k = 0; k < 3; k++) {
                auto it = yc3->fieldSlot.find(f[k]);
                if (it != yc3->fieldSlot.end()) o->fields[it->second] = Value::ofFlt(v[k]);
            }
            return o;
        };
        auto rdq = [&](Obj* o, const char* f) -> float {
            auto it = yc3->fieldSlot.find(f);
            return it == yc3->fieldSlot.end() ? 0.f : o->fields[it->second].asF();
        };
        if (mul) {
            struct C { const char* tag; float a[3]; float b[3]; };
            const C cs[] = {
                {"mulAB", {0.30f,0.20f,0.10f}, {0.15f,0.25f,0.35f}},
                {"mulBA", {0.15f,0.25f,0.35f}, {0.30f,0.20f,0.10f}},
                {"mulAI", {0.30f,0.20f,0.10f}, {0.f,0.f,0.f}},
                {"mulYY", {0.30f,0.f,0.f},     {0.40f,0.f,0.f}},
            };
            for (const auto& c : cs) {
                Obj* q = mkq(c.a[0], c.a[1], c.a[2]);
                std::vector<Value> ar{Value::ofObj(mkq(c.b[0], c.b[1], c.b[2]))};
                vm.invoke(mul, Value::ofObj(q), ar);
                std::printf("%s_y %.6f\n%s_p %.6f\n%s_r %.6f\n",
                            c.tag, rdq(q,"y"), c.tag, rdq(q,"p"), c.tag, rdq(q,"r"));
            }
        }
    }

    // String and Integer, where the vanilla-Java assumption breaks
    Class* sc = vm.find("java.lang.String");
    if (sc) {
        Method* ap = vm.resolve(sc, "append(I)", "");
        ap = vm.resolve(sc, "append", "(I)Ljava.lang.String;");
        if (ap) {
            std::vector<Value> a{Value::ofInt(42)};
            Value r = vm.invoke(ap, Value::ofStr(vm.intern("abc")), a);
            std::printf("str:s_app %s\n",
                        (r.t == VT::Str && r.s) ? r.s->c_str() : "<null>");
        }
        Method* iv = vm.resolve(sc, "intValue", "()I");
        if (iv) {
            std::vector<Value> none;
            std::printf("int:si_int %d\n",
                        vm.invoke(iv, Value::ofStr(vm.intern("  -17  ")), none).asI());
        }
        Method* fv = vm.resolve(sc, "floatValue", "()F");
        if (fv) {
            std::vector<Value> n1, n2;
            std::printf("sf_float %.6f\n",
                vm.invoke(fv, Value::ofStr(vm.intern("3.25xyz")), n1).asF());
            std::printf("sbad_float %.6f\n",
                vm.invoke(fv, Value::ofStr(vm.intern("notanumber")), n2).asF());
        }
    }
    Class* ic = vm.find("java.lang.Integer");
    if (ic) {
        Method* th = vm.resolve(ic, "toHexString", "(I)Ljava.lang.String;");
        if (th) {
            std::vector<Value> a{Value::ofInt(48879)};
            Value r = vm.invoke(th, Value::nil(), a);
            std::printf("str:i_hex %s\n",
                        (r.t == VT::Str && r.s) ? r.s->c_str() : "<null>");
        }
        Method* ts2 = vm.resolve(ic, "toString", "(I)Ljava.lang.String;");
        if (ts2) {
            std::vector<Value> a{Value::ofInt(-5)};
            Value r = vm.invoke(ts2, Value::nil(), a);
            std::printf("str:i_str %s\n",
                        (r.t == VT::Str && r.s) ? r.s->c_str() : "<null>");
        }
    }

    const char* fields[3] = {"sliction", "friction", "loadsmooth"};
    for (int i = 0; i < 4; i++) {
        Obj* t = vm.alloc(ty);
        vm.runFieldInit(ty, t);
        std::vector<Value> a{Value::ofInt(i)};
        vm.invoke(sr, Value::ofObj(t), a);
        for (int f = 0; f < 3; f++) {
            if (i > 0 && f == 2) continue;      // loadsmooth dumped for 0 only
            auto it = ty->fieldSlot.find(fields[f]);
            if (it == ty->fieldSlot.end()) continue;
            std::printf("rub%d_%s %.6f\n", i, fields[f],
                        t->fields[it->second].asF());
        }
    }
    return 0;
}

// --------------------------------------------------------------- --loop
//
// Drives the shipped game loop: GameLogic's time refresher thread, its timer,
// and the wait/notify pair between them. Nothing here reimplements the logic -
// every decision is made by real script code out of the corpus:
//
//   timer due  -> GameLogic.handleEvent(null, EVENT_TIME, 0)   [script]
//                   -> spendTime(timeRefreshRate*timeFactor)   [script]
//                        -> time += dt; day rollover; timeRefresher.notify()
//                   -> addTimer(timeRefreshRate, 0)            [re-arm]
//   notify     -> the refresher task wakes inside `while(1){ wait(); ... }`
//                 and parks again
//
// The host only supplies the clock and the objects the engine would have
// constructed. If wait() did not really park, run()'s `while(1)` would never
// return and this mode would hang instead of printing - so completing at all
// is part of the result.
static int loopDemo(VM& vm) {
    const char* GL = "java.game.GameLogic";
    Class* gl = vm.find(GL);
    Class* th = vm.find("java.lang.Thread");
    if (!gl) { std::printf("%s missing\n", GL); return 1; }
    if (!th) { std::printf("java.lang.Thread missing\n"); return 1; }

    if (const char* e = gameEventConstsError(vm)) {
        std::printf("cannot resolve EVENT_* constants: %s\n", e);
        std::printf("(they are static finals on java.util.resource.GameRef;\n"
                    " the host reads them rather than assuming a bit layout)\n");
        return 1;
    }
    const int EVENT_TIME = gameEventMaskFor(vm, "TIME");
    const int EVENT_HOTKEY = gameEventMaskFor(vm, "HOTKEY");
    std::printf("EVENT_* from the corpus: TIME=0x%x HOTKEY=0x%x "
                "CURSOR=0x%x COMMAND=0x%x ANY=0x%x\n",
                EVENT_TIME, EVENT_HOTKEY, gameEventMaskFor(vm, "CURSOR"),
                gameEventMaskFor(vm, "COMMAND"), gameEventMaskFor(vm, "ANY"));

    // Arrays: GameLogic's own static initialisers allocate several, so they
    // verify new[] against shipped code rather than a synthetic case.
    {
        vm.runStaticInit(gl);
        struct Want { const char* name; int len; };
        for (const FieldDecl& fd : gl->mod.fields) {
            const std::string* nm = gl->mod.str(fd.name);
            if (!nm || *nm != "CARCOLORS") continue;
            std::printf("CARCOLORS decl: static=%d init=%u desc=%s\n",
                        (int)fd.isStatic, fd.init,
                        gl->mod.cname(fd.desc).c_str());
            if (fd.init != NOTREE && fd.init < gl->mod.trees.size()) {
                const Tree& tr = gl->mod.trees[fd.init];
                std::printf("  init tree (%zu nodes):", tr.nodes.size());
                for (const Node& nn : tr.nodes)
                    std::printf("  %02X/%u", nn.op, nn.imm);
                std::printf("\n");
            }
        }
        const Want want[] = { {"CARCOLORS", 21}, {"CLUBNAMES", -1},
                              {"speedymen", -1} };
        for (const Want& w : want) {
            auto it = gl->statics.find(w.name);
            if (it == gl->statics.end()) { std::printf("array %s: absent\n", w.name); continue; }
            const Value& v = it->second;
            const bool isArr = (v.t == VT::Arr && v.a);
            std::printf("array %-10s : %s len=%zu %s\n", w.name,
                        isArr ? "Arr" : "NOT AN ARRAY",
                        isArr ? v.a->v.size() : 0u,
                        (w.len < 0) ? "" :
                        (isArr && (int)v.a->v.size() == w.len ? "ok" : "FAIL"));
        }
    }

    {
        // The chain matters: addTimer/setEventMask are natives declared on
        // GameType, reached only if GameLogic actually inherits from it.
        std::printf("chain:");
        for (Class* k = gl; k; k = k->super) std::printf(" %s", k->name.c_str());
        std::printf("\n");
    }

    vm.runStaticInit(gl);
    auto statF = [&](const char* n, float dflt) {
        auto it = gl->statics.find(n);
        return it == gl->statics.end() ? dflt : it->second.asF();
    };
    const float rate   = statF("timeRefreshRate", 0.f);
    const float factor = statF("timeFactor", 0.f);
    std::printf("timeRefreshRate=%g  timeFactor=%g  -> %g game-seconds per tick\n",
                rate, factor, rate * factor);
    if (rate <= 0.f) {
        std::printf("timeRefreshRate is not positive; nothing would ever fire\n");
        return 1;
    }

    // The objects the engine would have built in GameLogic.startup().
    Obj* logic = vm.alloc(gl);
    vm.runFieldInit(gl, logic);

    Obj* thread = vm.alloc(th);
    vm.runFieldInit(th, thread);
    // Thread's constructor assigns `target`; set it directly since we are
    // standing in for `new Thread(this, "...")`.
    auto ts = th->fieldSlot.find("target");
    if (ts == th->fieldSlot.end()) {
        std::printf("java.lang.Thread has no `target` field in the linked layout\n");
        return 1;
    }
    thread->fields[ts->second] = Value::ofObj(logic);

    // GameLogic.run() reads the static `timeRefresher`, and spendTime()
    // notifies it, so the script's own handle must be this object.
    gl->statics["timeRefresher"] = Value::ofObj(thread);

    {
        std::vector<Value> a{ Value::ofStr(vm.intern("Game time refresher")) };
        vm.callNative("java.lang.Thread.init(Ljava.lang.String;)V",
                      Value::ofObj(thread), a);
    }
    {
        std::vector<Value> none;
        vm.callNative("java.lang.Thread.start()V", Value::ofObj(thread), none);
    }

    // What GameLogic.startup() does: ask for time events, arm the first timer.
    {
        std::vector<Value> a{ Value::ofInt(EVENT_HOTKEY | EVENT_TIME) };
        vm.callNative("java.lang.GameType.setEventMask(I)V", Value::ofObj(logic), a);
    }

    // Sanity: drive the two script entry points directly before handing over
    // to the loop, so a later failure can be blamed on the dispatch path
    // rather than on the script. These also cover static-method argument
    // passing, which is where the first run of this mode found a real bug.
    {
        Method* sp = vm.resolve(gl, "spendTime", "(F)V");
        Method* he = vm.resolve(gl, "handleEvent",
                                "(Ljava.util.resource.GameRef;II)V");
        std::printf("spendTime resolved=%s  handleEvent resolved=%s\n",
                    sp ? "yes" : "NO", he ? "yes" : "NO");
        if (sp) {
            float t0 = statF("time", 0.f);
            std::vector<Value> a{ Value::ofFlt(40.f) };
            vm.invoke(sp, Value::nil(), a);
            std::printf("  spendTime(40) direct : time %g -> %g\n",
                        t0, statF("time", 0.f));
        }
        if (he) {
            float t1 = statF("time", 0.f);
            std::vector<Value> a{ Value::nil(), Value::ofInt(EVENT_TIME),
                                  Value::ofInt(0) };
            vm.invoke(he, Value::ofObj(logic), a);
            std::printf("  handleEvent(TIME)    : time %g -> %g   "
                        "timers queued after re-arm: %zu\n",
                        t1, statF("time", 0.f), gameTimerTotal());
        }
    }

    // The probe above left its own re-armed timer behind; clear the queue and
    // arm exactly one, so the dispatch count is predictable.
    {
        std::vector<Value> none;
        vm.callNative("java.lang.GameType.removeAllTimers()V",
                      Value::ofObj(logic), none);
        std::vector<Value> a{ Value::ofFlt(rate), Value::ofInt(0) };
        vm.callNative("java.lang.GameType.addTimer(FI)V", Value::ofObj(logic), a);
    }

    Sched& S = schedOf(vm);
    const float dt = 1.0f / 60.0f;
    const int frames = 3600;                      // 60 s of virtual time
    const float timeBefore = statF("time", 0.f);
    int fires = 0;

    for (int i = 0; i < frames; i++) {
        // Dispatch first, then run tasks: a handler's notify() should reach
        // the woken thread in the same frame, which is what the engine does.
        fires += dispatchGameEvents(vm, S.now(), dt);
        S.tick(dt);
    }

    const float timeAfter = statF("time", 0.f);
    const int expectedTicks = static_cast<int>((frames * dt) / rate);
    const float expectedAdv = expectedTicks * rate * factor;

    std::printf("\n%d frames at %g s  ->  virtual clock %.3f s\n",
                frames, dt, S.now());
    std::printf("timer dispatches      : %d   (expected ~%d)\n",
                fires, expectedTicks);
    std::printf("refresher wait() calls: %lld   (run() iterations)\n", S.waits);
    std::printf("context switches      : %lld\n", S.switches);
    std::printf("GameLogic.time        : %g -> %g   (advanced %g, expected ~%g)\n",
                timeBefore, timeAfter, timeAfter - timeBefore, expectedAdv);
    std::printf("timers still queued   : %zu  (GameTypes seen %zu)\n",
                gameTimerTotal(), gameTypeCount());
    std::printf("GameLogic.day         : %d\n",
                (int)statF("day", 0.f));

    std::vector<Value> none;
    Value alive = vm.callNative("java.lang.Thread.isAlive()I",
                                Value::ofObj(thread), none);
    std::printf("refresher alive       : %s   (live tasks %zu)\n",
                alive.asI() ? "yes" : "no", S.liveCount());

    // Thread.stop() must actually unwind a thread parked in wait(); before the
    // scheduler it was recorded and ignored.
    vm.callNative("java.lang.Thread.stop()V", Value::ofObj(thread), none);
    S.tick(dt);
    alive = vm.callNative("java.lang.Thread.isAlive()I",
                          Value::ofObj(thread), none);
    std::printf("after Thread.stop()   : alive=%s   live tasks %zu\n",
                alive.asI() ? "yes" : "no", S.liveCount());

    if (!vm.misses().empty()) {
        std::printf("native misses during the loop (%zu distinct):\n", vm.misses().size());
        int shown = 0;
        for (auto& kv : vm.misses()) {
            std::printf("    %-58s x%d\n", kv.first.c_str(), kv.second);
            if (++shown >= 12) { std::printf("    ...\n"); break; }
        }
    }
    if (!vm.storeForms.empty()) {
        std::printf("unhandled store forms: ");
        for (auto& kv : vm.storeForms) std::printf("op=%u x%d  ", kv.first, kv.second);
        std::printf("\n");
    }
    if (!vm.unknownOps.empty()) {
        std::printf("unknown opcodes: ");
        for (auto& kv : vm.unknownOps) std::printf("op=%u x%d  ", kv.first, kv.second);
        std::printf("\n");
    }
    // The loop is self-sustaining only if the script's own re-arm works, so
    // the dispatch count must match the clock rather than merely be non-zero.
    const bool countOk = fires >= expectedTicks - 1 && fires <= expectedTicks + 1;
    bool ok = countOk && S.waits > 1 && timeAfter > timeBefore && !alive.asI();
    std::printf("\n%s\n", ok
        ? "PASS - timers fire, the refresher really blocks and resumes, "
          "game time advances, and stop() unwinds it"
        : "FAIL - see the counters above");
    return ok ? 0 : 1;
}

// --------------------------------------------------------------- --scan
//
// Corpus-wide blast radius for interpreter defects. Both bugs fixed while
// getting the game loop running were silent - wrong values and dropped calls,
// never an error - so the only way to know what they affected is to count the
// shapes they mishandled across all 1,692 shipped classes.
static int scanDemo(VM& vm) {
    size_t staticWithArgs = 0, staticTotal = 0, instTotal = 0;
    std::map<std::string,int> staticByPkg;
    size_t call12 = 0, call12Implicit = 0, call12Qualified = 0, call12Unmarked = 0;
    std::map<uint32_t,size_t> assignSel;
    std::map<uint32_t,std::vector<std::string>> unhandledWhere;
    std::map<uint32_t,size_t> binOp;
    std::map<uint32_t,std::vector<std::string>> binOpWhere;
    std::map<uint32_t,size_t> opHist;
    size_t methodsWithTree = 0;

    auto pkgOf = [](const std::string& n) {
        size_t p = n.rfind('.');
        return p == std::string::npos ? std::string("(root)") : n.substr(0, p);
    };

    for (const std::string& cn : vm.classNames()) {
        Class* c = vm.find(cn);
        if (!c) continue;
        for (const Method& m : c->methods) {
            if (m.isNative) continue;
            // count parameters from the descriptor
            size_t nargs = 0;
            {
                size_t i = m.desc.find('(');
                size_t e = m.desc.find(')');
                if (i != std::string::npos && e != std::string::npos) {
                    for (size_t k = i + 1; k < e; k++) {
                        char ch = m.desc[k];
                        if (ch == 'L') { while (k < e && m.desc[k] != ';') k++; nargs++; }
                        else if (ch == '[') { continue; }
                        else nargs++;
                    }
                }
            }
            if (m.isStatic) {
                staticTotal++;
                if (nargs > 0) { staticWithArgs++; staticByPkg[pkgOf(cn)]++; }
            } else instTotal++;

            if (m.tree == NOTREE || !m.mod || m.tree >= m.mod->trees.size()) continue;
            methodsWithTree++;
            const Tree& tr = m.mod->trees[m.tree];
            int lastMarker = -1;
            for (const Node& nd : tr.nodes) {
                opHist[nd.op]++;
                if (nd.op == 0x07) {
                    binOp[nd.imm]++;
                    if (nd.imm == 9 || nd.imm == 10 || nd.imm == 11 ||
                        nd.imm == 12 || nd.imm == 8)
                        binOpWhere[nd.imm].push_back(cn + "." + m.name);
                }
                if (nd.op == 0x11) { lastMarker = (int)nd.imm; continue; }
                if (nd.op == 0x08) {
                    assignSel[nd.imm]++;
                    const uint32_t sl = nd.imm;
                    const int o2 = 55 - (int)sl;
                    const bool handled = (sl == 27 || sl == 34 || sl == 35 ||
                                          (sl >= 23 && sl <= 26) ||
                                          (o2 >= 12 && o2 <= 19));
                    if (!handled) unhandledWhere[sl].push_back(cn + "." + m.name);
                }
                if (nd.op == 0x12 || nd.op == 0x25) {
                    call12++;
                    if (lastMarker == 1) call12Implicit++;
                    else if (lastMarker == 2) call12Qualified++;
                    else call12Unmarked++;
                    lastMarker = -1;
                }
            }
        }
    }

    std::printf("corpus: %zu classes, %zu methods with a body\n\n",
                vm.classCount(), methodsWithTree);

    std::printf("--- bug 1: static methods took their arguments one slot high\n");
    std::printf("static methods            : %zu\n", staticTotal);
    std::printf("  of those, taking args   : %zu   <- every one of these was wrong\n",
                staticWithArgs);
    std::printf("instance methods          : %zu\n", instTotal);
    std::printf("worst-affected packages:\n");
    {
        std::vector<std::pair<std::string,int>> v(staticByPkg.begin(), staticByPkg.end());
        std::sort(v.begin(), v.end(), [](auto& a, auto& b){ return a.second > b.second; });
        for (size_t i = 0; i < v.size() && i < 8; i++)
            std::printf("  %-44s %4d\n", v[i].first.c_str(), v[i].second);
    }

    std::printf("\n--- bug 2: unqualified calls popped an argument as the receiver\n");
    std::printf("invoke-by-name sites      : %zu\n", call12);
    std::printf("  unqualified (implicit this, marker 1): %zu   <- these returned nil\n",
                call12Implicit);
    std::printf("  qualified (marker 2)                : %zu\n", call12Qualified);
    std::printf("  no preceding marker                 : %zu\n", call12Unmarked);

    std::printf("\n--- assignment selectors in use (0x08 immediates)\n");
    // 55 - sel is the operator; 23..26 are ++/--, 27 and 34 discard, 35 plain.
    for (auto& kv : assignSel) {
        const uint32_t sel = kv.first;
        const char* what = "compound";
        if (sel == 27 || sel == 34) what = "discard";
        else if (sel >= 23 && sel <= 26) what = "++/--";
        else if (sel == 35) what = "plain =";
        int op = 55 - (int)sel;
        bool handled = (sel == 27 || sel == 34 || sel == 35 ||
                        (sel >= 23 && sel <= 26) ||
                        (op >= 12 && op <= 19));
        std::printf("  sel=%-3u x%-7zu %-9s%s\n", sel, kv.second, what,
                    handled ? "" : "   <-- NOT HANDLED by the interpreter");
    }
    std::printf("\n--- binary operator numbers in use (0x07 immediates)\n");
    for (auto& kv : binOp)
        std::printf("  op=%-3u x%zu\n", kv.first, kv.second);
    std::printf("\nlow operator numbers, with source-bearing classes first:\n");
    for (auto& kv : binOpWhere) {
        std::printf("  op=%u:\n", kv.first);
        std::map<std::string,int> tally;
        for (auto& w : kv.second) tally[w]++;
        int shown = 0;
        for (auto& t : tally) {
            std::printf("      %-52s x%d\n", t.first.c_str(), t.second);
            if (++shown >= 400) { std::printf("      ... (%zu distinct)\n", tally.size()); break; }
        }
    }
    if (!unhandledWhere.empty()) {
        std::printf("\nwhere the unhandled selectors occur:\n");
        for (auto& kv : unhandledWhere) {
            std::printf("  sel=%u (op %d):\n", kv.first, 55 - (int)kv.first);
            std::map<std::string,int> tally;
            for (auto& w : kv.second) tally[w]++;
            for (auto& t : tally)
                std::printf("      %-52s x%d\n", t.first.c_str(), t.second);
        }
    }
    return 0;
}

// -------------------------------------------------------------- --ground
//
// GroundRef: the 9 natives any shipped script actually references, checked
// against hand-computed geometry. The road network is empty until loaded, so
// the first block verifies that an unloaded host takes the engine's own
// no-result path (null) rather than inventing a road.
static int groundDemo(VM& vm) {
    int fails = 0;
    Class* vc = vm.find("java.lang.Vector3");
    if (!vc) { std::printf("java.lang.Vector3 missing\n"); return 1; }

    auto vec = [&](float x, float y, float z) {
        Obj* o = vm.alloc(vc);
        auto set = [&](const char* n, float f) {
            auto it = vc->fieldSlot.find(n);
            if (it != vc->fieldSlot.end() && (size_t)it->second < o->fields.size())
                o->fields[it->second] = Value::ofFlt(f);
        };
        set("x", x); set("y", y); set("z", z);
        return Value::ofObj(o);
    };
    auto comp = [&](Value v, const char* n) {
        if (v.t != VT::Obj || !v.o) return 0.f;
        auto it = v.o->cls->fieldSlot.find(n);
        if (it == v.o->cls->fieldSlot.end()) return 0.f;
        return v.o->fields[it->second].asF();
    };
    auto call = [&](const char* k, std::vector<Value> args) {
        return vm.callNative(k, Value::nil(), args);
    };
    auto check = [&](const char* what, bool ok) {
        std::printf("  %-46s %s\n", what, ok ? "ok" : "FAIL");
        if (!ok) fails++;
    };
    const char* NC1 = "java.util.resource.GroundRef.getNearestCross"
                      "(Ljava.lang.Vector3;)Ljava.lang.Vector3;";
    const char* NC2 = "java.util.resource.GroundRef.getNearestCross"
                      "(Ljava.lang.Vector3;F)Ljava.lang.Vector3;";
    const char* SD  = "java.util.resource.GroundRef.getStartDirection"
                      "(Ljava.lang.Vector3;Ljava.lang.Vector3;)Ljava.lang.Vector3;";
    const char* RL  = "java.util.resource.GroundRef.getRouteLength"
                      "(Ljava.lang.Vector3;Ljava.lang.Vector3;)F";
    const char* AR  = "java.util.resource.GroundRef.alignToRoad"
                      "(Ljava.lang.Vector3;)[Ljava.lang.Vector3;";

    std::printf("no road network loaded (the engine's no-result path):\n");
    groundNet().clear();
    check("getNearestCross -> null", call(NC1, {vec(0,0,0)}).t == VT::Nil);
    check("getStartDirection -> null",
          call(SD, {vec(0,0,0), vec(1,0,0)}).t == VT::Nil);
    check("alignToRoad -> null", call(AR, {vec(0,0,0)}).t == VT::Nil);
    check("getRouteLength -> 0", call(RL, {vec(0,0,0), vec(1,0,0)}).asF() == 0.f);

    // An L: (0,0,0) -> (100,0,0) -> (100,0,100). Arc lengths 0, 100, 200.
    std::printf("\nL-shaped road, arc lengths 0 / 100 / 200:\n");
    {
        GroundNet& g = groundNet();
        g.clear();
        g.paths.emplace_back();
        g.paths.back().pts = { {0,0,0}, {100,0,0}, {100,0,100} };
        g.paths.back().finish();
        g.crossings = { {0,0,0}, {100,0,0}, {100,0,100} };
        check("path length is 200", std::fabs(g.paths[0].length - 200.f) < 1e-3f);
    }

    // nearest crossing to (90,0,5) is (100,0,0), at sqrt(100+25) = 11.18
    {
        Value r = call(NC1, {vec(90,0,5)});
        check("nearestCross(90,0,5) = (100,0,0)",
              r.t == VT::Obj && std::fabs(comp(r,"x")-100.f) < 1e-3f
                             && std::fabs(comp(r,"z")-0.f)   < 1e-3f);
        // The second argument is a TARGET DISTANCE, not a radius. RaceSetup
        // is what settles it:
        //     pStart  = getNearestCross(player.car.getPos());
        //     pFinish = getNearestCross(pStart, 500 + random() * 300);
        // which wants a finish line 500-800 m away, not every crossing
        // within 800 m of the start - read as a radius it handed back the
        // crossing the player was parked on and the race was 0 m long.
        // The three crossings here sit 90.1, 11.2 and 95.5 m from (90,0,5),
        // so asking for ~5 m gives the 11.2 one and asking for ~95 m gives
        // the 95.5 one. A radius reading would answer 11.2 to both.
        {
            Value near = call(NC2, {vec(90,0,5), Value::ofFlt(5.f)});
            check("target distance 5 -> the 11.2 m crossing",
                  near.t == VT::Obj && std::fabs(comp(near,"x")-100.f) < 1e-3f
                                    && std::fabs(comp(near,"z")-  0.f) < 1e-3f);
            Value far = call(NC2, {vec(90,0,5), Value::ofFlt(95.f)});
            check("target distance 95 -> the 95.5 m crossing, not the nearest",
                  far.t == VT::Obj && std::fabs(comp(far,"x")-100.f) < 1e-3f
                                   && std::fabs(comp(far,"z")-100.f) < 1e-3f);
        }
    }

    // alignToRoad(50,0,10) -> point (50,0,0), direction (1,0,0)
    {
        Value r = call(AR, {vec(50,0,10)});
        const bool shape = (r.t == VT::Arr && r.a && r.a->v.size() == 2);
        check("alignToRoad returns 2 Vector3", shape);
        if (shape) {
            Value p = r.a->v[0], d = r.a->v[1];
            check("  point is (50,0,0)",
                  std::fabs(comp(p,"x")-50.f) < 1e-3f &&
                  std::fabs(comp(p,"z")- 0.f) < 1e-3f);
            check("  direction is (1,0,0)",
                  std::fabs(comp(d,"x")-1.f) < 1e-3f &&
                  std::fabs(comp(d,"z")-0.f) < 1e-3f);
        }
    }

    // getRouteLength: arc(10,0,0) = 10, arc(100,0,50) = 150 -> 140
    {
        const float got = call(RL, {vec(10,0,0), vec(100,0,50)}).asF();
        std::printf("  routeLength (10,0,0)->(100,0,50) = %.3f (want 140)\n", got);
        check("  = |150 - 10| = 140", std::fabs(got - 140.f) < 1e-2f);
        // and it is symmetric, being an absolute difference
        const float rev = call(RL, {vec(100,0,50), vec(10,0,0)}).asF();
        check("  symmetric", std::fabs(rev - got) < 1e-3f);
    }

    // getStartDirection: along the path towards the destination, so the
    // direction flips with the order of the arguments.
    {
        Value f = call(SD, {vec(10,0,0), vec(100,0,50)});
        check("startDirection fwd = (1,0,0)",
              f.t == VT::Obj && std::fabs(comp(f,"x")-1.f) < 1e-3f);
        Value b = call(SD, {vec(100,0,50), vec(10,0,0)});
        check("startDirection back = (0,0,-1)",
              b.t == VT::Obj && std::fabs(comp(b,"z")+1.f) < 1e-3f
                             && std::fabs(comp(b,"x")-0.f) < 1e-3f);
    }

    // fog and traffic bookkeeping
    std::printf("\nfog and traffic state:\n");
    groundResetState();
    {
        std::vector<Value> a{ Value::ofInt(0x00A0B0B0), Value::ofFlt(0.f),
                              Value::ofFlt(1000.f) };
        vm.callNative("java.util.resource.GroundRef.setFog(IFF)V", Value::nil(), a);
        check("setFog stored (Drag_Track's own call)",
              groundFogSet() && groundFogColour() == 0x00A0B0B0
              && groundFogFar() == 1000.f);
    }
    {
        const char* AT = "java.util.resource.GroundRef.addTrafficP"
                         "(Ljava.util.resource.GameRef;Ljava.lang.Vector3;IFFF)I";
        std::vector<Value> a1{ Value::nil(), vec(1,2,3), Value::ofInt(7),
                               Value::ofFlt(1), Value::ofFlt(2), Value::ofFlt(3) };
        const int id1 = vm.callNative(AT, Value::nil(), a1).asI();
        std::vector<Value> a2 = a1;
        const int id2 = vm.callNative(AT, Value::nil(), a2).asI();
        check("addTrafficP hands out distinct ids",
              id1 > 0 && id2 > 0 && id1 != id2);
        check("two entries recorded", groundTrafficCount() == 2);
        std::vector<Value> none;
        vm.callNative("java.util.resource.GroundRef.delTraffic()V",
                      Value::nil(), none);
        check("delTraffic clears them", groundTrafficCount() == 0);
    }
    {
        std::vector<Value> a{ vec(5,0,5), Value::ofFlt(12.f) };
        vm.callNative("java.util.resource.GroundRef.haltTrafficCross"
                      "(Ljava.lang.Vector3;F)V", Value::nil(), a);
        std::vector<Value> b{ vec(0,0,0), vec(10,0,0) };
        vm.callNative("java.util.resource.GroundRef.haltTrafficPath"
                      "(Ljava.lang.Vector3;Ljava.lang.Vector3;)V", Value::nil(), b);
        check("two halt regions recorded", groundHaltCount() == 2);
    }

    // The engine reads coordinates by NAMED FIELD, so anything with x/y/z
    // works. Ypr has x? No - use a Vector3 subclass-free check: feed a Ypr,
    // which has y/p/r, and confirm the call still returns rather than crashing.
    std::printf("\nduck-typed argument (engine reads x/y/z by name):\n");
    {
        Class* yc = vm.find("java.lang.Ypr");
        if (yc) {
            Obj* y = vm.alloc(yc);
            Value r = call(NC1, {Value::ofObj(y)});
            // Ypr carries no x/z, so readVec finds nothing and the native
            // declines rather than reading garbage.
            check("a Ypr (no x/z) is declined, not misread", r.t == VT::Nil);
        }
    }

    std::printf("\n%s\n", fails == 0 ? "PASS" : "FAIL");
    return fails == 0 ? 0 : 1;
}


// --------------------------------------------------------------- --diff4
//
// Engine-vs-host differential for the four interpreter defects. The engine's
// side was produced by the instrumented compile-button handler and read out of
// hostdiff.bin; this runs the SAME compiled methods here and compares.
//
// The probes are positional on purpose: sarg3(1,2,3) returns a*100+b*10+c, so
// a slot mix-up comes back as a permuted number that names the permutation
// rather than as unattributable noise.
static int diff4Demo(VM& vm) {
    Class* od = vm.find("java.game.OptionsDialog");
    if (!od) { std::printf("java.game.OptionsDialog missing\n"); return 1; }
    vm.runStaticInit(od);

    struct Case { const char* label; const char* method; bool isStatic;
                  std::vector<float> args; float engine; };
    const Case cases[] = {
        { "static 3 args (bug 1)",      "sarg3", true,  {1,2,3}, 123.f },
        { "static 2 args (bug 1)",      "sarg2", true,  {7,1},    71.f },
        { "unqualified call (bug 2)",   "iarg3", false, {1,2,3}, 123.f },
        { "|= compound assign (bug 3)", "orprobe", true, {},        7.f },
        { "new int[5].length (bug 4)",  "arrprobe", true, {0},      5.f },
        { "  ia[3] round-trip",         "arrprobe", true, {1},      9.f },
        { "  ia[0] round-trip",         "arrprobe", true, {2},      2.f },
        { "  new float[3], fa[1]",      "arrprobe", true, {3},    2.5f },
    };
    Obj* self = vm.alloc(od);
    vm.runFieldInit(od, self);

    int fails = 0;
    std::printf("%-30s %10s %10s  %s\n", "probe", "engine", "host", "");
    for (const Case& c : cases) {
        Method* m = vm.resolveByName(od, c.method, c.args.size());
        if (!m) { std::printf("%-30s   method not found\n", c.label); fails++; continue; }
        std::vector<Value> a;
        for (float f : c.args) a.push_back(Value::ofFlt(f));
        const Value r = vm.invoke(m, c.isStatic ? Value::nil() : Value::ofObj(self), a);
        const float got = r.asF();
        const bool ok = std::fabs(got - c.engine) < 1e-3f;
        std::printf("%-30s %10.3f %10.3f  %s\n", c.label, c.engine, got,
                    ok ? "match" : "MISMATCH");
        if (!ok) fails++;
    }
    std::printf("\n%s\n", fails == 0
        ? "PASS - the host agrees with the engine on every probe"
        : "FAIL");
    return fails == 0 ? 0 : 1;
}


// --------------------------------------------------------------- --axes
// Dump java.io.Input's AXIS_* static finals as "name value" lines, so the
// control-set decoder can label bindings from the corpus rather than assume
// the constants follow declaration order.
static int cfgDemo(VM& vm) {
    Class* c = vm.find("java.util.Config");
    if (!c) { std::printf("java.util.Config missing\n"); return 1; }
    vm.runStaticInit(c);
    for (const auto& kv : c->statics)
        std::printf("%-28s t=%d  i=%d  f=%g\n", kv.first.c_str(),
                    (int)kv.second.t, kv.second.i, kv.second.f);
    return 0;
}

static int axesDemo(VM& vm) {
    Class* c = vm.find("java.io.Input");
    if (!c) { std::printf("java.io.Input missing\n"); return 1; }
    vm.runStaticInit(c);
    int n = 0;
    for (const auto& kv : c->statics) {
        if (kv.first.rfind("AXIS_", 0) != 0) continue;
        std::printf("%s %d\n", kv.first.c_str(), kv.second.asI());
        n++;
    }
    if (n == 0) std::printf("# no AXIS_ statics found\n");
    return 0;
}


// --------------------------------------------------------------- --gaps
// What is still missing, sourced from the host's own registry rather than by
// scanning the source for registration calls. tools/natrank.py does the
// latter and cannot see registrations built by string concatenation, so it
// reports implemented natives as missing - it has been wrong this way before.
static int gapsDemo(VM& vm) {
    std::printf("declared entries : %zu\n", vm.stubCount() + vm.implementedCount());
    std::printf("implemented      : %zu\n", vm.implementedCount());
    std::printf("stubbed          : %zu\n\n", vm.stubCount());
    std::printf("# stubbed natives, one per line (type-correct defaults)\n");
    for (const std::string& k : vm.stubNames()) std::printf("%s\n", k.c_str());
    return 0;
}


// -------------------------------------------------------------- --render
// The renderer boundary, checked against the one viewport in the corpus whose
// construction ships in source: Catalog.java builds
//     new Viewport( 12, 0.53, 0.205, 0.45, 0.40 )
// so the expected values are arithmetic, not a guess.
static int renderDemo(VM& vm) {
    int fails = 0;
    auto check = [&](const char* what, bool ok, float got, float want) {
        std::printf("  %-40s %9.4f (want %.4f)  %s\n", what, got, want,
                    ok ? "ok" : "FAIL");
        if (!ok) fails++;
    };
    Class* vc = vm.find("java.render.Viewport");
    if (!vc) { std::printf("java.render.Viewport missing\n"); return 1; }
    Obj* vp = vm.alloc(vc);
    vm.runFieldInit(vc, vp);
    Value self = Value::ofObj(vp);

    std::printf("Viewport from Catalog.java: (12, 0.53, 0.205, 0.45, 0.40)\n");
    {
        std::vector<Value> a{ Value::ofInt(12), Value::ofFlt(0.53f),
                              Value::ofFlt(0.205f), Value::ofFlt(0.45f),
                              Value::ofFlt(0.40f) };
        vm.callNative("java.render.Viewport.create(IFFFF)V", self, a);
    }
    auto g = [&](const char* k) {
        std::vector<Value> none;
        return vm.callNative(std::string("java.render.Viewport.") + k, self, none).asF();
    };
    check("getLeft",   std::fabs(g("getLeft()F")   - 0.53f)  < 1e-5f, g("getLeft()F"),   0.53f);
    check("getTop",    std::fabs(g("getTop()F")    - 0.205f) < 1e-5f, g("getTop()F"),    0.205f);
    check("getWidth",  std::fabs(g("getWidth()F")  - 0.45f)  < 1e-5f, g("getWidth()F"),  0.45f);
    check("getHeight", std::fabs(g("getHeight()F") - 0.40f)  < 1e-5f, g("getHeight()F"), 0.40f);
    // 800x600 from Config: (0.45*800)/(0.40*600) = 360/240 = 1.5
    check("getAspect  (0.45*800)/(0.40*600)",
          std::fabs(g("getAspect()F") - 1.5f) < 1e-4f, g("getAspect()F"), 1.5f);

    {   // resize must move it
        std::vector<Value> a{ Value::ofFlt(0.f), Value::ofFlt(0.f),
                              Value::ofFlt(1.f), Value::ofFlt(1.f) };
        vm.callNative("java.render.Viewport.resize(FFFF)V", self, a);
        check("after resize to full screen, aspect = 800/600",
              std::fabs(g("getAspect()F") - (800.f/600.f)) < 1e-4f,
              g("getAspect()F"), 800.f/600.f);
    }

    std::printf("\nGfxEngine\n");
    {
        std::vector<Value> none;
        Value n = vm.callNative("java.render.GfxEngine.numDisplayModes()I",
                                Value::nil(), none);
        std::printf("  %-40s %d  %s\n", "numDisplayModes (the configured one)",
                    n.asI(), n.asI() >= 1 ? "ok" : "FAIL");
        if (n.asI() < 1) fails++;
        std::vector<Value> z{ Value::ofInt(0) };
        Value nm = vm.callNative(
            "java.render.GfxEngine.displayModeName(I)Ljava.lang.String;",
            Value::nil(), z);
        std::printf("  %-40s %s\n", "displayModeName(0)",
                    nm.s ? nm.s->c_str() : "(null)");
        std::vector<Value> vn{ Value::ofStr(vm.intern("intro.bik")),
                               Value::ofInt(0), Value::ofInt(0) };
        vm.callNative("java.render.GfxEngine.openVideo(Ljava.lang.String;II)I",
                      Value::nil(), vn);
        std::vector<Value> none2;
        const int playing = vm.callNative(
            "java.render.GfxEngine.isPlayingVideo()I", Value::nil(), none2).asI();
        std::vector<Value> none3;
        vm.callNative("java.render.GfxEngine.closeVideo()V", Value::nil(), none3);
        std::vector<Value> none4;
        const int after = vm.callNative(
            "java.render.GfxEngine.isPlayingVideo()I", Value::nil(), none4).asI();
        std::printf("  %-40s %d then %d  %s\n", "openVideo / closeVideo",
                    playing, after, (playing == 1 && after == 0) ? "ok" : "FAIL");
        if (!(playing == 1 && after == 0)) fails++;
    }

    std::printf("\nknown gaps, returning the engine's no-result rather than a guess:\n");
    {
        Class* v3 = vm.find("java.lang.Vector3");
        Obj* p = v3 ? vm.alloc(v3) : nullptr;
        std::vector<Value> a{ p ? Value::ofObj(p) : Value::nil(), Value::ofInt(0) };
        Value r = vm.callNative(
            "java.render.Viewport.unproject(Ljava.lang.Vector3;I)Ljava.lang.Vector3;",
            self, a);
        std::printf("  %-40s %s\n", "unproject (needs a projection)",
                    r.t == VT::Nil ? "null" : "non-null");
        std::vector<Value> b{ Value::ofStr(vm.intern("TEST")), Value::nil() };
        Value w = vm.callNative("java.render.Text.getWidthPixels"
                                "(Ljava.lang.String;Ljava.util.resource.ResourceRef;)F",
                                Value::nil(), b);
        std::printf("  %-40s %g  (needs font metrics)\n",
                    "Text.getWidthPixels", w.asF());
    }
    std::printf("\n%s\n", fails == 0 ? "PASS" : "FAIL");
    return fails == 0 ? 0 : 1;
}


// --------------------------------------------------------------- --scene
// The resource / scene-graph layer: parenting, transforms, lifecycle.
// ------------------------------------------------------------------ --peds
// Walk pedestrians on the mesh decoded out of city.walk and check they stay
// on it. "Inside the polygon it is standing in" is the whole test: a
// pedestrian that leaves its cell is on the road or inside a building.
static int pedsDemo(const char* walk, int n, int steps, float dt) {
    std::string err;
    if (!walkNet().load(walk, &err)) {
        std::printf("cannot load %s: %s\n", walk, err.c_str());
        return 1;
    }
    size_t portals = 0, resolved = 0, verts = 0;
    for (const WalkCell& c : walkNet().cells) {
        verts += c.px.size();
        for (int e : c.edgeTo)
            if (e >= 0) { portals++; if (walkNet().index(e) >= 0) resolved++; }
    }
    std::printf("walk mesh      : %zu leaf cells, %zu edges, %zu portals"
                " (%zu reach a decoded cell)\n",
                walkNet().cells.size(), verts, portals, resolved);
    // Does the decode agree with the line's own bounding box? That is the
    // check on the coordinate frame, independent of anything else.
    size_t centroidIn = 0, inBox = 0;
    for (const WalkCell& c : walkNet().cells) {
        if (walkNet().inside(c, c.cx, c.cz)) centroidIn++;
        bool all = true;
        for (size_t k = 0; k < c.px.size(); k++)
            if (c.px[k] < c.box[0] - 2.f || c.px[k] > c.box[3] + 2.f ||
                c.pz[k] < c.box[2] - 2.f || c.pz[k] > c.box[5] + 2.f) { all = false; break; }
        if (all) inBox++;
    }
    std::printf("               : centroid inside its polygon %zu, polygon inside its box %zu\n",
                centroidIn, inBox);

    PedSim& ps = pedSim();
    ps.clear();
    ps.bind(walkNet());
    ps.spawn(n);
    {
        size_t edges = 0, linked = 0;
        for (const WalkCell& c : walkNet().cells) {
            edges += c.edgeNbr.size();
            for (int nb : c.edgeNbr) if (nb >= 0) linked++;
        }
        std::printf("adjacency      : %zu of %zu edges border another cell"
                    " (%.0f%%), from shared geometry\n",
                    linked, edges, edges ? 100.0 * (double)linked / (double)edges : 0.0);
    }
    std::printf("spawned        : %zu pedestrians\n", ps.peds.size());

    size_t crossings = 0, offEver = 0;
    double walked = 0;
    for (int i = 0; i < steps; i++) {
        ps.step(dt);
        crossings += ps.stats.crossings;
        offEver += ps.stats.offMesh;
        walked += (double)ps.stats.walking * (double)ps.stats.meanSpeed * dt;
        if (i == steps - 1)
            std::printf("  t=%6.1fs  walking %zu  mean %.2f m/s  off the mesh %zu\n",
                        (double)(i + 1) * dt, ps.stats.walking,
                        ps.stats.meanSpeed, ps.stats.offMesh);
    }
    std::printf("\nover %d steps of %.2fs (%.0f s simulated)\n", steps, dt,
                (double)steps * dt);
    std::printf("  distance walked    : %.0f m\n", walked);
    std::printf("  portals taken      : %zu\n", crossings);
    std::printf("  off-mesh pedestrian-steps: %zu\n", offEver);

    const bool ok = !ps.peds.empty() && offEver == 0 && walked > 0;
    std::printf("\n%s\n", ok
        ? "PASS - pedestrians walk and never leave the walkable polygons"
        : "FAIL");
    return ok ? 0 : 1;
}

// ------------------------------------------------------------------ --demo
// Run the game's OWN demo entry point rather than a hand-assembled view.
//
// The attract mode is java.game.Valocity.enter: it puts up the loading
// screen, picks a spawn near a crossing, reads the clock, and between 04:00
// and 22:00 asks the engine for nine batches of traffic. Everything it needs
// from the host is a map (a GroundRef with a road network under it) and the
// natives it calls on the way. Running it is the only honest test that the
// traffic work is wired to the game and not just to --view.
// Boot the game the way the engine does. java.game.Init is the startup
// class and its constructor IS the boot order:
//
//     Sound.init();
//     Frontend.init();
//     Frontend.loadingScreen.show();
//     Input.initControllers(world, "save/controls/active_control_set");
//     Input.enablePointingDevice();
//     gameLogic = new GameLogic();
//
// GameLogic comes LAST, after the controllers exist, because its own
// constructor ends with
//     player.controller = controllers[0];
// Constructing GameLogic on its own - which is what the harnesses did -
// leaves the player with no controller at all, and a player with no
// controller can never be handed a car to drive.
static Obj* bootGame(VM& vm, bool full) {
    Class* ic = vm.find("java.game.Init");
    Class* gl = vm.find("java.game.GameLogic");
    Class* in = vm.find("java.io.Input");
    if (!gl) return nullptr;
    vm.runStaticInit(gl);
    {   // Already booted?
        auto pf = gl->statics.find("player");
        if (pf != gl->statics.end() && pf->second.t == VT::Obj && pf->second.o)
            return pf->second.o;
    }

    std::map<std::string, int> bcalls;
    auto bprev = vm.callHook;
    vm.callHook = [&bcalls](Method* mm, Value, std::vector<Value>&,
                            Value&) -> bool {
        if (mm && mm->owner)
            bcalls[mm->owner->name + "." + mm->name
                   + (mm->isNative ? " [n]" : "")]++;
        return false;
    };
    const long long bsave = vm.budget;
    long long bcap = 400000000LL;
    if (const char* bc = getenv("SLRR_BOOT_BUDGET")) bcap = atoll(bc);
    vm.budget = vm.nodesExecuted + bcap;

    if (full && ic) {
        // The whole startup, in the engine's own order.
        vm.runStaticInit(ic);
        Obj* io = vm.alloc(ic);
        vm.runFieldInit(ic, io);
        std::vector<Value> ia{ Value::ofObj(nodeWTRoot(vm)) };
        Method* ctor = vm.resolve(ic, "<init>", "(I)");
        if (!ctor) ctor = vm.resolveByArgs(ic, "<init>", ia);
        if (ctor) vm.invoke(ctor, Value::ofObj(io), ia);
    } else {
        // The part of the startup the PLAYER needs. java.game.Init's
        // constructor is the boot order
        //     Sound.init(); Frontend.init(); loadingScreen.show();
        //     Input.initControllers(world, "save/controls/active_control_set");
        //     Input.enablePointingDevice();
        //     gameLogic = new GameLogic();
        // and only the last two lines bear on driving: GameLogic's own
        // constructor ends with `player.controller = controllers[0]`, so the
        // controllers have to exist first. Sound and the frontend are skipped
        // here because they are minutes of work for a headless race; `full`
        // runs them.
        // Input.initControllers is left OFF by default: it builds a
        // ControlSet per device out of save/controls/active_control_set and
        // that walk has not been made to terminate in this host yet (it runs
        // for minutes without reaching the end). Nothing in a race needs it -
        // City.startRace places player.car and startRace2 starts it, neither
        // through the controller - so it is behind `controllers` until the
        // walk is understood. Without it player.controller stays null, which
        // only costs the klampiPatch camera hand-off.
        // java.io.Input.initControllers used not to terminate here, so it
        // was opt-in.  It was never its own bug: the scan is
        //     while (i < n && (name = getDeviceName(i)) != null)
        //         if (name != "SysMouse") { ...; players++; }   i++;
        // and it needed getDeviceName to return nil past the end of the
        // device list, `!=` on references to compare identity, and `i++`
        // to actually increment.  With those three host defects fixed it
        // finishes in ~2000 nodes, so it runs by default now - without it
        // player.controller stays null and nobody is `controllable`.
        if (in && !getenv("SLRR_NO_CONTROLLERS")) {
            const double t0 = (double)clock() / CLOCKS_PER_SEC;
            vm.runStaticInit(in);
            std::vector<Value> ca{ Value::ofObj(nodeWTRoot(vm)),
                Value::ofStr(vm.intern("save/controls/active_control_set")) };
            if (Method* icm = vm.resolveByArgs(in, "initControllers", ca))
                vm.invoke(icm, Value::nil(), ca);
            std::vector<Value> none;
            if (Method* ep = vm.resolve(in, "enablePointingDevice", "()V"))
                vm.invoke(ep, Value::nil(), none);
            std::printf("   initControllers: %.1f s, %lld nodes\n",
                        (double)clock() / CLOCKS_PER_SEC - t0, vm.nodesExecuted);
            std::fflush(stdout);
        }
        const double t1 = (double)clock() / CLOCKS_PER_SEC;
        Obj* glo = vm.alloc(gl);
        vm.runFieldInit(gl, glo);
        std::vector<Value> none;
        if (Method* ctor = vm.resolveByArgs(gl, "<init>", none))
            vm.invoke(ctor, Value::ofObj(glo), none);
        std::printf("   new GameLogic  : %.1f s, %lld nodes\n",
                    (double)clock() / CLOCKS_PER_SEC - t1, vm.nodesExecuted);
        std::fflush(stdout);
    }

    const bool bover = vm.budgetHit;
    vm.budget = bsave;
    vm.budgetHit = false;
    vm.callHook = bprev;                       // BEFORE bcalls goes away
    if (getenv("SLRR_BOOT_TRACE") || bover) {
        std::printf("boot %s: %zu distinct calls\n",
                    bover ? "ABORTED on the node budget" : "ran", bcalls.size());
        std::vector<std::pair<int, std::string>> bs;
        for (const auto& kv : bcalls) bs.push_back({kv.second, kv.first});
        std::sort(bs.rbegin(), bs.rend());
        for (size_t i = 0; i < bs.size() && i < 12; i++)
            std::printf("   %-54s x%d\n", bs[i].second.c_str(), bs[i].first);
    }
    auto pf = gl->statics.find("player");
    return (pf != gl->statics.end() && pf->second.t == VT::Obj) ? pf->second.o
                                                                : nullptr;
}

// Where the player's car and the bot's end up, and what the player's
// controller was told to drive.
struct QrSide {
    Obj*        obj = nullptr;         // the Vehicle
    const RpkPack* pack = nullptr;     // its chassis entry
    uint32_t    entry = 0;
    std::string label, cfg;
    unsigned    handle = 0;
    float       pos[3] = {0, 0, 0};
};

// Read the chassis of a Vehicle: its entry, its label, and the .cfg the host
// assembles it from.
static void qrReadCar(Obj* veh, QrSide& out) {
    if (!veh || !veh->cls) return;
    out.obj = veh;
    if (const NodeState* vn = nodeOf(Value::ofObj(veh))) {
        out.handle = vn->id();
        for (int k = 0; k < 3; k++) out.pos[k] = vn->pos[k];
    }
    auto hf = veh->cls->fieldSlot.find("chassis");
    if (hf == veh->cls->fieldSlot.end()) return;
    const Value& hv = veh->fields[hf->second];
    if (hv.t != VT::Obj || !hv.o) return;
    if (const NodeState* hn = nodeOf(hv)) {
        out.pack  = static_cast<const RpkPack*>(hn->ownerPack);
        out.entry = hn->ridId;
        out.label = hn->name;
        out.cfg   = hn->nativeFile;
    }
}

// What --play needs out of the script's own quick-race setup. Filling this
// in and stopping is all the difference between the headless harness and the
// playable one: the shipped script picks the race either way.
struct QrHandoff {
    bool    ok = false;
    QrSide  me, rival;
    float   finish[3] = {0, 0, 0};
    float   botSkill = 1.f;
    float   startYaw = 0.f;       // the grid's heading, from the route
};

static int quickRaceRun(VM& vm, const std::string& rootStr, Class* gl,
                        Class* vc, Obj* player, const std::string& driver,
                        float aiOverride, QrHandoff* handoff);

// The race the live game has set up, read the way quickRaceRun reads the one
// it drives itself: City.startRace has parked GameLogic.player.car and
// raceBot.car on the grid and set raceFinish. False when the current section
// is not a City with a race on.
// An engine's samples straight from its folder, for a car whose engine
// parts never filled the chassis' tables (the quick race's and the demo's
// cars are put together without running those part scripts). The file names
// are the rpm each was recorded at; each row is heard from halfway to the
// row below it to halfway to the row above.
static bool engineSamplesFromFolder(const std::string& root, const std::string& label,
                                    std::vector<EngineSample>& idle, std::vector<EngineSample>& load) {
    std::string l = label;
    for (char& c : l) c = (char)std::tolower((unsigned char)c);
    std::string dir = "parts/engines/Einvagen_Duhen_Ishima_Focer";
    if (l.find("emer") != std::string::npos || l.find("baiern") != std::string::npos)
        dir = "parts/engines/Baiern_Emer";
    else if (l.find("superduty") != std::string::npos || l.find("prime") != std::string::npos
             || l.find("hauler") != std::string::npos)
        dir = "parts/engines/MC_Prime_SuperDuty";
    auto table = [&](const char* sub, std::vector<EngineSample>& out, float vmin, float vmax) {
        std::vector<std::pair<float, std::string>> rows;
        std::error_code ec;
        for (const auto& de : std::filesystem::directory_iterator(root + "/" + dir + "/sounds/" + sub, ec)) {
            const std::string n = de.path().filename().string();
            const float rpm = (float)std::atof(n.c_str());
            if (rpm > 100.f) rows.push_back({rpm, dir + "/sounds/" + sub + "/" + n});
        }
        std::sort(rows.begin(), rows.end());
        for (size_t i = 0; i < rows.size(); i++) {
            EngineSample e;
            e.file = rows[i].second;
            e.pitch = rows[i].first;
            e.pmin = i == 0 ? 0.f : 0.5f * (rows[i-1].first + rows[i].first);
            e.pmax = i + 1 == rows.size() ? 20000.f : 0.5f * (rows[i].first + rows[i+1].first);
            e.vmin = vmin; e.vmax = vmax;
            out.push_back(e);
        }
    };
    table("engine_IDL", idle, 0.45f, 0.6f);
    table("exhaust_WOT", load, 0.8f, 1.f);
    return !idle.empty() || !load.empty();
}

static bool qrFromLiveCity(VM& vm, QrHandoff& ho, bool* isDemo) {
    Class* gl = vm.find("java.game.GameLogic");
    if (!gl) return false;
    auto st = gl->statics.find("actualState");
    if (st == gl->statics.end() || st->second.t != VT::Obj || !st->second.o || !st->second.o->cls) return false;
    Obj* city = st->second.o;
    if (!vm.isSubclassOf(city->cls, "java.game.City")) return false;
    auto field = [&](Obj* o, const char* n) -> Value {
        if (!o || !o->cls) return Value::nil();
        auto it = o->cls->fieldSlot.find(n);
        if (it == o->cls->fieldSlot.end() || (size_t)it->second >= o->fields.size()) return Value::nil();
        return o->fields[it->second];
    };
    const Value fin = field(city, "raceFinish");
    if (fin.t != VT::Obj || !fin.o) return false;
    const Value fx = field(fin.o, "x"), fy = field(fin.o, "y"), fz = field(fin.o, "z");
    ho.finish[0] = fx.asF(); ho.finish[1] = fy.asF(); ho.finish[2] = fz.asF();
    auto pl = gl->statics.find("player");
    if (pl != gl->statics.end() && pl->second.t == VT::Obj) {
        const Value car = field(pl->second.o, "car");
        if (car.t == VT::Obj) qrReadCar(car.o, ho.me);
    }
    const Value bot = field(city, "raceBot");
    if (bot.t == VT::Obj && bot.o) {
        const Value car = field(bot.o, "car");
        if (car.t == VT::Obj) qrReadCar(car.o, ho.rival);
        const Value lvl = field(bot.o, "aiLevel");
        if (lvl.t != VT::Nil) ho.botSkill = lvl.asF();
    }
    const RoadRoute r = groundRouter().route(GVec{ho.me.pos[0], ho.me.pos[1], ho.me.pos[2]},
                                             GVec{ho.finish[0], ho.finish[1], ho.finish[2]});
    if (r.ok && r.pts.size() > 1)
        ho.startYaw = std::atan2(r.pts[1].x - r.pts[0].x, r.pts[1].z - r.pts[0].z);
    if (isDemo) {
        *isDemo = false;
        auto gm = gl->statics.find("gameMode"), gd = gl->statics.find("GM_DEMO");
        if (gm != gl->statics.end() && gd != gl->statics.end()) *isDemo = gm->second.asI() == gd->second.asI();
    }
    ho.ok = ho.me.pack && ho.rival.pack && r.ok;
    return ho.ok;
}

// ------------------------------------------------------------- --quickrace
//
// The PLAYER side. Quick race is its own entry path, and unlike the demo it
// runs through the game's own state machine the whole way:
//
//   MainMenuDialog.osdCommand(CMD_QUICKRACE)
//       GameLogic.loadDefaults();
//       GameLogic.gameMode = GM_QUICKRACE;
//       GameLogic.setTime((21 + random()*8) * 3600);     // a night race
//       if (player.car == null)
//           player.car = new Vehicle(player, <VS_DEMO descriptor>...);
//       GameLogic.changeActiveSection(new Valocity());
//
//   Valocity.enter(prev)                     prev is the menu, not a RaceSetup
//       super.enter(prev)                    -> City.enter builds raceBot
//       if (!(prev instanceof RaceSetup) && gameMode == GM_QUICKRACE) {
//           challenger = player; challenged = raceBot; raceState = 1;
//           if (GameLogic.racesetup == null) racesetup = new RaceSetup();
//           changeActiveSection(racesetup);
//       }
//
//   RaceSetup.enter(valocity)                the player's track picker
//       do { pStart  = map.getNearestCross(player.car.getPos());
//            pFinish = map.getNearestCross(pStart, 500 + random()*300); }
//       while (map.getStartDirection(pStart, pFinish) == null);
//
//   RaceSetup.osdCommand(CMD_RACE)           the player presses RACE
//       track.startRace(pStart, pFinish, forMoney);
//       changeActiveSection(track);          -> back into Valocity.enter,
//                                               which now skips the handoff
//
// and from there it is the same countdown and startRace2 the demo uses,
// except that the player's car goes on the grid instead of a second bot and
// startRace2 hands the controller the car:
//
//       player.controller.command("controllable " + player.car.id())
//
// so what this harness has to prove is that the player ends up with a car
// that is theirs to drive, on the grid, against a bot.
// --- the game -------------------------------------------------------------
//
// Everything before this was a harness: boot a piece, measure it, exit. This
// is the piece they were for: java.game.Init's constructor IS the game's
// entry point - the engine constructs it and everything else is script -
// and the host's job is only to keep the world ticking around it:
//
//     Init(0)                      on a scheduler task, because anything in
//                                  the boot may open a Dialog and block
//     schedOf(vm).tick(dt)         the script threads (GameLogic's time
//                                  refresher, parked dialogs)
//     dispatchGameEvents(now, dt)  timers and per-frame hooks
//     gameCursorClickAsync(...)    input, each tap on a task of its own
//     draw the render nodes        whatever the scripts built this frame
//
// The sections do the rest themselves: GameLogic's constructor ends in
// changeActiveSection(new SplashScreen(frontend:0x0005r)), the splash hands
// over to MainMenu, and MainMenu's dialog commands drive everything else.
// ------------------------------------------------------- car drawing core
// One assembled car as texture batches, built once and drawable from any
// camera: --carview orbits it, and the --game backdrop flies the main
// menu's own camera path round it.
// One batch per texture, as the map renderer does.
struct CarBatch {
    std::vector<RVertex> v;
    std::vector<uint32_t> i;
    const TextureFile* tex = nullptr;
    // The second diffuse layer. A car body's base slot is the PAINT
    // (default_white.png, swapped for default_<colour>.png below) and
    // this is the panel detail printed over it.
    const TextureFile* tex2 = nullptr;
    // The material's own reflection and illumination slots. The car path
    // ignored both for a long time, which is why chrome reflected the sky
    // by a guess and why nothing on a car was ever self-lit.
    const TextureFile* texRefl = nullptr;
    const TextureFile* texIllum = nullptr;
    float reflectAmount = 0.f;
    bool  reflectMasked = false;
    bool alphaTest = false;
    // SCX v3 material bit 0 is AlphaOpacity: the surface is see-through,
    // not a cutout. Alpha-testing a windscreen speckles it, because a
    // half-transparent texel either survives whole or vanishes.
    bool blend = false;
    float alpha = 1.f;
    bool untextured = false;
    bool shiny = false;
    float paint[3] = {1, 1, 1};
    bool paintUnderAlpha = false;
};

struct CarDraw {
    std::map<std::string, CarBatch> batches;
    std::map<std::string, TextureFile> texCache;
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    size_t tris = 0, drawnPieces = 0;
    // For picking: every triangle in car space and the piece it belongs to.
    // This is what the engine's cursor collision test answers from - which
    // PART is under the mouse, so the garage can name it and take it off.
    std::vector<float> pickV;            // 9 floats per triangle
    std::vector<uint16_t> pickPiece;     // one per triangle
    std::vector<std::string> pieceName;  // by piece index
    std::vector<uint32_t> pieceRes;      // the piece's entry id, by index
};

static void buildCarDraw(const Car& car, int colourIndex, const std::string& paint,
                         bool hideBody, CarDraw& out,
                         std::vector<std::string>* matLines,
                         const std::map<std::string, std::string>* piecePaint = nullptr,
                         const float* sagFR = nullptr,
                         const std::set<size_t>* skipPieces = nullptr);
// The career's way into the city. --play builds the whole city (terrain,
// placed objects, lights, the look of the hour) and runs it: a car the
// keyboard drives, traffic, pedestrians, collision, the chase camera. The
// career has its own loop, scene tree and UI. So when a career section
// stands on a city-scale map, the career calls viewDemo with a host, and
// --play's own loop runs the city while calling back into the career once
// a frame: `step` runs the career's frame (input, script threads, events),
// `overlay` draws the career's UI over the finished picture. When the
// section leaves the map, `step` says so and the world is torn down.
// How one particular car looks, beyond its pack assembly: the paint its
// panels carry and the pieces that have been taken off.
struct CarLook {
    std::string paint;                              // body: path, colour word or "#rrggbb"
    std::map<std::string, std::string> piecePaint;  // "name@rid" or "name"
    std::set<size_t> skip;                          // piece indices not fitted
};
struct CityHost {
    const CarLook* look = nullptr;
    // A race the game has set up (City.startRace), and whether nobody
    // drives the player's car (the attract-mode demo).
    bool haveRace = false, autopilot = false;
    QrHandoff race;
    // The career's own GL renderer, when it has one: the city draws with it
    // and the career's UI goes on top without the frame leaving the card.
    GlRenderer* gl = nullptr;
    Window* win = nullptr;          // the career's window (may not be open)
    // One career frame, without drawing: input, script threads, events.
    // False when the career has left the city (or is over).
    std::function<bool()> step;
    // Whether the frame just stepped is going to be looked at. A headless
    // script only needs the frames it records.
    std::function<bool()> wantFrame;
    // The finished city frame: the career draws its UI on it (and records).
    std::function<void(Framebuffer&)> overlay;
    // The car the player is in and where the script put it.
    const RpkPack* carPack = nullptr;
    uint32_t carId = 0;
    bool  haveStart = false;
    float startPos[3] = {0, 0, 0}, startDir[3] = {0, 0, 1};
    // Where the car is now, each frame, for the script side.
    std::function<void(const float pos[3], float yaw, float speed, float rpm, int gear, float throttle)> pose;
    // The rival's, in a race: its Vehicle follows, and the race triggers
    // (the finish line) are tested against both cars.
    std::function<void(const float pos[3], float yaw)> rivalPose;
    // The engines' torque curves, as the game's dyno computed them; empty
    // when a car's engine never ran calcDyno.
    std::vector<float> torque, rivalTorque;
    float torqueStep = 0.f, rivalTorqueStep = 0.f;
};
static CityHost* gCityHost = nullptr;
static bool gSunShadowsWanted = true;      // Config.shadows

// --- the in-car OSD ---------------------------------------------------------
// Player.showOsd() sends "osd <id>" to the controller and the engine draws the
// instruments itself; the scripts only own the GPS frame. The art is in
// cars.rpk: osd.png is the round rev counter (with windows for speed, gear,
// nitro and boost, and the red pin in a strip at its right edge) and
// SL2_Digital_Font_render.png the LCD glyphs. The layout below is measured
// off the texture: the tick ring is a circle of radius 180 px about
// (519, 432), and the thousands sit at the angles in kDialDeg.
static void osdBlit(Framebuffer& fb, const Image& im,
                    float sx0, float sy0, float sx1, float sy1,
                    float ox, float oy, float ax, float ay, float bx, float by,
                    const float tint[4]) {
    if (im.rgba.empty() || fb.w <= 0 || fb.h <= 0) return;
    // A textured quad like any other, so it lands wherever the frame is
    // being drawn - the software buffer or the card.
    Material mat;
    mat.texture = &im;
    mat.blend = true; mat.alphaTest = false; mat.twoSided = true; mat.useVertexColour = true;
    Light lit; lit.ambient = 1.f; lit.strength = 0.f;
    const float cx[4] = {ox, ox + ax, ox + ax + bx, ox + bx};
    const float cy[4] = {oy, oy + ay, oy + ay + by, oy + by};
    const float cu[4] = {sx0, sx1, sx1, sx0}, cv[4] = {sy0, sy0, sy1, sy1};
    RVertex v[4];
    for (int k = 0; k < 4; k++) {
        v[k].pos[0] = cx[k] / fb.w * 2.f - 1.f;
        v[k].pos[1] = 1.f - cy[k] / fb.h * 2.f;
        v[k].pos[2] = 0.f;
        v[k].uv[0] = cu[k] / (float)im.width; v[k].uv[1] = cv[k] / (float)im.height;
        for (int q = 0; q < 4; q++) v[k].rgba[q] = (uint8_t)(std::min(1.f, std::max(0.f, tint[q])) * 255.f + 0.5f);
        v[k].nrm[0] = 0; v[k].nrm[1] = 0; v[k].nrm[2] = 1;
    }
    const uint32_t ix[6] = {0, 1, 2, 0, 2, 3};
    const Mat4 id;
    drawTriangles(fb, id, v, 4, ix, 6, mat, lit);
}

struct CityOsd {
    bool tried = false, ok = false;
    TextureFile dial, font;
    void load(const std::string& root) {
        if (tried) return;
        tried = true;
        std::string e;
        ok = loadTexture(resolveCaseInsensitive(root, "cars/textures/osd.png"), dial, &e)
          && loadTexture(resolveCaseInsensitive(root, "cars/textures/SL2_Digital_Font_render.png"), font, &e)
          && dial.ok() && font.ok();
        if (!ok) std::printf("[game] no OSD art (%s)\n", e.c_str());
    }
    // unitMetres: System.setMeasure's unit (1000 km, 1600 miles), as the exe's
    // own speedometer divides by it.
    void draw(Framebuffer& fb, float kmh, float rpm, int gear, float unitMetres = 1000.f) const {
        const bool metric = unitMetres < 1300.f;
        if (!ok) return;
        const Image& di = dial.levels[0].image;
        const Image& fo = font.levels[0].image;
        // The dial's own corner of the texture, bottom right of the screen.
        const float s = fb.h / 768.f * 0.62f;
        const float sx0 = 300.f, sy0 = 218.f, sx1 = 740.f, sy1 = 600.f;
        const float ox = fb.w - (sx1 - sx0) * s - 6.f * s, oy = fb.h - (sy1 - sy0) * s;
        const float white[4] = {1, 1, 1, 1};
        osdBlit(fb, di, sx0, sy0, sx1, sy1, ox, oy, (sx1 - sx0) * s, 0, 0, (sy1 - sy0) * s, white);
        auto X = [&](float tx) { return ox + (tx - sx0) * s; };
        auto Y = [&](float ty) { return oy + (ty - sy0) * s; };
        // The pin.
        static const float kDialDeg[10] = {195.8f, 176.6f, 154.2f, 132.1f, 110.0f,
                                           86.8f, 60.5f, 33.7f, 7.5f, -16.2f};
        const float k = std::min(9.f, std::max(0.f, rpm / 1000.f));
        const int k0 = std::min(8, (int)k);
        const float deg = kDialDeg[k0] + (kDialDeg[k0 + 1] - kDialDeg[k0]) * (k - k0);
        const float th = deg * 3.14159265f / 180.f;
        const float dx = std::cos(th), dy = -std::sin(th);
        const float nx = -dy, ny = dx;
        const float r0 = 118.f * s, r1 = 172.f * s, w = 21.f * s;
        const float cx = X(519.f), cy = Y(432.f);
        osdBlit(fb, di, 950.f, 458.f, 971.f, 571.f,
                cx + dx * r0 - nx * w * 0.5f, cy + dy * r0 - ny * w * 0.5f,
                nx * w, ny * w, dx * (r1 - r0), dy * (r1 - r0), white);
        // The LCD windows: speed, then the gear.
        static const int kCell[13] = {0, 18, 36, 55, 74, 92, 112, 129, 148, 168, 188, 208, 229};
        static const int kWord[9] = {229, 257, 291, 325, 359, 392, 425, 455, 492};
        const float ink[4] = {0.07f, 0.08f, 0.07f, 0.92f};
        auto glyph = [&](int a, int b, float gx, float gy, float gs, const float* col) {
            osdBlit(fb, fo, (float)a, 4.f, (float)b, 28.f, gx, gy, (b - a) * gs * s, 0, 0, 24.f * gs * s, col);
            return (b - a) * gs * s;
        };
        char num[8];
        std::snprintf(num, sizeof num, "%d", (int)std::min(999.f, std::fabs(kmh) * 1000.f / unitMetres + 0.5f));
        const float gs = 1.25f;
        float pen = X(524.f);
        for (int i = (int)std::strlen(num) - 1; i >= 0; i--) {
            const int dgt = num[i] - '0';
            const int ci = dgt == 0 ? 9 : dgt - 1;
            pen -= (kCell[ci + 1] - kCell[ci]) * gs * s;
            glyph(kCell[ci], kCell[ci + 1], pen, Y(437.f), gs, ink);
        }
        if (gear >= 1 && gear <= 6) {
            const float wd = (kWord[gear] - kWord[gear - 1]) * gs * s;
            glyph(kWord[gear - 1], kWord[gear], X(564.f) - wd * 0.5f, Y(437.f), gs, ink);
        } else {
            const int ci = gear < 0 ? 11 : 10;         // R, N
            const float wd = (kCell[ci + 1] - kCell[ci]) * gs * s;
            glyph(kCell[ci], kCell[ci + 1], X(564.f) - wd * 0.5f, Y(437.f), gs, ink);
        }
        // The unit, small, over the speed window.
        const int uw = metric ? 7 : 6;                 // KM/H, MPH
        const float wu = (kWord[uw + 1] - kWord[uw]) * 0.7f * s;
        glyph(kWord[uw], kWord[uw + 1], X(482.f) - wu * 0.5f, Y(408.f), 0.7f, white);
    }
};

static int viewDemo(VM& vm, const char* root, const char* want, const char* outPath,
                    int argc, char** argv, int argAt);
// How many cores drawCarDraw fills on. 1 is the sequential reference path;
// the career window sets it to the machine's core count.
static int gCarDrawThreads = 1;
static void drawCarDraw(Framebuffer& fb, const Mat4& mvp, const CarDraw& cd,
                        const Light& lit, const float tint[3],
                        const Image* envImage, RasterStats* st);
static float lum24(int c);
static bool buildMapSectionDraw(const ResourceDB& db, const RpkPack& pk,
                                uint32_t sectionId, const std::string& root,
                                CarDraw& out);

namespace {

// What GameLogic.activeSection currently is, by class name.

// How far the tyre's top sits below the body directly above it, for the left
// wheel at one end of the car: the lowest chassis/body-panel vertex within a
// narrow column over the wheel centre, minus the tyre's highest point. The
// cfg authors every wheel hanging at full droop (the SunStrip's tyre is
// 0.28 m below its own wheelhouse), so this is what standing the car on its
// springs has to take up.
static float archClearance(const Car& car, bool front) {
    const CarPiece* tyre = nullptr;
    for (const CarPiece& cp : car.pieces)
        if (cp.name == "tyre" && cp.pos[0] < 0 && (front ? cp.pos[2] < 0 : cp.pos[2] > 0))
            { tyre = &cp; break; }
    if (!tyre) return 0.f;
    auto world = [](const CarPiece& cp, const ScxVertex& v, float w[3]) {
        for (int k = 0; k < 3; k++)
            w[k] = cp.mat[k*3]*v.pos[0] + cp.mat[k*3+1]*v.pos[1] + cp.mat[k*3+2]*v.pos[2] + cp.pos[k];
    };
    float top = -1e9f;
    {
        ScxFile sf; std::string e;
        if (!loadScx(tyre->meshPath, sf, &e)) return 0.f;
        for (const ScxMesh& m : sf.meshes) for (const ScxVertex& v : m.verts) {
            float w[3]; world(*tyre, v, w); top = std::max(top, w[1]);
        }
    }
    float arch = 1e9f;
    for (const CarPiece& cp : car.pieces) {
        if (!(cp.isChassis || cp.category == 2)) continue;
        ScxFile sf; std::string e;
        if (!loadScx(cp.meshPath, sf, &e)) continue;
        for (const ScxMesh& m : sf.meshes) {
            if (m.physics) continue;
            for (const ScxVertex& v : m.verts) {
                float w[3]; world(cp, v, w);
                if (std::fabs(w[2] - tyre->pos[2]) > 0.04f || std::fabs(w[0] - tyre->pos[0]) > 0.12f)
                    continue;
                if (w[1] <= tyre->pos[1] + 0.05f) continue;
                arch = std::min(arch, w[1]);
            }
        }
    }
    return (arch < 1e8f && top > -1e8f) ? arch - top : 0.f;
}

static std::string gameActiveSection(VM& vm) {
    Class* gl = vm.find("java.game.GameLogic");
    if (!gl) return "?";
    // GameLogic.changeActiveSection keeps it in `actualState`.
    for (const char* nm : {"actualState", "activeSection"}) {
        auto it = gl->statics.find(nm);
        if (it == gl->statics.end()) continue;
        if (it->second.t == VT::Obj && it->second.o && it->second.o->cls) {
            const std::string& full = it->second.o->cls->name;
            const size_t dot = full.rfind('.');
            return dot == std::string::npos ? full : full.substr(dot + 1);
        }
        return "(none)";
    }
    return "?";
}

} // namespace

// Set when the game left in order to come back in a new video mode.
static bool gRestartRequested = false;
static int gameDemo(VM& vm, const char* root, int argc, char** argv, int argAt) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);

    int frames = 600;
    std::string recordDir;
    int recordEvery = 10;
    // `from F`: record only from frame F on. `drawat F`: draw frame F without
    // saving it. A headless frame costs nothing; a drawn one loads whatever
    // is in view (the dealer's lot is minutes), and some state only settles
    // in the draw pass (the chassis update, the city host).
    int recordFrom = 0;
    std::set<int> drawAt;
    // `click <frame> <n>` presses the n-th LIVE hit box on that frame;
    // `clickcmd <frame> <cmd>` presses whichever box carries that command.
    struct Press { int frame; int index; int cmd; bool byCmd; bool panel = false; };
    std::vector<Press> presses;
    // `type <frame> <text>` types it, one key a frame; \n is Enter.
    struct Typing { int frame; std::string text; };
    std::vector<Typing> typings;
    std::set<int> boxDumps;        // `boxes <frame>`: list what is pressable
    // topDown: y measured from the top (a window tap). The scripted
    // `wclick` measures UI gadgets from the bottom and is left as it was.
    struct CursorAt { int frame; float x, y; bool click; bool topDown = false; };
    std::vector<CursorAt> cursorScript;
    // `play`: a window, the mouse and the keyboard instead of a script.
    bool playMode = false;
    // `hw`: draw on the GPU. `size W H`: the frame, 1024 x 768 unless said.
    // `audio FILE.wav`: record the sound mix, frames/60 seconds of it.
    std::string audioDump;
    float testOrbit[3] = {0.f, 0.f, 1.f};
    bool gameHw = false;
    int gameW = 0, gameH = 0;
    bool gameFullscreen = false;        // Config.video_windowed == 0
    // The city renderer hosting this loop, while a section stands on a
    // city-scale map; and the pack the scene last asked for.
    CityHost* city = nullptr;
    std::string wantCity, seenCity, citySection;
    bool leaveCity = false;
    // While the city's loop draws the world, the career draws only its UI
    // (and the sub-viewports that are part of it) over that picture.
    bool uiOnly = false;
    // The car the player is in, as the scene walk last saw it.
    Obj* cityCarNode = nullptr;
    std::map<Obj*, CarLook> carLooks;
    CityOsd cityOsd;
    float osdKmh = 0.f, osdRpm = 0.f; int osdGear = 1;
    for (int i = argAt; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "frames" && i + 1 < argc) frames = std::atoi(argv[++i]);
        else if (a == "record" && i + 1 < argc) recordDir = argv[++i];
        else if (a == "play") playMode = true;
        else if (a == "hw") gameHw = true;
        else if (a == "orbit" && i + 3 < argc) {      // a camera drag, for the record
            testOrbit[0] = (float)atof(argv[++i]); testOrbit[1] = (float)atof(argv[++i]); testOrbit[2] = (float)atof(argv[++i]);
        }
        else if (a == "audio" && i + 1 < argc) audioDump = argv[++i];
        else if (a == "size" && i + 2 < argc) { gameW = std::atoi(argv[++i]); gameH = std::atoi(argv[++i]); }
        else if (a == "every" && i + 1 < argc) recordEvery = std::atoi(argv[++i]);
        else if (a == "from" && i + 1 < argc) recordFrom = std::atoi(argv[++i]);
        else if (a == "drawat" && i + 1 < argc) drawAt.insert(std::atoi(argv[++i]));
        else if (a == "click" && i + 2 < argc) {
            Press p{}; p.frame = std::atoi(argv[++i]);
            p.index = std::atoi(argv[++i]); p.byCmd = false;
            presses.push_back(p);
        } else if (a == "clickpanel" && i + 2 < argc) {
            // `clickpanel <frame> <n>`: the n-th pressable box that lives in
            // a sub-viewport (inventory and catalog item panels), numbered
            // p0, p1... in a `boxes` dump. Kept apart so `click <n>` indices
            // in existing scripts still mean the full-screen boxes.
            Press p{}; p.frame = std::atoi(argv[++i]);
            p.index = std::atoi(argv[++i]); p.byCmd = false; p.panel = true;
            presses.push_back(p);
        } else if (a == "boxes" && i + 1 < argc) {
            boxDumps.insert(std::atoi(argv[++i]));
        } else if (a == "type" && i + 2 < argc) {
            Typing t; t.frame = std::atoi(argv[++i]); t.text = argv[++i];
            typings.push_back(t);
        } else if (a == "clickcmd" && i + 2 < argc) {
            Press p{}; p.frame = std::atoi(argv[++i]);
            p.cmd = std::atoi(argv[++i]); p.byCmd = true;
            presses.push_back(p);
        } else if (a == "holdcmd" && i + 3 < argc) {
            // `holdcmd <from> <to> <cmd>`: hold the button down - the
            // toolkit sees a press every 8 frames, the way a held mouse
            // button repeats.
            const int f0 = std::atoi(argv[++i]), f1 = std::atoi(argv[++i]);
            const int c = std::atoi(argv[++i]);
            for (int f = f0; f <= f1; f += 8) {
                Press p{}; p.frame = f; p.cmd = c; p.byCmd = true;
                presses.push_back(p);
            }
        } else if (a == "hover" && i + 3 < argc) {
            // `hover <frame> <x> <y>`: put the mouse there (0..1 of the
            // screen) from that frame on.
            CursorAt c; c.frame = std::atoi(argv[++i]);
            c.x = (float)std::atof(argv[++i]); c.y = (float)std::atof(argv[++i]);
            c.click = false; cursorScript.push_back(c);
        } else if (a == "wclick" && i + 3 < argc) {
            // `wclick <frame> <x> <y>`: left click there - the UI if a
            // gadget is under it, else whatever part of the world is.
            CursorAt c; c.frame = std::atoi(argv[++i]);
            c.x = (float)std::atof(argv[++i]); c.y = (float)std::atof(argv[++i]);
            c.click = true; cursorScript.push_back(c);
        }
    }

    // The boot, on a task. A dialog opened anywhere in it - the MWM
    // protection check is one WarningDialog.display() away - parks the task
    // instead of answering itself, and the loop below keeps running with the
    // dialog on screen, which is the whole point of the scheduler work.
    Sched& S = schedOf(vm);
    const int bootTask = S.spawnHost([&vm] {
        if (!bootGame(vm, true))
            std::printf("[game] boot returned without a player\n");
    }, "Init");
    std::printf("game            : java.game.Init on task %d\n", bootTask);

    // The painter: same resource rules as --ui (a node's id names a mesh and
    // a texture; a 256-cell mesh is a glyph atlas; substitutions override).
    const std::string fePack = std::string(root) + "/frontend.rpk";
    std::map<std::tuple<const void*, uint32_t, uint64_t>, UiResource> cache;
    std::set<uint32_t> complained;
    // A UI resource lives in the pack its handle names: Catalog's pages put
    // up `misc.catalog:0x0010r` backgrounds, and loading every id from
    // frontend.rpk drew frontend's entry 0x10 - a huge blurred button icon -
    // across the parts pages instead.
    auto resourceFor = [&](uint32_t id, uint32_t texOverride, const void* owner = nullptr,
                           const void* texOwner = nullptr) -> const UiResource* {
        std::string packPath = fePack, texPath;
        if (owner) {
            const RpkPack* op = static_cast<const RpkPack*>(owner);
            if (op->byId(id)) packPath = op->path; else owner = nullptr;
        }
        if (texOwner && texOverride) {
            const RpkPack* tp = static_cast<const RpkPack*>(texOwner);
            if (tp->byId(texOverride)) texPath = tp->path; else texOwner = nullptr;
        } else texOwner = nullptr;
        const auto key = std::make_tuple(owner, id, (uint64_t)texOverride | ((uint64_t)(uintptr_t)texOwner << 20));
        auto it = cache.find(key);
        if (it != cache.end()) return it->second.meshId ? &it->second : nullptr;
        UiResource r;
        std::string e;
        if (!loadUiResource(root, packPath, id, texOverride, r, &e, texPath)) {
            if (complained.insert(id).second)
                std::printf("   [draw] rid %04x -> %s\n", id, e.c_str());
            cache[key] = UiResource{};
            return nullptr;
        }
        cache[key] = std::move(r);
        return &cache[key];
    };

    // Script file paths are relative to the game folder.
    setScriptRoot(root ? root : ".");
    audioSetRoot(root ? root : ".");
    if (!audioDump.empty() && !audioDumpTo(audioDump))
        std::printf("[game] audio: cannot write %s\n", audioDump.c_str());
    struct AudioOff { ~AudioOff() { audioEngineStop(); audioClose(); } } audioOff;
    // The engine constructs the one java.util.Config, whose constructor
    // loads save/game/options. Nothing in the scripts does, so until now
    // every option a player had set was ignored and the defaults ran.
    if (Class* cfg = vm.find("java.util.Config")) {
        vm.runStaticInit(cfg);
        if (Method* lm = vm.resolve(cfg, "loadConfig", "(Ljava.lang.String;)I")) {
            std::vector<Value> la{Value::ofStr(vm.intern("save/game/options"))};
            const Value r = vm.invoke(lm, Value::ofObj(vm.alloc(cfg)), la);
            std::printf("[game] options: save/game/options %s\n", r.asI() ? "loaded" : "not loaded (defaults)");
        }
    }
    // The frame is the size the game's own options ask for (Config.video_x
    // by video_y; a change there restarts the game, by the script's own
    // rule). The frontend picks fonts and lays text out for that size, so a
    // frame of any other size has every label the wrong size for its box.
    bool sizeFromArgs = gameW > 0;
    if (!sizeFromArgs) {
        gameW = 800; gameH = 600;                     // Config's own defaults
        if (FILE* of = std::fopen(scriptPath("save/game/options", false).c_str(), "rb")) {
            unsigned char hb[28];
            const size_t got = std::fread(hb, 1, sizeof hb, of);
            std::fclose(of);
            const size_t base = (got >= 8 && !std::memcmp(hb, "SDAT", 4)) ? 8 : 0;
            if (got >= base + 20) {
                int32_t ox = 0, oy = 0, ow = 1;
                std::memcpy(&ow, hb + base + 8, 4);
                gameFullscreen = ow == 0;
                std::memcpy(&ox, hb + base + 12, 4);
                std::memcpy(&oy, hb + base + 16, 4);
                if (ox >= 640 && ox <= 7680 && oy >= 480 && oy <= 4320) { gameW = ox; gameH = oy; }
            }
        }
        std::printf("[game] frame %d x %d (save/game/options; `size W H` overrides)\n", gameW, gameH);
    }
    // The GPU renderer, when `hw` gets one (set up once the window is open).
    GlRenderer glGame;
    GlRenderer* gl = nullptr;
    Framebuffer fb;
    fb.resize(std::max(320, gameW), std::max(240, gameH));
    const float px = 2.0f / (float)fb.h;

    // The 3D behind the menus. MainMenu does not draw a picture behind
    // itself - it builds a scene: a Dummy, a sun, a stock Prime on its
    // wheels, and a Camera on that Dummy whose animate() flies a 28-point
    // path round the car. So the backdrop is whatever every live camera
    // sees, drawn before the UI, and it moves because the script moves it.
    std::map<std::pair<const void*, uint32_t>, std::unique_ptr<CarDraw>> carDraws;
    std::map<std::pair<const void*, uint64_t>, std::unique_ptr<CarDraw>> propDraws;
    struct SceneCar {
        Car car; float sag[2] = {0, 0};
        // What the chassis natives report in the garage (CarInfo).
        bool geo = false; int drive = 0; float mass = 0;
        float cm[3], mn[3], mx[3], wp[4][3], r[4];
    };
    std::map<std::pair<const void*, uint32_t>, std::shared_ptr<SceneCar>> sceneCars;
    std::map<Obj*, std::map<std::pair<uint32_t, std::string>, int>> carPartsMost;
    std::map<Obj*, size_t> carTreeHash;
    // The engine's default shadow (Config.shadows = 1, "folt" - a blot): a
    // soft dark patch under each car, not a projected silhouette. One unit
    // quad on the XZ plane with a radial falloff, scaled per car.
    CarDraw shadowDraw;
    std::map<uint32_t, float> carLift;     // settled height of each car, by handle
    // What the last frame drew full-screen, for the cursor to pick from.
    struct PickEntry { Mat4 mvp, model; const CarDraw* cd; Obj* obj; };
    struct SubView { Framebuffer fb; int ox, oy; int layer = 0; };
    std::vector<SubView> subViews;
    std::vector<PickEntry> framePick;
    {
        TextureFile& t = shadowDraw.texCache["(shadow blot)"];
        TexLevel lv;
        const int N = 64;
        lv.image.width = lv.image.height = N;
        lv.image.rgba.assign((size_t)N * N * 4, 0);
        for (int y = 0; y < N; y++)
            for (int x = 0; x < N; x++) {
                const float u = (x + 0.5f) / N * 2.f - 1.f, v = (y + 0.5f) / N * 2.f - 1.f;
                // A rounded rectangle, solid in the middle, fading to the edge.
                const float d = std::max(std::fabs(u), std::fabs(v)) * 0.6f
                              + std::sqrt(u * u + v * v) * 0.4f;
                const float a = std::max(0.f, std::min(1.f, (1.f - d) / 0.7f));
                lv.image.rgba[((size_t)y * N + x) * 4 + 3] = (uint8_t)(std::sqrt(a) * 200.f);
            }
        t.format = "blot"; t.width = t.height = N;
        t.levels.push_back(std::move(lv));
        CarBatch& b = shadowDraw.batches["shadow"];
        b.tex = &t;
        b.blend = true; b.alpha = 1.f;
        const float q[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
        for (int k = 0; k < 4; k++) {
            RVertex rv;
            rv.pos[0] = q[k][0]; rv.pos[1] = 0.f; rv.pos[2] = q[k][1];
            rv.uv[0] = q[k][0] + 0.5f; rv.uv[1] = q[k][1] + 0.5f;
            rv.nrm[0] = 0; rv.nrm[1] = 1; rv.nrm[2] = 0;
            b.v.push_back(rv);
        }
        const uint32_t ix[6] = {0, 1, 2, 0, 2, 3};
        b.i.assign(ix, ix + 6);
    }
    TextureFile bgEnvTex;
    bool bgEnvTried = false;
    const Image* bgEnv = nullptr;
    // The paint a script-built Vehicle wears: GameLogic.CARCOLORS[1] for the
    // menu's Prime (a cars.rpk solid-colour texture, Baiern Spring yellow).
    // cid: a cars.rpk colour entry, as Part.setTexture recorded it.
    auto paintFor = [&](uint32_t cid) -> std::string {
        if (!cid) return "";
        for (const RpkPack& p : db.packs()) {
            std::string pp = p.path;
            for (char& ch : pp) ch = (char)std::tolower((unsigned char)ch);
            if (pp.size() < 9 || pp.compare(pp.size() - 9, 9, "/cars.rpk")) continue;
            if (const RpkEntry* ce = p.byId(cid))
                return resolveCaseInsensitive(root, ce->sourceFile());
            break;
        }
        return "";
    };
    auto modelOf = [](const float pos[3], const float ypr[3]) {
        float M9[9];
        yprMatrix(ypr, M9);
        Mat4 m;
        for (int r2 = 0; r2 < 3; r2++) {
            for (int c2 = 0; c2 < 3; c2++) m.m[r2 * 4 + c2] = M9[r2 * 3 + c2];
            m.m[r2 * 4 + 3] = pos[r2];
        }
        return m;
    };
    // A camera to draw: where it is, what it looks at, and the scene root.
    struct ViewCam {
        float eye[3], at[3], up[3];
        float fovY, dmin, dmax;
        Obj* scene;
        float rect[4];      // left, top, width, height as screen fractions
        int priority;
    };
    // The cameras of the last frame drawn, for picking the world under the
    // mouse; and what the last pick found (MouseCursor.getPickedPos).
    std::vector<ViewCam> lastCams;
    bool  pickedValid = false;
    float pickedPos[3] = {0, 0, 0};
    // Where a ray from a full-screen camera through the cursor meets the
    // horizontal plane at height `planeY` in the scene `scene` belongs to.
    auto pickPlane = [&](float cx, float cyTopDown, Obj* inScene, float planeY, float out[3]) -> bool {
        for (auto it = lastCams.rbegin(); it != lastCams.rend(); ++it) {
            const ViewCam& vc = *it;
            if (inScene && vc.scene) {
                bool under = false;
                for (Obj* o = inScene; o; ) {
                    if (o == vc.scene) { under = true; break; }
                    NodeState* n = o->get<NodeState>();
                    o = n ? n->parent : nullptr;
                }
                if (!under) continue;
            }
            const float rx = vc.rect[0], ry = vc.rect[1], rw = vc.rect[2], rh = vc.rect[3];
            if (cx < rx || cx > rx + rw || cyTopDown < ry || cyTopDown > ry + rh) continue;
            float fwd[3] = {vc.at[0]-vc.eye[0], vc.at[1]-vc.eye[1], vc.at[2]-vc.eye[2]};
            float fl = std::sqrt(fwd[0]*fwd[0] + fwd[1]*fwd[1] + fwd[2]*fwd[2]);
            if (fl < 1e-6f) continue;
            for (float& q : fwd) q /= fl;
            float rt[3] = {fwd[1]*vc.up[2] - fwd[2]*vc.up[1], fwd[2]*vc.up[0] - fwd[0]*vc.up[2], fwd[0]*vc.up[1] - fwd[1]*vc.up[0]};
            float rl = std::sqrt(rt[0]*rt[0] + rt[1]*rt[1] + rt[2]*rt[2]);
            if (rl < 1e-6f) continue;
            for (float& q : rt) q /= rl;
            const float upv[3] = {rt[1]*fwd[2] - rt[2]*fwd[1], rt[2]*fwd[0] - rt[0]*fwd[2], rt[0]*fwd[1] - rt[1]*fwd[0]};
            const float nx = ((cx - rx) / rw) * 2.f - 1.f, ny = 1.f - ((cyTopDown - ry) / rh) * 2.f;
            const float th = std::tan(vc.fovY * 0.5f * 3.14159265f / 180.f);   // fovY is in degrees
            const float asp = (rw * fb.w) / std::max(1e-3f, rh * fb.h);
            float d[3];
            for (int q = 0; q < 3; q++) d[q] = fwd[q] + rt[q] * nx * th * asp + upv[q] * ny * th;
            if (std::fabs(d[1]) < 1e-6f) return false;
            const float t = (planeY - vc.eye[1]) / d[1];
            if (t <= 0.f) return false;
            for (int q = 0; q < 3; q++) out[q] = vc.eye[q] + d[q] * t;
            if (getenv("SLRR_PICK_TRACE"))
                std::printf("[pick] cam eye %.2f %.2f %.2f at %.2f %.2f %.2f up %.2f %.2f %.2f fov %.3f rect %.2f %.2f %.2f %.2f cursor %.3f %.3f plane %.2f -> %.2f %.2f %.2f\n",
                            vc.eye[0], vc.eye[1], vc.eye[2], vc.at[0], vc.at[1], vc.at[2], vc.up[0], vc.up[1], vc.up[2],
                            vc.fovY, rx, ry, rw, rh, cx, cyTopDown, planeY, out[0], out[1], out[2]);
            return true;
        }
        return false;
    };
    // Viewport.unproject(world, camera): where a world point lands in that
    // viewport, in the Osd's own coordinates (-1..1 across, -1 at the top),
    // z the distance in front of the camera; null behind it. City used it to
    // pin a 2D marker to the race start. The camera is the last frame's that
    // drew into a viewport of this size (the full-screen one by default).
    vm.registerNative("java.render.Viewport.unproject(Ljava.lang.Vector3;I)Ljava.lang.Vector3;",
        [&lastCams, &fb](VM& v, Value self, std::vector<Value>& a) -> Value {
            if (a.empty() || a[0].t != VT::Obj || !a[0].o || lastCams.empty()) return Value::nil();
            Class* c = v.find("java.lang.Vector3");
            if (!c) return Value::nil();
            auto fget = [&](Obj* o, const char* n) {
                auto it = o->cls ? o->cls->fieldSlot.find(n) : c->fieldSlot.end();
                return (o->cls && it != o->cls->fieldSlot.end() && (size_t)it->second < o->fields.size())
                     ? o->fields[it->second].asF() : 0.f;
            };
            const float p[3] = {fget(a[0].o, "x"), fget(a[0].o, "y"), fget(a[0].o, "z")};
            const ViewportState* vp = (self.t == VT::Obj && self.o) ? self.o->get<ViewportState>() : nullptr;
            const ViewCam* cam = &lastCams.back();
            for (const ViewCam& vc : lastCams) {
                if (vp && std::fabs(vc.rect[2] - vp->width) < 1e-3f && std::fabs(vc.rect[3] - vp->height) < 1e-3f
                       && std::fabs(vc.rect[0] - vp->left) < 1e-3f && std::fabs(vc.rect[1] - vp->top) < 1e-3f) { cam = &vc; break; }
                if (!vp && vc.rect[2] > 0.99f && vc.rect[3] > 0.7f) cam = &vc;
            }
            float f[3] = {cam->at[0]-cam->eye[0], cam->at[1]-cam->eye[1], cam->at[2]-cam->eye[2]};
            const float fl = std::sqrt(f[0]*f[0] + f[1]*f[1] + f[2]*f[2]);
            if (fl < 1e-6f) return Value::nil();
            for (float& q : f) q /= fl;
            float r[3] = {f[1]*cam->up[2] - f[2]*cam->up[1], f[2]*cam->up[0] - f[0]*cam->up[2], f[0]*cam->up[1] - f[1]*cam->up[0]};
            const float rl = std::sqrt(r[0]*r[0] + r[1]*r[1] + r[2]*r[2]);
            if (rl < 1e-6f) return Value::nil();
            for (float& q : r) q /= rl;
            const float u[3] = {r[1]*f[2] - r[2]*f[1], r[2]*f[0] - r[0]*f[2], r[0]*f[1] - r[1]*f[0]};
            const float d[3] = {p[0]-cam->eye[0], p[1]-cam->eye[1], p[2]-cam->eye[2]};
            const float z = d[0]*f[0] + d[1]*f[1] + d[2]*f[2];
            if (z <= 1e-4f) return Value::nil();
            const float th = std::tan(cam->fovY * 0.5f * 3.14159265f / 180.f);
            const float asp = (cam->rect[2] * fb.w) / std::max(1e-3f, cam->rect[3] * fb.h);
            const float x = (d[0]*r[0] + d[1]*r[1] + d[2]*r[2]) / (z * th * asp);
            const float y = (d[0]*u[0] + d[1]*u[1] + d[2]*u[2]) / (z * th);
            Obj* o = v.alloc(c);
            const float out[3] = {x, -y, z};
            static const char* nm[3] = {"x", "y", "z"};
            for (int i = 0; i < 3; i++) {
                auto it = c->fieldSlot.find(nm[i]);
                if (it != c->fieldSlot.end() && (size_t)it->second < o->fields.size()) o->fields[it->second] = Value::ofFlt(out[i]);
            }
            return Value::ofObj(o);
        });
    vm.registerNative("java.io.MouseCursor.getPickedPos()Ljava.lang.Vector3;",
        [&pickedValid, &pickedPos](VM& v, Value, std::vector<Value>&) -> Value {
            // Null until something has been picked: the scripts test for it.
            if (!pickedValid) return Value::nil();
            Class* c = v.find("java.lang.Vector3");
            if (!c) return Value::nil();
            Obj* o = v.alloc(c);
            static const char* nm[3] = {"x", "y", "z"};
            for (int i = 0; i < 3; i++) {
                auto it = c->fieldSlot.find(nm[i]);
                if (it != c->fieldSlot.end() && (size_t)it->second < o->fields.size())
                    o->fields[it->second] = Value::ofFlt(pickedPos[i]);
            }
            return Value::ofObj(o);
        });
    // The 3D behind the menus. Nothing in the frontend paints a picture
    // behind itself: each state builds a SCENE and points a camera at it.
    // MainMenu hangs a Prime under a Dummy and flies a java.render.Camera
    // round it; the Garage and the dealers load a GroundRef map, hang
    // props, lights and the car under it and drive an engine camera
    // (GameRef.RID_CAMERA) with "render"/"move"/"look" commands. So the
    // backdrop is whatever every live camera sees, drawn before the UI.
    std::set<const RpkPack*> cityPacks;
    // The player's adjustment to an orbiting camera (garage, dealer).
    float orbitYaw = 0.f, orbitPitch = 0.f, orbitZoom = 1.f;
    struct ViewCache { uint64_t sig = 0; int w = 0, h = 0; std::vector<uint8_t> colour; std::vector<float> depth; };
    std::map<size_t, ViewCache> viewCaches;
    auto drawWorld = [&]() -> size_t {
        size_t drawn = 0;
        framePick.clear();
        seenCity.clear();
        struct SeenCity { std::string& want; std::string& seen; ~SeenCity() { want = seen; } } seenGuard{wantCity, seenCity};
        subViews.clear();
        std::vector<ViewCam> cams;
        const float aspectFull = (float)fb.w / (float)fb.h;
        for (Obj* camO : cameraRegistry()) {
            CameraState* cs = camO ? camO->get<CameraState>() : nullptr;
            if (!cs || !cs->created || cs->destroyed || !cs->active || !cs->parent)
                continue;
            ViewCam vc{};
            vc.rect[0] = 0; vc.rect[1] = 0; vc.rect[2] = 1; vc.rect[3] = 1;
            if (cs->viewport)
                if (ViewportState* vs = cs->viewport->get<ViewportState>()) {
                    if (!vs->active || vs->destroyed) continue;
                    vc.rect[0] = vs->left; vc.rect[1] = vs->top;
                    vc.rect[2] = vs->width > 0 ? vs->width : 1.f;
                    vc.rect[3] = vs->height > 0 ? vs->height : 1.f;
                    vc.priority = vs->priority;
                }
            NodeState* cn = camO->get<NodeState>();
            if (!cn) continue;
            if (getenv("SLRR_NAV_TRACE"))
                std::printf("[nav] view cam %p node %p pos %.2f %.2f %.2f ypr %.2f %.2f %.2f\n", (void*)camO, (void*)cn,
                            cn->pos[0], cn->pos[1], cn->pos[2], cn->ypr[0], cn->ypr[1], cn->ypr[2]);
            float R[9];
            yprMatrix(cn->ypr, R);
            for (int k = 0; k < 3; k++) {
                vc.eye[k] = cn->pos[k];
                vc.at[k] = cn->pos[k] - R[2 + 3 * k];
                vc.up[k] = R[1 + 3 * k];
            }
            // create() was handed aov*0.5; DEF_AOV is 90, across the view.
            const float halfAov = (cs->params.size() > 1 && cs->params[1] > 1.f)
                                ? cs->params[1] : 45.f;
            const float asp = aspectFull * vc.rect[2] / vc.rect[3];
            vc.fovY = 2.f * std::atan(std::tan(halfAov * 3.14159265f / 180.f) / asp)
                    * 180.f / 3.14159265f;
            vc.dmin = (cs->params.size() > 2 && cs->params[2] > 0.f) ? cs->params[2] : 0.1f;
            vc.dmax = (cs->params.size() > 3 && cs->params[3] > vc.dmin) ? cs->params[3] : 1000.f;
            vc.scene = cs->parent;
            cams.push_back(vc);
        }
        // Engine cameras. Placed by their create() descriptor, then aimed
        // by their commands:
        //     move <handle> <offset> <dist>   orbit that object at dist
        //     look <handle> <offset> ...      look at it
        //     zoom <fov> ...                  field of view, degrees
        static const bool camTrace = getenv("SLRR_CAM_TRACE") != nullptr;
        for (Obj* camO : renderCameraRegistry()) {
            NodeState* cn = camO ? camO->get<NodeState>() : nullptr;
            if (camTrace && cn)
                std::printf("[cam] %s destroyed %d parent %p pos %.2f %.2f %.2f cmds %zu\n",
                            cn->name.c_str(), (int)cn->destroyed, (void*)cn->parent,
                            cn->pos[0], cn->pos[1], cn->pos[2], cn->commands.size());
            if (!cn || cn->destroyed || !cn->parent) continue;
            NodeState* pn = cn->parent->get<NodeState>();
            if (!pn || pn->destroyed) continue;
            ViewCam vc{};
            vc.rect[0] = 0; vc.rect[1] = 0; vc.rect[2] = 1; vc.rect[3] = 1;
            vc.scene = cn->parent;
            // `render <viewport id> ...`: where it draws. The catalog's car
            // turntable renders into Viewport(12, 0.53, 0.205, 0.45, 0.40),
            // not across the whole screen behind the list.
            {
                unsigned vpId = 0;
                for (const std::string& c : cn->commands)
                    if (c.compare(0, 7, "render ") == 0) std::sscanf(c.c_str(), "render %u", &vpId);
                Obj* vpo = vpId ? nodeByHandle(vm, vpId) : nullptr;
                if (ViewportState* vs = vpo ? vpo->get<ViewportState>() : nullptr) {
                    if (!vs->active || vs->destroyed) continue;
                    vc.rect[0] = vs->left; vc.rect[1] = vs->top;
                    vc.rect[2] = vs->width > 0 ? vs->width : 1.f;
                    vc.rect[3] = vs->height > 0 ? vs->height : 1.f;
                    vc.priority = vs->priority;
                }
                if (camTrace) std::printf("[cam] render vp %u -> %p rect %.2f %.2f %.2f %.2f\n", vpId, (void*)vpo,
                                          vc.rect[0], vc.rect[1], vc.rect[2], vc.rect[3]);
            }
            float R[9];
            yprMatrix(cn->ypr, R);
            for (int k = 0; k < 3; k++) {
                vc.eye[k] = cn->pos[k];
                vc.at[k] = cn->pos[k] - R[2 + 3 * k];
                vc.up[k] = 0.f;
            }
            vc.up[1] = 1.f;
            float hfov = 60.f;
            auto findHandle = [&](uint32_t h) -> NodeState* {
                NodeState* hit = nullptr;
                std::function<void(Obj*, int)> f = [&](Obj* o, int d) {
                    NodeState* n = o ? o->get<NodeState>() : nullptr;
                    if (!n || hit || d > 8) return;
                    if (n->handle == h) { hit = n; return; }
                    for (Obj* ch : n->children) f(ch, d + 1);
                };
                f(cn->parent, 0);
                return hit;
            };
            auto vec3 = [](const std::string& t, float out[3]) {
                out[0] = out[1] = out[2] = 0.f;
                std::sscanf(t.c_str(), "%f,%f,%f", &out[0], &out[1], &out[2]);
            };
            bool moved = false;
            float moveTarget[3] = {0, 0, 0}, moveDist = 0.f, camHeight = -1e9f;
            for (const std::string& c : cn->commands) {
                char verb[16] = {0}, off[96] = {0};
                unsigned h = 0;
                float f1 = 0;
                if (std::sscanf(c.c_str(), "%15s", verb) != 1) continue;
                if (!std::strcmp(verb, "zoom") && std::sscanf(c.c_str(), "zoom %f", &f1) == 1
                    && f1 > 1.f) hfov = f1;
                else if (!std::strcmp(verb, "height")
                         && std::sscanf(c.c_str(), "height %f", &f1) == 1) camHeight = f1;
                else if ((!std::strcmp(verb, "move") || !std::strcmp(verb, "look"))
                         && std::sscanf(c.c_str(), "%*s %u %95s %f", &h, off, &f1) >= 2) {
                    float o3[3]; vec3(off, o3);
                    float tp[3] = {o3[0], o3[1], o3[2]};
                    bool isCar = false;
                    if (NodeState* tn = findHandle(h)) {
                        for (int k = 0; k < 3; k++) tp[k] += tn->pos[k];
                        NodeState* an = tn->alias ? tn->alias->get<NodeState>() : nullptr;
                        isCar = tn->nativeKind == "car" || (an && an->nativeKind == "car");
                        auto cl = carLift.find(an ? an->handle : tn->handle);
                        if (cl == carLift.end()) cl = carLift.find(tn->handle);
                        if (cl != carLift.end()) tp[1] += cl->second;
                    }
                    if (verb[0] == 'm') {
                        // The script's own orbit distance (Garage 3.5,
                        // CarMarket 4.5). No surface allowance: the reference
                        // screenshots that suggested one were zoomed out by
                        // hand.
                        (void)isCar;
                        moved = true; moveDist = f1;
                        for (int k = 0; k < 3; k++) moveTarget[k] = tp[k];
                    } else {
                        for (int k = 0; k < 3; k++) vc.at[k] = tp[k];
                    }
                }
            }
            if (moved && moveDist > 0.f) {
                float d[3], len = 0.f;
                for (int k = 0; k < 3; k++) { d[k] = vc.eye[k] - moveTarget[k]; len += d[k] * d[k]; }
                len = std::sqrt(len);
                if (len > 1e-3f)
                    for (int k = 0; k < 3; k++) vc.eye[k] = moveTarget[k] + d[k] / len * moveDist;
                // "height h": the orbit's height over the ground, keeping
                // the horizontal distance.
                if (camHeight > -1e8f) {
                    float hx = vc.eye[0] - moveTarget[0], hz = vc.eye[2] - moveTarget[2];
                    const float hl = std::sqrt(hx * hx + hz * hz);
                    const float want = std::sqrt(std::max(0.f, moveDist * moveDist
                                                 - camHeight * camHeight));
                    if (hl > 1e-3f) {
                        vc.eye[0] = moveTarget[0] + hx / hl * want;
                        vc.eye[2] = moveTarget[2] + hz / hl * want;
                    }
                    vc.eye[1] = camHeight;
                }
            }
            // The player's own hand on an orbit: drag to swing round the
            // target and over it, wheel to come closer. The engine does this
            // itself for a `move` camera; the scripts only say what to
            // orbit and how far out to start.
            if (moved && moveDist > 0.f && vc.rect[2] > 0.99f
                && (orbitYaw != 0.f || orbitPitch != 0.f || orbitZoom != 1.f)) {
                float d[3];
                for (int k = 0; k < 3; k++) d[k] = vc.eye[k] - moveTarget[k];
                float dist = std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
                if (dist > 1e-3f) {
                    float yaw = std::atan2(d[0], d[2]) + orbitYaw;
                    float pitch = std::asin(std::max(-1.f, std::min(1.f, d[1] / dist))) + orbitPitch;
                    pitch = std::max(0.02f, std::min(1.45f, pitch));
                    dist *= orbitZoom;
                    vc.eye[0] = moveTarget[0] + std::sin(yaw) * std::cos(pitch) * dist;
                    vc.eye[1] = moveTarget[1] + std::sin(pitch) * dist;
                    vc.eye[2] = moveTarget[2] + std::cos(yaw) * std::cos(pitch) * dist;
                }
            }
            // "zoom 60 5": taken as the VERTICAL angle. Read across, the
            // garage's 3.5 m orbit framed a car door; read vertically it
            // frames the car, which is what the shipped garage shows.
            vc.fovY = hfov;
            vc.dmin = 0.05f; vc.dmax = 2000.f;
            if (const char* co = getenv("SLRR_CAM_OVERRIDE"))
                std::sscanf(co, "%f %f %f %f %f %f", &vc.eye[0], &vc.eye[1], &vc.eye[2],
                            &vc.at[0], &vc.at[1], &vc.at[2]);
            vc.priority = -1;
            cams.push_back(vc);
        }
        std::stable_sort(cams.begin(), cams.end(),
                         [](const ViewCam& x, const ViewCam& y) { return x.priority < y.priority; });

        // The environment map is whatever the state last set with
        // GfxEngine.setGlobalEnvmap - per garage (g1..g4), per dealer, per
        // time of day. Reload when it changes.
        static uint32_t envSeen = 0;
        static const void* envSeenPk = nullptr;
        if (gfxEnvSet() && gfxEnvOwner()
            && (gfxEnvId() != envSeen || gfxEnvOwner() != envSeenPk)) {
            envSeen = gfxEnvId(); envSeenPk = gfxEnvOwner();
            const RpkPack* ep = static_cast<const RpkPack*>(gfxEnvOwner());
            if (const RpkEntry* en = ep->byId(gfxEnvId())) {
                TextureFile t;
                std::string ee;
                if (loadTexture(resolveCaseInsensitive(root, en->sourceFile()), t, &ee)) {
                    buildMipChain(t);
                    bgEnvTex = std::move(t);
                    bgEnv = &bgEnvTex.levels[0].image;
                    bgEnvTried = true;
                }
            }
        }
        if (!cams.empty() && !bgEnvTried) {
            bgEnvTried = true;
            for (const RpkPack& p : db.packs()) {
                if (p.path.find("skydome.rpk") == std::string::npos) continue;
                if (const RpkEntry* en = p.byId(0x35)) {
                    std::string ee;
                    if (loadTexture(resolveCaseInsensitive(root, en->sourceFile()),
                                    bgEnvTex, &ee)) {
                        buildMipChain(bgEnvTex);
                        bgEnv = &bgEnvTex.levels[0].image;
                    }
                }
                break;
            }
        }

        uint64_t viewSig = 1469598103934665603ull;
        size_t viewOrdinal = 0;
        lastCams = cams;
        for (const ViewCam& vc : cams) {
            // What hangs under the scene, each with its world transform.
            struct Item { const CarDraw* cd; Mat4 model; bool unlit = false; uint32_t handle = 0; float baseY = 0.f; Obj* obj = nullptr; float col[3] = {1, 1, 1}; };
            std::vector<Item> items;
            // Line geometry under the scene (lineAdd, plotRoute), in world space.
            struct WLine { float a[3], b[3]; int colour; float width; };
            std::vector<WLine> wlines;
            bool haveSun = false, sceneOnGround = false, haveSetLight = false;
            std::vector<const CarDraw*> grounds;   // map sections in this scene
            std::vector<size_t> settle;            // car items to stand on them
            std::vector<const CarDraw*> skies;     // backdrops, drawn first
            int sunDiff = 0, sunAmb = 0;
            std::function<void(Obj*, const Mat4&, int)> walk =
                [&](Obj* o, const Mat4& parentM, int d) {
                NodeState* n = o ? o->get<NodeState>() : nullptr;
                if (!n || n->destroyed || d > 8) return;
                if (camTrace && d <= 1)
                    std::printf("[cam]   %*s%s '%s' kind '%s' pos %.2f %.2f %.2f kids %zu\n",
                                d * 2, "", o->cls ? o->cls->name.c_str() : "?",
                                n->name.c_str(), n->nativeKind.c_str(),
                                n->pos[0], n->pos[1], n->pos[2], n->children.size());
                const Mat4 M = parentM * modelOf(n->pos, n->ypr);
                for (const NodeState::Line& L : n->lines) {
                    WLine w;
                    for (int r2 = 0; r2 < 3; r2++) {
                        w.a[r2] = M.m[r2*4]*L.a[0] + M.m[r2*4+1]*L.a[1] + M.m[r2*4+2]*L.a[2] + M.m[r2*4+3];
                        w.b[r2] = M.m[r2*4]*L.b[0] + M.m[r2*4+1]*L.b[1] + M.m[r2*4+2]*L.b[2] + M.m[r2*4+3];
                    }
                    w.colour = L.colour; w.width = L.width;
                    wlines.push_back(w);
                }
                if (n->lightSet && !haveSun) {
                    haveSun = true; haveSetLight = true;
                    sunDiff = n->lightDiffuse; sunAmb = n->lightAmbient;
                }
                const RpkPack* pk = static_cast<const RpkPack*>(n->ownerPack);
                const RpkEntry* en = (pk && n->assigned) ? pk->byId(n->ridId) : nullptr;
                if (n->nativeKind == "car" && pk) {
                    cityCarNode = o;
                    // Keyed by colour too: a lot of the same model in
                    // different paints. The paint is what addStockParts
                    // handed the chassis (Part.setTexture <- desc.color).
                    const uint32_t paintId = (uint32_t)partTextureOf(o) & 0xFFFF;
                    // Per-part paints from the script's part tree: every part
                    // installed under this chassis, by entry name.
                    std::map<std::string, std::string> partPaint;
                    std::string sig;
                    std::string rootSpray;
                    std::function<void(Obj*, int)> parts = [&](Obj* po, int pd) {
                        NodeState* pn = po ? po->get<NodeState>() : nullptr;
                        if (!pn || pd > 12) return;
                        const uint32_t t = (uint32_t)partTextureOf(po) & 0xFFFF;
                        if (pd > 0 && t && !pn->name.empty()) {
                            const std::string pth = paintFor(t);
                            if (!pth.empty()) {
                                partPaint[pn->name] = pth;
                                sig += pn->name + ":" + std::to_string(t) + ";";
                            }
                        }
                        // A colour the Painter sprayed on wins over the
                        // texture paint: "#rrggbb", a tint over white.
                        if (const uint32_t sp = partPaintOf(po)) {
                            char hx[16]; std::snprintf(hx, sizeof hx, "#%06x", sp & 0xFFFFFF);
                            if (pd == 0) rootSpray = hx;
                            else if (!pn->name.empty()) {
                                // Keyed by entry too: names repeat within a
                                // pack (the SunStrip's door and quarterpanel
                                // are both "FL").
                                char key[24]; std::snprintf(key, sizeof key, "@%x", pn->ridId & 0xFFFF);
                                partPaint[pn->name + key] = hx;
                            }
                            sig += pn->name + hx + ";";
                        }
                        for (Obj* c : pn->children) parts(c, pd + 1);
                    };
                    parts(o, 0);
                    // The assembled car, once per model.
                    const auto carKey = std::make_pair((const void*)pk, n->ridId);
                    auto ci = sceneCars.find(carKey);
                    if (ci == sceneCars.end()) {
                        std::shared_ptr<SceneCar> sc2;
                        auto c2 = std::make_shared<SceneCar>();
                        std::string e;
                        if (buildCar(db, *pk, n->ridId, root, c2->car, &e, &vm)) {
                            const Car& car = c2->car;
                            // Corner load over spring rate, per axle.
                            const VehicleSpec vs2 = VehicleSpec::fromCfg(car.cfg, car.name, root);
                            const float load = vs2.mass * 9.81f * 0.25f;
                            // At least the physical sag; then down to a
                            // nominal 7 cm between tyre and wheelhouse.
                            // That figure is matched to the shipped build's
                            // garage (tyre tops tucked under the arch lips),
                            // not recovered from the engine.
                            const float kArchGap = 0.07f;
                            const float clrF = archClearance(car, true), clrR = archClearance(car, false);
                            c2->sag[0] = std::min(0.25f, std::max(load / std::max(1000.f, vs2.springF), clrF - kArchGap));
                            c2->sag[1] = std::min(0.25f, std::max(load / std::max(1000.f, vs2.springR), clrR - kArchGap));
                            std::printf("[game] %s: mass %.0f kg, springs %.0f/%.0f N/m, sag %.3f/%.3f m, %zu pieces\n",
                                        car.name.c_str(), vs2.mass, vs2.springF, vs2.springR,
                                        c2->sag[0], c2->sag[1], car.pieces.size());
                            sc2 = c2;
                        }
                        ci = sceneCars.emplace(carKey, sc2).first;
                    }
                    if (!ci->second) return;
                    SceneCar& scar = *ci->second;
                    // Parts taken off. The script's part tree is the truth -
                    // the Mechanic moves a removed part into the inventory -
                    // so a piece whose part is no longer under this car is
                    // not drawn. Counted per entry, against the most this car
                    // has ever carried, so pieces the scripts never fitted
                    // (the host assembles a few more) are left alone.
                    std::map<std::pair<uint32_t, std::string>, int> have;
                    std::function<void(Obj*, int)> census = [&](Obj* po, int pd) {
                        NodeState* pn = po ? po->get<NodeState>() : nullptr;
                        if (!pn || pd > 12) return;
                        if (pd > 0) have[{pn->ridId & 0xFFFF, pn->name}]++;
                        for (Obj* c : pn->children) census(c, pd + 1);
                    };
                    census(o, 0);
                    // The engine re-runs the chassis's updatevariables() when
                    // its part tree changes - that is what fills the engine's
                    // dynodata (Chassis: `engine.updatevariables(); ...
                    // dyno.calcDyno(steps)`), which CarInfo's Engine page and
                    // the test drive read. Do the same, once per distinct tree.
                    {
                        size_t h = have.size();
                        for (const auto& hv : have)
                            h = h * 1000003u ^ (hv.first.first * 31u + std::hash<std::string>{}(hv.first.second) + (size_t)hv.second);
                        auto& last = carTreeHash[o];
                        if (last != h) {
                            last = h;
                            Obj* real = nodeReal(o);
                            if (real && real->cls && vm.isSubclassOf(real->cls, "java.game.parts.bodypart.Chassis"))
                                if (Method* uv = vm.resolveByName(real->cls, "updatevariables", 0))
                                    S.spawnHost([&vm, uv, real] {
                                        std::vector<Value> none;
                                        vm.invoke(uv, Value::ofObj(real), none);
                                    }, "chassis update");
                        }
                    }
                    auto& most = carPartsMost[o];
                    for (const auto& h : have) most[h.first] = std::max(most[h.first], h.second);
                    std::set<size_t> skip;
                    std::string skipSig;
                    // A bare chassis: a scripted Chassis that has never been
                    // given a part (the catalog's CHASSIS view creates one and
                    // only calls addStockParts for VEHICLE). The engine draws
                    // that as the shell alone, so do not fill in the stock
                    // fitment the assembled car carries.
                    if (have.empty() && most.empty()) {
                        Obj* real = nodeReal(o);
                        if (real && real->cls && vm.isSubclassOf(real->cls, "java.game.parts.bodypart.Chassis")) {
                            for (size_t pi = 0; pi < scar.car.pieces.size(); pi++)
                                if (!scar.car.pieces[pi].isChassis) skip.insert(pi);
                            if (!skip.empty()) skipSig = "bare";
                        }
                    }
                    for (const auto& m2 : most) {
                        auto hv = have.find(m2.first);
                        int gone = m2.second - (hv == have.end() ? 0 : hv->second);
                        for (size_t pi = 0; pi < scar.car.pieces.size() && gone > 0; pi++) {
                            const CarPiece& cp = scar.car.pieces[pi];
                            if ((cp.resId & 0xFFFF) == m2.first.first && cp.name == m2.first.second) {
                                skip.insert(pi); gone--;
                                skipSig += std::to_string(pi) + ",";
                            }
                        }
                    }
                    {
                        CarLook& lk = carLooks[o];
                        lk.paint = rootSpray.empty() ? paintFor(paintId) : rootSpray;
                        lk.piecePaint = partPaint;
                        lk.skip = skip;
                    }
                    const uint32_t sigHash = (uint32_t)std::hash<std::string>{}(sig + "|" + skipSig);
                    const auto key = std::make_pair((const void*)pk,
                        (n->ridId | (paintId << 16)) ^ (sigHash & 0xFFFF0000u) ^ (sigHash << 24));
                    auto it = carDraws.find(key);
                    if (it == carDraws.end()) {
                        std::unique_ptr<CarDraw> cd(new CarDraw);
                        if (!skip.empty())
                            std::printf("[game] %s: %zu pieces off (%s)\n",
                                        scar.car.name.c_str(), skip.size(), skipSig.c_str());
                        buildCarDraw(scar.car, 0, rootSpray.empty() ? paintFor(paintId) : rootSpray, false, *cd, nullptr,
                                     partPaint.empty() ? nullptr : &partPaint, scar.sag,
                                     skip.empty() ? nullptr : &skip);
                        // Stand it on the INTACT car's tyres: a car with a
                        // wheel off still stands where it stood.
                        if (!skip.empty()) {
                            CarDraw whole;
                            buildCarDraw(scar.car, 0, "", false, whole, nullptr, nullptr, scar.sag);
                            for (int k = 0; k < 3; k++) { cd->lo[k] = whole.lo[k]; cd->hi[k] = whole.hi[k]; }
                        }
                        it = carDraws.emplace(key, std::move(cd)).first;
                    }
                    if (it->second && !scar.geo) {
                        // The chassis figures CarInfo reads. Box: the
                        // chassis entry's own triangles (the body shell the
                        // engine's chassis bounds come from); wheels at their
                        // cfg positions, which the sag leaves where they are
                        // while the body drops - so the clearance is the
                        // standing one.
                        const CarDraw& d = *it->second;
                        // One box per piece; the chassis entry's own if it
                        // is a whole shell, else the biggest piece (the
                        // Einvagen GTK's chassis entry is a small bracket,
                        // its shell another part).
                        std::map<uint16_t, std::array<float, 6>> boxes;
                        for (size_t t = 0; t < d.pickPiece.size(); t++) {
                            auto bi = boxes.find(d.pickPiece[t]);
                            if (bi == boxes.end())
                                bi = boxes.emplace(d.pickPiece[t], std::array<float, 6>{1e9f, 1e9f, 1e9f, -1e9f, -1e9f, -1e9f}).first;
                            for (int q = 0; q < 3; q++)
                                for (int k = 0; k < 3; k++) {
                                    bi->second[k] = std::min(bi->second[k], d.pickV[t * 9 + q * 3 + k]);
                                    bi->second[3 + k] = std::max(bi->second[3 + k], d.pickV[t * 9 + q * 3 + k]);
                                }
                        }
                        float lo[3] = {d.lo[0], d.lo[1], d.lo[2]}, hi[3] = {d.hi[0], d.hi[1], d.hi[2]};
                        std::array<float, 6> own{1e9f, 1e9f, 1e9f, -1e9f, -1e9f, -1e9f}, big{};
                        float bestVol = 0.f;
                        for (const auto& b : boxes) {
                            const float vol = (b.second[3] - b.second[0]) * (b.second[4] - b.second[1]) * (b.second[5] - b.second[2]);
                            if (b.first < d.pieceRes.size() && (d.pieceRes[b.first] & 0xFFFF) == (scar.car.id & 0xFFFF))
                                for (int k = 0; k < 3; k++) {
                                    own[k] = std::min(own[k], b.second[k]);
                                    own[3 + k] = std::max(own[3 + k], b.second[3 + k]);
                                }
                            if (vol > bestVol) { bestVol = vol; big = b.second; }
                        }
                        if (getenv("SLRR_INFO_TRACE"))
                            std::printf("[info] own box y %.3f..%.3f z %.3f..%.3f; big y %.3f..%.3f z %.3f..%.3f; %zu pieces\n",
                                        own[1], own[4], own[2], own[5], big[1], big[4], big[2], big[5], boxes.size());
                        const std::array<float, 6>* pick = own[5] - own[2] > 1.5f ? &own : bestVol > 0.f ? &big : nullptr;
                        if (pick) for (int k = 0; k < 3; k++) { lo[k] = (*pick)[k]; hi[k] = (*pick)[3 + k]; }
                        // Left in the drawn frame: the body there is
                        // dropped by the static sag while the wheels stay at
                        // their cfg positions, which is the standing car, so
                        // CarInfo's clearance is the standing clearance.
                        for (int k = 0; k < 3; k++) { scar.mn[k] = lo[k]; scar.mx[k] = hi[k]; }
                        const VehicleSpec vs3 = VehicleSpec::fromCfg(scar.car.cfg, scar.car.name, root);
                        const auto& W = scar.car.cfg.wheels;
                        for (int i = 0; i < 4; i++) {
                            for (int k = 0; k < 3; k++) scar.wp[i][k] = i < (int)W.size() ? W[i].pos[k] : 0.f;
                            scar.r[i] = (i < (int)W.size() && W[i].radius > 0.05f) ? W[i].radius : vs3.wheelRadius;
                        }
                        const float fz = 0.5f * (scar.wp[0][2] + scar.wp[1][2]);
                        const float rz = 0.5f * (scar.wp[2][2] + scar.wp[3][2]);
                        const float ab = std::max(0.1f, vs3.a + vs3.b);
                        scar.cm[0] = 0.f;
                        scar.cm[1] = lo[1] + vs3.cgHeight;
                        scar.cm[2] = fz + (rz - fz) * (vs3.a / ab);
                        scar.drive = vs3.driveFront && vs3.driveRear ? 1 : vs3.driveFront ? 2 : 3;
                        scar.mass = vs3.mass;
                        scar.geo = true;
                        if (getenv("SLRR_INFO_TRACE"))
                            std::printf("[info] %s geo: box y %.3f..%.3f z %.3f..%.3f, wheel0 (%.3f %.3f %.3f) r %.3f, cfg r %.3f\n",
                                        scar.car.name.c_str(), lo[1], hi[1], lo[2], hi[2], scar.wp[0][0], scar.wp[0][1],
                                        scar.wp[0][2], scar.r[0], W.empty() ? 0.f : W[0].radius);
                    }
                    if (it->second && scar.geo) {
                        n->carDriveType = scar.drive;
                        // The script's Vehicle.chassis is the object CarInfo asks.
                        Obj* real = nodeReal(o);
                        Obj* chas = nullptr;
                        if (real && real->cls) {
                            auto fs = real->cls->fieldSlot.find("chassis");
                            if (fs != real->cls->fieldSlot.end() && real->fields[fs->second].t == VT::Obj)
                                chas = real->fields[fs->second].o;
                        }
                        // The drawn node is usually the chassis itself (a
                        // Duhen_SunStrip_1_8_DVC is a Chassis subclass).
                        if (!chas) chas = real;
                        if (getenv("SLRR_INFO_TRACE"))
                            std::printf("[info] car node %p real %p (%s) chassis %p\n", (void*)o, (void*)real,
                                        real && real->cls ? real->cls->name.c_str() : "-", (void*)chas);
                        if (chas) {
                            chassisSetGeometry(vm, chas, scar.cm, scar.mn, scar.mx, scar.wp, scar.r, scar.mass);
                            if (Obj* cr = nodeReal(chas)) if (cr != chas)
                                chassisSetGeometry(vm, cr, scar.cm, scar.mn, scar.mx, scar.wp, scar.r, scar.mass);
                        }
                    }
                    if (it->second) {
                        // A script places a car with y = 0 meaning ON the
                        // ground (CarMarket's carPos are all y 0.000) and the
                        // engine's physics settles it on its tyres. The model
                        // origin is mid-body, so stand it on its lowest point.
                        // Only on a ground: MainMenu's Prime hangs under a
                        // bare Dummy with nothing to settle onto, and its
                        // camera path is laid out round the unsettled origin
                        // (the shipped menu looks through the cabin).
                        Mat4 lift;
                        if (sceneOnGround) lift.m[7] = -it->second->lo[1];
                        items.push_back({it->second.get(), M * lift, false, n->handle, M.m[7], o});
                        if (sceneOnGround) settle.push_back(items.size() - 1);
                    }
                    return;                 // its parts are inside the CarDraw
                }
                // A loose part - an inventory slot's, or one lying in the
                // garage - drawn as itself, lit like a car.
                if (n->nativeKind == "part" && pk && en) {
                    // A part comes off WITH what is bolted to it: a door
                    // brings its window and mirror, and the inventory holds
                    // the lot in one piece. So the whole subtree is drawn,
                    // every piece where it sat on the car - taken from the
                    // assembled car that carried it - and centred together.
                    std::vector<std::pair<std::pair<uint32_t, std::string>, uint32_t>> sub;   // (rid, name), paint
                    std::function<void(Obj*, int)> collect = [&](Obj* po, int pd) {
                        NodeState* pn = po ? po->get<NodeState>() : nullptr;
                        if (!pn || pd > 12) return;
                        sub.push_back({{pn->ridId & 0xFFFF, pn->name}, (uint32_t)partTextureOf(po) & 0xFFFF});
                        for (Obj* c : pn->children) collect(c, pd + 1);
                    };
                    collect(o, 0);
                    std::string subSig;
                    for (const auto& e : sub)
                        subSig += std::to_string(e.first.first) + e.first.second + ":" + std::to_string(e.second) + ";";
                    const uint32_t subHash = (uint32_t)std::hash<std::string>{}(subSig);
                    const auto key = std::make_pair((const void*)pk, n->ridId ^ subHash ^ 0x80000000u);
                    auto it = propDraws.find(key);
                    if (it == propDraws.end()) {
                        std::unique_ptr<CarDraw> cd;
                        Car one;
                        one.name = en->name;
                        std::map<std::string, std::string> subPaint;
                        // The car-space pieces, from whichever assembled car has this part.
                        if (sub.size() > 1)
                            for (const auto& sc : sceneCars) {
                                if (!sc.second) continue;
                                const Car& car = sc.second->car;
                                std::vector<bool> used(car.pieces.size(), false);
                                std::vector<CarPiece> got;
                                for (const auto& e : sub)
                                    for (size_t pi = 0; pi < car.pieces.size(); pi++)
                                        if (!used[pi] && (car.pieces[pi].resId & 0xFFFF) == e.first.first
                                            && car.pieces[pi].name == e.first.second) {
                                            used[pi] = true; got.push_back(car.pieces[pi]);
                                            if (e.second) { const std::string pth = paintFor(e.second); if (!pth.empty()) subPaint[e.first.second] = pth; }
                                            break;
                                        }
                                if (!got.empty() && (got[0].resId & 0xFFFF) == (n->ridId & 0xFFFF) && got[0].name == n->name) {
                                    one.pieces = got;
                                    break;
                                }
                            }
                        if (one.pieces.empty()) {
                            CarPiece pc;
                            if (partPiece(db, *pk, n->ridId, root, pc)) one.pieces.push_back(pc);
                        }
                        if (!one.pieces.empty()) {
                            const uint32_t paintId = (uint32_t)partTextureOf(o) & 0xFFFF;
                            cd.reset(new CarDraw);
                            buildCarDraw(one, 0, paintFor(paintId), false, *cd, nullptr,
                                         subPaint.empty() ? nullptr : &subPaint);
                            std::printf("[game] loose part %s: %zu pieces, %zu triangles\n",
                                        en->name.c_str(), one.pieces.size(), cd->tris);
                        }
                        it = propDraws.emplace(key, std::move(cd)).first;
                    }
                    if (it->second) {
                        // About its own middle: a part's mesh is authored where
                        // it sits on the car (a door's hinge at x = -0.8), and
                        // the slot's camera looks at the origin. The shipped
                        // slots show every part centred.
                        Mat4 ctr;
                        for (int k = 0; k < 3; k++)
                            ctr.m[k * 4 + 3] = -0.5f * (it->second->lo[k] + it->second->hi[k]);
                        items.push_back({it->second.get(), M * ctr, false, n->handle, M.m[7], o});
                        return;             // the bolted-on parts are inside it
                    }
                    for (Obj* ch : n->children) walk(ch, M, d + 1);
                    return;
                }
                if (en) {
                    // A RenderRef given a colour is drawn from greyscaled
                    // textures so the colour can tint it: the Painter's can
                    // mesh is skinned red, and setColor recolours it.
                    const bool recolour = (uint32_t)n->colour != 0xFFFFFFFFu;
                    // changeResource: a template whose texture or mesh was
                    // swapped (the Navigator's map tiles are one `segment`
                    // quad, each with its own piece of the small map).
                    uint64_t substKey = 0;
                    if (en->kind() == 14)
                        for (const NodeState::Subst& sb : n->subst)
                            substKey = substKey * 1000003ull
                                     ^ (((uint64_t)(uintptr_t)sb.toOwner >> 4) + sb.toId * 7919ull
                                        + (uint64_t)(sb.scale[0] * 64.f) * 31ull + (uint64_t)(sb.scale[1] * 64.f) * 131ull
                                        + (uint64_t)(sb.scale[2] * 64.f) * 17ull + 1);
                    const auto key = std::make_pair((const void*)pk,
                        (uint64_t)(n->ridId | (recolour ? 0x80000000u : 0u)) | (substKey << 32));
                    auto it = propDraws.find(key);
                    if (it == propDraws.end()) {
                        std::unique_ptr<CarDraw> cd;
                        if (en->kind() == 14 && !en->value("mesh").empty()) {
                            Car one;
                            CarPiece pc;
                            if (renderObjectPiece(db, *pk, n->ridId, root, pc)) {
                                float meshScale[3] = {1, 1, 1};
                                for (const NodeState::Subst& sb : n->subst) {
                                    const RpkPack* tp = sb.toOwner ? static_cast<const RpkPack*>(sb.toOwner) : pk;
                                    const RpkPack* tin = nullptr;
                                    const RpkEntry* te = db.resolve(*tp, sb.toId, &tin);
                                    if (!te) continue;
                                    std::string sf = te->sourceFile();
                                    std::string lsf = sf;
                                    for (char& ch : lsf) ch = (char)std::tolower((unsigned char)ch);
                                    if (lsf.size() > 4 && lsf.compare(lsf.size() - 4, 4, ".scx") == 0) {
                                        pc.meshPath = resolveCaseInsensitive(root, sf);
                                        for (int k = 0; k < 3; k++) meshScale[k] = sb.scale[k];
                                    } else if (!sf.empty()) {
                                        // Which slot: the one the swapped-out texture held.
                                        size_t slot = 0;
                                        const RpkPack* fin = nullptr;
                                        if (const RpkEntry* fe = db.resolve(*pk, sb.fromId, &fin)) {
                                            const std::string fp = resolveCaseInsensitive(root, fe->sourceFile());
                                            for (size_t q = 0; q < pc.texPaths.size(); q++)
                                                if (pc.texPaths[q] == fp) { slot = q; break; }
                                        }
                                        if (pc.texPaths.empty()) pc.texPaths.push_back("");
                                        pc.texPaths[slot] = resolveCaseInsensitive(root, sf);
                                    }
                                }
                                for (int k = 0; k < 3; k++)
                                    for (int j = 0; j < 3; j++) pc.mat[j * 3 + k] *= meshScale[k];
                                if (getenv("SLRR_NAV_TRACE") && !n->subst.empty())
                                    std::printf("[nav] prop %s at %.2f %.2f %.2f scale %.2f %.2f %.2f mesh %s tex %s\n", n->name.c_str(),
                                                n->pos[0], n->pos[1], n->pos[2], meshScale[0], meshScale[1], meshScale[2],
                                                pc.meshPath.c_str(), pc.texPaths.empty() ? "-" : pc.texPaths[0].c_str());
                                one.name = en->name;
                                one.pieces.push_back(pc);
                                cd.reset(new CarDraw);
                                buildCarDraw(one, 0, "", false, *cd, nullptr);
                                if (recolour)
                                    for (auto& cbp : cd->batches)
                                        for (RVertex& rv : cbp.second.v) {
                                            const uint8_t l = std::max(rv.rgba[0], std::max(rv.rgba[1], rv.rgba[2]));
                                            rv.rgba[0] = rv.rgba[1] = rv.rgba[2] = l;
                                        }
                                if (recolour)
                                    for (auto& tc : cd->texCache) {
                                        tc.second.blockFormat = 0;
                                        for (TexLevel& lv : tc.second.levels) {
                                            lv.blocks.clear();
                                            std::vector<uint8_t>& px = lv.image.rgba;
                                            float mx = 1.f;
                                            for (size_t q = 0; q + 3 < px.size(); q += 4)
                                                mx = std::max(mx, std::max((float)px[q], std::max((float)px[q+1], (float)px[q+2])));
                                            for (size_t q = 0; q + 3 < px.size(); q += 4) {
                                                const float l = std::max((float)px[q], std::max((float)px[q+1], (float)px[q+2])) * 255.f / mx;
                                                px[q] = px[q+1] = px[q+2] = (uint8_t)std::min(255.f, l);
                                            }
                                        }
                                    }
                            }
                        } else if (en->kind() == 0x01) {
                            // A map this big is a city (the garage room is
                            // 3,011 triangles, Valo City's terrain 198,579):
                            // the city renderer draws it.
                            // And so is ANY map the active section drives on:
                            // a java.game.Track (the drag strip is 23,672
                            // triangles, under the size test, and was drawn
                            // as scenery with no car physics at all).
                            bool onTrack = false;
                            if (Class* glc = vm.find("java.game.GameLogic")) {
                                auto as = glc->statics.find("actualState");
                                if (as != glc->statics.end() && as->second.t == VT::Obj && as->second.o
                                    && as->second.o->cls)
                                    onTrack = vm.isSubclassOf(as->second.o->cls, "java.game.Track");
                            }
                            MapFile mfc;
                            if (readMap(*pk, mfc, &db, root) && (mfc.totalTris() > 50000 || onTrack))
                                cityPacks.insert(pk);
                            else {
                                cd.reset(new CarDraw);
                                if (!buildMapSectionDraw(db, *pk, n->ridId, root, *cd)) cd.reset();
                            }
                        }
                        if (cd)
                            std::printf("[game] scene %s: %s, %zu triangles\n",
                                        en->kind() == 1 ? "map" : "prop",
                                        en->name.c_str(), cd->tris);
                        it = propDraws.emplace(key, std::move(cd)).first;
                    }
                    if (en->kind() == 0x01 && cityPacks.count(pk)) {
                        const size_t sl = pk->path.find_last_of("/\\");
                        seenCity = sl == std::string::npos ? pk->path : pk->path.substr(sl + 1);
                    }
                    static const char* skipProp = getenv("SLRR_SKIP_PROP");
                    // A sky (anything out of maps\skydome.rpk) is a backdrop:
                    // centred on the eye, drawn first, depth thrown away.
                    // Placed at its node it sat in the garage as a wall of
                    // blue bars in front of the car.
                    if (it->second && pk->path.find("skydome") != std::string::npos) {
                        skies.push_back(it->second.get());
                    } else
                    if (it->second && !(skipProp && en->name == skipProp)) {
                        // Maps and props are drawn UNLIT: the engine's static
                        // geometry carries its lighting in its textures.
                        items.push_back({it->second.get(), M, true});
                        // RenderRef.setColor: the Painter's spray cans are one
                        // white can mesh, each tinted with its paint.
                        if ((uint32_t)n->colour != 0xFFFFFFFFu)
                            for (int k = 0; k < 3; k++)
                                items.back().col[k] = ((n->colour >> (16 - 8 * k)) & 0xFF) / 255.f;
                        if (en->kind() == 0x01) grounds.push_back(it->second.get());
                    }
                    // A kind-13 light record is the scene's sun when nothing
                    // called setLight: the garage's `neon` duplicates one.
                    if (en->kind() == 13 && !haveSun
                        && en->value("type").find("directional") != std::string::npos) {
                        float dr = 1, dg = 1, db2 = 1, ar = .3f, ag = .3f, ab = .3f, x;
                        std::sscanf(en->value("diffuse").c_str(), "%f %f %f %f", &x, &dr, &dg, &db2);
                        std::sscanf(en->value("ambient").c_str(), "%f %f %f %f", &x, &ar, &ag, &ab);
                        auto pack = [](float r, float g, float b) {
                            auto c = [](float v) { return std::max(0, std::min(255, (int)(v * 255.f + .5f))); };
                            return (c(r) << 16) | (c(g) << 8) | c(b);
                        };
                        haveSun = true;
                        sunDiff = pack(dr, dg, db2);
                        sunAmb = pack(ar, ag, ab);
                    }
                }
                for (Obj* ch : n->children) walk(ch, M, d + 1);
            };
            sceneOnGround = vc.scene && vc.scene->cls
                && vm.isSubclassOf(vc.scene->cls, "java.util.resource.GroundRef");
            walk(vc.scene, Mat4{}, 0);
            // Stand each car on the floor actually under it: the highest
            // map vertex within a metre of its centre that is not above the
            // car's roof. The garage's floor is not at y = 0.
            for (size_t si : settle) {
                Mat4& m = items[si].model;
                const float cx = m.m[3], cz = m.m[11];
                const float top = m.m[7] + 1.0f;
                float best = -1e9f;
                for (const CarDraw* g : grounds)
                    for (const auto& kv : g->batches)
                        for (const RVertex& rv : kv.second.v) {
                            const float dx = rv.pos[0] - cx, dz = rv.pos[2] - cz;
                            if (dx * dx + dz * dz > 1.0f || rv.pos[1] > top) continue;
                            best = std::max(best, rv.pos[1]);
                        }
                if (best > -1e8f) m.m[7] = best - items[si].cd->lo[1];
                // Where the car really stands, for the camera that looks at
                // it next frame: the engine's camera follows the settled car.
                carLift[items[si].handle] = m.m[7] - items[si].baseY;
            }
            if (camTrace)
                std::printf("[cam] view eye %.2f %.2f %.2f at %.2f %.2f %.2f rect %.2f %.2f %.2f %.2f pri %d: %zu items\n",
                            vc.eye[0], vc.eye[1], vc.eye[2], vc.at[0], vc.at[1], vc.at[2],
                            vc.rect[0], vc.rect[1], vc.rect[2], vc.rect[3], vc.priority,
                            items.size());
            if (items.empty() && skies.empty()) continue;

            Light lit;
            float tint[3] = {1, 1, 1};
            if (haveSun) {
                lit.ambient = lum24(sunAmb);
                lit.strength = lum24(sunDiff);

                tint[0] = ((sunDiff >> 16) & 0xFF) / 255.f;
                tint[1] = ((sunDiff >> 8) & 0xFF) / 255.f;
                tint[2] = (sunDiff & 0xFF) / 255.f;
                const float mx = std::max(tint[0], std::max(tint[1], tint[2]));
                if (mx > 1e-3f) for (int k = 0; k < 3; k++) tint[k] /= mx;
            }
            for (int k = 0; k < 3; k++) lit.eye[k] = vc.eye[k];

            // A sub-viewport (an inventory slot's spinning part) renders
            // into its own buffer and is composited where it drew.
            const bool full = vc.rect[0] <= 0.f && vc.rect[1] <= 0.f
                           && vc.rect[2] >= 0.999f && vc.rect[3] >= 0.999f;
            if (uiOnly && full) continue;      // the city's loop drew the world
            Framebuffer sub;
            Framebuffer& tgt = full ? fb : sub;
            int ox = 0, oy = 0;
            if (!full) {
                ox = (int)(vc.rect[0] * fb.w); oy = (int)(vc.rect[1] * fb.h);
                const int w = std::max(1, (int)(vc.rect[2] * fb.w));
                const int h = std::max(1, (int)(vc.rect[3] * fb.h));
                sub.resize(w, h);
                sub.clear(0, 0, 0);
            } else {
                clearDepth(fb);
            }
            const float asp = (float)tgt.w / (float)tgt.h;
            // Straight down (or up) the up vector is a degenerate lookAt;
            // tilt the up vector to the view's forward instead.
            float upv[3] = {vc.up[0], vc.up[1], vc.up[2]};
            {
                float f[3] = {vc.at[0] - vc.eye[0], vc.at[1] - vc.eye[1], vc.at[2] - vc.eye[2]};
                const float fl = std::sqrt(f[0]*f[0] + f[1]*f[1] + f[2]*f[2]);
                const float ul = std::sqrt(upv[0]*upv[0] + upv[1]*upv[1] + upv[2]*upv[2]);
                if (fl > 1e-6f && ul > 1e-6f) {
                    const float c = (f[0]*upv[0] + f[1]*upv[1] + f[2]*upv[2]) / (fl * ul);
                    if (std::fabs(c) > 0.999f) { upv[0] = 0; upv[1] = 0; upv[2] = -1; }
                }
            }
            const Mat4 VP = perspective(vc.fovY, asp, vc.dmin, vc.dmax)
                          * lookAt(vc.eye, vc.at, upv);
            // A view that is the same as last frame's is not drawn again.
            // The garage, the dealer's lot and the catalog stand still for
            // most of their frames - camera parked, nothing moving - and the
            // software rasteriser spent 80% of each of those frames filling
            // the same room and the same car. The signature is everything
            // the picture depends on, chained through the views before it.
            auto mix = [&](const void* p, size_t n) {
                const uint8_t* b = static_cast<const uint8_t*>(p);
                for (size_t q = 0; q < n; q++) { viewSig ^= b[q]; viewSig *= 1099511628211ull; }
            };
            mix(VP.m, sizeof VP.m); mix(vc.rect, sizeof vc.rect); mix(vc.eye, sizeof vc.eye);
            mix(&tgt.w, sizeof tgt.w); mix(&tgt.h, sizeof tgt.h);
            mix(tint, sizeof tint); mix(&lit.ambient, sizeof lit.ambient); mix(&lit.strength, sizeof lit.strength);
            mix(&sunDiff, sizeof sunDiff); mix(&sunAmb, sizeof sunAmb);
            { const void* e = bgEnv; mix(&e, sizeof e); const int cfgSh = haveSetLight ? 1 : 0; mix(&cfgSh, sizeof cfgSh); }
            for (const CarDraw* sk : skies) mix(&sk, sizeof sk);
            for (const Item& it : items) {
                mix(&it.cd, sizeof it.cd); mix(it.model.m, sizeof it.model.m);
                mix(it.col, sizeof it.col); mix(&it.unlit, sizeof it.unlit);
            }
            for (const WLine& w : wlines) mix(&w, sizeof w);
            ViewCache& vcache = viewCaches[viewOrdinal++];
            const bool onCard = rasterBackendFor(tgt) != nullptr;
            const bool viewHit = !onCard && !getenv("SLRR_NO_VIEWCACHE") && vcache.sig == viewSig
                && vcache.w == tgt.w && vcache.h == tgt.h
                && vcache.colour.size() == tgt.colour.size();
            if (viewHit) {
                tgt.colour = vcache.colour;
                tgt.depth = vcache.depth;
                for (const Item& it : items) {
                    if (!it.unlit && full && it.obj) framePick.push_back({VP * it.model, it.model, it.cd, it.obj});
                    drawn++;
                }
            } else {
            if (!skies.empty()) {
                Mat4 at;
                at.m[3] = vc.eye[0]; at.m[7] = vc.eye[1]; at.m[11] = vc.eye[2];
                Light skyLit;
                skyLit.ambient = 1.f; skyLit.strength = 0.f;
                const float one[3] = {1, 1, 1};
                const Mat4 skyVP = perspective(vc.fovY, asp, 0.5f, 100000.f)
                                 * lookAt(vc.eye, vc.at, upv);
                for (const CarDraw* sk : skies)
                    drawCarDraw(tgt, skyVP * at, *sk, skyLit, one, nullptr, nullptr);
                clearDepth(tgt);
            }
            // Static geometry's brightness: full texture indoors (the garage
            // is lit by its own record only, and the shipped build shows its
            // walls at texture brightness); outdoors, the sun's diffuse plus
            // ambient, which is what brings the baked daylight down at night.
            Light flat;
            flat.strength = 0.f;
            flat.ambient = haveSetLight
                ? std::min(1.f, lum24(sunDiff) + lum24(sunAmb)) : 1.f;
            for (int k = 0; k < 3; k++) flat.eye[k] = vc.eye[k];
            const float white[3] = {1, 1, 1};
            for (const Item& it : items) {
                if (!it.unlit) continue;
                drawCarDraw(tgt, VP * it.model, *it.cd, flat, it.col, nullptr, nullptr);
                drawn++;
            }
            // Shadows go on the static geometry, under the cars.
            int shadowMode = 1;
            if (Class* cfgC = vm.find("java.util.Config")) {
                auto sh = cfgC->statics.find("shadows");
                if (sh != cfgC->statics.end()) shadowMode = sh->second.asI();
            }
            if (camTrace) std::printf("[cam] shadows mode %d, %zu cars\n", shadowMode, settle.size());
            if (shadowMode > 0)
                for (size_t si : settle) {
                    const Item& it = items[si];
                    const CarDraw& c = *it.cd;
                    Mat4 sc;
                    sc.m[0] = (c.hi[0] - c.lo[0]) * 1.5f;
                    sc.m[10] = (c.hi[2] - c.lo[2]) * 1.2f;
                    sc.m[3] = 0.5f * (c.hi[0] + c.lo[0]);
                    sc.m[11] = 0.5f * (c.hi[2] + c.lo[2]);
                    sc.m[7] = c.lo[1] + 0.015f;
                    drawCarDraw(tgt, VP * it.model * sc, shadowDraw, flat, white, nullptr, nullptr);
                }
            // The lines, as flat ribbons facing the camera, in their colour.
            if (!wlines.empty()) {
                std::vector<RVertex> lv;
                std::vector<uint32_t> li;
                lv.reserve(wlines.size() * 4); li.reserve(wlines.size() * 6);
                for (const WLine& w : wlines) {
                    const float d[3] = {w.b[0]-w.a[0], w.b[1]-w.a[1], w.b[2]-w.a[2]};
                    const float mid[3] = {0.5f*(w.a[0]+w.b[0]) - vc.eye[0], 0.5f*(w.a[1]+w.b[1]) - vc.eye[1],
                                          0.5f*(w.a[2]+w.b[2]) - vc.eye[2]};
                    float sd[3] = {d[1]*mid[2] - d[2]*mid[1], d[2]*mid[0] - d[0]*mid[2], d[0]*mid[1] - d[1]*mid[0]};
                    const float sl = std::sqrt(sd[0]*sd[0] + sd[1]*sd[1] + sd[2]*sd[2]);
                    if (sl < 1e-9f) continue;
                    const float hw = 0.5f * (w.width > 0.f ? w.width : 0.02f) / sl;
                    for (float& q : sd) q *= hw;
                    const uint32_t base = (uint32_t)lv.size();
                    const float* ends[2] = {w.a, w.b};
                    for (int e = 0; e < 4; e++) {
                        RVertex rv{};
                        const float* p = ends[e < 2 ? 0 : 1];
                        const float sg = (e == 0 || e == 3) ? 1.f : -1.f;
                        for (int q = 0; q < 3; q++) rv.pos[q] = p[q] + sd[q] * sg;
                        rv.rgba[0] = (uint8_t)((w.colour >> 16) & 0xFF);
                        rv.rgba[1] = (uint8_t)((w.colour >> 8) & 0xFF);
                        rv.rgba[2] = (uint8_t)(w.colour & 0xFF);
                        rv.rgba[3] = 255;
                        rv.nrm[1] = 1.f;
                        lv.push_back(rv);
                    }
                    const uint32_t q6[6] = {base, base + 1, base + 2, base, base + 2, base + 3};
                    li.insert(li.end(), q6, q6 + 6);
                }
                if (!li.empty()) {
                    Material lm;
                    lm.twoSided = true; lm.useVertexColour = true;
                    Light ll; ll.ambient = 1.f; ll.strength = 0.f;
                    drawTriangles(tgt, VP, lv.data(), lv.size(), li.data(), li.size(), lm, ll);
                }
            }
            for (const Item& it : items) {
                if (it.unlit) continue;
                drawCarDraw(tgt, VP * it.model, *it.cd, lit, tint, bgEnv, nullptr);
                if (full && it.obj) framePick.push_back({VP * it.model, it.model, it.cd, it.obj});
                drawn++;
            }
            // A sub-viewport (an inventory slot) goes OVER its own OSD - the
            // slot's frosted button is that viewport's backdrop, and the part
            // sits on it - so it is composited after the UI, not now.
            if (!onCard) {
                vcache.sig = viewSig; vcache.w = tgt.w; vcache.h = tgt.h;
                vcache.colour = tgt.colour; vcache.depth = tgt.depth;
            }
            }
            if (!full) subViews.push_back({std::move(sub), ox, oy, vc.priority});
        }
        // The UI is drawn flat over whatever the world left in the depth
        // buffer; it must not be clipped by the car.
        clearDepth(fb);
        return drawn;
    };

    auto drawUi = [&]() -> std::pair<size_t, size_t> {
        if (!uiOnly) clearColour(fb, 10, 12, 16);
        drawWorld();
        std::vector<SceneNode> snap;
        sceneSnapshot(vm, snap);
        // The scale: SCALE_3D and a full-screen 4:3 viewport, the same
        // conversion Text.create applies on the way in.
        float sc = 1.469f;
        if (Class* osdC = vm.find("java.render.Osd")) {
            auto it = osdC->statics.find("SCALE_3D");
            if (it != osdC->statics.end()) sc = it->second.asF();
        }
        const float uiSy = 1.f / sc;
        const float uiSx = 1.f / (sc * 1.3333333f);
        // Only what the engine would draw: nodes whose Osd's viewport is
        // active. Without this every menu the boot ever built - options,
        // driver select, key bindings, quick race - composites into one
        // frame, because Osd.hide() destroys nothing.
        // And only what is the FRONTEND's. A node's pack number is an index
        // into its own class's constant table, so 0x0006 in a car class and
        // 0x0006 in the frontend are different things; the resolved pack is
        // what says whose it is. A pre-cached Prime DLH 500 was being looked
        // up in frontend.rpk and coming back as the menu background.
        const RpkPack* fePk = nullptr;
        for (const RpkPack& pk : db.packs()) {
            std::string pp = pk.path;
            for (char& ch : pp) ch = (char)std::tolower((unsigned char)ch);
            if (pp.size() >= 12 && pp.rfind("frontend.rpk") == pp.size() - 12)
                { fePk = &pk; break; }
        }
        std::vector<const SceneNode*> vis;
        std::map<const SceneNode*, int> layerOf;
        for (const SceneNode& n : snap) {
            if (!n.assigned || !uiNodeVisible(vm, n.obj)) continue;
            if (n.ridId && n.ownerPack && fePk && n.ownerPack != fePk) continue;
            const int layer = uiNodeLayer(vm, n.obj);
            // Layer 0 is the world: nodes under no Osd viewport. drawWorld
            // renders what a camera sees; painting them here as flat quads
            // looked their ids up in frontend.rpk - the dealer's sun and
            // sky came out as a white square in the middle of the screen.
            if (layer == 0) continue;
            vis.push_back(&n);
            layerOf[&n] = layer;
        }
        if (getenv("SLRR_GAME_NODES")) {
            for (const SceneNode& n : snap) {
                if (!n.assigned) continue;
                const bool v = uiNodeVisible(vm, n.obj);
                std::printf("   [vis%c] %-28s rid %04x:%04x own %s pos %.2f %.2f %.3f L%d '%s' subst:",
                            v ? '+' : '-', n.cls.c_str(), n.ridPack, n.ridId,
                            n.ownerPack == fePk ? "fe" : (n.ownerPack ? "other" : "none"),
                            n.pos[0], n.pos[1], n.pos[2], uiNodeLayer(vm, n.obj),
                            n.name.substr(0, 20).c_str());
                for (const SceneSubst& q : n.subst)
                    std::printf(" (%04x->%04x s %.2f %.2f)", q.fromId, q.toId,
                                q.scale[0], q.scale[1]);
                std::printf("\n");
            }
        }
        // And in the toolkit's own stacking order: z is pri/1000 and
        // "higher overlaps lower", so a dialog lands on top of its menu.
        std::stable_sort(vis.begin(), vis.end(),
                         [&](const SceneNode* a2, const SceneNode* b2) {
                             const int la = layerOf[a2], lb = layerOf[b2];
                             if (la != lb) return la < lb;
                             return a2->pos[2] < b2->pos[2]; });
        // One viewport at a time, each COMPLETELY - panels then text - before
        // the next, in viewport priority order. Drawing every panel and then
        // every label put the main menu's text on top of the dialog that was
        // supposed to be covering it.
        std::vector<int> layers;
        for (const SceneNode* np : vis)
            if (layers.empty() || layers.back() != layerOf[np])
                layers.push_back(layerOf[np]);
        size_t txt = 0, quads = 0;
        // A sub-viewport (an inventory or catalog slot) goes over its own
        // OSD - the slot's button is its backdrop - but under anything in a
        // higher viewport: the catalog's BUY PART dialog drew with the three
        // rim pictures punched through it.
        std::vector<bool> svDone(subViews.size(), false);
        auto compositeSubViews = [&](int upTo) {
            for (size_t si = 0; si < subViews.size(); si++) {
                if (svDone[si] || subViews[si].layer > upTo) continue;
                svDone[si] = true;
                const SubView& sv = subViews[si];
                if (RasterBackend* be = rasterBackendFor(fb)) {
                    // Drawn in software (they are small), shown as a picture:
                    // opaque where the view drew something, clear elsewhere.
                    static std::vector<uint8_t> pic;
                    pic = sv.fb.colour;
                    for (size_t q = 0; q < sv.fb.depth.size() && q * 4 + 3 < pic.size(); q++)
                        pic[q * 4 + 3] = sv.fb.depth[q] > 0.f ? 255 : 0;
                    be->rbBlit(sv.ox, sv.oy, sv.fb.w, sv.fb.h, pic.data());
                    continue;
                }
                for (int y = 0; y < sv.fb.h; y++)
                    for (int x = 0; x < sv.fb.w; x++) {
                        if (sv.fb.depth[(size_t)y * sv.fb.w + x] <= 0.f) continue;
                        const int fx = sv.ox + x, fy = sv.oy + y;
                        if (fx < 0 || fy < 0 || fx >= fb.w || fy >= fb.h) continue;
                        std::memcpy(&fb.colour[((size_t)fy * fb.w + fx) * 4],
                                    &sv.fb.colour[((size_t)y * sv.fb.w + x) * 4], 4);
                    }
            }
        };
        int prevLayer = INT_MIN;
        for (int layer : layers)
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 0 && prevLayer != INT_MIN) compositeSubViews(prevLayer);
            prevLayer = layer;
            for (const SceneNode* np : vis) {
                if (layerOf[np] != layer) continue;
                const SceneNode& n = *np;
                uint32_t texOverride = 0;
                const void* texOwner = nullptr;
                float sx = 1.f, sy = 1.f;
                uint32_t substFrom = 0;
                for (const SceneSubst& s2 : n.subst) {
                    if (s2.toId && s2.scale[0] != 1.f) { sx = s2.scale[0]; sy = s2.scale[1]; }
                    else if (s2.toId) { texOverride = s2.toId; texOwner = s2.toOwner; }
                    if (s2.fromId && !substFrom) substFrom = s2.fromId;
                }
                uint32_t baseId = n.ridId;
                if (!baseId) {
                    if (!substFrom) continue;
                    baseId = substFrom;
                }
                const UiResource* r = resourceFor(baseId, texOverride, n.ridId ? n.ownerPack : nullptr, texOwner);
                if (!r && getenv("SLRR_GAME_TRACE") && pass == 0) {
                    std::printf("   [node] %s rid %04x:%04x pos %.2f %.2f %.3f subst:",
                                n.cls.c_str(), n.ridPack, n.ridId,
                                n.pos[0], n.pos[1], n.pos[2]);
                    for (const SceneSubst& q : n.subst)
                        std::printf(" (%04x->%04x s %.2f %.2f)", q.fromId, q.toId,
                                    q.scale[0], q.scale[1]);
                    std::printf("\n");
                }
                if (!r) continue;
                if (getenv("SLRR_GAME_TRACE") && pass == 0) {
                    static std::set<uint32_t> seenPk;
                    if (seenPk.insert(n.ridPack).second)
                        std::printf("   [drawn pack] %04x (%s, first id %04x)\n",
                                    n.ridPack, n.cls.c_str(), baseId);
                }
                uint8_t col[4] = {(uint8_t)((n.colour >> 16) & 0xFF),
                                  (uint8_t)((n.colour >> 8) & 0xFF),
                                  (uint8_t)(n.colour & 0xFF),
                                  (uint8_t)((n.colour >> 24) & 0xFF)};
                if (col[3] == 0) { col[0] = col[1] = col[2] = col[3] = 255; }
                // Node x is in units of SCALE_3D times the viewport's own
                // PHYSICAL aspect, and 0,0 is the viewport's centre. A
                // full-screen Osd and the 4:3 dialogs are both 4:3 and
                // centred, which is why one fixed 1.333 looked right until
                // the dealer's DF_WIDE "BUY CAR" dialog - a 2:1 viewport -
                // drew its body a screen-width off to the left.
                float nsx = uiSx, nsy = uiSy, ox = 0.f, oy = 0.f;
                if (const ViewportState* vs = uiNodeViewport(vm, n.obj)) {
                    if (vs->width > 1e-3f && vs->height > 1e-3f) {
                        const float vpAsp = (vs->width * (float)fb.w) / (vs->height * (float)fb.h);
                        nsx = 1.f / (sc * vpAsp);
                        ox = (vs->left + vs->width * 0.5f) * 2.f - 1.f;
                        oy = 1.f - (vs->top + vs->height * 0.5f) * 2.f;
                    }
                }
                if (r->isAtlas) {
                    if (pass == 0 || n.name.empty()) continue;
                    // Each font at its own mesh size, kUiFontPxPerUnit pixels
                    // per unit on a Config.video_y-tall screen. Normalising
                    // every font to one height drew the menu labels as large
                    // as the header.
                    float videoY = 600.f;
                    if (Class* cfgC = vm.find("java.util.Config")) {
                        auto vy = cfgC->statics.find("video_y");
                        if (vy != cfgC->statics.end() && vy->second.asF() > 100.f)
                            videoY = vy->second.asF();
                    }
                    const float scale = 2.f * kUiFontPxPerUnit * uiFontGrow(vm) / videoY;
                    uiDrawResText(fb, *r, n.name, ox + n.pos[0] * nsx,
                                  oy + n.pos[1] * nsy, scale, n.align, col,
                                  (float)fb.h / (float)fb.w);
                    txt++;
                } else {
                    if (pass == 1) continue;
                    static const bool qt = getenv("SLRR_QUAD_TRACE") != nullptr;
                    if (qt)
                        std::printf("[quad] %s rid %04x:%04x owner %s res %s pos %.2f %.2f s %.2f %.2f\n", n.cls.c_str(),
                                    n.ridPack, n.ridId,
                                    n.ownerPack ? static_cast<const RpkPack*>(n.ownerPack)->path.c_str() : "-",
                                    r->name.c_str(), n.pos[0], n.pos[1], sx, sy);
                    uiDrawQuad(fb, *r, ox + n.pos[0] * nsx, oy + n.pos[1] * nsy,
                               sx * nsx, sy * nsy, col);
                    quads++;
                }
            }
        }
        compositeSubViews(INT_MAX);
        // (sub-views above every UI layer, if any are left)
        if (false)
        for (const SubView& sv : subViews)
            for (int y = 0; y < sv.fb.h; y++)
                for (int x = 0; x < sv.fb.w; x++) {
                    if (sv.fb.depth[(size_t)y * sv.fb.w + x] <= 0.f) continue;
                    const int fx = sv.ox + x, fy = sv.oy + y;
                    if (fx < 0 || fy < 0 || fx >= fb.w || fy >= fb.h) continue;
                    std::memcpy(&fb.colour[((size_t)fy * fb.w + fx) * 4],
                                &sv.fb.colour[((size_t)y * sv.fb.w + x) * 4], 4);
                }
        // Config.video_gamma: the engine sets it as the device gamma ramp,
        // so it applies to the whole finished frame, UI included.
        float gamma = 1.f;
        if (Class* cfgC = vm.find("java.util.Config")) {
            auto g = cfgC->statics.find("video_gamma");
            if (g != cfgC->statics.end()) gamma = g->second.asF();
        }
        if (gl) gl->setGamma(gamma > 0.05f ? gamma : 1.f);
        if (!rasterBackendFor(fb) && gamma > 0.05f && std::fabs(gamma - 1.f) > 1e-3f) {
            uint8_t lut[256];
            for (int k = 0; k < 256; k++)
                lut[k] = (uint8_t)std::min(255.f, 255.f * std::pow(k / 255.f, 1.f / gamma) + 0.5f);
            for (size_t k = 0; k < fb.colour.size(); k++)
                if ((k & 3) != 3) fb.colour[k] = lut[fb.colour[k]];
        }
        return {txt, quads};
    };

    if (!recordDir.empty()) {
        std::string mk = "mkdir -p '" + recordDir + "'";
        if (std::system(mk.c_str()) != 0) {}
    }

    // SLRR_GAME_CALLS="animate,lastKey,key" counts calls to those methods.
    std::map<std::string, long> callCount;
    std::set<std::string> callWatch;
    if (const char* cw = getenv("SLRR_GAME_CALLS")) {
        std::string w(cw), cur;
        for (char ch : w + ",") {
            if (ch == ',') { if (!cur.empty()) callWatch.insert(cur); cur.clear(); }
            else cur += ch;
        }
        vm.callHook = [&](Method* mm, Value, std::vector<Value>& av, Value&) -> bool {
            if (mm && callWatch.count(mm->name)) {
                callCount[(mm->owner ? mm->owner->name : std::string("?"))
                          + "." + mm->name + mm->desc]++;
                if (getenv("SLRR_GAME_ARGS")) {
                    std::printf("   [call] %s.%s%s",
                                mm->owner ? mm->owner->name.c_str() : "?",
                                mm->name.c_str(), mm->desc.c_str());
                    for (const Value& a2 : av) {
                        if (a2.t == VT::Int) std::printf(" i:%d(0x%x)", a2.asI(), (unsigned)a2.asI());
                        else if (a2.t == VT::Flt) std::printf(" f:%g", a2.asF());
                        else if (a2.t == VT::Str && a2.s) std::printf(" s:\"%s\"", a2.s->c_str());
                        else std::printf(" t%d", (int)a2.t);
                    }
                    std::printf("\n");
                }
            }
            return false;
        };
    }

    const float dt = 1.f / 60.f;
    double now = 0.0;
    std::string lastSection;
    bool dragOn = false, dragMoved = false, dragOverUi = false;
    float dragX = 0.f, dragY = 0.f;
    bool restartWanted = false;
    long pressed = 0, framesDrawn = 0;
    std::set<std::string> sectionsSeen;
    bool haveCursor = false, pendingWorldClick = false;
    float curX = 0.5f, curY = 0.5f;
    Obj* hoverPart = nullptr;
    Window win;
    if (playMode) {
        if (!win.open((int)fb.w, (int)fb.h, "SLRR 3.0 - career", gameFullscreen)) {
            std::printf("[game] play: no display to open a window on; running the script instead\n");
            playMode = false;
        } else {
            win.setEscQuits(false);
            hostInputAttach(&win);
            {
                std::string why;
                if (audioOpen(&why)) std::printf("[game] audio: playing\n");
                else std::printf("[game] audio: %s\n", why.c_str());
            }
            gCarDrawThreads = (int)std::max(1u, std::thread::hardware_concurrency());
            std::printf("[game] play: window open. Mouse to click, keyboard to type; close the window to quit.\n");
        }
    }
    // The GPU path. One renderer for everything the career draws: it sits
    // behind the rasteriser's entry points (RasterBackend), so the scene,
    // the UI and the text reach it as the same DrawItems the software path
    // fills, and the city renderer is handed it when a map is entered.
    if (gameHw) {
        std::string ge;
        GlTarget tgt;
        if (playMode && win.nativeWindow()) {
#if defined(__ANDROID__)
            tgt.platform = GlTarget::kAndroid;
            tgt.nativeWindow = (void*)(uintptr_t)win.nativeWindow();
#elif defined(_WIN32)
            tgt.platform = GlTarget::kWin32;
            tgt.nativeWindow = (void*)(uintptr_t)win.nativeWindow();
#else
            if (win.nativeDisplay()) {
                tgt.platform = GlTarget::kX11;
                tgt.nativeDisplay = win.nativeDisplay();
                tgt.nativeWindow = (void*)(uintptr_t)win.nativeWindow();
            }
#endif
        }
        if (!glGame.init(fb.w, fb.h, &ge, &tgt)) {
            std::printf("[game] hw: %s - staying on the software rasteriser\n", ge.c_str());
        } else {
            gl = &glGame;
            setRasterBackend(gl, &fb);
            setKeepTextureBlocks(true);
            std::printf("[game] hw: %s (%s)\n", glGame.info().c_str(),
                        glGame.windowed() ? "the window's own buffer" : "offscreen, read back");
        }
    }
    struct BackendOff { ~BackendOff() { setRasterBackend(nullptr, nullptr); } } backendOff;
    // The finished frame to wherever it is going: the window, a recording.
    auto showFrame = [&](const char* recordPath) {
        if (gl) {
            if (recordPath) { gl->readbackInto(fb); writePng(recordPath, fb.toImage()); }
            if (playMode) {
                if (gl->windowed()) gl->present();
                else {
                    if (!recordPath) gl->readbackInto(fb);
                    win.present(fb.colour.data(), fb.w, fb.h);
                }
            }
            gl->nextFrame();
            return;
        }
        if (recordPath) writePng(recordPath, fb.toImage());
        if (playMode) win.present(fb.colour.data(), fb.w, fb.h);
    };
    // GfxEngine.forceRendering / flush: put a frame of the menus on screen
    // now, from inside the script that asked (LoadingDialog.show, before a
    // load that blocks). Over the city it is a no-op: the city frame is the
    // city renderer's.
    setHostForceRender([&]() {
        if (!playMode || city) return;
        drawUi();
        showFrame(nullptr);
        framesDrawn++;
    });
    struct ForceRenderOff { ~ForceRenderOff() { setHostForceRender(nullptr); } } forceRenderOff;
    auto wall = std::chrono::steady_clock::now();
    Obj* uiHover = nullptr;
    float uiHoverX = 0.f, uiHoverY = 0.f;
    int f = 0;
    // One career frame. False ends the run. Inside the city this is called
    // by the city's own loop (CityHost::step), which pumps the window, keeps
    // time and draws the world itself.
    std::function<bool()> frameBody;
    frameBody = [&]() -> bool {
        // Between frames nothing on this thread is inside script, so the
        // heap can be collected here.
        vm.gcSafePoint();
        if (playMode && gameExitRequested() && !restartWanted) {
            std::printf("[game] frame %d: System.exit - closing\n", f);
            return false;
        }
        audioAdvance(1.f / 60.f);
        audioMusicTick();
        if (getenv("SLRR_HEAP_STATS") && f % 250 == 0)
            std::printf("[heap] frame %d: %zu objects, %zu arrays, %zu strings\n", f, vm.heapObjects(), vm.heapArrays(), vm.heapStrings());
        // The video options cycle through OptionsDialog.ResX_list / ResY_list,
        // which the constructor fills with twenty modes ending at
        // 1280 x 1024. The list is lengthened here with what screens are
        // now; the dialog reads its length each time, so it just cycles on.
        if ((f & 15) == 0)
            if (Class* od = vm.find("java.game.OptionsDialog")) {
                auto rx = od->statics.find("ResX_list"), ry = od->statics.find("ResY_list");
                if (rx != od->statics.end() && ry != od->statics.end()
                    && rx->second.t == VT::Arr && ry->second.t == VT::Arr && rx->second.a && ry->second.a
                    && rx->second.a->v.size() == 20 && ry->second.a->v.size() == 20) {
                    static const int more[][2] = {{1280, 800}, {1360, 768}, {1366, 768}, {1440, 900}, {1600, 900},
                                                  {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200},
                                                  {2560, 1080}, {2560, 1440}, {3440, 1440}, {3840, 2160}};
                    for (const auto& m : more) {
                        rx->second.a->v.push_back(Value::ofInt(m[0]));
                        ry->second.a->v.push_back(Value::ofInt(m[1]));
                    }
                    // The running size too, if it is not one of them.
                    bool have = false;
                    for (size_t q = 0; q < rx->second.a->v.size(); q++)
                        if (rx->second.a->v[q].asI() == fb.w && ry->second.a->v[q].asI() == fb.h) have = true;
                    if (!have) { rx->second.a->v.push_back(Value::ofInt(fb.w)); ry->second.a->v.push_back(Value::ofInt(fb.h)); }
                }
            }
        if (playMode) {
            if (!city && !win.pump()) return false;
            hostInputPoll();
            // Keep game time on the wall clock: a slow frame runs the missed
            // ticks before this one's.
            const auto t1 = std::chrono::steady_clock::now();
            const double el = std::chrono::duration<double>(t1 - wall).count();
            wall = t1;
            int extra = (int)(el / dt + 0.5) - 1;
            if (extra > 8) extra = 8;
            if (city) extra = 0;
            for (int k = 0; k < extra; k++) {
                gameKeyFrame();
                S.tick(dt);
                dispatchGameEvents(vm, now, dt);
                now += dt;
            }
            for (int ch : win.takeChars())
                gameKeyPush(ch, ch == 27 ? 0x01 : ch == 13 ? 0x1C : ch == 8 ? 0x0E : 0);
            cursorScript.clear();
            float mx = 0.5f, my = 0.5f;
            const bool havePtr = win.pointer(mx, my);
            if (havePtr) cursorScript.push_back({f, mx, my, false, true});
            // Dragging swings the camera: the right button always, the left
            // one once it has moved far enough to be a drag and not a click
            // (a click still picks the part under it). Not over a gadget.
            {
                const bool l = win.button(0), r = win.button(1);
                if ((l || r) && havePtr) {
                    if (!dragOn) {
                        dragOn = true; dragMoved = false; dragX = mx; dragY = my;
                        const float sc0 = 1.469f;
                        dragOverUi = gameHitBoxAt(vm, (mx * 2.f - 1.f) * sc0 * 1.3333333f, (1.f - my * 2.f) * sc0) != nullptr;
                    }
                    const float dx = mx - dragX, dy = my - dragY;
                    if (!dragMoved && (r || std::fabs(dx) + std::fabs(dy) > 0.012f) && !dragOverUi) dragMoved = true;
                    if (dragMoved) {
                        orbitYaw -= dx * 5.5f;
                        orbitPitch += dy * 3.0f;
                        orbitPitch = std::max(-1.3f, std::min(1.3f, orbitPitch));
                        dragX = mx; dragY = my;
                    }
                } else dragOn = false;
                const float wh = win.takeWheel();
                if (wh != 0.f) orbitZoom = std::max(0.35f, std::min(3.f, orbitZoom * std::pow(0.9f, wh)));
            }
            for (const Window::Tap& tp : win.takeTaps()) {
                if (dragMoved) continue;            // that release ended a drag
                cursorScript.push_back({f, tp.x, tp.y, true, true});
            }
            if (!win.button(0) && !win.button(1)) dragMoved = false;
            // What the toolkit hears as the mouse crosses its gadgets.
            if (win.pointer(mx, my)) {
                const float sc0 = 1.469f;
                const float hx = (mx * 2.f - 1.f) * sc0 * 1.3333333f, hy = (1.f - my * 2.f) * sc0;
                Obj* hb = gameHitBoxAt(vm, hx, hy);
                if (hb != uiHover) {
                    const bool hadOld = uiHover != nullptr, haveNew = hb != nullptr;
                    const float ox = uiHoverX, oy = uiHoverY;
                    S.spawnHost([&vm, hadOld, haveNew, ox, oy, hx, hy] {
                        if (hadOld) gameCursorEvent(vm, ox, oy, 16);
                        if (haveNew) gameCursorEvent(vm, hx, hy, 15);
                    }, "ui hover");
                    uiHover = hb;
                }
                // The old box is addressed by a point inside it.
                if (hb) { uiHoverX = hx; uiHoverY = hy; }
            }
        }
        for (const Typing& t : typings) {
            if (t.frame != f) continue;
            for (size_t k = 0; k < t.text.size(); k++) {
                char ch = t.text[k];
                int scan = 0;
                // \n: Enter as a character (a name box); \r: the Enter KEY
                // (scan code too, so hotkeys hear it); \e: Escape.
                if (ch == '\\' && k + 1 < t.text.size() && t.text[k + 1] == 'n')
                    { ch = 13; k++; }
                else if (ch == '\\' && k + 1 < t.text.size() && t.text[k + 1] == 'r')
                    { ch = 13; scan = 0x1C; k++; }
                else if (ch == '\\' && k + 1 < t.text.size() && t.text[k + 1] == 'e')
                    { ch = 27; scan = 0x01; k++; }
                gameKeyPush((unsigned char)ch, scan);
            }
            std::printf("[game] frame %d: typing \"%s\"\n", f, t.text.c_str());
        }
        gameKeyFrame();
        S.tick(dt);
        dispatchGameEvents(vm, now, dt);
        now += dt;

        for (const Press& p : presses) {
            if (p.frame != f) continue;
            float bx = 0.f, by = 0.f;
            bool have = false;
            if (p.byCmd) {
                have = gameHitBoxWithCommand(vm, p.cmd, &bx, &by);
            } else {
                int seen = 0;
                for (Obj* b : uiHitBoxList()) {
                    NodeState* ns = b ? b->get<NodeState>() : nullptr;
                    if (!ns || !ns->hitBox || ns->destroyed) continue;
                    float cx, cy, hx, hy;
                    gameBoxScreen(vm, b, ns, cx, cy, hx, hy);
                    if (gameHitBoxAt(vm, cx, cy) != b)
                        continue;           // dead or covered: not pressable
                    const bool inPanel = cx != ns->volPos[0] || cy != ns->volPos[1];
                    if (inPanel != p.panel) continue;
                    if (seen++ == p.index) { bx = cx; by = cy; have = true; break; }
                }
            }
            if (have) {
                gameCursorClickAsync(vm, bx, by);
                pressed++;
                std::printf("[game] frame %d: click %s%d at (%+.3f, %+.3f)\n",
                            f, p.byCmd ? "cmd " : p.panel ? "p" : "#", p.byCmd ? p.cmd : p.index,
                            bx, by);
            } else {
                std::printf("[game] frame %d: click %s%d found nothing\n",
                            f, p.byCmd ? "cmd " : "#", p.byCmd ? p.cmd : p.index);
            }
        }

        // The mouse over the world. A cursor script entry puts the mouse
        // somewhere; every frame after, what is under it is picked from the
        // last full-screen camera's cars, and the cursor's handlers hear
        // HOVER / LEAVE as it changes and LCLICK when it is pressed - the
        // engine's cursor collision test, answered from the same triangles
        // that were drawn.
        for (const CursorAt& c : cursorScript) {
            if (c.frame != f) continue;
            haveCursor = true; curX = c.x; curY = c.y;
            hostSetCursor(curX, curY);
            if (!c.click) continue;
            const float sc = 1.469f;
            const float ux = (c.x * 2.f - 1.f) * sc * 1.3333333f,
                        uy = (c.topDown ? 1.f - c.y * 2.f : c.y * 2.f - 1.f) * sc;
            if (Obj* hb = gameHitBoxAt(vm, ux, uy)) {
                gameCursorClickAsync(vm, ux, uy);
                NodeState* hn = hb->get<NodeState>();
                std::printf("[game] frame %d: click UI at (%.3f, %.3f): box %s at (%+.2f,%+.2f) size (%.2f,%.2f) parent %s\n",
                            f, c.x, c.y, hb->cls ? hb->cls->name.c_str() : "?",
                            hn ? hn->volPos[0] : 0, hn ? hn->volPos[1] : 0,
                            hn ? hn->volSize[0] : 0, hn ? hn->volSize[1] : 0,
                            hn && hn->parent && hn->parent->cls ? hn->parent->cls->name.c_str() : "?");
                if (hn && hn->parent && hn->parent->cls)
                    if (Method* fg = vm.resolve(hn->parent->cls, "findGadget", "(I)Ljava.render.osd.Gadget;")) {
                        std::vector<Value> fa{Value::ofInt((int32_t)hn->id())};
                        const Value g = vm.invoke(fg, Value::ofObj(hn->parent), fa);
                        std::printf("        gadget %s cmd %d\n",
                                    g.t == VT::Obj && g.o && g.o->cls ? g.o->cls->name.c_str() : "(none)",
                                    gameGadgetCommandAt(vm, ux, uy));
                    }
            } else {
                pendingWorldClick = true;
            }
        }
        if (haveCursor && !city) {
            // In a window the last presented frame is what the mouse is over.
            if (!playMode) drawWorld();
            Obj* hitPart = nullptr;
            float hitLocal[3] = {0, 0, 0}, hitWorld[3] = {0, 0, 0};
            std::string hitName;
            {
                const float nx = curX * 2.f - 1.f, ny = 1.f - curY * 2.f;
                float bestZ = 1e9f;
                const PickEntry* bestE = nullptr;
                int bestPiece = -1;
                size_t okCount = 0;
                for (const PickEntry& e : framePick) {
                    const std::vector<float>& V = e.cd->pickV;
                    for (size_t t = 0; t < e.cd->pickPiece.size(); t++) {
                        float sx[3], sy[3], sz[3];
                        bool ok = true;
                        for (int c3 = 0; c3 < 3 && ok; c3++) {
                            const float* v = &V[(t * 3 + c3) * 3];
                            const float* m = e.mvp.m;
                            const float cx = m[0]*v[0] + m[1]*v[1] + m[2]*v[2] + m[3];
                            const float cy = m[4]*v[0] + m[5]*v[1] + m[6]*v[2] + m[7];
                            const float cz = m[8]*v[0] + m[9]*v[1] + m[10]*v[2] + m[11];
                            const float cw = m[12]*v[0] + m[13]*v[1] + m[14]*v[2] + m[15];
                            if (cw <= 1e-4f) { ok = false; break; }
                            sx[c3] = cx / cw; sy[c3] = cy / cw; sz[c3] = cz / cw;
                        }
                        if (!ok) continue;
                        okCount++;
                        const float d = (sy[1] - sy[2]) * (sx[0] - sx[2]) + (sx[2] - sx[1]) * (sy[0] - sy[2]);
                        if (std::fabs(d) < 1e-12f) continue;
                        const float l0 = ((sy[1] - sy[2]) * (nx - sx[2]) + (sx[2] - sx[1]) * (ny - sy[2])) / d;
                        const float l1 = ((sy[2] - sy[0]) * (nx - sx[2]) + (sx[0] - sx[2]) * (ny - sy[2])) / d;
                        const float l2 = 1.f - l0 - l1;
                        if (l0 < 0 || l1 < 0 || l2 < 0) continue;
                        const float z = l0 * sz[0] + l1 * sz[1] + l2 * sz[2];
                        if (z >= bestZ) continue;
                        bestZ = z; bestE = &e; bestPiece = e.cd->pickPiece[t];
                        for (int k = 0; k < 3; k++)
                            hitLocal[k] = l0 * V[(t*3)*3 + k] + l1 * V[(t*3+1)*3 + k] + l2 * V[(t*3+2)*3 + k];
                    }
                }
                if (getenv("SLRR_PICK_TRACE"))
                    std::printf("[pick] ok %zu nx %.3f ny %.3f mvp15 %.3f\n", okCount, nx, ny, framePick.empty()?0:framePick[0].mvp.m[15]), std::printf("[pick] f%d entries %zu best piece %d z %.4f tris %zu mvp0 %.3f %.3f t %.3f %.3f %.3f\n", f, framePick.size(), bestPiece, bestZ, framePick.empty()?0:framePick[0].cd->pickPiece.size(), framePick.empty()?0:framePick[0].mvp.m[0], framePick.empty()?0:framePick[0].mvp.m[3], framePick.empty()?0:framePick[0].model.m[3], framePick.empty()?0:framePick[0].model.m[7], framePick.empty()?0:framePick[0].model.m[11]);
                if (bestE && bestPiece >= 0 && bestPiece < (int)bestE->cd->pieceName.size()) {
                    hitName = bestE->cd->pieceName[(size_t)bestPiece];
                    const float* m = bestE->model.m;
                    for (int k = 0; k < 3; k++)
                        hitWorld[k] = m[k*4]*hitLocal[0] + m[k*4+1]*hitLocal[1] + m[k*4+2]*hitLocal[2] + m[k*4+3];
                    // The script part by that entry name under the car; the
                    // chassis itself if none (or if it is the chassis).
                    // Matched on the entry id first: a pack's entry names
                    // repeat (the SunStrip calls both a door and a
                    // quarterpanel "FL").
                    const uint32_t wantRes = bestE->cd->pieceRes[(size_t)bestPiece] & 0xFFFF;
                    std::function<Obj*(Obj*, int)> byRes = [&](Obj* o, int d) -> Obj* {
                        NodeState* n = o ? o->get<NodeState>() : nullptr;
                        if (!n || d > 12) return nullptr;
                        if (d > 0 && (n->ridId & 0xFFFF) == wantRes && n->name == hitName) return o;
                        for (Obj* ch : n->children) if (Obj* r = byRes(ch, d + 1)) return r;
                        return nullptr;
                    };
                    std::function<Obj*(Obj*, int)> byName = [&](Obj* o, int d) -> Obj* {
                        NodeState* n = o ? o->get<NodeState>() : nullptr;
                        if (!n || d > 12) return nullptr;
                        if (d > 0 && n->name == hitName) return o;
                        for (Obj* ch : n->children) if (Obj* r = byName(ch, d + 1)) return r;
                        return nullptr;
                    };
                    hitPart = byRes(bestE->obj, 0);
                    if (!hitPart) hitPart = byName(bestE->obj, 0);
                    if (!hitPart) hitPart = bestE->obj;
                }
            }
            if (hitPart != hoverPart) {
                NodeState* on = hoverPart ? hoverPart->get<NodeState>() : nullptr;
                NodeState* nn = hitPart ? hitPart->get<NodeState>() : nullptr;
                // The engine's cursor events name the INSTANCE (its handle):
                // the Painter does `new GameRef(id)` on it and paints that
                // part. id() is the resource id for a part that was never
                // instantiated, and a GameRef of that is a bare resource.
                const uint32_t oldId = on ? on->handle : 0, newId = nn ? nn->handle : 0;
                nodeIndexHandle(hoverPart); nodeIndexHandle(hitPart);
                Obj* oldP = hoverPart;
                Obj* newP = hitPart;
                S.spawnHost([&vm, oldP, newP, oldId, newId] {
                    char prm[96];
                    if (oldP) {
                        std::snprintf(prm, sizeof prm, "16 %u %u", oldId, oldId);
                        gameWorldCursorEvent(vm, oldP, prm);
                    }
                    if (newP) {
                        std::snprintf(prm, sizeof prm, "15 %u %u 0 1", newId, newId);
                        gameWorldCursorEvent(vm, newP, prm);
                    }
                }, "cursor hover");
                NodeState* hs = hitPart ? hitPart->get<NodeState>() : nullptr;
                std::printf("[game] frame %d: cursor over %s (%s)\n", f,
                            hitPart ? hitName.c_str() : "nothing",
                            hs ? hs->name.c_str() : "-");
                hoverPart = hitPart;
            }
            if (pendingWorldClick) {
                pendingWorldClick = false;
                if (hitPart) {
                    NodeState* nn = hitPart->get<NodeState>();
                    nodeIndexHandle(hitPart);
                    char prm[192];
                    // The id goes in both the second and third token: the
                    // Painter reads the part from the second
                    // (paintPart(new GameRef(t1))), the hover consumers
                    // (Mechanic) from the third.
                    std::snprintf(prm, sizeof prm, "5 %u %u %.3f %.3f %.3f %.3f %.3f %.3f",
                                  nn ? nn->handle : 0, nn ? nn->handle : 0, hitLocal[0], hitLocal[1], hitLocal[2],
                                  hitWorld[0], hitWorld[1], hitWorld[2]);
                    const std::string ps(prm);
                    Obj* src = hitPart;
                    S.spawnHost([&vm, src, ps] { gameWorldCursorEvent(vm, src, ps); }, "cursor click");
                    std::printf("[game] frame %d: click on %s\n", f, hitName.c_str());
                    pickedValid = true;
                    for (int k = 0; k < 3; k++) pickedPos[k] = hitWorld[k];
                } else {
                    // An object put in the world only to be clicked (RaceSetup's
                    // "navigator click-object" over the map, so the player can
                    // choose the finish): its EVENT_CURSOR listeners hear the
                    // click, and the point is where the cursor's ray meets the
                    // plane the object lies in.
                    const int cursorMask = gameEventMaskFor(vm, "CURSOR");
                    int sent = 0;
                    const std::vector<Notification> snap = gameNotifications();
                    for (const Notification& n : snap) {
                        if (!n.owner || !n.owner->cls || !n.target || !(n.mask & cursorMask)) continue;
                        if (n.handler.empty() || n.handler == "handleEvent") continue;
                        NodeState* tn = n.target->get<NodeState>();
                        if (!tn || tn->destroyed) continue;
                        // The object's height in its scene.
                        float wy = 0.f;
                        for (Obj* o = n.target; o; ) {
                            NodeState* on = o->get<NodeState>();
                            if (!on) break;
                            wy += on->pos[1];
                            o = on->parent;
                        }
                        float hit[3];
                        if (!pickPlane(curX, curY, n.target, wy, hit)) continue;
                        pickedValid = true;
                        for (int k = 0; k < 3; k++) pickedPos[k] = hit[k];
                        Method* h = vm.resolve(n.owner->cls, n.handler,
                                               "(Ljava.util.resource.GameRef;ILjava.lang.String;)V");
                        if (!h) continue;
                        char prm[160];
                        std::snprintf(prm, sizeof prm, "5 0 %u %u %.3f %.3f %.3f", tn->handle, tn->handle, hit[0], hit[1], hit[2]);
                        const std::string ps(prm);
                        Obj* owner = n.owner; Obj* tgt = n.target;
                        S.spawnHost([&vm, h, owner, tgt, ps, cursorMask] {
                            std::vector<Value> args{Value::ofObj(tgt), Value::ofInt(cursorMask), Value::ofStr(vm.intern(ps))};
                            vm.invoke(h, Value::ofObj(owner), args);
                        }, "object click");
                        sent++;
                        std::printf("[game] frame %d: click on %s at (%.2f, %.2f, %.2f)\n", f,
                                    tn->name.empty() ? "an object" : tn->name.c_str(), hit[0], hit[1], hit[2]);
                    }
                    if (!sent) std::printf("[game] frame %d: click on nothing\n", f);
                }
            }
        }

        if (boxDumps.count(f)) {
            std::printf("[game] frame %d: pressable now -\n", f);
            int idx = 0, pidx = 0;
            const bool all = getenv("SLRR_GAME_TRACE") != nullptr;
            for (Obj* b : uiHitBoxList()) {
                NodeState* ns = b ? b->get<NodeState>() : nullptr;
                if (!ns || !ns->hitBox || ns->destroyed) continue;
                float bx, by, bhx, bhy;
                gameBoxScreen(vm, b, ns, bx, by, bhx, bhy);
                const bool top = gameHitBoxAt(vm, bx, by) == b;
                if (!top && !all) continue;
                const bool inPanel = bx != ns->volPos[0] || by != ns->volPos[1];
                if (inPanel)
                    std::printf("         p%d (%+.3f, %+.3f) cmd %d  %s", top ? pidx++ : -1,
                                bx, by, gameGadgetCommandAt(vm, bx, by), ns->name.c_str());
                else
                std::printf("         #%d (%+.3f, %+.3f) cmd %d  %s", top ? idx++ : -1,
                            bx, by, gameGadgetCommandAt(vm, bx, by), ns->name.c_str());
                if (all)
                    std::printf("   [layer %d z %.4f half %.2f x %.2f%s]",
                                uiNodeLayer(vm, b), ns->volPos[2],
                                ns->volSize[0], ns->volSize[1],
                                top ? "" : ", covered or dead");
                std::printf("\n");
            }
        }
        const std::string sec = gameActiveSection(vm);
        if (getenv("SLRR_GAME_TASKS") && f % atoi(getenv("SLRR_GAME_TASKS")) == 0) {
            std::printf("[game] frame %d tasks:\n", f);
            S.dump();
        }
        if (sec != lastSection) {
            std::printf("[game] frame %d: section %s -> %s (tasks %zu, boxes"
                        " %zu live, timers %zu)\n",
                        f, lastSection.empty() ? "(boot)" : lastSection.c_str(),
                        sec.c_str(), S.aliveCount(), gameLiveHitBoxCount(vm),
                        gameTimerTotal());
            lastSection = sec;
            orbitYaw = testOrbit[0]; orbitPitch = testOrbit[1]; orbitZoom = testOrbit[2];
            // changeActiveSection(null) is how the scripts leave the game.
            // Leaving because the video options asked for a restart ("Game
            // restart is requiring to apply changes") is a restart: the
            // host comes back up at the size now in Config.
            if (sec == "(none)" && !sectionsSeen.empty()) {
                if (Class* cc = vm.find("java.util.Config")) {
                    auto vx = cc->statics.find("video_x"), vy = cc->statics.find("video_y"), vw = cc->statics.find("video_windowed");
                    if (vx != cc->statics.end() && vy != cc->statics.end()
                        && (vx->second.asI() != fb.w || vy->second.asI() != fb.h
                            || (vw != cc->statics.end() && (vw->second.asI() == 0) != gameFullscreen)))
                        restartWanted = !sizeFromArgs;
                    if (Method* sm = vm.resolve(cc, "saveConfig", "(Ljava.lang.String;)I")) {
                        std::vector<Value> sa{Value::ofStr(vm.intern("save/game/options"))};
                        vm.invoke(sm, Value::ofObj(vm.alloc(cc)), sa);
                    }
                }
                restartWanted = restartWanted && playMode;
                std::printf("[game] frame %d: the game asked to exit%s\n", f, restartWanted ? " - restarting for the new video mode" : "");
                if (playMode) return false;
            }
            if (sec != "?" && sec != "(none)") sectionsSeen.insert(sec);
            // What can be pressed here, by the command each gadget carries.
            for (Obj* b : uiHitBoxList()) {
                NodeState* ns = b ? b->get<NodeState>() : nullptr;
                if (!ns || !ns->hitBox || ns->destroyed) continue;
                float cx, cy, hx, hy;
                gameBoxScreen(vm, b, ns, cx, cy, hx, hy);
                if (gameHitBoxAt(vm, cx, cy) != b) continue;
                std::printf("         box (%+.3f, %+.3f) cmd %d  %s\n",
                            cx, cy, gameGadgetCommandAt(vm, cx, cy), ns->name.c_str());
            }
        }

        if (!city && drawAt.count(f)) { drawUi(); if (gl) gl->nextFrame(); }
        if (!city && !recordDir.empty() && (f % recordEvery) == 0 && f >= recordFrom) {
            auto drawn = drawUi();
            char path[512];
            std::snprintf(path, sizeof path, "%s/g%05d.png", recordDir.c_str(), f);
            if (playMode) { if (gl) gl->readbackInto(fb); writePng(path, fb.toImage()); }
            else showFrame(path);
            framesDrawn++;
            if (f == 0)
                std::printf("[game] frame 0 drew %zu labels, %zu panels\n",
                            drawn.first, drawn.second);
        }
        if (playMode && !city) {
            drawUi();
            showFrame(nullptr);
            framesDrawn++;
            static auto fpsT = std::chrono::steady_clock::now();
            static long fpsN = 0;
            if (++fpsN == 100) {
                const auto t2 = std::chrono::steady_clock::now();
                std::printf("[game] play: %.1f frames a second in %s\n",
                            100.0 / std::chrono::duration<double>(t2 - fpsT).count(), lastSection.c_str());
                std::fflush(stdout);
                fpsT = t2; fpsN = 0;
            }
        }
        // Into the city: the scene now stands on a city-scale map. Build it
        // and carry on from inside the city renderer.
        if (!city && !wantCity.empty()) {
            std::printf("[game] frame %d: entering the city renderer for %s\n", f, wantCity.c_str());
            std::fflush(stdout);
            const std::string pack = wantCity;
            // The hour the career clock stands at decides the look: the
            // engine's clock as GameLogic last synced it (System.syncGameTime),
            // or GameLogic.time itself if it has not synced yet.
            float hour = 12.f;
            if (gHostClock.synced) hour = gHostClock.secs / 3600.f;
            else if (Class* gl = vm.find("java.game.GameLogic")) {
                auto ti = gl->statics.find("time");
                if (ti != gl->statics.end())
                    hour = std::fmod((ti->second.t == VT::Flt ? ti->second.f : (float)ti->second.asI()) / 3600.f, 24.f);
            }
            std::printf("[game] clock %02d:%02d (%s, %lld syncs)%s\n", (int)hour, (int)(hour * 60.f) % 60,
                        gHostClock.synced ? "syncGameTime" : "GameLogic.time", gHostClock.syncs,
                        gHostClock.vehicleLights ? ", vehicle lights on" : "");
            char hourS[32]; std::snprintf(hourS, sizeof hourS, "%.2f", hour);
            char wS[16], hS[16], thS[16];
            std::snprintf(wS, sizeof wS, "%d", (int)fb.w);
            std::snprintf(hS, sizeof hS, "%d", (int)fb.h);
            std::snprintf(thS, sizeof thS, "%d", playMode ? (int)std::max(1u, std::thread::hardware_concurrency()) : 1);
            // The game options the city has an answer for: how far it draws,
            // how much traffic and how many people, whether shadows are on.
            auto cfgNum = [&](const char* nm, float dflt) {
                if (Class* cc = vm.find("java.util.Config")) {
                    auto it = cc->statics.find(nm);
                    if (it != cc->statics.end() && it->second.t != VT::Nil) return it->second.asF();
                }
                return dflt;
            };
            char farS[16], trS[16], pdS[16];
            const float viewRange = cfgNum("cameras_viewrange", 400.f);
            std::snprintf(farS, sizeof farS, "%.0f", std::max(150.f, std::min(viewRange, gl ? 1500.f : 400.f)));
            std::snprintf(trS, sizeof trS, "%d", (int)std::lround(60.f * std::max(0.f, cfgNum("trafficDensity", 0.5f))));
            std::snprintf(pdS, sizeof pdS, "%d", (int)std::lround(100.f * std::max(0.f, cfgNum("pedestrianDensity", 0.4f))));
            gSunShadowsWanted = cfgNum("shadows", 1.f) > 0.5f;
            std::printf("[game] city options: view %s m, traffic %s, pedestrians %s, shadows %s\n",
                        farS, trS, pdS, gSunShadowsWanted ? "on" : "off");
            std::vector<std::string> as{"slrr", root ? root : ".", pack, "/dev/null", "play", "drive", "street",
                                        "size", wS, hS, "time", hourS, "threads", thS, "far", farS,
                                        "traffic", trS, "peds", pdS, "trafficradius", "300"};
            if (gl) as.push_back("hw");
            std::vector<char*> av;
            for (std::string& a2 : as) av.push_back(&a2[0]);
            CityHost host;
            host.win = &win;
            host.gl = gl;
            {
                bool demo = false;
                if (qrFromLiveCity(vm, host.race, &demo)) {
                    host.haveRace = true;
                    host.autopilot = demo;
                    std::printf("[game] a race is set up: %s vs %s%s\n", host.race.me.label.c_str(),
                                host.race.rival.label.c_str(), demo ? " (demo: both cars driven)" : "");
                }
            }
            citySection = lastSection;
            leaveCity = false;
            // The player's car is GameLogic.player.car, not whichever car the
            // scene walk met last: in a quick race that was the rival, and
            // both cars started on the same spot.
            {
                Obj* pveh = host.haveRace ? host.race.me.obj : nullptr;
                if (!pveh)
                    if (Class* glc = vm.find("java.game.GameLogic")) {
                        auto pl = glc->statics.find("player");
                        if (pl != glc->statics.end() && pl->second.t == VT::Obj && pl->second.o && pl->second.o->cls) {
                            auto cf = pl->second.o->cls->fieldSlot.find("car");
                            if (cf != pl->second.o->cls->fieldSlot.end() && (size_t)cf->second < pl->second.o->fields.size()) {
                                const Value& cv = pl->second.o->fields[cf->second];
                                if (cv.t == VT::Obj) pveh = cv.o;
                            }
                        }
                    }
                if (pveh && pveh->cls) {
                    auto hf = pveh->cls->fieldSlot.find("chassis");
                    if (hf != pveh->cls->fieldSlot.end() && (size_t)hf->second < pveh->fields.size()) {
                        const Value& hv = pveh->fields[hf->second];
                        if (hv.t == VT::Obj && hv.o && hv.o->get<NodeState>()) cityCarNode = hv.o;
                    }
                }
            }
            host.torque.clear(); host.rivalTorque.clear();
            if (cityCarNode) dynoCurveOfCar(cityCarNode, host.torque, host.torqueStep);
            if (host.haveRace && host.race.rival.obj) {
                Obj* rv = host.race.rival.obj;
                if (rv->cls) {
                    auto hf = rv->cls->fieldSlot.find("chassis");
                    if (hf != rv->cls->fieldSlot.end() && (size_t)hf->second < rv->fields.size()
                        && rv->fields[hf->second].t == VT::Obj)
                        dynoCurveOfCar(rv->fields[hf->second].o, host.rivalTorque, host.rivalTorqueStep);
                }
            }
            // The player's car: its pack entry and where the script stood it.
            if (NodeState* cn = cityCarNode ? cityCarNode->get<NodeState>() : nullptr) {
                host.carPack = static_cast<const RpkPack*>(cn->ownerPack);
                host.carId = cn->ridId & 0xFFFF;
                host.haveStart = true;
                {
                    // The car's own voice: the tables its engine parts filled.
                    std::vector<EngineSample> idle, load;
                    float exMin = 0.f;
                    if (chassisEngineSamples(cityCarNode, idle, load, exMin)
                        || engineSamplesFromFolder(root ? root : ".", cn->name, idle, load)) {
                        audioEngineStart(idle, load, exMin > 0.f ? exMin : 0.3f);
                        std::printf("[game] audio: engine %zu samples, exhaust %zu\n", idle.size(), load.size());
                    } else std::printf("[game] audio: this car has no engine samples\n");
                    audioWorldStart(true);
                    // The rival's engine, heard where it is: one exhaust
                    // sample from the middle of its range, pitched by its revs.
                    if (host.haveRace) {
                        std::vector<EngineSample> ri, rl;
                        float rmin = 0.f;
                        bool got = false;
                        if (host.race.rival.obj && host.race.rival.obj->cls) {
                            auto hf = host.race.rival.obj->cls->fieldSlot.find("chassis");
                            if (hf != host.race.rival.obj->cls->fieldSlot.end()) {
                                const Value& hv = host.race.rival.obj->fields[hf->second];
                                if (hv.t == VT::Obj && hv.o) got = chassisOwnEngineSamples(hv.o, ri, rl, rmin);
                            }
                        }
                        if (!got) engineSamplesFromFolder(root ? root : ".", host.race.rival.label, ri, rl);
                        const std::vector<EngineSample>& use = rl.empty() ? ri : rl;
                        if (!use.empty()) {
                            const EngineSample& m = use[use.size() / 2];
                            audioWorldOtherEngine(m.file, m.pitch);
                        }
                    }
                }
                auto lki = carLooks.find(cityCarNode);
                if (lki != carLooks.end()) host.look = &lki->second;
                std::printf("[game] the player's car look: %s\n", host.look ? host.look->paint.c_str() : "(stock)");
                for (int k = 0; k < 3; k++) host.startPos[k] = cn->pos[k];
                // Yaw 1.56 outside garage 1 is nose to -x (away from the door).
                // A scene node faces -Z, as the cameras do: forward is
                // (-sin yaw, 0, -cos yaw). (The garage forecourt faces -x,
                // where a wrong sign on z made no difference; the demo's
                // start points along the route and ended up nose-in to a
                // house.)
                host.startDir[0] = -std::sin(cn->ypr[0]); host.startDir[1] = 0.f; host.startDir[2] = -std::cos(cn->ypr[0]);
                std::printf("[game] the car stands at %.1f %.1f %.1f, yaw %.3f (pitch %.3f roll %.3f) -> heading %.2f %.2f\n",
                            cn->pos[0], cn->pos[1], cn->pos[2], cn->ypr[0], cn->ypr[1], cn->ypr[2], host.startDir[0], host.startDir[2]);
                std::printf("[game] the player's car: %s at (%.1f, %.1f, %.1f) yaw %.2f\n", cn->name.c_str(),
                            cn->pos[0], cn->pos[1], cn->pos[2], cn->ypr[0]);
            }
            host.step = [&]() -> bool {
                if (playMode ? !win.isOpen() : f >= frames) return false;
                const bool ok = frameBody();
                f++;
                return ok && !leaveCity;
            };
            host.wantFrame = [&]() -> bool {
                const int g = f - 1;
                return playMode || drawAt.count(g)
                    || (!recordDir.empty() && (g % recordEvery) == 0 && g >= recordFrom);
            };
            host.overlay = [&](Framebuffer& cfb) {
                if (cfb.w != fb.w || cfb.h != fb.h) return;
                uiOnly = true;
                // On the card the city frame is already in the target; the
                // UI is drawn straight over it and the frame is shown here.
                if (gl) clearDepth(fb);
                else fb.colour = cfb.colour;
                cityOsd.load(root ? root : ".");
                cityOsd.draw(fb, osdKmh, osdRpm, osdGear, gHostMeasure);
                drawUi();
                if (!gl) cfb.colour = fb.colour;
                uiOnly = false;
                framesDrawn++;
                const int g = f - 1;
                char path[512] = "";
                if (!recordDir.empty() && (g % recordEvery) == 0 && g >= recordFrom)
                    std::snprintf(path, sizeof path, "%s/g%05d.png", recordDir.c_str(), g);
                if (gl) showFrame(path[0] ? path : nullptr);
                else if (path[0]) writePng(path, fb.toImage());
            };
            // A Vehicle and the chassis it built are one engine object: move
            // both, and the script's getPos sees where the car really is.
            auto moveVehicle = [&](Obj* veh, const float pos[3], float nodeYaw) {
                if (!veh) return;
                if (NodeState* vn = veh->get<NodeState>()) {
                    for (int k = 0; k < 3; k++) vn->pos[k] = pos[k];
                    vn->ypr[0] = nodeYaw;
                }
                if (veh->cls) {
                    auto hf = veh->cls->fieldSlot.find("chassis");
                    if (hf != veh->cls->fieldSlot.end() && (size_t)hf->second < veh->fields.size()) {
                        const Value& hv = veh->fields[hf->second];
                        if (hv.t == VT::Obj && hv.o)
                            if (NodeState* hn = hv.o->get<NodeState>()) {
                                for (int k = 0; k < 3; k++) hn->pos[k] = pos[k];
                                hn->ypr[0] = nodeYaw;
                            }
                    }
                }
            };
            float rivalAt[3] = {0, 0, 0};
            bool rivalMoved = false;
            host.rivalPose = [&](const float pos[3], float yaw) {
                for (int k = 0; k < 3; k++) rivalAt[k] = pos[k];
                rivalMoved = true;
                moveVehicle(host.race.rival.obj, pos, yaw + 3.14159265f);
            };
            host.pose = [&](const float pos[3], float yaw, float speed, float rpm, int gear, float throttle) {
                osdKmh = speed * 3.6f; osdRpm = rpm; osdGear = gear;
                // The race's trigger volumes (City's finish line) against both
                // cars, as the engine's own trigger test would: it is what
                // calls City.event_handlerRaceFinish with the car's id.
                if (host.haveRace) {
                    std::vector<TriggerMover> movers;
                    if (host.race.me.handle) movers.push_back({host.race.me.handle, pos});
                    if (host.race.rival.handle && rivalMoved) movers.push_back({host.race.rival.handle, rivalAt});
                    const int fired = gameTriggerStep(vm, movers);
                    if (fired) std::printf("[game] frame %d: %d race trigger(s) fired\n", f, fired);
                }
                audioEngineUpdate(rpm, throttle);
                if (getenv("SLRR_POSE_TRACE") && (f % 60) == 0)
                    std::printf("[pose] f %d pos %.1f %.2f %.1f yaw %.2f %.0f km/h\n", f, pos[0], pos[1], pos[2], yaw, speed * 3.6f);
                hostSetDrivenCar(pos, speed);
                // The drive model's yaw faces +Z (sin, cos); a node's faces -Z.
                const float nodeYaw = yaw + 3.14159265f;
                if (NodeState* cn = cityCarNode ? cityCarNode->get<NodeState>() : nullptr) {
                    // The Vehicle handle and the chassis it built are one
                    // engine object: whatever stood with the car moves with it.
                    if (NodeState* pn = cn->parent ? cn->parent->get<NodeState>() : nullptr)
                        for (Obj* sib : pn->children) {
                            NodeState* sn = sib ? sib->get<NodeState>() : nullptr;
                            if (!sn || sn == cn || !sib->cls || !vm.isSubclassOf(sib->cls, "java.game.Vehicle")) continue;
                            if (std::fabs(sn->pos[0] - cn->pos[0]) + std::fabs(sn->pos[2] - cn->pos[2]) > 0.05f) continue;
                            for (int k = 0; k < 3; k++) sn->pos[k] = pos[k];
                            sn->ypr[0] = nodeYaw;
                        }
                    for (int k = 0; k < 3; k++) cn->pos[k] = pos[k];
                    cn->ypr[0] = nodeYaw;
                }
            };
            city = &host;
            gCityHost = &host;
            f++;
            viewDemo(vm, root, pack.c_str(), "/dev/null", (int)av.size(), av.data(), 4);
            gCityHost = nullptr;
            audioEngineStop();
            audioWorldStop();
            hostSetDrivenCar(nullptr, 0.f);
            city = nullptr;
            wantCity.clear();
            citySection.clear();
            std::printf("[game] frame %d: left the city (section %s)\n", f, lastSection.c_str());
            if (playMode ? !win.isOpen() : f >= frames) return false;
            f--;
            return true;
        }
        // Out of it: the section changed.
        if (city && lastSection != citySection) leaveCity = true;
        return true;
    };
    for (; playMode ? win.isOpen() : f < frames; f++)
        if (!frameBody()) break;

    // The exit report: what the boot reached and what is still alive.
    std::printf("\nran %d frames at %.0f Hz; %ld presses, %ld frames drawn\n",
                frames, 1.f / dt, pressed, framesDrawn);
    std::printf("sections seen   :");
    for (const std::string& s2 : sectionsSeen) std::printf(" %s", s2.c_str());
    // SLRR_STATICS="Class.field,Class.field": print script statics at the end.
    if (const char* sv = getenv("SLRR_STATICS")) {
        std::string all = sv;
        size_t p0 = 0;
        while (p0 < all.size()) {
            size_t p1 = all.find(',', p0); if (p1 == std::string::npos) p1 = all.size();
            const std::string item = all.substr(p0, p1 - p0);
            const size_t dot = item.rfind('.');
            if (dot != std::string::npos)
                if (Class* c = vm.find(item.substr(0, dot))) {
                    auto it = c->statics.find(item.substr(dot + 1));
                    if (it != c->statics.end())
                    {
                        std::printf("static %s = t%d i%d f%g", item.c_str(), (int)it->second.t, it->second.i, it->second.f);
                        if (it->second.t == VT::Arr && it->second.a) std::printf(" len %zu", it->second.a->v.size());
                        if (it->second.t == VT::Obj && it->second.o && it->second.o->cls) std::printf(" %s", it->second.o->cls->name.c_str());
                        if (it->second.t == VT::Rid) std::printf(" rid %x:%x", it->second.ridPack, it->second.ridId);
                        std::printf("\n");
                    } else {
                        std::printf("static %s absent; have:", item.c_str());
                        for (auto& kv : c->statics) std::printf(" %s", kv.first.c_str());
                        std::printf("\n");
                    }
                }
            p0 = p1 + 1;
        }
    }
    gRestartRequested = restartWanted;
    std::printf("\nfinal           : section %s, %zu tasks alive, %zu live"
                " boxes, %zu timers pending\n",
                lastSection.c_str(), S.aliveCount(),
                gameLiveHitBoxCount(vm), gameTimerTotal());
    if (!callCount.empty()) {
        vm.callHook = nullptr;
        std::printf("calls watched   :\n");
        for (auto& kv : callCount)
            std::printf("   %8ld  %s\n", kv.second, kv.first.c_str());
    }
    if (!vm.misses().empty()) {
        std::printf("natives missed  :\n");
        for (auto& kv : vm.misses())
            std::printf("   %6d  %s\n", kv.second, kv.first.c_str());
    }
    const bool pass = sectionsSeen.count("MainMenu") != 0;
    std::printf("\n%s\n", pass
        ? "PASS - the shipped boot reached the main menu"
        : "DID NOT reach the main menu (yet) - the log above says how far it got");
    return pass ? 0 : 1;
}

static int quickRaceDemo(VM& vm, const char* root, float hour, int argc,
                         char** argv, int argAt, QrHandoff* handoff = nullptr) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const std::string rootStr = root ? root : ".";
    std::string driver = "autopilot";
    float aiLevel = -1.f;              // -1: use the bot's own aiLevel
    bool  fullBoot = false;            // `fullboot` runs Sound/Frontend too
    for (int i = argAt; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "seed" && i + 1 < argc) {
            vm.randSeed = (uint32_t)strtoul(argv[++i], nullptr, 10);
            if (!vm.randSeed) vm.randSeed = 1u;
            vm.randState = vm.randSeed;
        } else if (a == "time" && i + 1 < argc) {
            hour = (float)atof(argv[++i]);
        } else if (a == "driver" && i + 1 < argc) {
            driver = argv[++i];        // autopilot | flatout | coast
        } else if (a == "ai" && i + 1 < argc) {
            aiLevel = (float)atof(argv[++i]);
        } else if (a == "fullboot") {
            fullBoot = true;
        }
    }

    // The city.
    std::string terr;
    if (!groundNet().loadTrc(rootStr + "/maps/city/ai/city.trc", &terr)) {
        std::printf("no road network (%s)\n", terr.c_str());
        return 1;
    }
    std::printf("roads           : %zu paths, %.0f m\n",
                groundNet().paths.size(), lastTrcStats().totalLength);
    trafficSim().clear(); trafficSim().bind(groundNet());
    std::string werr;
    walkNet().load(rootStr + "/maps/city/ai/city.walk", &werr);
    pedSim().clear(); pedSim().types.clear(); pedSim().bind(walkNet());

    Class* gl = vm.find("java.game.GameLogic");
    Class* vc = vm.find("java.game.Valocity");
    if (!gl || !vc) { std::printf("GameLogic or Valocity missing\n"); return 1; }
    vm.runStaticInit(gl);

    // --- the menu's quick-race case, in its own order ----------------------
    if (!bootGame(vm, fullBoot)) {
        std::printf("the game did not boot\n");
        return 1;
    }
    if (Method* ld = vm.resolve(gl, "loadDefaults", "()V")) {
        std::map<std::string, int> lc;
        auto lprev = vm.callHook;
        vm.callHook = [&lc](Method* mm, Value, std::vector<Value>&, Value&) -> bool {
            if (mm && mm->owner)
                lc[mm->owner->name + "." + mm->name
                   + (mm->isNative ? " [n]" : "")]++;
            return false;
        };
        const long long sv = vm.budget;
        vm.budget = vm.nodesExecuted + 30000000LL;
        std::vector<Value> none;
        vm.invoke(ld, Value::nil(), none);
        const bool over = vm.budgetHit;
        vm.budget = sv; vm.budgetHit = false;
        vm.callHook = lprev;
        std::printf("loadDefaults    : %s\n", over ? "ABORTED" : "ran");
        if (over) {
            std::vector<std::pair<int,std::string>> bs;
            for (const auto& kv : lc) bs.push_back({kv.second, kv.first});
            std::sort(bs.rbegin(), bs.rend());
            for (size_t i = 0; i < bs.size() && i < 10; i++)
                std::printf("   %-54s x%d\n", bs[i].second.c_str(), bs[i].first);
            return 1;
        }
    }
    auto gmIt = gl->statics.find("GM_QUICKRACE");
    if (gmIt == gl->statics.end()) {
        std::printf("GameLogic.GM_QUICKRACE absent\n");
        return 1;
    }
    gl->statics["gameMode"] = gmIt->second;
    if (Method* stm = vm.resolve(gl, "setTime", "(F)V")) {
        std::vector<Value> ta{ Value::ofFlt(hour * 3600.f) };
        vm.invoke(stm, Value::nil(), ta);
    }
    std::printf("gameMode        : GM_QUICKRACE (%d), clock %.2f h\n",
                gmIt->second.asI(), hour);

    Obj* player = nullptr;
    {
        auto pf = gl->statics.find("player");
        if (pf != gl->statics.end() && pf->second.t == VT::Obj)
            player = pf->second.o;
    }
    if (!player || !player->cls) { std::printf("GameLogic.player missing\n"); return 1; }

    // player.car, built the way the menu builds it when the player has none.
    auto playerField = [&](const char* n) -> Value {
        auto it = player->cls->fieldSlot.find(n);
        return it == player->cls->fieldSlot.end() ? Value::nil()
                                                  : player->fields[it->second];
    };
    if (playerField("car").t != VT::Obj || !playerField("car").o) {
        Class* vtc = vm.find("java.game.VehicleType");
        Class* vehc = vm.find("java.game.Vehicle");
        if (!vtc || !vehc) { std::printf("VehicleType/Vehicle missing\n"); return 1; }
        vm.runStaticInit(vtc);
        Value vsDemo = vtc->statics.count("VS_DEMO") ? vtc->statics["VS_DEMO"]
                                                     : Value::ofInt(1);
        std::vector<Value> da{ vsDemo };
        Method* gvd = vm.resolveByArgs(gl, "getVehicleDescriptor", da);
        Value vd = gvd ? vm.invoke(gvd, Value::nil(), da) : Value::nil();
        if (vd.t != VT::Obj || !vd.o || !vd.o->cls) {
            std::printf("getVehicleDescriptor(VS_DEMO) gave nothing -"
                        " the car table is empty\n");
            return 1;
        }
        auto vdf = [&](const char* n) -> Value {
            auto it = vd.o->cls->fieldSlot.find(n);
            return it == vd.o->cls->fieldSlot.end() ? Value::nil()
                                                    : vd.o->fields[it->second];
        };
        std::vector<Value> ca{ Value::ofObj(player), vdf("id"),
                               vdf("colorIndex"), vdf("optical"),
                               vdf("power"), vdf("wear"), vdf("tear") };
        Obj* car = vm.alloc(vehc);
        vm.runFieldInit(vehc, car);
        if (Method* ctor = vm.resolveByArgs(vehc, "<init>", ca))
            vm.invoke(ctor, Value::ofObj(car), ca);
        auto cf = player->cls->fieldSlot.find("car");
        if (cf != player->cls->fieldSlot.end())
            player->fields[cf->second] = Value::ofObj(car);
    }
    std::printf("player.car      : %s\n",
                (playerField("car").t == VT::Obj && playerField("car").o)
                  ? "built" : "MISSING");
    // Where the controller comes from: GameLogic.<init> walks
    // Input.initControllers' device list and fills GameLogic.controllers[],
    // then assigns player.controller = controllers[0].
    if (gl->statics.count("controllers")) {
        const Value& cv = gl->statics["controllers"];
        std::printf("GameLogic.controllers: %s len %zu\n",
                    cv.t == VT::Arr ? "array" : "not an array",
                    (cv.t == VT::Arr && cv.a) ? cv.a->v.size() : 0u);
        if (cv.t == VT::Arr && cv.a)
            for (size_t i = 0; i < cv.a->v.size(); i++)
                std::printf("   [%zu] %s\n", i,
                            cv.a->v[i].t == VT::Obj && cv.a->v[i].o
                              && cv.a->v[i].o->cls
                              ? cv.a->v[i].o->cls->name.c_str() : "null");
    }
    std::printf("player.controller: %s\n",
                (playerField("controller").t == VT::Obj
                 && playerField("controller").o) ? "built" : "MISSING");
    return quickRaceRun(vm, rootStr, gl, vc, player, driver, aiLevel, handoff);
}

// The second half of --quickrace: hand the city to the state machine, let the
// player's own RaceSetup pick the track, press RACE, run the countdown, and
// drive.
static int quickRaceRun(VM& vm, const std::string& rootStr, Class* gl,
                        Class* vc, Obj* player, const std::string& driver,
                        float aiOverride, QrHandoff* handoff) {
    // Every command the scripts send an engine object, with its receiver. The
    // one that matters on the player side is
    //     player.controller.command("controllable " + player.car.id())
    // because that is the engine being told which car the human drives.
    std::vector<std::pair<unsigned, std::string>> cmds;
    // Every section change, as "<from> -> <to>". RaceSetup.enter opens with
    //     lastState = prev;  track = (City)prev;
    // so entering it with ITSELF as prev leaves track pointing at the
    // RaceSetup, track.map nil, and its
    //     do { pFinish = ... } while (getStartDirection(...) == null)
    // unable ever to finish. Worth seeing rather than guessing at.
    std::vector<std::string> sections;
    auto prevHook = vm.callHook;
    vm.callHook = [&cmds, &sections, gl, &vm](Method* mm, Value self,
                                              std::vector<Value>& ar,
                                              Value&) -> bool {
        if (mm && mm->isNative && mm->owner
            && (mm->name == "queueEvent" || mm->name == "command")) {
            unsigned id = 0;
            if (const NodeState* ns = nodeOf(self)) id = ns->id();
            for (const Value& v : ar)
                if (v.t == VT::Str && v.s && !v.s->empty())
                    cmds.push_back({ id, *v.s });
        }
        if (mm && mm->name == "changeActiveSection") {
            auto nm = [](const Value& v) -> const char* {
                return (v.t == VT::Obj && v.o && v.o->cls)
                         ? v.o->cls->name.c_str() : "none";
            };
            const Value from = (gl && gl->statics.count("actualState"))
                                 ? gl->statics["actualState"] : Value::nil();
            // The hook runs before invoke() pushes its own frame, so the
            // top of the method stack is the CALLER - which is what says
            // where a duplicate section change came from.
            const char* who = vm.methodStack.empty() ? "?"
                                : vm.methodStack.back()->owner
                                  ? vm.methodStack.back()->owner->name.c_str()
                                  : "?";
            const char* whom = vm.methodStack.empty() ? "?"
                                : vm.methodStack.back()->name.c_str();
            std::string line = std::string(nm(from)) + " -> "
                             + (ar.empty() ? "none" : nm(ar[0]))
                             + "   from " + who + "." + whom;
            if (!ar.empty() && from.t == VT::Obj && ar[0].t == VT::Obj
                && from.o == ar[0].o)
                line += "   (SAME OBJECT)";
            sections.push_back(line);
            if (getenv("SLRR_SECTION_TRACE")) {
                std::printf("[section] %s\n", line.c_str());
                std::fflush(stdout);
            }
        }
        return false;
    };

    // --- the menu's last line: changeActiveSection(new Valocity()) ---------
    Obj* vo = vm.alloc(vc);
    vm.runFieldInit(vc, vo);
    {
        std::vector<Value> none;
        if (Method* ctor = vm.resolveByArgs(vc, "<init>", none))
            vm.invoke(ctor, Value::ofObj(vo), none);
    }
    // Valocity.map is the GroundRef everything is asked of.
    if (Class* grc = vm.find("java.util.resource.GroundRef")) {
        auto mf = vc->fieldSlot.find("map");
        if (mf != vc->fieldSlot.end() && (size_t)mf->second < vo->fields.size()) {
            Obj* g = vm.alloc(grc);
            vm.runFieldInit(grc, g);
            vo->fields[mf->second] = Value::ofObj(g);
        }
    }
    Method* cas = vm.resolve(gl, "changeActiveSection", "(Ljava.game.GameState;)V");
    if (!cas) { std::printf("changeActiveSection missing\n"); return 1; }
    {
        std::vector<Value> sa{ Value::ofObj(vo) };
        vm.invoke(cas, Value::nil(), sa);
    }

    auto voField = [&](const char* n) -> Value {
        auto it = vc->fieldSlot.find(n);
        return it == vc->fieldSlot.end() ? Value::nil() : vo->fields[it->second];
    };
    auto voInt = [&](const char* n) -> int {
        auto it = vc->fieldSlot.find(n);
        return it == vc->fieldSlot.end() ? -1 : vo->fields[it->second].asI();
    };
    std::printf("after enter     : raceState %d, actualState %s\n",
                voInt("raceState"),
                (gl->statics.count("actualState")
                 && gl->statics["actualState"].t == VT::Obj
                 && gl->statics["actualState"].o
                 && gl->statics["actualState"].o->cls)
                  ? gl->statics["actualState"].o->cls->name.c_str() : "none");

    // --- the player's track picker ----------------------------------------
    Obj* rs = nullptr;
    if (gl->statics.count("racesetup") && gl->statics["racesetup"].t == VT::Obj)
        rs = gl->statics["racesetup"].o;
    if (!rs || !rs->cls) {
        std::printf("FAIL - quick race did not hand off to RaceSetup\n");
        vm.callHook = prevHook;
        return 1;
    }
    auto rsVec = [&](const char* n, float out[3]) -> bool {
        auto it = rs->cls->fieldSlot.find(n);
        if (it == rs->cls->fieldSlot.end()) return false;
        const Value& v = rs->fields[it->second];
        if (v.t != VT::Obj || !v.o || !v.o->cls) return false;
        const char* f[3] = {"x", "y", "z"};
        for (int k = 0; k < 3; k++) {
            auto q = v.o->cls->fieldSlot.find(f[k]);
            out[k] = (q == v.o->cls->fieldSlot.end()) ? 0.f
                   : v.o->fields[q->second].asF();
        }
        return true;
    };
    float ps[3] = {0,0,0}, pf[3] = {0,0,0};
    const bool haveS = rsVec("pStart", ps), haveF = rsVec("pFinish", pf);
    RoadRoute route;
    if (haveS && haveF)
        route = groundRouter().route(GVec{ps[0],ps[1],ps[2]},
                                     GVec{pf[0],pf[1],pf[2]});
    std::printf("RaceSetup       : %s\n", rs->cls->name.c_str());
    std::printf("   pStart       : %.0f %.0f %.0f\n", ps[0], ps[1], ps[2]);
    std::printf("   pFinish      : %.0f %.0f %.0f  (route %s, %.0f m)\n",
                pf[0], pf[1], pf[2], route.ok ? "found" : "NONE", route.length);

    // --- the player presses RACE ------------------------------------------
    vm.runStaticInit(rs->cls);
    Value cmdRace = rs->cls->statics.count("CMD_RACE") ? rs->cls->statics["CMD_RACE"]
                                                       : Value::ofInt(0);
    if (Method* oc = vm.resolve(rs->cls, "osdCommand", "(I)V")) {
        std::vector<Value> oa{ cmdRace };
        vm.invoke(oc, Value::ofObj(rs), oa);
    } else {
        std::printf("RaceSetup.osdCommand missing\n");
        vm.callHook = prevHook;
        return 1;
    }
    std::printf("pressed RACE    : raceState %d\n", voInt("raceState"));

    // --- the countdown ----------------------------------------------------
    Sched& S = schedOf(vm);
    const float dt = 1.f / 120.f;
    int fired = 0;
    const size_t cmdsBefore = cmds.size();
    for (int i = 0; i < 900 && gameTimerTotal(); i++) {
        fired += dispatchGameEvents(vm, S.now(), dt);
        S.tick(dt);
    }
    std::printf("countdown       : %d timer dispatches\n", fired);

    // What the player's side was told.
    QrSide me, rival;
    qrReadCar(voField("player").t == VT::Obj ? nullptr : nullptr, me);
    {
        auto cf = player->cls->fieldSlot.find("car");
        if (cf != player->cls->fieldSlot.end()) {
            const Value& cv = player->fields[cf->second];
            if (cv.t == VT::Obj) qrReadCar(cv.o, me);
        }
    }
    Obj* bot = nullptr;
    {
        auto bf = vc->fieldSlot.find("raceBot");
        if (bf != vc->fieldSlot.end() && vo->fields[bf->second].t == VT::Obj)
            bot = vo->fields[bf->second].o;
    }
    float botSkill = 1.f;
    if (bot && bot->cls) {
        auto cf = bot->cls->fieldSlot.find("car");
        if (cf != bot->cls->fieldSlot.end()
            && bot->fields[cf->second].t == VT::Obj)
            qrReadCar(bot->fields[cf->second].o, rival);
        auto af = bot->cls->fieldSlot.find("aiLevel");
        if (af != bot->cls->fieldSlot.end())
            botSkill = bot->fields[af->second].asF();
    }
    if (aiOverride >= 0.f) botSkill = aiOverride;

    // Both cars' node positions, and the chassis under each, so a slot that
    // did not land is visible rather than guessed at.
    auto showNode = [](const char* who, Obj* o) {
        if (!o) { std::printf("   %-8s (none)\n", who); return; }
        const NodeState* n = nodeOf(Value::ofObj(o));
        std::printf("   %-8s %-22s pos %.2f %.2f %.2f  ypr %.2f\n", who,
                    o->cls ? o->cls->name.c_str() : "?",
                    n ? n->pos[0] : 0.f, n ? n->pos[1] : 0.f,
                    n ? n->pos[2] : 0.f, n ? n->ypr[0] : 0.f);
    };
    std::printf("\nnode positions after the grid was set:\n");
    showNode("player", me.obj);
    showNode("bot", rival.obj);
    // --play takes it from here: the script has chosen the race, built both
    // cars and parked them on the grid, which is everything a real-time loop
    // needs. The headless race below is the other way of finishing it.
    if (handoff) {
        handoff->me = me;
        handoff->rival = rival;
        handoff->botSkill = botSkill;
        for (int k = 0; k < 3; k++) handoff->finish[k] = pf[k];
        const RoadRoute r2 = groundRouter().route(
            GVec{me.pos[0], me.pos[1], me.pos[2]},
            GVec{pf[0], pf[1], pf[2]});
        if (r2.ok && r2.pts.size() > 1) {
            const float dx = r2.pts[1].x - r2.pts[0].x;
            const float dz = r2.pts[1].z - r2.pts[0].z;
            handoff->startYaw = std::atan2(dx, dz);
        }
        handoff->ok = me.pack && rival.pack && route.ok;
        vm.callHook = prevHook;
        return handoff->ok ? 0 : 1;
    }
    std::printf("\nthe grid:\n");
    std::printf("   player  %-26s %s\n   %-33s at %.0f %.0f %.0f  handle %u\n",
                me.label.empty() ? "(no chassis)" : me.label.c_str(),
                me.cfg.empty() ? "(no assembly file)" : me.cfg.c_str(), "",
                me.pos[0], me.pos[1], me.pos[2], me.handle);
    std::printf("   raceBot %-26s %s\n   %-33s at %.0f %.0f %.0f  handle %u"
                "  aiLevel %.2f\n",
                rival.label.empty() ? "(no chassis)" : rival.label.c_str(),
                rival.cfg.empty() ? "(no assembly file)" : rival.cfg.c_str(), "",
                rival.pos[0], rival.pos[1], rival.pos[2], rival.handle,
                botSkill);

    // The controller binding: the engine being told which car is the human's.
    // It is issued by Track.enter, NOT by startRace, so the scan has to cover
    // the whole log - looking only at the commands after CMD_RACE reported
    // "controllable: nobody" even once player.controller existed.
    unsigned controllable = 0;
    auto scan = [&controllable](const std::pair<unsigned, std::string>& c) {
        if (c.second.compare(0, 13, "controllable ") == 0)
            controllable = (unsigned)strtoul(c.second.c_str() + 13, nullptr, 10);
    };
    std::printf("\ncommands while entering the city:\n");
    for (size_t i = 0; i < cmdsBefore; i++) {
        std::printf("   #%-7u %s\n", cmds[i].first, cmds[i].second.c_str());
        scan(cmds[i]);
    }
    std::printf("\ncommands after RACE:\n");
    for (size_t i = cmdsBefore; i < cmds.size(); i++) {
        std::printf("   #%-7u %s\n", cmds[i].first, cmds[i].second.c_str());
        scan(cmds[i]);
    }
    std::printf("\ncontrollable    : %u %s\n", controllable,
                (controllable && controllable == me.handle)
                  ? "(the player's own car)"
                  : (controllable ? "(NOT the player's car)" : "(nobody)"));

    // ------------------------------------------------------- and now race it
    //
    // Everything above is the shipped script's own work.  This drives the
    // result.  The raceBot gets a brain and the commands the script sent it;
    // the player's car has to be driven too, because `controllable <id>` only
    // tells the engine which car the human steers - the axes themselves are
    // native and no script reads them, so in a headless harness something
    // has to supply them.  `driver` picks what that something is:
    //    autopilot  a clean driver on the racing line (the default)
    //    flatout    never lifts: full throttle, no brake
    //    coast      never touches the throttle
    const bool canRace = route.ok && me.pack && rival.pack
                      && controllable == me.handle;
    if (!canRace) {
        std::printf("\nnot racing      : %s\n",
                    !route.ok        ? "no route between the two crossings"
                  : !me.pack         ? "the player's car has no assembly"
                  : !rival.pack      ? "the bot's car has no assembly"
                                     : "the player's car is not controllable");
        vm.callHook = prevHook;
        return 1;
    }

    struct Side {
        BotBrain     bot;
        VehicleSpec  spec;
        VehicleState st;
        bool  ok = false;
        float finishTime = 0.f, along = 0.f, best = 0.f;
    } side[2];                         // 0 = the player, 1 = the raceBot
    const QrSide* qs[2] = { &me, &rival };
    const float skill[2] = { aiOverride > 0.f ? aiOverride : 1.f, botSkill };
    bool built = true;
    std::printf("\nthe cars:\n");
    for (int k = 0; k < 2 && built; k++) {
        Car c;
        std::string e;
        if (!buildCar(resourceDB(), *qs[k]->pack, qs[k]->entry, rootStr,
                      c, &e, &vm)) {
            std::printf("   %s: cannot assemble (%s)\n",
                        qs[k]->label.c_str(), e.c_str());
            built = false;
            break;
        }
        side[k].spec = VehicleSpec::fromCfg(c.cfg, c.name, rootStr);
        std::string terr;
        side[k].spec.loadTyre("tyres/semi_slick.tyre", &terr);
        char cmd[192];
        std::snprintf(cmd, sizeof cmd, "AI_level %.3f", skill[k]);
        side[k].bot.command(cmd);
        side[k].bot.command("AI_BeginRace 0");
        std::snprintf(cmd, sizeof cmd, "AI_race %.3f,%.3f,%.3f %u",
                      pf[0], pf[1], pf[2], qs[1 - k]->handle);
        side[k].bot.command(cmd);
        if (!side[k].bot.planRoute(groundRouter(), qs[k]->pos)) {
            std::printf("   %s: no route from its grid slot\n",
                        qs[k]->label.c_str());
            built = false;
            break;
        }
        float p0[3], t0[3];
        side[k].bot.spline.sample(0.f, p0, t0);
        side[k].st.placeOn(p0, t0, 0.f);
        side[k].st.gear = 1;
        side[k].ok = true;
        std::printf("   %-8s %-26s %.0f m route, mu %.2f, %s %.2f\n",
                    k ? "raceBot" : "player", qs[k]->label.c_str(),
                    side[k].bot.spline.length, side[k].spec.mu,
                    k ? "aiLevel" : "driver skill", skill[k]);
    }
    if (!(built && side[0].ok && side[1].ok)) {
        vm.callHook = prevHook;
        return 1;
    }

    const float limit = std::max(side[0].bot.spline.length,
                                 side[1].bot.spline.length) / 6.f + 120.f;
    float t = 0.f;
    int triggerHits = 0;
    std::printf("\nfinish trigger  : %zu notification(s) registered\n",
                gameNotifications().size());
    while (t < limit && !(side[0].bot.arrived && side[1].bot.arrived)) {
        for (int k = 0; k < 2; k++) {
            if (side[k].bot.arrived) continue;
            VehicleState* opp = &side[1 - k].st;
            DriverControls c = side[k].bot.drive(side[k].st, side[k].spec,
                                                 opp, dt);
            // The player's pedals, once the brain has found the line.
            if (k == 0) {
                if (driver == "flatout") { c.throttle = 1.f; c.brake = 0.f; }
                else if (driver == "coast") { c.throttle = 0.f; c.brake = 0.f; }
            }
            side[k].st.gear = c.gear;
            side[k].st.step(side[k].spec, c, dt);
            float rp[3], rt[3];
            side[k].bot.spline.sample(side[k].bot.arc, rp, rt);
            side[k].st.setHeight(rp[1]);
            side[k].along = side[k].bot.arc;
            side[k].best = std::max(side[k].best, side[k].st.speed());
            if (side[k].bot.arrived && side[k].finishTime == 0.f)
                side[k].finishTime = t;
        }
        // The script's own finish line. City.startRace hung a 20 m sphere
        // Trigger on raceFinish; each car carries its own handle, which is
        // what event_handlerRaceFinish compares against.
        std::vector<TriggerMover> movers{
            { me.handle,    side[0].st.pos },
            { rival.handle, side[1].st.pos } };
        triggerHits += gameTriggerStep(vm, movers);
        dispatchGameEvents(vm, S.now(), dt);
        S.tick(dt);
        t += dt;
        // A car that has stopped dead and is not going to move again (coast)
        // should not hold the race open for the full time limit.
        if (driver == "coast" && t > 20.f && side[0].st.speed() < 0.3f
            && side[1].bot.arrived)
            break;
    }

    std::printf("\nthe race:\n");
    for (int k = 0; k < 2; k++)
        std::printf("   %-8s %-26s %6.1f s  %5.0f m of %.0f   top %3.0f km/h\n",
                    k ? "raceBot" : "player", qs[k]->label.c_str(),
                    side[k].bot.arrived ? side[k].finishTime : t,
                    side[k].along, side[k].bot.spline.length,
                    side[k].best * 3.6f);
    if (side[0].bot.arrived && side[1].bot.arrived) {
        const int w = side[0].finishTime <= side[1].finishTime ? 0 : 1;
        std::printf("   winner: %s by %.2f s\n", w ? "the raceBot" : "THE PLAYER",
                    std::fabs(side[0].finishTime - side[1].finishTime));
    } else {
        std::printf("   %s did not finish\n",
                    side[0].bot.arrived ? "the raceBot" : "the player");
    }
    std::printf("   finish trigger fired %d time(s); raceState %d\n",
                triggerHits, voInt("raceState"));

    // Let the flag play out: event_handlerRaceFinish slows time and arms its
    // own timers, and the last of them is what hands the city back.
    const size_t cmdsFlag = cmds.size();
    const size_t sectionsFlag = sections.size();
    auto backAtPicker = [&]() {
        if (!gl->statics.count("actualState")) return false;
        const Value& a = gl->statics["actualState"];
        return a.t == VT::Obj && a.o && a.o->cls
            && a.o->cls->name == "java.game.RaceSetup";
    };
    // Stop as soon as the city has handed back to the picker: that IS the end
    // of the race, and it is as far as this harness is meant to drive the
    // game. Running on past it keeps firing timers with nobody pressing
    // anything, and on the loser path (raceState 2) a second
    // changeActiveSection(parentState) then enters the picker with ITSELF as
    // prev - RaceSetup.enter's `track = (City)prev` makes track the
    // RaceSetup, track.map is nil, and its do/while can never finish.
    // Bounded in nodes as well as in ticks. The loser path can re-enter the
    // picker with itself (see below), and RaceSetup.enter's finish-line
    // do/while then has no exit; a budget turns that into a reported result
    // instead of a host that never comes back.
    const long long nodes0 = vm.nodesExecuted;
    vm.budget = nodes0 + 80000000LL;
    vm.budgetHit = false;
    for (int i = 0; i < 12000 && gameTimerTotal(); i++) {
        dispatchGameEvents(vm, S.now(), dt);
        S.tick(dt);
        if (vm.budgetHit) break;
        if (sections.size() > sectionsFlag && backAtPicker()) break;
    }
    vm.budget = 0;
    if (vm.budgetHit)
        std::printf("   the flag playout ran away: %lld nodes without"
                    " settling\n", vm.nodesExecuted - nodes0);
    std::printf("   after the flag : raceState %d, %zu timer(s) left,"
                " actualState %s\n", voInt("raceState"), gameTimerTotal(),
                (gl->statics.count("actualState")
                 && gl->statics["actualState"].t == VT::Obj
                 && gl->statics["actualState"].o
                 && gl->statics["actualState"].o->cls)
                  ? gl->statics["actualState"].o->cls->name.c_str() : "none");
    if (cmds.size() > cmdsFlag) {
        std::printf("\ncommands after the flag:\n");
        for (size_t i = cmdsFlag; i < cmds.size(); i++)
            std::printf("   #%-7u %s\n", cmds[i].first, cmds[i].second.c_str());
    }
    std::printf("\nsection changes (%zu):\n", sections.size());
    for (size_t i = 0; i < sections.size() && i < 24; i++)
        std::printf("   %s\n", sections[i].c_str());
    if (sections.size() > 24) std::printf("   ... and %zu more\n",
                                         sections.size() - 24);
    vm.callHook = prevHook;
    return 0;
}

static int demoDemo(VM& vm, const char* root, float hour, bool attract) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const std::string rootStr = root ? root : ".";

    // The roads. Without these addTraffic has nowhere to put anything.
    std::string terr;
    const std::string trc = rootStr + "/maps/city/ai/city.trc";
    if (!groundNet().loadTrc(trc, &terr))
        std::printf("no road network (%s) - traffic will have nowhere to go\n",
                    terr.c_str());
    else
        std::printf("roads          : %zu paths, %.0f m\n",
                    groundNet().paths.size(), lastTrcStats().totalLength);
    trafficSim().clear();
    trafficSim().bind(groundNet());

    // The pavements. Valocity.enter registers six pedestrian types and a
    // density, and the engine places them from here.
    const std::string walk = rootStr + "/maps/city/ai/city.walk";
    std::string werr;
    if (!walkNet().load(walk, &werr))
        std::printf("no walkable mesh (%s)\n", werr.c_str());
    else
        std::printf("pavements      : %zu walkable cells\n", walkNet().cells.size());
    pedSim().clear();
    pedSim().types.clear();
    pedSim().bind(walkNet());

    Class* vc = vm.find("java.game.Valocity");
    if (!vc) { std::printf("java.game.Valocity missing\n"); return 1; }

    // GameLogic.time drives the day/night branch, and the traffic batches sit
    // inside `if (hour >= 4 && hour < 22)`. Set it before entering.
    if (Class* gl = vm.find("java.game.GameLogic")) {
        vm.runStaticInit(gl);
        auto it = gl->statics.find("time");
        if (it != gl->statics.end())
            gl->statics["time"] = Value::ofFlt(hour * 3600.f);
        std::printf("clock          : %.2f h\n", hour);
        // Attract mode. GM_DEMO is what the main menu sets before handing the
        // city the baton, and it is the only thing that separates the demo
        // from a career session: City.enter builds two random Bots instead of
        // the player's car, and Valocity.enter finishes by picking a random
        // crossing and starting a race between them.
        if (attract) {
            auto gm = gl->statics.find("GM_DEMO");
            if (gm == gl->statics.end()) {
                std::printf("GameLogic.GM_DEMO absent - cannot run attract mode\n");
                return 1;
            }
            // MainMenuDialog.osdCommand's demo case, in its own order:
            //     loadingScreen.show(); GameLogic.loadDefaults();
            //     GameLogic.timeout = 60*10;
            //     GameLogic.gameMode = GM_DEMO;
            //     GameLogic.setTime(Math.random()*24*3600);
            //     GameLogic.changeActiveSection(new Valocity());
            // loadDefaults is what builds the car tables: every
            // java.game.cars.*_VT registers its vehicleSetMask there, and
            // VS_DEMO is a bit in that mask, so without it
            // getVehicleDescriptor(VS_DEMO) has nothing to pick and both bots
            // get a car with no model. The clock is kept as the harness's
            // `time` argument rather than randomised, so runs compare.
            // GameLogic.player has to exist first. The engine builds it in
            // GameLogic.<init>: that constructor fills CLUBNAMES, the colour
            // table and the per-player controller array (in the do-while that
            // `jump.back` drives), and ends with `player = new Player()`.
            // Nothing else creates it, and GameLogic.erase() - the first
            // thing loadDefaults does - walks player.decals, so with a null
            // player it loops for ever.
            {
                auto pf = gl->statics.find("player");
                const bool havePlayer = pf != gl->statics.end()
                                     && pf->second.t == VT::Obj && pf->second.o;
                if (!havePlayer) {
                    Obj* glo = vm.alloc(gl);
                    vm.runFieldInit(gl, glo);
                    std::vector<Value> none;
                    if (Method* ctor = vm.resolveByArgs(gl, "<init>", none))
                        vm.invoke(ctor, Value::ofObj(glo), none);
                }
                pf = gl->statics.find("player");
                std::printf("GameLogic.player: %s\n",
                            (pf != gl->statics.end() && pf->second.t == VT::Obj
                             && pf->second.o) ? "built" : "STILL NULL");
            }
            if (Method* ld = vm.resolve(gl, "loadDefaults", "()V")) {
                std::vector<Value> none;
                std::map<std::string, int> lcalls;
                auto lprev = vm.callHook;
                vm.callHook = [&lcalls](Method* mm, Value, std::vector<Value>&,
                                        Value&) -> bool {
                    if (mm && mm->owner)
                        lcalls[mm->owner->name + "." + mm->name
                               + (mm->isNative ? " [native]" : "")]++;
                    return false;
                };
                const long long b0 = vm.budget;
                vm.budget = vm.nodesExecuted + 20000000LL;
                vm.invoke(ld, Value::nil(), none);
                const bool over = vm.budgetHit;
                vm.budget = b0; vm.budgetHit = false;
                vm.callHook = lprev;
                std::printf("loadDefaults   : %s\n", over ? "ABORTED" : "ran");
                if (over) {
                    std::vector<std::pair<int, std::string>> bc;
                    for (const auto& kv : lcalls) bc.push_back({kv.second, kv.first});
                    std::sort(bc.rbegin(), bc.rend());
                    for (size_t i = 0; i < bc.size() && i < 8; i++)
                        std::printf("   %-52s x%d\n", bc[i].second.c_str(),
                                    bc[i].first);
                    return 1;
                }
            } else {
                std::printf("loadDefaults   : MISSING\n");
            }
            gl->statics["timeout"] = Value::ofInt(60 * 10);
            gl->statics["gameMode"] = gm->second;
            if (Method* stm = vm.resolve(gl, "setTime", "(F)V")) {
                std::vector<Value> ta{ Value::ofFlt(hour * 3600.f) };
                vm.invoke(stm, Value::nil(), ta);
            }
            std::printf("gameMode       : GM_DEMO (%d), timeout %d s\n",
                        gm->second.asI(), gl->statics["timeout"].asI());
        }
    }

    vm.runStaticInit(vc);
    Obj* vo = vm.alloc(vc);
    vm.runFieldInit(vc, vo);
    std::vector<Value> ia;
    if (Method* ctor = vm.resolveByArgs(vc, "<init>", ia))
        vm.invoke(ctor, Value::ofObj(vo), ia);

    // Valocity.map is the GroundRef everything is asked of. Give it one.
    if (Class* grc = vm.find("java.util.resource.GroundRef")) {
        auto mf = vc->fieldSlot.find("map");
        if (mf != vc->fieldSlot.end() && (size_t)mf->second < vo->fields.size()) {
            Obj* g = vm.alloc(grc);
            vm.runFieldInit(grc, g);
            vo->fields[mf->second] = Value::ofObj(g);
        }
    }

    Method* m = nullptr;
    for (Class* c = vc; c && !m; c = c->super)
        for (Method& mm : c->methods)
            if (mm.name == "enter") { m = &mm; break; }
    if (!m) { std::printf("Valocity.enter missing\n"); return 1; }

    bool attractRaced = false, attractFinished = false;
    bool attractLooped = false;
    const size_t missBefore = vm.misses().size();
    const size_t beforeCars = trafficSim().cars.size();
    if (Class* gl2 = vm.find("java.game.GameLogic")) {
        auto it = gl2->statics.find("time");
        std::printf("GameLogic.time at entry: %g s (%.2f h)\n",
                    it == gl2->statics.end() ? -1.f : it->second.asF(),
                    it == gl2->statics.end() ? -1.f : it->second.asF() / 3600.f);
    }

    // Watch what the demo asks the engine for. The call list IS the contract.
    std::map<std::string, int> calls;
    auto prev = vm.callHook;
    // Every TEXT command the scripts send an engine object. The AI contract is
    // carried entirely in these strings - GameRef.command(String) is a wrapper
    // round queueEvent(null, EVENT_COMMAND, s) - so logging them is how the
    // demo's instructions to the two bot brains become visible.
    std::vector<std::string> cmds;
    vm.callHook = [&calls, &cmds](Method* mm, Value, std::vector<Value>& ar,
                                  Value&) -> bool {
        if (mm && mm->isNative && mm->owner) {
            calls[mm->owner->name + "." + mm->name]++;
            for (const Value& v : ar)
                if (v.t == VT::Str && v.s && !v.s->empty())
                    cmds.push_back(mm->owner->name + "." + mm->name
                                   + "  \"" + *v.s + "\"");
        }
        return false;                      // observe only
    };
    std::vector<Value> a{Value::nil()};    // enter(GameState) - none in a test
    // Attract mode can spin: Valocity.enter's demo branch is a `do { pick a
    // crossing } while (getStartDirection(...) == null)` and a host that
    // never routes would never leave it. A budget turns that into a report.
    const long long budgetSave = vm.budget;
    if (attract && !vm.budget) vm.budget = 50000000LL;
    vm.invoke(m, Value::ofObj(vo), a);
    const bool spun = vm.budgetHit;
    vm.budget = budgetSave;
    vm.budgetHit = false;
    vm.callHook = prev;
    if (spun) {
        std::printf("\nABORTED after %lld nodes - Valocity.enter did not finish.\n"
                    "natives it called, most first:\n", vm.nodesExecuted);
        std::vector<std::pair<int, std::string>> byCount;
        for (const auto& kv : calls) byCount.push_back({kv.second, kv.first});
        std::sort(byCount.rbegin(), byCount.rend());
        for (size_t i = 0; i < byCount.size() && i < 20; i++)
            std::printf("   %-58s x%d\n", byCount[i].second.c_str(), byCount[i].first);
        return 1;
    }

    std::printf("\nValocity.enter ran %zu nodes\n", vm.nodesExecuted);
    std::printf("traffic spawned: %zu cars\n",
                trafficSim().cars.size() - beforeCars);
    std::printf("pedestrians    : %zu types, density %.6f /m^2 over %.0f m^2"
                " of pavement -> %zu walking\n",
                pedSim().types.size(), pedSim().density,
                walkNet().totalArea, pedSim().peds.size());
    if (!pedSim().peds.empty()) {
        for (int i = 0; i < 300; i++) pedSim().step(0.1f);
        std::printf("after 30 s     : %zu walking, %zu off the mesh\n",
                    pedSim().stats.walking, pedSim().stats.offMesh);
    }
    if (!trafficSim().cars.empty()) {
        // Let it run a little so the figures mean something.
        for (int i = 0; i < 300; i++) trafficSim().step(0.1f);
        trafficSim().measureOverlaps(4.3f, 1.8f);
        std::printf("after 30 s     : moving %zu, mean %.1f km/h, %zu overlapping\n",
                    trafficSim().stats.moving,
                    trafficSim().stats.meanSpeed * 3.6f,
                    trafficSim().stats.overlaps);
    }

    // ---------------------------------------------------------- attract mode
    //
    // Valocity.enter's GM_DEMO branch has now run. What it leaves behind is a
    // race that has not started yet: City.startRace put the two bots on a
    // two-wide grid along the route direction, hung the start/finish markers
    // and the finish trigger, sent each brain "AI_BeginRace 0.5", and armed
    // addTimer(1, 9). The countdown is four timers:
    //
    //   9  -> "3"   speech3   addTimer(1,10)
    //   10 -> "2"   speech2   addTimer(1,11)
    //   11 -> "1"   speech1   raceBot.brain.command("AI_BeginRace 1.0")
    //                        addTimer(1,12)
    //   12 -> "GO!" speechGO  startRace2()
    //
    // and startRace2 is what finally issues the race itself:
    //   raceBot.startRace(raceFinish, demoBot); demoBot.startRace(raceFinish, raceBot);
    // i.e. each brain gets `AI_race <finish> <the other car's id>`.
    //
    // So the host runs the clock and lets the shipped script do all of it.
    if (attract) {
        auto vecOf = [&](const char* field, float out[3]) -> bool {
            auto f = vc->fieldSlot.find(field);
            if (f == vc->fieldSlot.end()) return false;
            if ((size_t)f->second >= vo->fields.size()) return false;
            const Value& v = vo->fields[f->second];
            if (v.t != VT::Obj || !v.o || !v.o->cls) return false;
            const char* n[3] = {"x", "y", "z"};
            for (int k = 0; k < 3; k++) {
                auto it = v.o->cls->fieldSlot.find(n[k]);
                out[k] = (it == v.o->cls->fieldSlot.end()) ? 0.f
                       : v.o->fields[it->second].asF();
            }
            return true;
        };
        auto intOf = [&](const char* field) -> int {
            auto f = vc->fieldSlot.find(field);
            if (f == vc->fieldSlot.end() || (size_t)f->second >= vo->fields.size())
                return -1;
            return vo->fields[f->second].asI();
        };
        auto botOf = [&](const char* field) -> Obj* {
            auto f = vc->fieldSlot.find(field);
            if (f == vc->fieldSlot.end() || (size_t)f->second >= vo->fields.size())
                return nullptr;
            const Value& v = vo->fields[f->second];
            return (v.t == VT::Obj) ? v.o : nullptr;
        };

        float st3[3] = {0,0,0}, fi3[3] = {0,0,0};
        const bool haveStart = vecOf("raceStart", st3);
        const bool haveFin   = vecOf("raceFinish", fi3);
        std::printf("\n--- attract mode ------------------------------------------\n");
        if (Class* gl2 = vm.find("java.game.GameLogic")) {
            auto vr = gl2->statics.find("VEHICLETYPE_ROOT");
            unsigned rr = 0;
            if (vr != gl2->statics.end() && vr->second.t == VT::Obj)
                if (const NodeState* ns = nodeOf(vr->second)) rr = ns->rid();
            auto vts = gl2->statics.find("vehicleTypes");
            std::printf("VEHICLETYPE_ROOT rid %04x:%04x -> vehicleTypes[%zu]\n",
                        rr >> 16, rr & 0xFFFF,
                        (vts != gl2->statics.end() && vts->second.t == VT::Arr
                         && vts->second.a) ? vts->second.a->v.size() : 0u);
            if (vts != gl2->statics.end() && vts->second.t == VT::Arr
                && vts->second.a) {
                for (const Value& tv : vts->second.a->v) {
                    if (tv.t != VT::Obj || !tv.o || !tv.o->cls) {
                        std::printf("   vehicleType: NULL\n"); continue;
                    }
                    auto fi = [&](const char* n) -> Value {
                        auto it = tv.o->cls->fieldSlot.find(n);
                        return it == tv.o->cls->fieldSlot.end() ? Value::nil()
                                                : tv.o->fields[it->second];
                    };
                    const Value arr = fi("vtdarr");
                    size_t models = 0;
                    unsigned firstRid = 0;
                    int firstMask = 0;
                    if (arr.t == VT::Obj && arr.o && arr.o->cls) {
                        auto ec = arr.o->cls->fieldSlot.find("elementCount");
                        if (ec != arr.o->cls->fieldSlot.end())
                            models = (size_t)arr.o->fields[ec->second].asI();
                        auto ed = arr.o->cls->fieldSlot.find("elementData");
                        if (ed != arr.o->cls->fieldSlot.end()) {
                            const Value& d = arr.o->fields[ed->second];
                            if (d.t == VT::Arr && d.a && !d.a->v.empty()
                                && d.a->v[0].t == VT::Obj && d.a->v[0].o
                                && d.a->v[0].o->cls) {
                                Obj* m = d.a->v[0].o;
                                auto idf = m->cls->fieldSlot.find("id");
                                auto mkf = m->cls->fieldSlot.find("vehicleSetMask");
                                if (idf != m->cls->fieldSlot.end()) {
                                    const Value& iv = m->fields[idf->second];
                                    firstRid = (iv.t == VT::Rid)
                                        ? ((iv.ridPack << 16) | (iv.ridId & 0xFFFF))
                                        : (unsigned)iv.asI();
                                }
                                if (mkf != m->cls->fieldSlot.end())
                                    firstMask = m->fields[mkf->second].asI();
                            }
                        }
                    }
                    std::printf("   %-28s %zu models, mask %d, prevalence %g"
                                "  first model rid %04x:%04x mask %d\n",
                                tv.o->cls->name.c_str(), models,
                                fi("vehicleSetMask").asI(),
                                fi("prevalence").asF(),
                                firstRid >> 16, firstRid & 0xFFFF, firstMask);
                }
            }
        }
        std::printf("raceState      : %d\n", intOf("raceState"));
        if (haveStart && haveFin) {
            const float dx = fi3[0]-st3[0], dz = fi3[2]-st3[2];
            std::printf("start          : %.0f %.0f %.0f\n", st3[0], st3[1], st3[2]);
            std::printf("finish         : %.0f %.0f %.0f   (%.0f m away straight)\n",
                        fi3[0], fi3[1], fi3[2], std::sqrt(dx*dx+dz*dz));
            const RoadRoute r = groundRouter().route(
                GVec{st3[0],st3[1],st3[2]}, GVec{fi3[0],fi3[1],fi3[2]});
            std::printf("route          : %s, %.0f m over %zu points\n",
                        r.ok ? "found" : "NONE", r.length, r.pts.size());
        }
        RoadRouter& router2 = groundRouter();
        int carsWithBody = 0;
        struct GridCar {
            const RpkPack* pack = nullptr;
            uint32_t entry = 0;
            std::string label;
            float pos[3] = {0, 0, 0};
            float ypr[3] = {0, 0, 0};
        } grid[2];                      // [0] raceBot, [1] demoBot
        Obj* rb = botOf("raceBot");
        Obj* db = botOf("demoBot");
        Obj* rb2 = rb; Obj* db2 = db;
        std::printf("raceBot/demoBot: %s / %s\n", rb ? "built" : "MISSING",
                    db ? "built" : "MISSING");
        for (int k = 0; k < 2; k++) {
            Obj* b = k ? db : rb;
            if (!b || !b->cls) continue;
            auto fl = [&](const char* n) -> float {
                auto it = b->cls->fieldSlot.find(n);
                return it == b->cls->fieldSlot.end() ? -1.f
                     : b->fields[it->second].asF();
            };
            auto has = [&](const char* n) -> bool {
                auto it = b->cls->fieldSlot.find(n);
                return it != b->cls->fieldSlot.end()
                    && b->fields[it->second].t == VT::Obj
                    && b->fields[it->second].o;
            };
            auto idOf = [&](const char* n) -> unsigned {
                auto it = b->cls->fieldSlot.find(n);
                if (it == b->cls->fieldSlot.end()) return 0;
                const Value& v = b->fields[it->second];
                if (v.t != VT::Obj || !v.o) return 0;
                const NodeState* ns = nodeOf(v);
                return ns ? ns->id() : 0u;
            };
            const char* names[] = {"aiLevel", "prestige", "club"};
            std::string sk;
            for (const char* n : names) {
                auto it = b->cls->fieldSlot.find(n);
                if (it == b->cls->fieldSlot.end()) continue;
                char tmp[64];
                std::snprintf(tmp, sizeof tmp, " %s=%g", n,
                              b->fields[it->second].asF());
                sk += tmp;
            }
            auto ridOf = [&](const char* n) -> unsigned {
                auto it = b->cls->fieldSlot.find(n);
                if (it == b->cls->fieldSlot.end()) return 0;
                const Value& v = b->fields[it->second];
                if (v.t != VT::Obj || !v.o) return 0;
                const NodeState* ns = nodeOf(v);
                return ns ? ns->rid() : 0u;
            };
            // The model lives on Vehicle.chassis, not on the Vehicle: the
            // 7-argument constructor does
            //     chassis = create(parent, new GameRef(vd.id),
            //                      "0,0,0,0,0,0", "Vehicle");
            // so the chassis is the car entry and the Vehicle is the wrapper.
            std::string chassis = "none";
            {
                auto cf = b->cls->fieldSlot.find("car");
                if (cf != b->cls->fieldSlot.end()) {
                    const Value& cv = b->fields[cf->second];
                    if (cv.t == VT::Obj && cv.o && cv.o->cls) {
                        auto hf = cv.o->cls->fieldSlot.find("chassis");
                        if (hf != cv.o->cls->fieldSlot.end()) {
                            const Value& hv = cv.o->fields[hf->second];
                            if (hv.t == VT::Obj && hv.o) {
                                const NodeState* hn = nodeOf(hv);
                                char tmp[160];
                                std::snprintf(tmp, sizeof tmp,
                                    "%-34s entry %-26s %s %s",
                                    hv.o->cls ? hv.o->cls->name.c_str() : "?",
                                    (hn && !hn->name.empty()) ? hn->name.c_str()
                                                              : "(unnamed)",
                                    (hn && !hn->nativeKind.empty())
                                        ? hn->nativeKind.c_str() : "-",
                                    (hn && !hn->nativeFile.empty())
                                        ? hn->nativeFile.c_str() : "(no assembly file)");
                                chassis = tmp;
                            }
                        }
                    }
                }
            }
            std::printf("   %-8s chassis %s\n",
                        k ? "demoBot" : "raceBot", chassis.c_str());
            if (chassis.find(".cfg") != std::string::npos) carsWithBody++;
            // Keep what the race stage needs: the chassis entry (so the car
            // can be assembled) and where the script parked the car (so it
            // starts from its own grid slot).
            {
                auto cf = b->cls->fieldSlot.find("car");
                if (cf != b->cls->fieldSlot.end()) {
                    const Value& cv = b->fields[cf->second];
                    if (cv.t == VT::Obj && cv.o && cv.o->cls) {
                        auto hf = cv.o->cls->fieldSlot.find("chassis");
                        if (hf != cv.o->cls->fieldSlot.end()) {
                            const Value& hv = cv.o->fields[hf->second];
                            if (const NodeState* hn = nodeOf(hv)) {
                                grid[k].pack =
                                    static_cast<const RpkPack*>(hn->ownerPack);
                                grid[k].entry = hn->ridId;
                                grid[k].label = hn->name;
                            }
                        }
                        if (const NodeState* cn = nodeOf(cv)) {
                            for (int q = 0; q < 3; q++) grid[k].pos[q] = cn->pos[q];
                            for (int q = 0; q < 3; q++) grid[k].ypr[q] = cn->ypr[q];
                        }
                    }
                }
            }
            std::printf("   %-8s car %s handle %u  brain %s handle %u%s\n",
                        k ? "demoBot" : "raceBot",
                        has("car") ? "yes" : "no", idOf("car"),
                        has("brain") ? "yes" : "no", idOf("brain"),
                        sk.c_str());
            (void)fl;
        }

        // Run the countdown. The timers live on the Valocity GameType, and
        // dispatchGameEvents is the same entry the real loop uses.
        cmds.clear();
        // Only the command channel: queueEvent(target, EVENT_COMMAND, text)
        // and the command(String) wrappers over it. Everything else that
        // carries a string - button labels, resource names - is noise here.
        vm.callHook = [&cmds](Method* mm, Value self, std::vector<Value>& ar,
                              Value&) -> bool {
            if (mm && mm->isNative && mm->owner
                && (mm->name == "queueEvent" || mm->name == "command")) {
                unsigned id = 0;
                if (const NodeState* ns = nodeOf(self)) id = ns->id();
                for (const Value& v : ar)
                    if (v.t == VT::Str && v.s && !v.s->empty()) {
                        char pre[48];
                        std::snprintf(pre, sizeof pre, "%-12s #%-6u ",
                                      mm->owner->name.c_str() +
                                      (mm->owner->name.rfind('.') + 1), id);
                        cmds.push_back(std::string(pre) + *v.s);
                    }
            }
            return false;
        };
        Sched& S = schedOf(vm);
        const float dt = 1.f / 60.f;
        int fired = 0;
        const double t0 = S.now();
        for (int i = 0; i < 480 && gameTimerTotal(); i++) {   // up to 8 s
            fired += dispatchGameEvents(vm, S.now(), dt);
            S.tick(dt);
        }
        std::printf("countdown      : %d timer dispatches over %.2f s"
                    " (%zu still queued)\n",
                    fired, S.now() - t0, gameTimerTotal());
        std::printf("commands the demo issued, in order:\n");
        for (const std::string& c : cmds) std::printf("   %s\n", c.c_str());
        vm.callHook = prev;

        // What makes the demo a demo: two brains, each told to race to the
        // finish against the OTHER car. Both halves have to hold - two
        // AI_race commands, and two different non-zero rival handles - or the
        // attract mode is only driving an empty city around.
        std::vector<long> rivals;
        for (const std::string& c : cmds) {
            const size_t k = c.find("AI_race ");
            if (k == std::string::npos) continue;
            const size_t sp = c.rfind(' ');
            if (sp != std::string::npos)
                rivals.push_back(strtol(c.c_str() + sp + 1, nullptr, 10));
        }
        attractRaced = rivals.size() == 2 && rivals[0] > 0 && rivals[1] > 0
                    && rivals[0] != rivals[1] && haveStart && haveFin
                    && carsWithBody == 2
                    && groundRouter().route(GVec{st3[0],st3[1],st3[2]},
                                            GVec{fi3[0],fi3[1],fi3[2]}).ok;
        std::printf("race started   : %s (%zu AI_race commands, %d of 2 cars"
                    " resolved to an assembly file)\n",
                    attractRaced ? "yes" : "NO", rivals.size(), carsWithBody);

        // ------------------------------------------------- and now run it
        //
        // Everything above is the shipped script's own work; this drives the
        // result. Each bot gets a brain, the car the demo chose for it, and
        // the commands the demo sent it - AI_level from the Bot's skill,
        // AI_BeginRace, then AI_race <finish> - starting from the grid slot
        // City.startRace parked it on.
        if (attractRaced && grid[0].pack && grid[1].pack) {
            struct Runner {
                BotBrain     bot;
                VehicleSpec  spec;
                VehicleState st;
                bool  ok = false;
                float finishTime = 0.f;
                float along = 0.f;
                float best = 0.f;          // top speed reached, m/s
            } run[2];
            bool built = true;
            for (int k = 0; k < 2 && built; k++) {
                Car c;
                std::string e;
                if (!buildCar(resourceDB(), *grid[k].pack, grid[k].entry,
                              rootStr, c, &e, &vm)) {
                    std::printf("   %s: cannot assemble (%s)\n",
                                grid[k].label.c_str(), e.c_str());
                    built = false;
                    break;
                }
                run[k].spec = VehicleSpec::fromCfg(c.cfg, c.name, rootStr);
                std::string terr;
                run[k].spec.loadTyre("tyres/semi_slick.tyre", &terr);
                // The skill the demo rolled for this bot.
                Obj* bb = k ? db2 : rb2;
                float skill = 0.75f;
                if (bb && bb->cls) {
                    // java.game.Bot's own field; City.enter's demo branch
                    // rolls it with a plain random(), the full 0..1 band.
                    for (const char* n : {"aiLevel"}) {
                        auto it = bb->cls->fieldSlot.find(n);
                        if (it == bb->cls->fieldSlot.end()) continue;
                        const float v = bb->fields[it->second].asF();
                        if (v > 0.f && v <= 1.f) { skill = v; break; }
                    }
                }
                char cmd[192];
                std::snprintf(cmd, sizeof cmd, "AI_level %.3f", skill);
                run[k].bot.command(cmd);
                run[k].bot.command("AI_BeginRace 0.5");
                std::snprintf(cmd, sizeof cmd, "AI_race %.3f,%.3f,%.3f %d",
                              fi3[0], fi3[1], fi3[2], (int)rivals[k]);
                run[k].bot.command(cmd);
                if (!run[k].bot.planRoute(router2, grid[k].pos)) {
                    std::printf("   %s: no route from its grid slot\n",
                                grid[k].label.c_str());
                    built = false;
                    break;
                }
                float p0[3], t0[3];
                run[k].bot.spline.sample(0.f, p0, t0);
                run[k].st.placeOn(p0, t0, 0.f);
                run[k].st.gear = 1;
                run[k].ok = true;
                std::printf("   %-26s %.0f m route, mu %.2f, skill %.2f\n",
                            grid[k].label.c_str(), run[k].bot.spline.length,
                            run[k].spec.mu, skill);
            }
            if (built && run[0].ok && run[1].ok) {
                Sched& S2 = schedOf(vm);
                // Watch for the attract loop closing. In GM_DEMO the finish
                // handler arms timer 14, and timer 14 is the hinge:
                //     timeWarp(1); cam.command("simulate 0");
                //     cleanupRace();
                //     GameLogic.changeActiveSection(parentState);
                // so a changeActiveSection after the flag means the city has
                // asked for its next section - another crossing, another race.
                int sections = 0;
                auto prevHook = vm.callHook;
                vm.callHook = [&sections](Method* mm, Value,
                                          std::vector<Value>&, Value&) -> bool {
                    if (mm && mm->name == "changeActiveSection") sections++;
                    return false;
                };
                const float dt = 1.f / 120.f;
                const float limit =
                    std::max(run[0].bot.spline.length,
                             run[1].bot.spline.length) / 6.f + 120.f;
                float t = 0.f;
                // The script's own finish line: City.startRace hung a
                // 20 m sphere Trigger on raceFinish and asked to be told
                // when anything enters it. Feeding the two cars through
                // gameTriggerStep is what lets that reach
                // City.event_handlerRaceFinish - and in the demo, what sends
                // the city round for another race.
                std::printf("   finish trigger : %zu notification(s) registered\n",
                            gameNotifications().size());
                for (const Notification& nn : gameNotifications()) {
                    const NodeState* tn = nn.target ? nn.target->get<NodeState>()
                                                    : nullptr;
                    std::printf("      %-28s vol %d at (%.0f,%.0f,%.0f) r %.1f"
                                " mask %#x\n", nn.handler.c_str(),
                                tn ? (int)tn->vol : -1,
                                tn ? tn->volPos[0] : 0, tn ? tn->volPos[1] : 0,
                                tn ? tn->volPos[2] : 0,
                                tn ? tn->volSize[0] : 0, nn.mask);
                }
                int triggerHits = 0;
                while (t < limit && !(run[0].bot.arrived && run[1].bot.arrived)) {
                    for (int k = 0; k < 2; k++) {
                        if (run[k].bot.arrived) continue;
                        // Each bot's rival is the other car, which is what
                        // the AI_race command named.
                        VehicleState* rival = &run[1 - k].st;
                        const DriverControls c =
                            run[k].bot.drive(run[k].st, run[k].spec, rival, dt);
                        run[k].st.gear = c.gear;
                        run[k].st.step(run[k].spec, c, dt);
                        float rp[3], rt[3];
                        run[k].bot.spline.sample(run[k].bot.arc, rp, rt);
                        run[k].st.setHeight(rp[1]);
                        run[k].along = run[k].bot.arc;
                        run[k].best = std::max(run[k].best, run[k].st.speed());
                        if (run[k].bot.arrived && run[k].finishTime == 0.f)
                            run[k].finishTime = t;
                    }
                    {
                        // Each car's own handle, which is what the
                        // handler compares against: raceBot's car is the
                        // rival demoBot's AI_race named, and the reverse.
                        std::vector<TriggerMover> movers{
                            { (unsigned)rivals[1], run[0].st.pos },
                            { (unsigned)rivals[0], run[1].st.pos } };
                        triggerHits += gameTriggerStep(vm, movers);
                    }
                    // A timer the handler armed (timer 14 ends the race) runs
                    // on the city's own clock, so the scheduler has to turn.
                    dispatchGameEvents(vm, S2.now(), dt);
                    S2.tick(dt);
                    t += dt;
                }
                std::printf("\nthe race:\n");
                for (int k = 0; k < 2; k++)
                    std::printf("   %-26s %-8s %6.1f s   %5.0f m of %.0f"
                                "   top %3.0f km/h\n",
                                grid[k].label.c_str(),
                                k ? "demoBot" : "raceBot",
                                run[k].bot.arrived ? run[k].finishTime : t,
                                run[k].along, run[k].bot.spline.length,
                                run[k].best * 3.6f);
                if (run[0].bot.arrived && run[1].bot.arrived) {
                    const int w = run[0].finishTime <= run[1].finishTime ? 0 : 1;
                    std::printf("   winner: %s (%s) by %.2f s\n",
                                grid[w].label.c_str(),
                                w ? "demoBot" : "raceBot",
                                std::fabs(run[0].finishTime - run[1].finishTime));
                    attractFinished = true;
                    std::printf("   finish trigger fired %d time(s);"
                                " raceState %d right after\n",
                                triggerHits, intOf("raceState"));
                    // Let the finish play out. event_handlerRaceFinish slows
                    // time and arms its own timers, and in GM_DEMO the last
                    // of them (14) is the attract loop's hinge:
                    //     timeWarp(1); cam.command("simulate 0");
                    //     cleanupRace();
                    //     GameLogic.changeActiveSection(parentState);
                    if (getenv("SLRR_TIMER_DUMP")) gameDumpTimers(S2.now());
                    for (int i = 0; i < 12000 && gameTimerTotal(); i++) {
                        dispatchGameEvents(vm, S2.now(), dt);
                        S2.tick(dt);
                    }
                    if (getenv("SLRR_TIMER_DUMP")) gameDumpTimers(S2.now());
                    std::printf("   after the flag : raceState %d,"
                                " %zu timer(s) left, changeActiveSection x%d\n",
                                intOf("raceState"), gameTimerTotal(), sections);
                    attractLooped = sections > 0;
                    if (attractLooped)
                        std::printf("   the attract loop closed: the city asked"
                                    " for its next section\n");
                } else {
                    std::printf("   neither car reached the line inside %.0f s\n",
                                limit);
                }
                vm.callHook = prevHook;
            }
        }
    }

    std::printf("\nnatives the demo asked for:\n");
    for (const auto& kv : calls)
        std::printf("   %-58s x%d\n", kv.first.c_str(), kv.second);

    if (!vm.nilRecv.empty()) {
        std::printf("\ninstance calls declined on a null receiver"
                    " (the engine would fault):\n");
        std::vector<std::pair<int, std::string>> nr;
        for (const auto& kv : vm.nilRecv) nr.push_back({kv.second, kv.first});
        std::sort(nr.rbegin(), nr.rend());
        for (size_t i = 0; i < nr.size() && i < 12; i++)
            std::printf("   %-58s x%d\n", nr[i].second.c_str(), nr[i].first);
        if (nr.size() > 12)
            std::printf("   ... and %zu more\n", nr.size() - 12);
    }
    if (vm.misses().size() > missBefore) {
        std::printf("\nnatives it wanted and the host does not have:\n");
        for (const auto& kv : vm.misses())
            std::printf("   %-58s x%d\n", kv.first.c_str(), kv.second);
    }

    const bool ok = !trafficSim().cars.empty()
                 && (!attract || (attractRaced && attractFinished
                                  && attractLooped));
    if (!attract)
        std::printf("\n%s\n", ok
            ? "PASS - the game's own demo entry point runs and populates the city"
            : "FAIL - Valocity.enter ran but put no traffic on the roads");
    else
        std::printf("\n%s\n", ok
            ? "PASS - attract mode picks a crossing, routes to it, grids two"
              " bots in real cars, races them to the line, and goes round for"
              " the next one"
            : "FAIL - attract mode did not run a race and come round again");
    return ok ? 0 : 1;
}

static int sceneDemo(VM& vm, const char* dataRoot) {
    int fails = 0;
    auto ok = [&](const char* what, bool good) {
        std::printf("  %-50s %s\n", what, good ? "ok" : "FAIL");
        if (!good) fails++;
    };
    Class* rr = vm.find("java.util.resource.ResourceRef");
    Class* gr = vm.find("java.util.resource.GameRef");
    Class* v3 = vm.find("java.lang.Vector3");
    Class* yp = vm.find("java.lang.Ypr");
    if (!rr || !gr || !v3 || !yp) { std::printf("missing classes\n"); return 1; }
    auto mk = [&](Class* c) { Obj* o = vm.alloc(c); vm.runFieldInit(c, o); return o; };
    auto vec = [&](float x, float y, float z) {
        Obj* o = mk(v3);
        auto set=[&](const char* n, float f){ auto i=v3->fieldSlot.find(n);
            if(i!=v3->fieldSlot.end()) o->fields[i->second]=Value::ofFlt(f); };
        set("x",x); set("y",y); set("z",z); return Value::ofObj(o); };
    auto ypr = [&](float y, float p, float r) {
        Obj* o = mk(yp);
        auto set=[&](const char* n, float f){ auto i=yp->fieldSlot.find(n);
            if(i!=yp->fieldSlot.end()) o->fields[i->second]=Value::ofFlt(f); };
        set("y",y); set("p",p); set("r",r); return Value::ofObj(o); };

    std::printf("world tree root is a singleton\n");
    {
        std::vector<Value> n1, n2;
        Value a = vm.callNative("java.util.resource.ResourceRef.getWTRoot()"
                                "Ljava.util.resource.ResourceRef;", Value::nil(), n1);
        Value b = vm.callNative("java.util.resource.ResourceRef.getWTRoot()"
                                "Ljava.util.resource.ResourceRef;", Value::nil(), n2);
        ok("two calls return the same object", a.t==VT::Obj && a.o && a.o==b.o);
    }

    std::printf("\nparenting\n");
    Value root = Value::ofObj(mk(gr));
    Value kid1 = Value::ofObj(mk(gr));
    Value kid2 = Value::ofObj(mk(gr));
    {
        std::vector<Value> a{ root };
        vm.callNative("java.util.resource.GameRef.setParent"
                      "(Ljava.util.resource.ResourceRef;)V", kid1, a);
        std::vector<Value> b{ root };
        vm.callNative("java.util.resource.GameRef.setParent"
                      "(Ljava.util.resource.ResourceRef;)V", kid2, b);
        ok("root has 2 children", sceneChildCount(root) == 2);
        std::vector<Value> n;
        Value p = vm.callNative("java.util.resource.ResourceRef.getParent()"
                                "Ljava.util.resource.ResourceRef;", kid1, n);
        ok("child's getParent is the root", p.t==VT::Obj && p.o==root.o);
        // reparent kid2 under kid1: it must leave root's child list
        std::vector<Value> c{ kid1 };
        vm.callNative("java.util.resource.GameRef.setParent"
                      "(Ljava.util.resource.ResourceRef;)V", kid2, c);
        ok("after reparent root has 1 child", sceneChildCount(root) == 1);
        ok("and kid1 has 1", sceneChildCount(kid1) == 1);
    }

    std::printf("\ntransform round-trip\n");
    {
        std::vector<Value> a{ vec(1.5f, -2.25f, 3.0f), ypr(0.5f, 0.25f, -0.125f) };
        vm.callNative("java.util.resource.GameRef.setMatrix"
                      "(Ljava.lang.Vector3;Ljava.lang.Ypr;)V", kid1, a);
        // RenderRef.getPos reads the same payload, so the position set through
        // GameRef must come back out through it
        std::vector<Value> n;
        Value p = vm.callNative("java.util.resource.RenderRef.getPos()"
                                "Ljava.lang.Vector3;", kid1, n);
        float x=0,y=0,z=0;
        if (p.t==VT::Obj && p.o) {
            auto g=[&](const char* nm){ auto i=p.o->cls->fieldSlot.find(nm);
                return i==p.o->cls->fieldSlot.end()?0.f:p.o->fields[i->second].asF(); };
            x=g("x"); y=g("y"); z=g("z");
        }
        ok("position survives the round trip",
           std::fabs(x-1.5f)<1e-6f && std::fabs(y+2.25f)<1e-6f && std::fabs(z-3.f)<1e-6f);
    }

    std::printf("\nflags and emptiness\n");
    {
        std::vector<Value> n0;
        const int wasEmpty = vm.callNative("java.util.resource.GameRef.isEmpty()I",
                                           Value::ofObj(mk(gr)), n0).asI();
        ok("a fresh handle reports empty", wasEmpty == 1);
        std::vector<Value> a{ Value::ofInt(0x0F) };
        vm.callNative("java.util.resource.GameRef.setFlags(I)V", kid1, a);
        std::vector<Value> b{ Value::ofInt(0x03) };
        vm.callNative("java.util.resource.GameRef.clearFlags(I)V", kid1, b);
        std::vector<Value> n;
        const int f = vm.callNative("java.util.resource.GameRef.getFlags()I", kid1, n).asI();
        ok("setFlags(0x0F) then clearFlags(0x03) leaves 0x0C", f == 0x0C);
    }

    std::printf("\ndebug line geometry\n");
    {
        std::vector<Value> a{ Value::nil(), Value::nil() };
        vm.callNative("java.util.resource.RenderRef.lineCreate"
                      "(Ljava.util.resource.ResourceRef;Ljava.util.resource.ResourceRef;)I", kid2, a);
        for (int i = 0; i < 3; i++) {
            std::vector<Value> b{ vec(0,0,(float)i), vec(1,0,(float)i),
                                  Value::ofInt(0xFF0000), Value::ofFlt(1.f) };
            vm.callNative("java.util.resource.RenderRef.lineAdd"
                          "(Ljava.lang.Vector3;Ljava.lang.Vector3;IF)V", kid2, b);
        }
        ok("3 lines recorded", sceneLineCount(kid2) == 3);
    }

    std::printf("\nskeletons and animation\n");
    {
        std::vector<Value> a{ Value::ofStr(vm.intern("bone00")) };
        const int b = vm.callNative("java.util.resource.RenderRef.getBoneId"
                                    "(Ljava.lang.String;)I", kid1, a).asI();
        ok("getBoneId on a node with no skeleton -> -1", b == -1);
        // humans.rpk: kim_w (0x2b) is the render object that names
        // kim_walk.skl; kim_walk (0x21) the animation, its .matrixdata.
        setScriptRoot(dataRoot ? dataRoot : ".");
        ResourceDB& db = resourceDB();
        if (!db.pack("humans.rpk") && dataRoot)
            db.loadPack(std::string(dataRoot) + "/humans.rpk", nullptr);
        const RpkPack* hp = db.pack("humans.rpk");
        if (!hp) ok("humans.rpk loads", false);
        else {
            Obj* ro = mk(gr);
            NodeState* ns = ro->ensure<NodeState>();
            ns->ownerPack = hp; ns->ridId = 0x2b;
            Obj* ao = mk(gr);
            NodeState* as2 = ao->ensure<NodeState>();
            as2->ownerPack = hp; as2->ridId = 0x21;
            auto bone = [&](const char* n) {
                std::vector<Value> q{ Value::ofStr(vm.intern(n)) };
                return vm.callNative("java.util.resource.RenderRef.getBoneId"
                                     "(Ljava.lang.String;)I", Value::ofObj(ro), q).asI(); };
            std::printf("  %-50s %d %d %d\n", "Bip01 Head / Bip01 / Bip01 Tail", bone("Bip01 Head"),
                        bone("Bip01"), bone("Bip01 Tail"));
            ok("getBoneId finds bones by name", bone("Bip01 Head") == 2 && bone("bip01") == 24
                                                && bone("Bip01 Tail") == -1);
            Class* an = vm.find("java.util.resource.Animation");
            if (!an) ok("Animation class", false);
            else {
                Value anim = Value::ofObj(mk(an));
                std::vector<Value> c{ Value::ofObj(ro), Value::ofObj(ao) };
                vm.callNative("java.util.resource.Animation.<init>"
                              "(Ljava.util.resource.RenderRef;Ljava.util.resource.ResourceRef;)", anim, c);
                auto call = [&](const char* m, float f) {
                    std::vector<Value> q{ Value::ofFlt(f) };
                    vm.callNative(std::string("java.util.resource.Animation.") + m, anim, q); };
                auto pos = [&]() { std::vector<Value> q;
                    return vm.callNative("java.util.resource.Animation.getPos()F", anim, q).asF(); };
                std::vector<Value> none;
                vm.callNative("java.util.resource.Animation.loopPlay()V", anim, none);
                call("seek(F)V", 1.5f);              // past the 1.2 s loop: wraps
                const float p1 = pos();
                std::vector<Xf> skin;
                const bool posed = animationPose(vm, anim.o, skin);
                std::printf("  %-50s %.2f, %zu bones posed\n", "seek 1.5 into the 1.2 s walk loop", p1, skin.size());
                ok("a looping animation wraps and poses its rig", std::fabs(p1 - 0.3f) < 1e-3f
                                                                  && posed && skin.size() == 25);
                vm.callNative("java.util.resource.Animation.play()V", anim, none);
                call("seek(F)V", 5.f);
                ok("a single play clamps at its end", std::fabs(pos() - 1.2f) < 1e-3f);
            }
        }
    }
    std::printf("\nengine state natives\n");
    {
        std::vector<Value> a{ Value::ofStr(vm.intern("humans.rpk")) };
        const int id = vm.callNative("java.lang.System.openLib(Ljava.lang.String;)I", Value::nil(), a).asI();
        const auto& packs = resourceDB().packs();
        const bool back = id >= 0x3000 && (size_t)(id - 0x3000) < packs.size()
                          && &packs[(size_t)(id - 0x3000)] == resourceDB().pack("humans.rpk");
        std::printf("  %-50s 0x%x\n", "openLib(\"humans.rpk\")", id);
        ok("openLib answers the pack's id", back);
        std::vector<Value> b{ Value::ofStr(vm.intern("no_such_pack.rpk")) };
        ok("openLib of a missing pack -> 0",
           vm.callNative("java.lang.System.openLib(Ljava.lang.String;)I", Value::nil(), b).asI() == 0);
        std::vector<Value> t{ Value::ofFlt(86400.f * 2 + 21.5f * 3600.f) };
        vm.callNative("java.lang.System.syncGameTime(F)V", Value::nil(), t);
        std::printf("  %-50s %d s, night materials %d, vehicle lights %d\n", "syncGameTime(day 3, 21:30)",
                    gHostClock.secs, gHostClock.nightMaterials, gHostClock.vehicleLights);
        ok("syncGameTime keeps the time of day and the exe's flags",
           gHostClock.secs == 77400 && gHostClock.nightMaterials && gHostClock.vehicleLights);
        std::vector<Value> t2{ Value::ofFlt(6.5f * 3600.f) };
        vm.callNative("java.lang.System.syncGameTime(F)V", Value::nil(), t2);
        ok("06:30: dawn materials lit, vehicle lights off", gHostClock.nightMaterials && !gHostClock.vehicleLights);
        std::vector<Value> m{ Value::ofFlt(1600.f) };
        vm.callNative("java.lang.System.setMeasure(F)V", Value::nil(), m);
        ok("setMeasure(1600) sets the speed unit to miles", gHostMeasure == 1600.f);
        std::vector<Value> m2{ Value::ofFlt(1000.f) };
        vm.callNative("java.lang.System.setMeasure(F)V", Value::nil(), m2);
    }
    std::printf("\n%s\n", fails == 0 ? "PASS" : "FAIL");
    return fails == 0 ? 0 : 1;
}


// ---------------------------------------------------------------- --dyno
// Read a real shipped engine's DynoData. Used to establish what the engine
// model is actually fed before implementing anything that consumes it.
static int dynoDemo(VM& vm, const char* want) {
    Class* target = nullptr;
    for (const std::string& cn : vm.classNames()) {
        if (cn.find(want) == std::string::npos) continue;
        Class* c = vm.find(cn);
        if (!c) continue;
        if (c->fieldSlot.count("dynodata")) { target = c; break; }
    }
    if (!target) { std::printf("no class matching '%s' carries dynodata\n", want); return 1; }
    std::printf("engine class: %s\n", target->name.c_str());
    vm.runStaticInit(target);
    Obj* o = vm.alloc(target);
    vm.runFieldInit(target, o);
    // Chassis does `engine.updatevariables(); DynoData dyno = engine.dynodata;`
    // so the field is built by that call, not by the field initialisers.
    if (Method* uv = vm.resolveByName(target, "updatevariables", 0)) {
        long long n0 = vm.nodesExecuted;
        std::vector<Value> none;
        vm.invoke(uv, Value::ofObj(o), none);
        std::printf("updatevariables() ran %lld nodes\n", vm.nodesExecuted - n0);
    } else {
        std::printf("no updatevariables() on this class\n");
    }
    auto it = target->fieldSlot.find("dynodata");
    Value dv = o->fields[it->second];
    if (dv.t != VT::Obj || !dv.o) {
        std::printf("dynodata is %s after field init - the engine's own "
                    "initialisers did not build it here\n",
                    dv.t == VT::Nil ? "null" : "not an object");
        return 1;
    }
    std::printf("dynodata class: %s\n\n", dv.o->cls->name.c_str());
    std::vector<std::pair<std::string,float>> rows;
    for (const auto& kv : dv.o->cls->fieldSlot)
        if ((size_t)kv.second < dv.o->fields.size())
            rows.push_back({kv.first, dv.o->fields[kv.second].asF()});
    std::sort(rows.begin(), rows.end());
    int nz = 0;
    for (auto& r : rows) {
        if (r.second != 0.f) nz++;
        std::printf("  %-26s %12g\n", r.first.c_str(), r.second);
    }
    std::printf("\n%zu fields, %d non-zero\n", rows.size(), nz);
    return 0;
}


// Recursive .scx sweep. Case-insensitive on the extension: the install
// ships both "Driver.SCX" and "Pneumatic_SA.scx", and a case-sensitive
// filesystem would silently skip most of them.
static void scxWalk(const std::string& dir, std::vector<std::string>& out) {
    DIR* dp = opendir(dir.c_str());
    if (!dp) return;
    while (struct dirent* de = readdir(dp)) {
        const std::string nm = de->d_name;
        if (nm == "." || nm == "..") continue;
        const std::string full = dir + "/" + nm;
        struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { scxWalk(full, out); continue; }
        if (nm.size() < 5) continue;
        std::string ext = nm.substr(nm.size() - 4);
        for (char& ch : ext) ch = (char)std::tolower((unsigned char)ch);
        if (ext == ".scx") out.push_back(full);
    }
    closedir(dp);
}

// ----------------------------------------------------------------- --scx
// Every SCX mesh in the install, parsed. A sweep is the only honest test of
// a format decode: one file proves the happy path, 3224 prove the branches.
static int scxDemo(VM&, const char* root) {
    std::vector<std::string> files;
    scxWalk(root ? root : ".", files);
    std::sort(files.begin(), files.end());
    std::printf("scx files    : %zu\n", files.size());

    size_t okN = 0, failN = 0, meshes = 0, verts = 0, tris = 0, phys = 0, empty = 0;
    size_t matMismatch = 0, skinned = 0, boneIds = 0;
    std::map<uint32_t,size_t> byVersion;
    std::map<uint32_t,size_t> byFlags;
    std::map<size_t,size_t>   byStride;
    std::vector<std::string>  failures;
    const ScxFile* biggest = nullptr;
    ScxFile keep;

    for (const std::string& f : files) {
        ScxFile sf;
        std::string err;
        if (!loadScx(f, sf, &err)) {
            failN++;
            if (failures.size() < 10) failures.push_back(err);
            continue;
        }
        okN++;
        byVersion[sf.version]++;
        matMismatch += sf.matWalkMismatch;
        meshes += sf.meshes.size();
        if (sf.meshes.empty()) empty++;
        for (const ScxMesh& m : sf.meshes) {
            verts += m.verts.size();
            tris  += m.triangles();
            if (m.physics) phys++;
            if (!m.bonePalette.empty()) { skinned++; boneIds += m.bonePalette.size(); }
            if (sf.version != 3) {
                byFlags[m.vertexFlags]++;
                byStride[scxVertexStride(m.vertexFlags)]++;
            }
        }
        if (!biggest || sf.totalTris() > keep.totalTris()) { keep = sf; biggest = &keep; }
    }

    std::printf("parsed       : %zu\nfailed       : %zu\n", okN, failN);
    for (const std::string& e : failures) std::printf("   %s\n", e.c_str());
    std::printf("by version   :");
    for (const auto& kv : byVersion) std::printf(" v%u=%zu", kv.first, kv.second);
    std::printf("\nmeshes       : %zu  (%zu physics, %zu files with none)\n", meshes, phys, empty);
    std::printf("vertices     : %zu\ntriangles    : %zu\n", verts, tris);

    // Two checks that a wrong stride cannot survive. Read vertices at the
    // wrong pitch and the "normals" become arbitrary floats, so their length
    // stops being 1; read an index block at the wrong offset and the indices
    // stop pointing inside their own vertex array. Both are swept over every
    // mesh, not sampled.
    size_t nrmChecked = 0, nrmBad = 0, nrmZero = 0, idxChecked = 0, idxBad = 0, uvChecked = 0, uvWild = 0;
    for (const std::string& f : files) {
        ScxFile sf;
        std::string e;
        if (!loadScx(f, sf, &e)) continue;
        for (const ScxMesh& m : sf.meshes) {
            const bool hasNrm = sf.version == 3 || (m.vertexFlags & SCX_NORMAL);
            const bool hasUv  = sf.version == 3 || (m.vertexFlags & SCX_UV1);
            for (const ScxVertex& v : m.verts) {
                if (hasNrm) {
                    const float len = std::sqrt(v.nrm[0]*v.nrm[0] + v.nrm[1]*v.nrm[1] + v.nrm[2]*v.nrm[2]);
                    nrmChecked++;
                    // A literal zero normal is degenerate source art, not a
                    // misread record: count those apart from normals that are
                    // some other length, which is what a wrong stride gives.
                    if (len == 0.0f) nrmZero++;
                    else if (std::fabs(len - 1.0f) > 0.02f) nrmBad++;
                }
                if (hasUv) {
                    uvChecked++;
                    if (std::fabs(v.uv[0][0]) > 64.0f || std::fabs(v.uv[0][1]) > 64.0f) uvWild++;
                }
            }
            for (uint32_t i : m.indices) {
                idxChecked++;
                if (i >= m.verts.size()) idxBad++;
            }
        }
    }
    std::printf("skin groups  : %zu, %zu palette entries\n", skinned, boneIds);
    std::printf("material walk: %zu blocks not consumed exactly\n", matMismatch);
    std::printf("normals      : %zu checked, %zu exactly zero (degenerate art), "
                "%zu some other length (%.4f%%)\n",
                nrmChecked, nrmZero, nrmBad,
                nrmChecked ? 100.0 * (double)nrmBad / (double)nrmChecked : 0.0);
    std::printf("indices      : %zu checked, %zu out of range (%.4f%%)\n",
                idxChecked, idxBad, idxChecked ? 100.0 * (double)idxBad / (double)idxChecked : 0.0);
    std::printf("uv1          : %zu checked, %zu beyond +/-64 (%.4f%%)\n",
                uvChecked, uvWild, uvChecked ? 100.0 * (double)uvWild / (double)uvChecked : 0.0);

    return failN == 0 ? 0 : 1;
}

static size_t secVerts(const MapSection& s) {
    size_t n = 0;
    for (const MapPoly& p : s.polys) n += p.verts();
    forEachNode(s.nodes, [&](const MapNode& x) {
        for (const MapPoly& p : x.polys) n += p.verts();
    });
    return n;
}
static size_t secTris(const MapSection& s) {
    size_t n = 0;
    for (const MapPoly& p : s.polys) n += p.tris();
    forEachNode(s.nodes, [&](const MapNode& x) {
        for (const MapPoly& p : x.polys) n += p.tris();
    });
    return n;
}
static size_t secPolyBlocks(const MapSection& s) {
    size_t n = s.polys.size();
    forEachNode(s.nodes, [&](const MapNode& x) { n += x.polys.size(); });
    return n;
}

static std::string mapBasename(const std::string& p) {
    const size_t at = p.find_last_of("/\\");
    return at == std::string::npos ? p : p.substr(at + 1);
}

// ----------------------------------------------------------------- --map
// Map sections. The check that matters is at the bottom: the pack stores its
// own precomputed scene bounding box, so the geometry this reader assembles
// can be compared against a number the engine wrote, not against itself.
static int mapDemo(VM&, const char* root) {
    ResourceDB& db = resourceDB();
    db.loadAll(root ? root : ".");

    size_t withSections = 0, sections = 0, polys = 0, physBlocks = 0;
    size_t verts = 0, tris = 0, physFaces = 0, nodes = 0, instances = 0, unparsed = 0;
    size_t exactBoxes = 0, boxedSections = 0;
    size_t treeNodes = 0, treeClean = 0, boxNest = 0, boxNestChecked = 0;
    size_t superOk = 0, superChecked = 0;
    size_t ownChecked = 0, ownExact = 0, ownClose = 0, nodesWithGeom = 0;
    size_t nodeVerts = 0, nodeTris = 0, nodePhys = 0, dupPoly = 0, dupPhys = 0;
    size_t matSections = 0, matMissing = 0, matCount = 0;
    size_t matReflect = 0, matSpec = 0;
    float  reflectSum = 0.f;
    std::vector<std::string> reflectLines;
    size_t texRefs = 0, texFound = 0, matIdxChecked = 0, matIdxOk = 0;
    std::set<std::pair<std::string,uint32_t>> seenPoly, seenPhys;
    std::map<int,std::pair<size_t,size_t>> nestByDepth;
    int    maxDepth = 0;
    float  worstOver = 0;
    std::map<std::string,size_t> otherTags;
    std::vector<std::string> lines;

    for (const RpkPack& pk : db.packs()) {
        MapFile mf;
        if (!readMap(pk, mf, &db, root ? root : ".")) continue;
        withSections++;
        sections += mf.sections.size();
        verts += mf.totalVerts();
        tris  += mf.totalTris();
        physFaces += mf.totalPhysFaces();
        instances += mf.instances.size();
        for (const MapSection& s : mf.sections) {
            polys += s.polys.size();
            forEachNode(s.nodes, [&](const MapNode& x) {
                polys += x.polys.size();
                physBlocks += x.phys.size();
                for (const std::string& t : x.otherTags) {
                    if (t.size() > 4) unparsed++;
                    else otherTags[t]++;
                }
            });
            if (s.hasBox) boxedSections++;
            treeNodes += s.treeNodes;
            for (size_t k = 0; k < s.materials.reflection.size(); k++) {
                if (s.materials.reflection[k] >= 0) {
                    matReflect++;
                    const float amt = (k < s.materials.reflectAmount.size())
                                    ? s.materials.reflectAmount[k] : 0.f;
                    reflectSum += amt;
                    char buf[400];
                    const size_t ri = (size_t)s.materials.reflection[k];
                    std::snprintf(buf, sizeof buf,
                        "%-26s strength %.3f  spec %.3f  map -> %s",
                        s.materials.names[k].c_str(), amt,
                        k < s.materials.specAmount.size() ? s.materials.specAmount[k] : 0.f,
                        ri < s.materials.texturePaths.size()
                            ? s.materials.texturePaths[ri].c_str() : "?");
                    reflectLines.push_back(buf);
                }
                if (k < s.materials.specAmount.size() && s.materials.specAmount[k] > 0.f)
                    matSpec++;
            }
            if (s.materials.ok()) {
                matSections++;
                matCount += s.materials.names.size();
                for (size_t k = 0; k < s.materials.textureResolved.size(); k++) {
                    texRefs++;
                    if (!s.materials.textureResolved[k].empty()) texFound++;
                }
                // Every POLY material index must name a material that exists.
                size_t worst = 0;
                forEachNode(s.nodes, [&](const MapNode& x) {
                    for (const MapPoly& p : x.polys)
                        for (const MapMesh& m : p.meshes) {
                            matIdxChecked++;
                            if (m.material >= 0 && (size_t)m.material < s.materials.names.size())
                                matIdxOk++;
                            else worst = std::max(worst, (size_t)(m.material + 1));
                        }
                });
                (void)worst;
            } else if (s.polys.size() || s.treeNodes) {
                matMissing++;
            }
            if (s.treeOk) treeClean++;
            // Each node's box should contain every child's box. That is an
            // internal consistency check the file has to satisfy for the tree
            // to be a spatial hierarchy at all, and it does not depend on any
            // other part of the decode being right.
            // Does a node's box equal the bounds of the geometry attributed
            // to that node alone? If so the box is per-node, not a bounding
            // volume over the subtree, and the nesting test above is simply
            // asking the wrong question of it.
            std::function<void(const MapNode&)> ownBox = [&](const MapNode& n) {
                if (n.hasBox && !n.polys.empty()) {
                    float lo[3], hi[3];
                    for (int k = 0; k < 3; k++) {
                        lo[k] =  1e30f; hi[k] = -1e30f;
                    }
                    bool any = false;
                    for (const MapPoly& p : n.polys)
                        for (const MapMesh& m : p.meshes)
                            for (uint32_t v = 0; v < m.vertexCount; v++) {
                                const size_t at2 = (size_t)m.fileOffset + (size_t)v * 56;
                                if (at2 + 12 > pk.raw.size()) break;
                                float pos[3];
                                std::memcpy(pos, &pk.raw[at2], 12);
                                any = true;
                                for (int k = 0; k < 3; k++) {
                                    if (pos[k] < lo[k]) lo[k] = pos[k];
                                    if (pos[k] > hi[k]) hi[k] = pos[k];
                                }
                            }
                    if (any) {
                        ownChecked++;
                        float worst = 0;
                        for (int k = 0; k < 3; k++) {
                            worst = std::max(worst, std::fabs((lo[k]+hi[k])*0.5f - n.boxCentre[k]));
                            worst = std::max(worst, std::fabs((hi[k]-lo[k])*0.5f - n.boxHalf[k]));
                        }
                        if (worst < 0.01f) ownExact++;
                        else if (worst < 1.0f) ownClose++;
                    }
                }
                if (!n.polys.empty()) nodesWithGeom++;
                for (const MapPoly& p : n.polys) {
                    nodeVerts += p.verts(); nodeTris += p.tris();
                    // Keyed by pack as well as offset: two packs can
                    // legitimately hold a block at the same file offset.
                    if (!seenPoly.insert({pk.path, p.offset}).second) dupPoly++;
                }
                for (const MapPhys& p : n.phys) {
                    nodePhys += p.faces;
                    if (!seenPhys.insert({pk.path, p.offset}).second) dupPhys++;
                }
                for (const MapNode& c : n.children) ownBox(c);
            };
            for (const MapNode& n : s.nodes) ownBox(n);

            std::function<void(const MapNode&)> nest = [&](const MapNode& n) {
                maxDepth = std::max(maxDepth, n.depth);
                for (const MapNode& c : n.children) {
                    superChecked++;
                    if (c.super == n.id) superOk++;
                    if (n.hasBox && c.hasBox) {
                        boxNestChecked++;
                        bool in = true;
                        for (int k = 0; k < 3; k++) {
                            const float slack = std::fabs(c.boxCentre[k] - c.boxHalf[k]
                                                 - (n.boxCentre[k] - n.boxHalf[k]));
                            const float slack2 = std::fabs(c.boxCentre[k] + c.boxHalf[k]
                                                 - (n.boxCentre[k] + n.boxHalf[k]));
                            if (c.boxCentre[k] - c.boxHalf[k] < n.boxCentre[k] - n.boxHalf[k] - 0.01f) {
                                in = false; worstOver = std::max(worstOver, slack);
                            }
                            if (c.boxCentre[k] + c.boxHalf[k] > n.boxCentre[k] + n.boxHalf[k] + 0.01f) {
                                in = false; worstOver = std::max(worstOver, slack2);
                            }
                        }
                        if (in) { boxNest++; nestByDepth[n.depth].second++; }
                        nestByDepth[n.depth].first++;
                    }
                    nest(c);
                }
            };
            for (const MapNode& n : s.nodes) nest(n);
            physBlocks += s.phys.size();
            nodes += s.nodeRecords;
            for (const std::string& t : s.unknownTags) {
                if (t.size() > 4) unparsed++;
                else otherTags[t]++;
            }
        }

        // Compare against the box each section itself carries. A section's
        // POLY vertices are only part of what the box covers -- a map built
        // out of placed objects has most of its extent in those -- so the
        // comparison is reported with the placement count beside it rather
        // than as a pass/fail.
        for (const MapSection& sec : mf.sections) {
            char buf[320];
            float lo[3], hi[3];
            const bool got = sectionBounds(pk, sec, lo, hi);
            if (got && sec.hasBox) {
                float worst = 0;
                for (int k = 0; k < 3; k++) {
                    const float c = (lo[k] + hi[k]) * 0.5f;
                    const float h = (hi[k] - lo[k]) * 0.5f;
                    worst = std::max(worst, std::fabs(c - sec.boxCentre[k]));
                    worst = std::max(worst, std::fabs(h - sec.boxHalf[k]));
                }
                if (worst < 0.01f) exactBoxes++;
                std::snprintf(buf, sizeof buf,
                    "%-22s %-14s %4zu poly %8zu v %7zu t %6zu obj  box delta %9.3f m",
                    mapBasename(pk.path).c_str(), sec.name.c_str(), secPolyBlocks(sec),
                    secVerts(sec), secTris(sec), mf.instances.size(), (double)worst);
            } else {
                std::snprintf(buf, sizeof buf,
                    "%-22s %-14s %4zu poly %8zu v %7zu t %6zu obj  (no %s)",
                    mapBasename(pk.path).c_str(), sec.name.c_str(), secPolyBlocks(sec),
                    secVerts(sec), secTris(sec), mf.instances.size(),
                    got ? "stored box" : "geometry");
            }
            lines.push_back(buf);
        }

    }

    std::printf("packs with map sections : %zu\n", withSections);
    std::printf("sections                : %zu\n", sections);
    std::printf("POLY blocks             : %zu  (%zu unparsed)\n", polys, unparsed);
    std::printf("PHYS blocks             : %zu, %zu faces\n", physBlocks, physFaces);
    std::printf("object placements       : %zu\n", instances);
    std::printf("sections whose geometry reproduces their stored box exactly: %zu of %zu\n",
                exactBoxes, boxedSections);
    std::printf("spatial tree nodes      : %zu  (%zu sections with a clean tree of %zu)\n",
                treeNodes, treeClean, sections);
    std::printf("tree depth reached      : %d\n", maxDepth);
    std::printf("children whose super is their parent's id: %zu of %zu\n",
                superOk, superChecked);
    std::printf("node boxes containing their children's: %zu of %zu "
                "(worst overhang %.4f m)\n", boxNest, boxNestChecked, (double)worstOver);
    std::printf("node boxes equal to that node's OWN geometry bounds: %zu exact, "
                "%zu within 1 m, of %zu\n", ownExact, ownClose, ownChecked);
    std::printf("nodes carrying geometry : %zu, holding %zu v / %zu t\n",
                nodesWithGeom, nodeVerts, nodeTris);
    std::printf("   by parent depth:");
    for (const auto& kv : nestByDepth)
        std::printf(" d%d=%zu/%zu", kv.first, kv.second.second, kv.second.first);
    std::printf("\n");
    std::printf("terrain vertices        : %zu\nterrain triangles       : %zu\n", verts, tris);
    // The RPAK sweep reports 598 absent .scx sourcefile rows. Split them by
    // whether the pack is a map: a map's render geometry is baked into its
    // POLY blocks (the nodes are BSP labels like "0A", not resource names),
    // so for those the row names the authoring source rather than shipped
    // content. Outside the maps, absent means absent.
    {
        size_t mapAbsent = 0, otherAbsent = 0;
        for (const RpkPack& pk : db.packs()) {
            MapFile probe;
            const bool isMap = readMap(pk, probe, nullptr, "");
            for (const RpkEntry& e : pk.entries) {
                const std::string sf = e.sourceFile();
                if (sf.size() < 4) continue;
                std::string ext = sf.substr(sf.size() - 4);
                for (char& c : ext) c = (char)std::tolower((unsigned char)c);
                if (ext != ".scx") continue;
                if (!resolveCaseInsensitive(root ? root : ".", sf).empty()) continue;
                if (isMap) mapAbsent++; else otherAbsent++;
            }
        }
        std::printf("absent .scx rows        : %zu in map packs (geometry is baked "
                    "into POLY), %zu elsewhere\n", mapAbsent, otherAbsent);
    }
    std::printf("sections with a resolved material chain: %zu (%zu without), "
                "%zu materials\n", matSections, matMissing, matCount);
    std::printf("   declaring a reflection map: %zu (mean strength %.3f), "
                "a specular: %zu\n", matReflect,
                matReflect ? reflectSum / (float)matReflect : 0.f, matSpec);
    for (const std::string& line : reflectLines) std::printf("      %s\n", line.c_str());
    std::printf("texture references      : %zu, %zu found on disk\n", texRefs, texFound);
    std::printf("POLY material indices in range: %zu of %zu\n", matIdxOk, matIdxChecked);
    std::printf("per-node totals         : %zu POLY blocks, %zu PHYS faces, "
                "%zu blocks counted twice\n",
                seenPoly.size(), nodePhys, dupPoly + dupPhys);
    std::printf("   the section-level walk and the per-node walk %s\n",
                (nodeVerts == verts && nodeTris == tris)
                    ? "agree exactly" : "DISAGREE -- one of them is wrong");
    std::printf("other block tags        :");
    for (const auto& kv : otherTags) std::printf(" %s=%zu", kv.first.c_str(), kv.second);
    std::printf("\n\nper pack:\n");
    for (const std::string& l : lines) std::printf("   %s\n", l.c_str());
    return 0;
}

// -------------------------------------------------------------- --mapobj
// Writes one map's terrain to a Wavefront OBJ, so the decode can be looked
// at rather than only counted. Axes are converted to the (x, -z, y) frame
// Blender and invo use; positions stay in metres.
static int mapObjDemo(VM&, const char* root, const char* want, const char* outPath,
                      bool withObjects) {
    ResourceDB& db = resourceDB();
    db.loadAll(root ? root : ".");
    const RpkPack* pk = db.pack(want);
    if (!pk) { std::printf("no such pack: %s\n", want); return 1; }
    MapFile mf;
    if (!readMap(*pk, mf, &db, root ? root : ".")) { std::printf("%s holds no map section\n", want); return 1; }

    FILE* f = std::fopen(outPath, "w");
    if (!f) { std::printf("cannot write %s\n", outPath); return 1; }

    // An .mtl beside the .obj, with texture paths relative to the install
    // root -- drop both next to the game folder and Blender finds the images.
    std::string mtlPath = outPath;
    const size_t dot = mtlPath.find_last_of('.');
    if (dot != std::string::npos) mtlPath = mtlPath.substr(0, dot);
    mtlPath += ".mtl";
    std::string mtlName = mtlPath;
    const size_t slash = mtlName.find_last_of('/');
    if (slash != std::string::npos) mtlName = mtlName.substr(slash + 1);

    size_t mtlWritten = 0, mtlTextured = 0;
    if (FILE* mf2 = std::fopen(mtlPath.c_str(), "w")) {
        std::fprintf(mf2, "# %s -- materials from the section's .scy, textures\n"
                          "# from the render resource's ordered texture list.\n", want);
        for (size_t si = 0; si < mf.sections.size(); si++) {
            const MapMaterials& mm = mf.sections[si].materials;
            for (size_t k = 0; k < mm.names.size(); k++) {
                std::fprintf(mf2, "newmtl s%zu_m%zu_%s\n", si, k,
                             mm.names[k].empty() ? "mat" : mm.names[k].c_str());
                std::fprintf(mf2, "Kd 1 1 1\nd 1\nillum 1\n");
                mtlWritten++;
                const int di = mm.diffuse[k];
                if (di >= 0 && (size_t)di < mm.texturePaths.size()
                    && !mm.texturePaths[(size_t)di].empty()) {
                    std::string tp = mm.texturePaths[(size_t)di];
                    for (char& c : tp) if (c == '\\') c = '/';
                    std::fprintf(mf2, "map_Kd %s\n", tp.c_str());
                    mtlTextured++;
                }
                std::fprintf(mf2, "\n");
            }
        }
        std::fclose(mf2);
    }

    std::fprintf(f, "# %s -- SLRR map terrain, decoded by slrr_vm\n", want);
    std::fprintf(f, "mtllib %s\n", mtlName.c_str());

    size_t vbase = 1, nodes = 0, meshes = 0, tris = 0;
    for (size_t si = 0; si < mf.sections.size(); si++) {
        const MapSection& sec = mf.sections[si];
        std::vector<const MapNode*> withGeom;
        forEachNode(sec.nodes, [&](const MapNode& n) {
            if (!n.polys.empty()) withGeom.push_back(&n);
        });
        for (const MapNode* n : withGeom) {
            nodes++;
            std::fprintf(f, "o %s_node_%08x\n", sec.name.c_str(), n->id);
            for (const MapPoly& p : n->polys)
                for (const MapMesh& m : p.meshes) {
                    meshes++;
                    if (m.material >= 0 && (size_t)m.material < sec.materials.names.size()) {
                        const std::string& nm = sec.materials.names[(size_t)m.material];
                        std::fprintf(f, "usemtl s%zu_m%d_%s\n", si, m.material,
                                     nm.empty() ? "mat" : nm.c_str());
                    }
                    const unsigned char* base = pk->raw.data() + m.fileOffset;
                    for (uint32_t v = 0; v < m.vertexCount; v++) {
                        float pos[3], nrm[3], uv[2];
                        std::memcpy(pos, base + (size_t)v * 56, 12);
                        std::memcpy(nrm, base + (size_t)v * 56 + 12, 12);
                        std::memcpy(uv,  base + (size_t)v * 56 + 32, 8);
                        std::fprintf(f, "v %.5f %.5f %.5f\n", pos[0], -pos[2], pos[1]);
                        std::fprintf(f, "vn %.5f %.5f %.5f\n", nrm[0], -nrm[2], nrm[1]);
                        std::fprintf(f, "vt %.5f %.5f\n", uv[0], 1.0f - uv[1]);
                    }
                    const unsigned char* idx = base + (size_t)m.vertexCount * 56;
                    for (uint32_t t = 0; t < m.triangleCount; t++) {
                        uint32_t a[3];
                        std::memcpy(a, idx + (size_t)t * 12, 12);
                        if (a[0] >= m.vertexCount || a[1] >= m.vertexCount || a[2] >= m.vertexCount)
                            continue;
                        tris++;
                        std::fprintf(f, "f %zu/%zu/%zu %zu/%zu/%zu %zu/%zu/%zu\n",
                            vbase + a[0], vbase + a[0], vbase + a[0],
                            vbase + a[1], vbase + a[1], vbase + a[1],
                            vbase + a[2], vbase + a[2], vbase + a[2]);
                    }
                    vbase += m.vertexCount;
                }
        }
    }
    // Placed objects. Each placement is one object definition's render parts,
    // each part's mesh transformed by the part's own offset and then by the
    // placement -- R = Ry(yaw)*Rx(pitch)*Rz(roll) at both levels.
    size_t placed = 0, placedVerts = 0, placedTris = 0, skipped = 0;
    // name -> texture path, for the object meshes' own materials. An object
    // mesh is a .scx, so its material carries a diffuse map INDEX, and the
    // render resource that named the mesh carries the texture list that
    // index points into.
    std::map<std::string, std::string> objMats;
    if (withObjects) {
        std::map<uint32_t, ObjectDef> defs;
        std::map<std::string, ScxFile> meshes;
    std::map<uint32_t, std::string> variantMesh;
        for (const MapInstance& inst : mf.instances) {
            auto it = defs.find(inst.gametype);
            if (it == defs.end()) {
                ObjectDef d;
                if (readObjectDef(db, *pk, inst.gametype, root ? root : ".", d)) keepTopLod(d);
                it = defs.emplace(inst.gametype, d).first;
            }
            const ObjectDef& def = it->second;
            if (!def.ok()) { skipped++; continue; }

            float wm[9];
            yprMatrix(inst.rot, wm);
            bool any = false;
            for (const ObjRenderPart& part : def.parts) {
                if (part.meshResolved.empty()) continue;
                auto mit = meshes.find(part.meshResolved);
                if (mit == meshes.end()) {
                    ScxFile sf;
                    std::string e2;
                    loadScx(part.meshResolved, sf, &e2);
                    mit = meshes.emplace(part.meshResolved, std::move(sf)).first;
                }
                const ScxFile& sf = mit->second;
                if (sf.meshes.empty()) continue;
                float pm[9];
                yprMatrix(part.rot, pm);
                for (size_t mi = 0; mi < sf.meshes.size(); mi++) {
                    const ScxMesh& sm = sf.meshes[mi];
                    if (sm.physics || sm.verts.empty() || sm.indices.empty()) continue;
                    if (!any) {
                        std::fprintf(f, "o obj_%08x_%zu\n", inst.gametype, placed);
                        any = true;
                    }
                    char mn[128];
                    std::snprintf(mn, sizeof mn, "o%08x_%zu", part.renderId, mi);
                    if (!objMats.count(mn)) {
                        std::string tp;
                        const ScxTexMap& base = sm.material.baseMap();
                        const uint32_t di = base.index;
                        if (base.present && di < part.texturePaths.size())
                            tp = part.texturePaths[di];
                        for (char& c : tp) if (c == '\\') c = '/';
                        objMats[mn] = tp;
                    }
                    std::fprintf(f, "usemtl %s\n", mn);
                    for (const ScxVertex& v : sm.verts) {
                        float a[3], b[3];
                        transformPoint(pm, part.pos, v.pos, a);
                        transformPoint(wm, inst.pos, a, b);
                        std::fprintf(f, "v %.4f %.4f %.4f\n", b[0], -b[2], b[1]);
                        std::fprintf(f, "vt %.5f %.5f\n", v.uv[0][0], 1.0f - v.uv[0][1]);
                        placedVerts++;
                    }
                    for (size_t t = 0; t + 2 < sm.indices.size(); t += 3) {
                        const uint32_t i0 = sm.indices[t], i1 = sm.indices[t+1], i2 = sm.indices[t+2];
                        if (i0 >= sm.verts.size() || i1 >= sm.verts.size() || i2 >= sm.verts.size())
                            continue;
                        std::fprintf(f, "f %zu/%zu %zu/%zu %zu/%zu\n",
                            vbase + i0, vbase + i0, vbase + i1, vbase + i1, vbase + i2, vbase + i2);
                        placedTris++;
                    }
                    vbase += sm.verts.size();
                }
            }
            if (any) placed++;
        }
    }

    std::fclose(f);

    if (!objMats.empty()) {
        if (FILE* mf3 = std::fopen(mtlPath.c_str(), "a")) {
            for (const auto& kv : objMats) {
                std::fprintf(mf3, "newmtl %s\nKd 1 1 1\nd 1\nillum 1\n", kv.first.c_str());
                if (!kv.second.empty()) {
                    std::fprintf(mf3, "map_Kd %s\n", kv.second.c_str());
                    mtlTextured++;
                }
                std::fprintf(mf3, "\n");
                mtlWritten++;
            }
            std::fclose(mf3);
        }
    }

    std::printf("%s -> %s\n", want, outPath);
    std::printf("   %zu nodes, %zu meshes, %zu vertices, %zu triangles written\n",
                nodes, meshes, vbase - 1, tris);
    std::printf("   %s: %zu materials, %zu with a diffuse texture\n",
                mtlPath.c_str(), mtlWritten, mtlTextured);
    if (withObjects)
        std::printf("   %zu placed objects, %zu vertices, %zu triangles "
                    "(%zu placements had no definition)\n",
                    placed, placedVerts, placedTris, skipped);
    return 0;
}

// -------------------------------------------------------------- --objlib
// Every placement in every map, resolved to the object it names and the
// meshes that object is built from.
static int objLibDemo(VM&, const char* root) {
    ResourceDB& db = resourceDB();
    const std::string r = root ? root : ".";
    db.loadAll(r);

    size_t placements = 0, resolved = 0, unresolved = 0;
    size_t parts = 0, partsAfterLod = 0, meshNamed = 0, meshOnDisk = 0;
    std::map<uint32_t,size_t> missingTypes;
    std::map<std::string,size_t> byType;
    std::set<std::string> missingMeshes;

    for (const RpkPack& pk : db.packs()) {
        MapFile mf;
        if (!readMap(pk, mf, &db, r)) continue;
        if (mf.instances.empty()) continue;

        // One definition per distinct gametype, not per placement.
        std::map<uint32_t, ObjectDef> defs;
        for (const MapInstance& inst : mf.instances) {
            placements++;
            auto it = defs.find(inst.gametype);
            if (it == defs.end()) {
                ObjectDef d;
                const bool got = readObjectDef(db, pk, inst.gametype, r, d);
                if (got) { keepTopLod(d); }
                it = defs.emplace(inst.gametype, got ? d : ObjectDef()).first;
            }
            if (it->second.ok()) resolved++;
            else { unresolved++; missingTypes[inst.gametype]++; }
        }
        for (const auto& kv : defs) {
            if (!kv.second.ok()) continue;
            byType[kv.second.type]++;
            partsAfterLod += kv.second.parts.size();
            for (const ObjRenderPart& p : kv.second.parts) {
                parts++;
                if (!p.meshPath.empty()) {
                    meshNamed++;
                    if (!p.meshResolved.empty()) meshOnDisk++;
                    else missingMeshes.insert(p.meshPath);
                }
            }
        }
    }

    std::printf("placements           : %zu\n", placements);
    std::printf("   resolved to an object definition : %zu (%.1f%%)\n",
                resolved, placements ? 100.0 * (double)resolved / (double)placements : 0.0);
    std::printf("   unresolved                       : %zu across %zu gametypes\n",
                unresolved, missingTypes.size());
    std::printf("render parts (top LOD): %zu\n", parts);
    std::printf("   naming a mesh      : %zu\n", meshNamed);
    std::printf("   mesh present on disk: %zu  (%zu distinct files absent)\n",
                meshOnDisk, missingMeshes.size());
    std::printf("cfg types            :");
    for (const auto& kv : byType) std::printf(" %s=%zu", kv.first.c_str(), kv.second);
    std::printf("\n");
    if (!missingTypes.empty()) {
        std::printf("unresolved gametypes (top):");
        size_t shown = 0;
        for (const auto& kv : missingTypes) {
            if (shown++ >= 8) break;
            std::printf(" %#x x%zu", kv.first, kv.second);
        }
        std::printf("\n");
    }
    size_t shown = 0;
    for (const std::string& m : missingMeshes) {
        if (shown++ >= 6) break;
        std::printf("   absent: %s\n", m.c_str());
    }
    return 0;
}

// ----------------------------------------------------------------- --tex
// Every .dds and .ptx in the install, decoded. Writes a few PNGs when a
// directory is named so the result can be looked at, not only counted.
static void texWalk(const std::string& dir, std::vector<std::string>& out) {
    DIR* dp = opendir(dir.c_str());
    if (!dp) return;
    while (struct dirent* de = readdir(dp)) {
        const std::string nm = de->d_name;
        if (nm == "." || nm == "..") continue;
        const std::string full = dir + "/" + nm;
        struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { texWalk(full, out); continue; }
        if (nm.size() < 5) continue;
        std::string ext = nm.substr(nm.size() - 4);
        for (char& c : ext) c = (char)std::tolower((unsigned char)c);
        if (ext == ".dds" || ext == ".ptx" || ext == ".png"
            || ext == ".bmp" || ext == ".tga" || ext == ".jpg") out.push_back(full);
    }
    closedir(dp);
}

static int texDemo(VM&, const char* root, const char* dumpDir) {
    std::vector<std::string> files;
    texWalk(root ? root : ".", files);
    std::sort(files.begin(), files.end());
    std::printf("texture files : %zu\n", files.size());

    size_t okN = 0, failN = 0, levels = 0, pixels = 0, withAlpha = 0;
    std::map<std::string,size_t> byFormat;
    std::map<std::string,size_t> failKinds;
    std::vector<std::string> failures;
    std::vector<std::pair<std::string,TextureFile>> keep;

    for (const std::string& f : files) {
        TextureFile tf;
        std::string err;
        if (!loadTexture(f, tf, &err)) {
            failN++;
            const size_t at = err.find(": ");
            failKinds[at == std::string::npos ? err : err.substr(at + 2)]++;
            if (failures.size() < 8) failures.push_back(err);
            continue;
        }
        okN++;
        byFormat[tf.format]++;
        levels += tf.levels.size();
        for (const TexLevel& lv : tf.levels)
            pixels += (size_t)lv.image.width * lv.image.height;
        if (tf.levels[0].image.hasAlpha()) withAlpha++;
        if (dumpDir && keep.size() < 6
            && tf.width >= 128 && tf.levels[0].image.hasAlpha() == (tf.format[0] == 'P'))
            keep.emplace_back(f, tf);
    }

    std::printf("decoded       : %zu\nfailed        : %zu\n", okN, failN);
    for (const std::string& e : failures) std::printf("   %s\n", e.c_str());
    if (failN) {
        std::printf("failure kinds :");
        for (const auto& kv : failKinds) std::printf(" [%s]=%zu", kv.first.c_str(), kv.second);
        std::printf("\n");
    }
    std::printf("by format     :");
    for (const auto& kv : byFormat) std::printf(" %s=%zu", kv.first.c_str(), kv.second);
    std::printf("\nmip levels    : %zu, %zu megapixels decoded\n",
                levels, pixels / 1000000);
    std::printf("with a non-opaque alpha channel: %zu\n", withAlpha);

    if (dumpDir) {
        for (size_t i = 0; i < keep.size(); i++) {
            char buf[512];
            std::snprintf(buf, sizeof buf, "%s/tex%zu.png", dumpDir, i);
            if (writePng(buf, keep[i].second.levels[0].image))
                std::printf("   %s  <- %s (%s %ux%u)\n", buf, keep[i].first.c_str(),
                            keep[i].second.format.c_str(),
                            keep[i].second.width, keep[i].second.height);
        }
    }
    return failN == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- --roads
// The traffic road network: load a .trc and run the GroundRef queries that
// have had nothing to answer against until now.
// --------------------------------------------------------------- --traffic
// Drive the traffic simulation on a real road network and report whether the
// fleet behaves: do cars keep moving, do they take junctions, do they stay on
// the network, does car-following hold a gap, and do any of them end up
// inside each other.
static int trafficDemo(const char* trc, int nCars, int steps, float dt,
                       float cruise) {
    std::string err;
    if (!groundNet().loadTrc(trc, &err)) {
        std::printf("cannot load %s: %s\n", trc, err.c_str());
        return 1;
    }
    const TrcStats& ts = lastTrcStats();
    std::printf("network        : %zu paths, %zu junction points, %.0f m of road\n",
                ts.paths, ts.crossings, ts.totalLength);

    TrafficSim& sim = trafficSim();
    sim.clear();
    sim.bind(groundNet());
    size_t linked = 0, multi = 0;
    for (const Junction& j : sim.junctions) {
        if (j.ends.size() >= 2) linked++;
        if (j.ends.size() >= 3) multi++;
    }
    std::printf("junction graph : %zu nodes, %zu with a through route, %zu real crossings\n",
                sim.junctions.size(), linked, multi);

    // How far is each path from its nearest neighbour? This decides whether a
    // .trc path is a ROAD centreline or a LANE - and that decides whether a
    // car drives on it or offset from it.
    if (getenv("SLRR_LANE_PROBE")) {
        const GroundNet& gn = groundNet();
        int hist[12] = {0};
        size_t sampled = 0;
        for (size_t i = 0; i < gn.paths.size(); i += 7) {
            if (gn.paths[i].pts.size() < 3) continue;
            const GVec& mid = gn.paths[i].pts[gn.paths[i].pts.size()/2];
            float best = 1e9f;
            for (size_t j = 0; j < gn.paths.size(); j++) {
                if (j == i || gn.paths[j].pts.size() < 3) continue;
                for (size_t k = 0; k < gn.paths[j].pts.size(); k += 2) {
                    const GVec& q = gn.paths[j].pts[k];
                    if (std::fabs(q.y - mid.y) > 2.f) continue;
                    const float dx = q.x-mid.x, dz = q.z-mid.z;
                    const float d2 = dx*dx + dz*dz;
                    if (d2 < best) best = d2;
                }
            }
            const float d = std::sqrt(best);
            int b = (int)d; if (b > 11) b = 11;
            hist[b]++; sampled++;
        }
        std::printf("nearest-path distance over %zu sampled paths:\n", sampled);
        for (int b = 0; b < 12; b++)
            std::printf("   %2d-%2d m : %4d%s\n", b, b+1, hist[b],
                        b == 11 ? "+" : "");
    }

    sim.spawn(nCars, 0, 0, cruise * 0.6f, cruise * 1.4f);
    std::printf("spawned        : %zu cars at %.0f-%.0f km/h\n",
                sim.aliveCount(), cruise * 0.6f * 3.6f, cruise * 1.4f * 3.6f);

    // Overlaps at rest, before anything moves: those are spawn placement.
    // Everything after is the driving model's doing, and the two want
    // separating or a change to one reads as a change to the other.
    sim.measureOverlaps(4.3f, 1.8f);
    const size_t spawnOverlaps = sim.stats.overlaps;
    std::printf("overlaps at spawn: %zu pairs\n", spawnOverlaps);

    double distance = 0;
    size_t junctionsTaken = 0, strandedTotal = 0;
    size_t overlapSteps = 0, overlapPairs = 0;
    float  worstOverlap = 0.f, worstGap = 1e9f;
    for (int i = 0; i < steps; i++) {
        sim.step(dt);
        distance += sim.stats.totalDistance;
        junctionsTaken += sim.stats.junctionsTaken;
        strandedTotal += sim.stats.strandedNoExit;
        if (sim.stats.minGap > 0.f) worstGap = std::min(worstGap, sim.stats.minGap);
        // 4.3 m long, 1.8 m wide is a fair average over this fleet.
        sim.measureOverlaps(4.3f, 1.8f);
        if (sim.stats.overlaps) { overlapSteps++; overlapPairs += sim.stats.overlaps; }
        worstOverlap = std::max(worstOverlap, sim.stats.worstOverlap);
        if (i == steps / 2 || i == steps - 1)
            std::printf("  t=%6.1fs  moving %zu  stopped %zu  mean %5.1f km/h  closest gap %5.1f m\n",
                        (double)(i + 1) * dt, sim.stats.moving, sim.stats.stopped,
                        sim.stats.meanSpeed * 3.6f, sim.stats.minGap);
    }

    // Are they still on the road? Project every car back onto the network.
    size_t offRoad = 0;
    float worstOff = 0.f;
    for (const TrafficCar& c : sim.cars) {
        GVec p; p.x = c.pos[0]; p.y = c.pos[1]; p.z = c.pos[2];
        const Projection pr = groundNet().project(p);
        const float d = pr.ok ? pr.dist : 1e9f;
        if (d > c.lane + 1.5f) offRoad++;
        worstOff = std::max(worstOff, pr.ok ? d : 0.f);
    }

    std::printf("\nover %d steps of %.2fs (%.0f s simulated)\n", steps, dt,
                (double)steps * dt);
    std::printf("  distance driven    : %.0f m  (%.1f m per car)\n",
                distance, sim.cars.empty() ? 0.0 : distance / (double)sim.cars.size());
    std::printf("  junctions taken    : %zu  (%.2f per car)\n", junctionsTaken,
                sim.cars.empty() ? 0.0 : (double)junctionsTaken / (double)sim.cars.size());
    std::printf("  dead-end turnarounds: %zu\n", strandedTotal);
    std::printf("  closest gap ever   : %.1f m\n", worstGap > 1e8f ? 0.f : worstGap);
    std::printf("  off the network    : %zu of %zu  (worst offset %.2f m)\n",
                offRoad, sim.cars.size(), worstOff);
    // Overlaps per car-step is the honest figure. Zero is not reachable from
    // this data: the .trc has lanes crossing at points it describes no
    // junction for, so two cars can legitimately arrive at the same metre of
    // road with nothing to arbitrate them. What matters is that it stays
    // rare, and that none of it is spawn placement.
    const double carSteps = (double)sim.cars.size() * (double)steps;
    const double rate = carSteps > 0 ? (double)overlapPairs / carSteps : 0.0;
    std::printf("  cars overlapping   : %zu pair-steps on %zu of %d steps"
                " (worst %.2f m), %.4f%% of car-steps\n",
                overlapPairs, overlapSteps, steps, worstOverlap, rate * 100.0);

    const bool ok = offRoad == 0 && junctionsTaken > 0 && spawnOverlaps == 0
                 && rate < 0.01
                 && distance > 0 && sim.stats.moving > sim.cars.size() / 2;
    std::printf("\n%s\n", ok
        ? "PASS - the fleet drives, turns at junctions, keeps its gaps, spawns clear and stays on the roads"
        : "FAIL");
    return ok ? 0 : 1;
}

static int roadsDemo(VM& vm, const char* file) {
    GroundNet& net = groundNet();
    std::string err;
    if (!net.loadTrc(file, &err)) { std::printf("%s\n", err.c_str()); return 1; }
    const TrcStats& st = lastTrcStats();
    std::printf("lane records   : %zu  (%zu of %zu bytes, %.1f%% of the file)\n",
                st.lanes, st.bytesCovered, st.bytesTotal,
                100.0 * (double)st.bytesCovered / (double)st.bytesTotal);
    std::printf("chained paths  : %zu, %.0f m of road in total\n", st.paths, (double)st.totalLength);
    std::printf("junctions      : %zu\n", st.crossings);
    std::printf("bounds         : x %.1f..%.1f  y %.1f..%.1f  z %.1f..%.1f\n",
                st.lo[0], st.hi[0], st.lo[1], st.hi[1], st.lo[2], st.hi[2]);

    // The same probe the engine was measured with: anchor a point to the road,
    // step a fixed distance along the direction it returns, re-anchor, and ask
    // for the route length. On an arc-length measure that comes back at least
    // as large as the straight-line distance between the two anchors.
    size_t probes = 0, routeGEchord = 0, nullAligns = 0;
    double worstRatio = 1e9, bestRatio = 0;
    for (size_t i = 0; i < net.paths.size(); i += 7) {
        const RoadPath& rp = net.paths[i];
        if (rp.length < 60.f) continue;
        const GVec q = rp.pts[rp.pts.size() / 2];
        const Projection a = net.project({q.x + 3.f, q.y, q.z + 3.f});
        if (!a.ok) { nullAligns++; continue; }
        const GVec step{a.point.x + a.tangent.x * 50.f,
                        a.point.y + a.tangent.y * 50.f,
                        a.point.z + a.tangent.z * 50.f};
        const Projection b = net.project(step);
        if (!b.ok || b.path != a.path) continue;
        const float chord = std::sqrt((b.point.x - a.point.x) * (b.point.x - a.point.x)
                                    + (b.point.y - a.point.y) * (b.point.y - a.point.y)
                                    + (b.point.z - a.point.z) * (b.point.z - a.point.z));
        const float route = std::fabs(b.arc - a.arc);
        probes++;
        if (route >= chord - 1e-3f) routeGEchord++;
        if (chord > 1e-3f) {
            worstRatio = std::min(worstRatio, (double)(route / chord));
            bestRatio  = std::max(bestRatio,  (double)(route / chord));
        }
    }
    std::printf("\narc-length probes: %zu\n", probes);
    std::printf("   route length >= straight-line distance: %zu of %zu "
                "(ratio %.5f .. %.5f)\n", routeGEchord, probes, worstRatio, bestRatio);
    std::printf("   alignToRoad found no road: %zu\n", nullAligns);

    // Nearest-crossing coverage: from a road point, is there a junction nearby?
    size_t withCross = 0, tried = 0;
    double sumd = 0;
    for (size_t i = 0; i < net.paths.size(); i += 5) {
        const GVec q = net.paths[i].pts[0];
        const int c = net.nearestCross(q, 0.f);
        tried++;
        if (c >= 0) {
            withCross++;
            const GVec& cp = net.crossings[(size_t)c];
            sumd += std::sqrt((cp.x - q.x) * (cp.x - q.x) + (cp.y - q.y) * (cp.y - q.y)
                            + (cp.z - q.z) * (cp.z - q.z));
        }
    }
    std::printf("nearest crossing : found for %zu of %zu path starts, mean distance %.2f m\n",
                withCross, tried, tried && withCross ? sumd / (double)withCross : 0.0);
    (void)vm;
    return 0;
}

// ---------------------------------------------------------------- --view
// The host draws a map itself: terrain and placed objects, textured, into
// its own framebuffer. Everything this project has rendered until now was
// rasterised outside slrr_vm.
namespace {


const TextureFile* cachedTexture(std::map<std::string, TextureFile>& cache,
                                 const std::string& root, const std::string& rel) {
    if (rel.empty()) return nullptr;
    const std::string resolved = resolveCaseInsensitive(root, rel);
    if (resolved.empty()) return nullptr;
    auto it = cache.find(resolved);
    if (it == cache.end()) {
        TextureFile tf;
        std::string e;
        if (loadTexture(resolved, tf, &e)) buildMipChain(tf);
        it = cache.emplace(resolved, std::move(tf)).first;
    }
    if (!it->second.ok()) return nullptr;
    return &it->second;
}

} // namespace

// What the game's own schedule says the world looks like at a given hour.
// Everything here comes from running java.game.Scene, not from a table
// written by hand.
struct SceneLook {
    bool     ok = false;
    int      config = -1;
    std::string domeName;              // "egbolt-am_02"
    uint32_t domePack = 0, domeId = 0; // the Skydome_* render object
    uint32_t envPack = 0, envId = 0;   // the global environment map
    int      fogColour = 0;
    float    fogNear = 0, fogFar = 0;
    int      sunDiffuse = 0, sunAmbient = 0;
    bool     night = false;
};

static float lum24(int c) {
    const float r = ((c >> 16) & 0xFF) / 255.f;
    const float g = ((c >> 8) & 0xFF) / 255.f;
    const float b = (c & 0xFF) / 255.f;
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

static bool sceneLookAt(VM& vm, float hours, SceneLook& out) {
    Class* sc = vm.find("java.game.Scene");
    if (!sc) return false;
    vm.runStaticInit(sc);
    Method* t2c = nullptr;
    Method* add = nullptr;
    for (Method& m : sc->methods) {
        if (m.name == "time2Config" && m.desc == "(F)I") t2c = &m;
        if (m.name == "addSceneElements" && m.desc == "(I)V") add = &m;
    }
    if (!t2c || !add) return false;

    Obj* o = vm.alloc(sc);
    vm.runFieldInit(sc, o);
    auto lc = sc->fieldSlot.find("lastConfig");
    if (lc != sc->fieldSlot.end()) o->fields[lc->second] = Value::ofInt(-1);
    if (Class* gr = vm.find("java.util.resource.GroundRef")) {
        auto mp = sc->fieldSlot.find("map");
        if (mp != sc->fieldSlot.end()) {
            Obj* g = vm.alloc(gr);
            vm.runFieldInit(gr, g);
            nodeReparent(g, nodeWTRoot(vm));
            o->fields[mp->second] = Value::ofObj(g);
        }
    }
    groundResetState();
    std::vector<Value> ta{Value::ofFlt(hours * 3600.0f)};
    out.config = vm.invoke(t2c, Value::ofObj(o), ta).asI();
    std::vector<Value> aa{Value::ofInt(out.config)};
    vm.invoke(add, Value::ofObj(o), aa);

    std::vector<SceneNode> snap;
    sceneSnapshot(vm, snap);
    for (const SceneNode& n : snap)
        if (n.name.compare(0, 7, "egbolt-") == 0) {
            out.domeName = n.name; out.domePack = n.ridPack; out.domeId = n.ridId;
        }
    if (gfxEnvSet()) { out.envPack = gfxEnvPack(); out.envId = gfxEnvId(); }
    if (groundFogSet()) {
        out.fogColour = groundFogColour();
        out.fogNear = groundFogNear();
        out.fogFar = groundFogFar();
    }
    auto st2 = sc->fieldSlot.find("suntype");
    if (st2 != sc->fieldSlot.end() && o->fields[st2->second].t == VT::Obj)
        if (NodeState* ns = nodeOf(o->fields[st2->second])) {
            out.sunDiffuse = ns->lightDiffuse;
            out.sunAmbient = ns->lightAmbient;
        }
    // Whether the lamps are on. The schedule has no explicit flag, but its
    // fog colour tracks darkness closely and is set for every config: it runs
    // #07121E at midnight and #B0BCBC at nine in the morning.
    out.night = lum24(out.fogColour) < 0.30f;
    out.ok = !out.domeName.empty();
    return out.ok;
}


// Which texture a material with no diffuse index should take.
//
// The index is the normal route: a material's diffuseMap slot picks from
// the part's texture list. But plenty of materials carry no slot at all -
// an Erbilac's "window", "chassis" and "chrome", a rim, a set of belts -
// and those need the part's OWN SKIN. Taking the last entry is right on
// almost every car only because the skin happens to be listed last; the
// Erbilac's chassis lists (nothing, Erbilac_chassis, the shared
// general_frame_engine_bay from cars\traffic.rpk) and `back()` painted
// the entire car in the engine bay's texture - a brown smear with a red
// stripe where the number plate should be.
//
// The provenance decides it. A kind-14 render object's texture ids carry
// their dependency slot in the high half, so a zero high half is the
// car's own file. The last OWN-pack texture is the part's skin; falling
// back to the last entry of all keeps every car that has no own-pack
// texture at all behaving exactly as before.
static std::string skinTexture(const CarPiece& p) {
    if (p.texPaths.empty()) return std::string();
    for (size_t i = p.texPaths.size(); i-- > 0; ) {
        if (i < p.texShared.size() && p.texShared[i]) continue;
        if (!p.texPaths[i].empty()) return p.texPaths[i];
    }
    return p.texPaths.back();
}

// Is this material the car's PAINT?
//
// Flag bit 0 is on every painted panel - that is already recorded, it is
// why bit 0 cannot mean transparency - and (flags & 0x22) == 0x22 is the
// glass-and-chrome signature, which is painted on nothing. The two agree
// with the palettes: the Erbilac's and Wagon's body materials are 0x0f,
// bit 0 set and not glass, and they are the only two traffic cars whose
// cfg carries a multi-colour palette. A taxi's and a coach's bodies are
// 0x0c - bit 0 clear - and a liveried car must not be repainted.
static bool isPaintedMaterial(uint32_t flags) {
    if ((flags & 0x22) == 0x22) return false;
    return (flags & 0x01) != 0;
}

// The palette entry a given car instance wears. 0x00RRGGBB, as a multiplier.
static void carPaint(const CarCfg& cfg, int instance, float out[3]) {
    out[0] = out[1] = out[2] = 1.f;
    if (cfg.colours.empty()) return;
    const uint32_t c = cfg.colours[(size_t)((instance % (int)cfg.colours.size()
                                             + (int)cfg.colours.size())
                                            % (int)cfg.colours.size())];
    out[0] = (float)((c >> 16) & 0xFF) / 255.f;
    out[1] = (float)((c >>  8) & 0xFF) / 255.f;
    out[2] = (float)( c        & 0xFF) / 255.f;
}

// A uniform XZ grid over one batch's triangles, so a frame can draw the
// part of the city that is actually in front of the camera.
//
// --view submits the whole map every time: 1,522,072 triangles for one still,
// of which 325k are drawn and 886k are thrown away at the near plane. That is
// fine for a PNG and hopeless at thirty frames a second, and it is all
// transform cost - the shading is only ~450k pixels. Bucketing the triangles
// by where they are, once, turns the per-frame question into "which cells are
// near and in front", which is a few hundred cheap tests.
struct TriGrid {
    float cell = 48.f;
    float ox = 0.f, oz = 0.f;          // world position of cell (0,0)
    int   nx = 0, nz = 0;
    std::vector<uint32_t> start;       // nx*nz + 1 offsets into tri
    std::vector<uint32_t> tri;         // triangle indices, bucketed by cell
    // Each bucketed triangle's size, so a frame can drop the ones that would
    // land on less than a pixel. The city is modelled to be walked around in,
    // so most of what is in range at any moment is far enough to be sub-pixel
    // detail - 132,544 triangles drawn into a 480x270 frame is one triangle
    // per pixel, and they cost the same to set up whatever they cover.
    std::vector<float> rad;            // half the longest edge, metres
    // Triangles too big to belong to one cell. A terrain quad can be
    // hundreds of metres across, so its CENTROID can sit far outside the
    // view while the quad itself covers the camera - culling it by that
    // centroid cut the road out from under the car and showed whatever was
    // beneath it as a slab of stripes. These are always submitted.
    std::vector<uint32_t> always;
};

static void buildTriGrid(const SceneBatch& b, TriGrid& g) {
    const size_t nt = b.idx.size() / 3;
    g.start.clear(); g.tri.clear(); g.nx = g.nz = 0;
    if (!nt) return;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (const RVertex& v : b.verts)
        for (int k = 0; k < 3; k++) {
            lo[k] = std::min(lo[k], v.pos[k]);
            hi[k] = std::max(hi[k], v.pos[k]);
        }
    g.ox = lo[0]; g.oz = lo[2];
    g.nx = std::max(1, (int)((hi[0] - lo[0]) / g.cell) + 1);
    g.nz = std::max(1, (int)((hi[2] - lo[2]) / g.cell) + 1);
    // Guard against a degenerate batch asking for a billion cells.
    while ((long long)g.nx * g.nz > 400000LL) { g.cell *= 2.f;
        g.nx = std::max(1, (int)((hi[0] - lo[0]) / g.cell) + 1);
        g.nz = std::max(1, (int)((hi[2] - lo[2]) / g.cell) + 1); }

    auto cellOf = [&](size_t t) -> int {
        const uint32_t a = b.idx[t*3], c = b.idx[t*3+1], d = b.idx[t*3+2];
        if (a >= b.verts.size() || c >= b.verts.size() || d >= b.verts.size())
            return 0;
        const float cx = (b.verts[a].pos[0] + b.verts[c].pos[0] + b.verts[d].pos[0]) / 3.f;
        const float cz = (b.verts[a].pos[2] + b.verts[c].pos[2] + b.verts[d].pos[2]) / 3.f;
        int ix = (int)((cx - g.ox) / g.cell); int iz = (int)((cz - g.oz) / g.cell);
        ix = std::min(std::max(ix, 0), g.nx - 1);
        iz = std::min(std::max(iz, 0), g.nz - 1);
        return iz * g.nx + ix;
    };
    // Counting sort: one pass to count, one to place.
    g.start.assign((size_t)g.nx * g.nz + 1, 0);
    for (size_t t = 0; t < nt; t++) g.start[(size_t)cellOf(t) + 1]++;
    for (size_t i = 1; i < g.start.size(); i++) g.start[i] += g.start[i-1];
    auto radOf = [&](size_t t) {
        const uint32_t a = b.idx[t*3], c = b.idx[t*3+1], d = b.idx[t*3+2];
        if (a >= b.verts.size() || c >= b.verts.size() || d >= b.verts.size())
            return 0.f;
        const float* P[3] = { b.verts[a].pos, b.verts[c].pos, b.verts[d].pos };
        float r = 0.f;
        for (int e = 0; e < 3; e++) {
            const float* u = P[e];
            const float* v = P[(e + 1) % 3];
            const float dx = u[0]-v[0], dy = u[1]-v[1], dz = u[2]-v[2];
            r = std::max(r, dx*dx + dy*dy + dz*dz);
        }
        return std::sqrt(r) * 0.5f;
    };
    g.tri.resize(nt);
    g.rad.resize(nt);
    std::vector<uint32_t> cur(g.start.begin(), g.start.end() - 1);
    for (size_t t = 0; t < nt; t++) {
        const float r = radOf(t);
        // Anything wider than a cell cannot be represented by the cell it
        // happens to centre in.
        if (r > g.cell) { g.always.push_back((uint32_t)t); continue; }
        const uint32_t slot = cur[(size_t)cellOf(t)]++;
        g.tri[slot] = (uint32_t)t;
        g.rad[slot] = r;
    }
    // The oversized ones left holes in the buckets; close them up so each
    // cell's range still holds only triangles that were placed in it.
    {
        std::vector<uint32_t> tri2, rad2idx;
        std::vector<float> rad2;
        std::vector<uint32_t> start2(g.start.size(), 0);
        for (size_t c = 0; c + 1 < g.start.size(); c++) {
            start2[c] = (uint32_t)tri2.size();
            for (uint32_t k = g.start[c]; k < cur[c]; k++) {
                tri2.push_back(g.tri[k]);
                rad2.push_back(g.rad[k]);
            }
        }
        start2.back() = (uint32_t)tri2.size();
        g.start.swap(start2);
        g.tri.swap(tri2);
        g.rad.swap(rad2);
    }
}

// Append the indices of every triangle in a cell that is within `far` of the
// eye and not behind the camera. `cosHalf` is the cosine of half the
// DIAGONAL field of view, with a cell's own radius allowed for, so nothing
// pops at the edge of the screen.
// pxScale converts a world radius at one metre into pixels; minPx is the
// smallest a triangle may project to and still be worth setting up.
static void gatherTris(const SceneBatch& b, const TriGrid& g,
                       const float eye[3], const float fwd[3],
                       float farDist, float cosHalf,
                       float pxScale, float minPx,
                       std::vector<uint32_t>& out) {
    if (!g.nx || !g.nz) return;
    // The oversized triangles, always. There are few of them and each one
    // covers more ground than any cell test could speak for.
    for (uint32_t t : g.always) {
        out.push_back(b.idx[t*3]);
        out.push_back(b.idx[t*3+1]);
        out.push_back(b.idx[t*3+2]);
    }
    const float cellR = g.cell * 0.7072f;        // half-diagonal of a cell
    int ix0 = (int)std::floor((eye[0] - farDist - g.ox) / g.cell);
    int ix1 = (int)std::floor((eye[0] + farDist - g.ox) / g.cell);
    int iz0 = (int)std::floor((eye[2] - farDist - g.oz) / g.cell);
    int iz1 = (int)std::floor((eye[2] + farDist - g.oz) / g.cell);
    ix0 = std::max(ix0, 0); iz0 = std::max(iz0, 0);
    ix1 = std::min(ix1, g.nx - 1); iz1 = std::min(iz1, g.nz - 1);
    for (int iz = iz0; iz <= iz1; iz++)
        for (int ix = ix0; ix <= ix1; ix++) {
            const float cx = g.ox + (ix + 0.5f) * g.cell;
            const float cz = g.oz + (iz + 0.5f) * g.cell;
            const float dx = cx - eye[0], dz = cz - eye[2];
            const float d2 = dx*dx + dz*dz;
            const float lim = farDist + cellR;
            if (d2 > lim * lim) continue;
            const float d = std::sqrt(d2);
            if (d > cellR) {
                // Behind-the-camera test, widened by the cell's radius.
                const float dot = (dx * fwd[0] + dz * fwd[2]) / d;
                const float slack = cellR / d;
                if (dot < cosHalf - slack) continue;
            }
            const size_t c = (size_t)iz * g.nx + ix;
            // One distance for the whole cell is close enough to decide what
            // is sub-pixel, and costs one divide per cell instead of per
            // triangle. Cells nearer than their own radius keep everything.
            const float near = std::max(d - cellR, 1.f);
            const float minRad = (minPx > 0.f && d > cellR)
                               ? minPx * near / pxScale : 0.f;
            for (uint32_t k = g.start[c]; k < g.start[c+1]; k++) {
                if (g.rad[k] < minRad) continue;
                const uint32_t t = g.tri[k];
                out.push_back(b.idx[t*3]);
                out.push_back(b.idx[t*3+1]);
                out.push_back(b.idx[t*3+2]);
            }
        }
}

// Everything about a frame's LOOK that is not the geometry: the hour's tint
// and dimming, the environment map, and the two debug overrides.

// Object-level culling: one sphere test per placement instead of one per
// triangle.
//
// A batch is merged by material across the whole city, but it now remembers
// which triangles each placement contributed, so a building 300 m away is
// rejected once rather than five hundred times. The size test is the same
// idea as the per-triangle one and strictly better informed: it knows the
// object's own distance and its own radius, where the grid only knew the
// nearest corner of a 48 m cell.
static size_t gatherObjects(const SceneBatch& b, const float eye[3],
                            const float fwd[3], float farDist, float cosHalf,
                            float pxScale, float minPx, float minTriPx,
                            std::vector<uint32_t>& out) {
    size_t kept = 0;
    for (const SceneBatch::ObjRange& o : b.objects) {
        const float dx = o.c[0] - eye[0], dy = o.c[1] - eye[1],
                    dz = o.c[2] - eye[2];
        const float d2 = dx*dx + dy*dy + dz*dz;
        const float lim = farDist + o.r;
        if (d2 > lim * lim) continue;
        const float d = std::sqrt(d2);
        if (d > o.r) {
            const float dot = (dx * fwd[0] + dz * fwd[2])
                            / std::sqrt(std::max(dx*dx + dz*dz, 1e-6f));
            if (dot < cosHalf - o.r / d) continue;
            // How many pixels across it would be. An object smaller than a
            // few of them is not worth any of its triangles.
            if (minPx > 0.f && o.r * pxScale / std::max(d - o.r, 1.f)
                             < minPx) continue;
        }
        // Now the triangles, at the object's OWN distance - which the grid
        // never knew, it only had the nearest corner of a 48 m cell.
        const float near2 = std::max(d - o.r, 1.f);
        const float minRad = (minTriPx > 0.f && !b.triRad.empty())
                           ? minTriPx * near2 / pxScale : 0.f;
        const uint32_t end = o.first + o.count;
        for (uint32_t t = o.first; t < end && t * 3 + 2 < b.idx.size(); t++) {
            if (minRad > 0.f && t < b.triRad.size() && b.triRad[t] < minRad)
                continue;
            out.push_back(b.idx[t*3]);
            out.push_back(b.idx[t*3+1]);
            out.push_back(b.idx[t*3+2]);
        }
        kept++;
    }
    return kept;
}

// The ground under a point: the highest terrain triangle over (x, z) that is
// no more than `up` above and `down` below a reference height. The road
// network only knows the carriageway; a forecourt, a lawn or a pavement is
// terrain all the same, and a car that leaves the road has to stand on it.
static bool terrainHeightAt(const std::vector<SceneBatch>& batches,
                            const std::vector<TriGrid>& grids,
                            float x, float z, float yRef, float up, float down,
                            float* outY) {
    float best = -1e30f;
    auto test = [&](const SceneBatch& b, uint32_t t) {
        if ((size_t)t * 3 + 2 >= b.idx.size()) return;
        const uint32_t ia = b.idx[t*3], ib = b.idx[t*3+1], ic = b.idx[t*3+2];
        if (ia >= b.verts.size() || ib >= b.verts.size() || ic >= b.verts.size()) return;
        const float* A = b.verts[ia].pos; const float* B = b.verts[ib].pos; const float* C = b.verts[ic].pos;
        const float d = (B[0]-A[0])*(C[2]-A[2]) - (C[0]-A[0])*(B[2]-A[2]);
        if (std::fabs(d) < 1e-7f) return;
        const float w1 = ((x-A[0])*(C[2]-A[2]) - (C[0]-A[0])*(z-A[2])) / d;
        const float w2 = ((B[0]-A[0])*(z-A[2]) - (x-A[0])*(B[2]-A[2])) / d;
        if (w1 < -1e-4f || w2 < -1e-4f || w1 + w2 > 1.0001f) return;
        const float y = A[1] + w1 * (B[1]-A[1]) + w2 * (C[1]-A[1]);
        if (y > yRef + up || y < yRef - down) return;
        if (y > best) best = y;
    };
    for (size_t bi = 0; bi < batches.size() && bi < grids.size(); bi++) {
        const SceneBatch& b = batches[bi];
        const TriGrid& g = grids[bi];
        if (!b.objects.empty() || b.blend || !g.nx || !g.nz) continue;
        for (uint32_t t : g.always) test(b, t);
        const int cx = (int)std::floor((x - g.ox) / g.cell), cz = (int)std::floor((z - g.oz) / g.cell);
        for (int iz = cz - 1; iz <= cz + 1; iz++)
            for (int ix = cx - 1; ix <= cx + 1; ix++) {
                if (ix < 0 || iz < 0 || ix >= g.nx || iz >= g.nz) continue;
                const size_t c = (size_t)iz * g.nx + ix;
                for (uint32_t k = g.start[c]; k < g.start[c+1]; k++) test(b, g.tri[k]);
            }
    }
    if (best < -1e29f) return false;
    *outY = best;
    return true;
}

// The walls within `radius` of a point, taken from the rendered geometry.
//
// The install ships 115 physics meshes in 3,224 .scx files, and they are all
// car parts - the city has none, so there is no separate collision world to
// read. What there is, is the geometry itself, and the culling grid already
// answers "what is near here" in a few cell lookups. So the walls are found
// per frame around the car rather than built once for the whole map: at a
// few metres' radius that is one cell per batch, and it costs less than
// storing hundreds of thousands of segments would.
static void wallsNear(const std::vector<SceneBatch>& batches,
                      const std::vector<TriGrid>& grids,
                      float px, float py, float pz, float radius,
                      std::vector<WallSeg>& out) {
    out.clear();
    for (size_t bi = 0; bi < batches.size() && bi < grids.size(); bi++) {
        const SceneBatch& b = batches[bi];
        const TriGrid& g = grids[bi];
        auto consider = [&](uint32_t t) {
            const uint32_t i0 = b.idx[t*3], i1 = b.idx[t*3+1], i2 = b.idx[t*3+2];
            if (i0 >= b.verts.size() || i1 >= b.verts.size()
                || i2 >= b.verts.size()) return;
            const float* P[3] = { b.verts[i0].pos, b.verts[i1].pos,
                                  b.verts[i2].pos };
            float lo = P[0][1], hi = P[0][1];
            for (int k = 1; k < 3; k++) {
                lo = std::min(lo, P[k][1]); hi = std::max(hi, P[k][1]);
            }
            // Only what the car could actually hit: knee height to roof.
            if (hi < py + 0.25f || lo > py + 1.5f) return;
            const float e1[3] = { P[1][0]-P[0][0], P[1][1]-P[0][1], P[1][2]-P[0][2] };
            const float e2[3] = { P[2][0]-P[0][0], P[2][1]-P[0][1], P[2][2]-P[0][2] };
            const float nx = e1[1]*e2[2] - e1[2]*e2[1];
            const float ny = e1[2]*e2[0] - e1[0]*e2[2];
            const float nz = e1[0]*e2[1] - e1[1]*e2[0];
            const float nl = std::sqrt(nx*nx + ny*ny + nz*nz);
            if (nl < 1e-6f) return;
            if (std::fabs(ny / nl) > 0.55f) return;          // a floor, not a wall
            int ai = 0, aj = 1; float best = -1.f;
            for (int q = 0; q < 3; q++) {
                const int q2 = (q + 1) % 3;
                const float dx = P[q][0] - P[q2][0], dz = P[q][2] - P[q2][2];
                const float l2 = dx*dx + dz*dz;
                if (l2 > best) { best = l2; ai = q; aj = q2; }
            }
            if (best < 0.04f) return;
            // How tall the face is ACROSS its long edge, not how far its
            // corners differ in height: a 7 m kerb strip on a hill spans half
            // a metre of height while its face is a hand high. A car steps
            // over that; treated as a wall it stopped dead at every corner
            // where a route came near the kerb.
            {
                const float* A = P[ai]; const float* B = P[aj]; const float* C = P[3 - ai - aj];
                const float ux = B[0]-A[0], uy = B[1]-A[1], uz = B[2]-A[2];
                const float vx = C[0]-A[0], vy = C[1]-A[1], vz = C[2]-A[2];
                const float cx = uy*vz - uz*vy, cy = uz*vx - ux*vz, cz = ux*vy - uy*vx;
                const float ul = std::sqrt(ux*ux + uy*uy + uz*uz);
                const float across = ul > 1e-4f ? std::sqrt(cx*cx + cy*cy + cz*cz) / ul : 0.f;
                if (across < 0.32f) return;
            }
            WallSeg w;
            w.x0 = P[ai][0]; w.z0 = P[ai][2];
            w.x1 = P[aj][0]; w.z1 = P[aj][2];
            w.yLo = lo; w.yHi = hi;
            w.src = (int)bi;
            out.push_back(w);
        };
        // A batch that culls by placement has no grid - the buildings are
        // exactly what a car runs into, so they have to be reached the same
        // way they are drawn.
        if (!b.objects.empty()) {
            for (const SceneBatch::ObjRange& o : b.objects) {
                const float dx = o.c[0] - px, dz = o.c[2] - pz;
                const float lim = radius + o.r;
                if (dx*dx + dz*dz > lim * lim) continue;
                const uint32_t end = o.first + o.count;
                for (uint32_t t = o.first; t < end && t*3+2 < b.idx.size(); t++)
                    consider(t);
            }
            if (out.size() > 4000) break;
            continue;
        }
        if (!g.nx || !g.nz) continue;
        int ix0 = (int)std::floor((px - radius - g.ox) / g.cell);
        int ix1 = (int)std::floor((px + radius - g.ox) / g.cell);
        int iz0 = (int)std::floor((pz - radius - g.oz) / g.cell);
        int iz1 = (int)std::floor((pz + radius - g.oz) / g.cell);
        ix0 = std::max(ix0, 0); iz0 = std::max(iz0, 0);
        ix1 = std::min(ix1, g.nx - 1); iz1 = std::min(iz1, g.nz - 1);
        for (int iz = iz0; iz <= iz1; iz++)
            for (int ix = ix0; ix <= ix1; ix++) {
                const size_t c = (size_t)iz * g.nx + ix;
                for (uint32_t k = g.start[c]; k < g.start[c+1]; k++)
                    consider(g.tri[k]);
            }
        for (uint32_t t : g.always) consider(t);
        if (out.size() > 4000) break;         // a car cannot be in more
    }
}

// Stamp one assembled car into a batch map at a world pose.
//
// This is how --view draws traffic, and the play loop needs exactly the same
// thing for the player's car and its rival, so it lives here rather than
// inside --view's own traffic loop. Everything it knows was settled by that
// loop: the ride height comes from the cfg's own wheel hub minus tyre radius
// (deriving it from the lowest vertex rests a Civilvan on its floor, 36 cm
// under its contact patch), car space is -z forward so the yaw gets a half
// turn, glass is the (flags & 0x22) == 0x22 signature and must BLEND rather
// than alpha-test or it speckles, and a car piece's texture paths are
// already absolute.
struct CarStamp {
    std::map<std::string, ScxFile>*     meshes   = nullptr;
    std::map<std::string, TextureFile>* textures = nullptr;
    const CarLook*                      look     = nullptr;
};

// out = m * v, a row-major 3x3 against a vector.
static void apply3x3(const float m[9], const float v[3], float out[3]) {
    for (int r = 0; r < 3; r++)
        out[r] = m[r*3+0]*v[0] + m[r*3+1]*v[1] + m[r*3+2]*v[2];
}

// out = a * b, both row-major 3x3.
static void mul3x3s(const float a[9], const float b[9], float out[9]) {
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++)
            out[r*3+c] = a[r*3+0]*b[0*3+c] + a[r*3+1]*b[1*3+c] + a[r*3+2]*b[2*3+c];
}

// A car's footprint, from its own data: the wheelbase the physics model
// already derives, and the track width the cfg's wheel positions give.
static CarShape carShapeOf(const VehicleSpec& s, const CarCfg& cfg) {
    CarShape c;
    // Wheelbase plus an overhang at each end. a + b IS the wheelbase - the
    // model keeps the CG-to-axle distances - and a road car's overhangs come
    // to roughly a third of it again.
    const float wb = std::max(1.5f, s.a + s.b);
    c.halfF = wb * 0.5f + wb * 0.17f;
    float halfTrack = 0.f;
    for (const CarCfg::Wheel& w : cfg.wheels)
        halfTrack = std::max(halfTrack, std::fabs(w.pos[0]));
    c.halfL = halfTrack > 0.2f ? halfTrack + 0.12f : 0.85f;
    return c;
}

// The height to lift a car's origin by so its tyres touch the road.
static float carRideHeight(const Car& car) {
    float contact = 1e9f;
    for (const CarCfg::Wheel& w : car.cfg.wheels)
        contact = std::min(contact, w.pos[1] - w.radius);
    return (contact < 1e8f) ? -contact : 0.f;
}

// paintIndex < 0 leaves every material its own colour; >= 0 picks one of the
// car's shipped body colours. Returns the triangle count stamped.
// What a car's lamps are doing this instant. The `flags` on a part's render
// slot is a STATE MASK, not the map's day/night gate - the Focer's lamp parts
// carry one slot per state, each with its own lens mesh and its own light
// record out of racers.rpk:
//     flags  1   brake        0x0f  fakespot  red 0.5   range  5
//     flags  2   reverse      0x13  fakespot  white 0.3 range 20
//     flags  4   lights on    0x08  spot      white 0.2 range 250  (head)
//                             0x11  fakespot  red 0.4   range  5   (tail)
//     flags 16   left  indic. 0x26  fakespot  amber     range 80
//     flags 32   right indic. 0x26  fakespot  amber     range 80
// Left carries 16 and right 32, which is what says these are indicators
// rather than one amber lamp. "fake" means the record never reaches the
// hardware: it is a glow and nothing else, which is why a taillight has a
// range of five metres and still reads at night.
// java.io.Input's own axis numbers. 156 statics name them; these are the
// ones a car is driven with.
enum InputAxis {
    AXIS_TURN_LEFTRIGHT = 1,
    AXIS_THROTTLE       = 28,
    AXIS_BRAKE          = 29,
    AXIS_SHIFT_UPDOWN   = 30,
    AXIS_HANDBRAKE      = 48,
    AXIS_CLUTCH         = 49,
    AXIS_GEAR_UPDOWN    = 50,
    AXIS_GEAR_SET       = 51,
};

enum LampState {
    LAMP_BRAKE   = 1,
    LAMP_REVERSE = 2,
    LAMP_ON      = 4,
    LAMP_INDIC_L = 16,
    LAMP_INDIC_R = 32,
};

// What makes two car triangles shareable. It used to be the diffuse texture
// and a variant number, which was right while a car part had only a diffuse
// texture. It does not any more: 588 of the install's car materials carry a
// second diffuse layer, and many carry a reflection or an emissive map, and
// batching those together by diffuse alone would silently draw one material
// with another's layers.
struct CarBatchKey {
    const TextureFile* tex   = nullptr;
    const TextureFile* tex2  = nullptr;
    const TextureFile* refl  = nullptr;
    const TextureFile* illum = nullptr;
    int variant = 0;          // blended/opaque, and which paint colour
    bool operator<(const CarBatchKey& o) const {
        if (tex   != o.tex)   return tex   < o.tex;
        if (tex2  != o.tex2)  return tex2  < o.tex2;
        if (refl  != o.refl)  return refl  < o.refl;
        if (illum != o.illum) return illum < o.illum;
        return variant < o.variant;
    }
};

// What each corner is doing, so the wheels can turn, steer and lean.
// Everything here is in the CAR's own frame: x right, y up, z forward.
struct WheelPose {
    float spin = 0.f;     // rolled angle about the axle, radians
    float steer = 0.f;    // about y, the kingpin
    float camber = 0.f;   // about z, +ve leans the top outward on the left
    bool  hide = false;   // the corner is gone
};

static size_t stampCarAt(const Car& car, const float pos[3], float yaw,
                         int paintIndex, CarStamp& cc,
                         std::map<CarBatchKey, SceneBatch>& out,
                         const std::function<void(const float*)>* grow,
                         bool bodyOnly = false,
                         uint32_t lampMask = 0,
                         std::vector<PointLight>* spotsOut = nullptr,
                         std::vector<Glow>* glowsOut = nullptr,
                         const Image* flareTex = nullptr,
                         const WheelPose* poses = nullptr,
                         const std::vector<uint8_t>* hidden = nullptr) {
    if (!cc.meshes || !cc.textures) return 0;
    const float ride = carRideHeight(car);
    const float cy = std::cos(yaw + 3.14159265f);
    const float sy = std::sin(yaw + 3.14159265f);
    const float ym[9] = { cy, 0, sy,   0, 1, 0,  -sy, 0, cy };
    size_t tris = 0;
    for (size_t pieceIx = 0; pieceIx < car.pieces.size(); pieceIx++) {
        const CarPiece& cp = car.pieces[pieceIx];
        if (hidden && pieceIx < hidden->size() && (*hidden)[pieceIx]) continue;
        if (cc.look && cc.look->skip.count(pieceIx)) continue;
        // This car's own paint on this piece (see buildCarDraw).
        const std::string* lookPaint = nullptr;
        if (cc.look) {
            char lk[24]; std::snprintf(lk, sizeof lk, "@%x", cp.resId & 0xFFFF);
            auto pit = cc.look->piecePaint.find(cp.name + lk);
            if (pit == cc.look->piecePaint.end()) pit = cc.look->piecePaint.find(cp.name);
            if (pit != cc.look->piecePaint.end()) lookPaint = &pit->second;
            else if (!cc.look->paint.empty()) lookPaint = &cc.look->paint;
        }
        // A shipped car is assembled whole, engine bay and all, and that is
        // most of it: the Focer is 93,444 triangles, of which the body panels
        // and wheels are a small part. Category 1 is the mechanicals - engine,
        // box, running gear - which sit inside the shell and cannot be seen
        // from a chase camera, so a driving view simply leaves them out.
        if (bodyOnly && cp.category == 1 && !cp.isChassis) continue;
        auto mit = cc.meshes->find(cp.meshPath);
        if (mit == cc.meshes->end()) {
            ScxFile sf; std::string e;
            loadScx(cp.meshPath, sf, &e);
            mit = cc.meshes->emplace(cp.meshPath, std::move(sf)).first;
        }
        // A corner that moves. The wheel and the tyre roll, steer and
        // lean; the brake steers and leans with the hub but does not roll;
        // everything else on the corner stays where the assembly put it.
        //
        // The extra rotation happens about the WHEEL CENTRE, which the car's
        // own `wheel` line gives, not about the car's origin - a piece
        // rotated about the origin would swing out of the arch.
        float local[9];
        for (int k = 0; k < 9; k++) local[k] = cp.mat[k];
        float cpos[3] = {cp.pos[0], cp.pos[1], cp.pos[2]};
        const int corner = cp.dmgCorner;
        if (poses && corner >= 0 && corner < 4
            && (size_t)corner < car.cfg.wheels.size()
            && (cp.dmgKind == 0x04 || cp.dmgKind == 0x05 || cp.dmgKind == 0x06)) {
            const WheelPose& wp = poses[corner];
            if (wp.hide) continue;
            const bool rolls = cp.dmgKind != 0x06;
            const float st = wp.steer;
            // No per-side flip: `camber` is already in the CAR's frame,
            // where a negative value leans the left wheel's top toward +x
            // and a positive value leans the right wheel's top toward -x -
            // both of them inward, which is what negative camber means.
            const float cb = wp.camber;
            const float sp = rolls ? wp.spin : 0.f;
            const float cs = std::cos(st), ss = std::sin(st);
            const float cc2 = std::cos(cb), sc = std::sin(cb);
            const float cr = std::cos(sp), sr = std::sin(sp);
            const float Ry[9] = {  cs, 0, ss,   0, 1, 0,  -ss, 0, cs };
            const float Rz[9] = { cc2, -sc, 0,  sc, cc2, 0,  0, 0, 1 };
            const float Rx[9] = { 1, 0, 0,   0, cr, -sr,   0, sr, cr };
            float t1[9], Rw[9];
            mul3x3s(Ry, Rz, t1);
            mul3x3s(t1, Rx, Rw);
            float t2[9];
            mul3x3s(Rw, cp.mat, t2);
            for (int k = 0; k < 9; k++) local[k] = t2[k];
            const float* C = car.cfg.wheels[(size_t)corner].pos;
            const float d[3] = {cp.pos[0] - C[0], cp.pos[1] - C[1], cp.pos[2] - C[2]};
            for (int k = 0; k < 3; k++)
                cpos[k] = C[k] + Rw[k*3+0]*d[0] + Rw[k*3+1]*d[1] + Rw[k*3+2]*d[2];
        }
        float full[9];
        mul3x3s(ym, local, full);
        float origin[3];
        const float base[3] = {pos[0], pos[1] + ride, pos[2]};
        transformPoint(ym, base, cpos, origin);
        for (const ScxMesh& sm : mit->second.meshes) {
            if (sm.physics || sm.verts.empty() || sm.indices.empty()) continue;
            // Resolve one of the material's texture slots against the
            // piece's own texture list, caching by path.
            bool sprayed = false;
            auto slotTexture = [&](const ScxTexMap& slot) -> const TextureFile* {
                if (!slot.present || slot.index >= cp.texPaths.size()) return nullptr;
                std::string p = cp.texPaths[slot.index];
                if (p.empty()) return nullptr;
                if (lookPaint && p.find("default_") != std::string::npos) {
                    const std::string& paint = *lookPaint;
                    const size_t sl = p.find_last_of('/');
                    if (paint[0] == '#') { p = p.substr(0, sl + 1) + "default_white.png"; sprayed = true; }
                    else if (paint.find('/') != std::string::npos) p = paint;
                    else p = p.substr(0, sl + 1) + "default_" + paint + ".png";
                }
                auto it = cc.textures->find(p);
                if (it == cc.textures->end()) {
                    TextureFile t2;
                    std::string te;
                    if (loadTexture(p, t2, &te)) buildMipChain(t2);
                    it = cc.textures->emplace(p, std::move(t2)).first;
                }
                return it->second.ok() ? &it->second : nullptr;
            };

            const TextureFile* tf = slotTexture(sm.material.baseMap());
            if (!tf && !cp.texPaths.empty()) {
                // No diffuse slot: fall back to the piece's skin, which is
                // how a painted body with only a paint texture is drawn.
                const std::string tp = skinTexture(cp);
                if (!tp.empty()) {
                    auto tit = cc.textures->find(tp);
                    if (tit == cc.textures->end()) {
                        TextureFile t2;
                        std::string te;
                        if (loadTexture(tp, t2, &te)) buildMipChain(t2);
                        tit = cc.textures->emplace(tp, std::move(t2)).first;
                    }
                    if (tit->second.ok()) tf = &tit->second;
                }
            }
            // The three slots the car path used to drop on the floor. 588 of
            // the install's car materials carry a second diffuse layer -
            // chassis.scx among them - and until now every one of them was
            // drawn with its base layer only.
            // Only an OVERLAY is a second layer. Where the material names
            // the second slot alone it is the base, already taken above.
            const TextureFile* tf2   = sm.material.hasOverlay()
                                     ? slotTexture(sm.material.diffuseMix2)
                                     : nullptr;
            if (getenv("SLRR_L2DUMP") && sm.material.diffuseMix2.present) {
                auto nm = [&](const ScxTexMap& t) -> const char* {
                    return (t.present && t.index < cp.texPaths.size())
                         ? cp.texPaths[t.index].c_str() : "(none)";
                };
                std::fprintf(stderr, "[l2] flags 0x%02X  base %s  +  layer2 %s"
                             "  (ch %u, alpha %.2f)\n",
                             sm.material.flags, nm(sm.material.diffuseMap),
                             nm(sm.material.diffuseMix2),
                             (unsigned)sm.material.diffuseMix2.channel,
                             sm.material.diffuse[3]);
            }
            const TextureFile* tRefl = slotTexture(sm.material.reflectionMap);
            const TextureFile* tIll  = slotTexture(sm.material.emissiveMap);
            const bool shiny = (sm.material.flags & 0x22) == 0x22;
            const bool seeThrough = shiny
                && (!tf || sm.material.diffuse[3] < 0.999f);
            float pc3[3] = {1, 1, 1};
            int pkey = 0;
            if (paintIndex >= 0 && isPaintedMaterial(sm.material.flags)
                && !car.cfg.colours.empty()) {
                pkey = 1 + (paintIndex % (int)car.cfg.colours.size());
                carPaint(car.cfg, pkey - 1, pc3);
            }
            if (sprayed && isPaintedMaterial(sm.material.flags)) {
                const unsigned long rgb = std::strtoul(lookPaint->c_str() + 1, nullptr, 16);
                pc3[0] = ((rgb >> 16) & 0xFF) / 255.f;
                pc3[1] = ((rgb >> 8) & 0xFF) / 255.f;
                pc3[2] = (rgb & 0xFF) / 255.f;
                pkey = 0x100 + (int)(rgb & 0xFFFFFF);
            } else sprayed = false;
            CarBatchKey key;
            key.tex = tf; key.tex2 = tf2; key.refl = tRefl; key.illum = tIll;
            key.variant = (seeThrough ? 1 : 0) + pkey * 2;
            SceneBatch& b = out[key];
            b.texFile = tf;
            b.tex = tf ? &tf->levels[0].image : nullptr;
            if (tf2) {
                b.tex2File = tf2;
                b.uv2Set = std::min(2, (int)sm.material.diffuseMix2.channel);
                // Which weight blends the two layers is the open question.
                // SLRR_L2 picks, so the three candidates can be compared
                // against the real game rather than argued about:
                //   3 (default) the second layer's own alpha - a decal
                //   2           layer one's alpha, as map geometry uses
                //   1           the vertex colour
                static const int kMode = getenv("SLRR_L2")
                                       ? atoi(getenv("SLRR_L2")) : 3;
                b.layer2Mode = kMode;
            }
            if (sm.material.reflects()) {
                // tRefl is all but always null - see ScxMaterial::reflects.
                // When it is, the scene's environment map stands in, which
                // is what the material meant in the first place.
                b.texEnv = tRefl;
                b.reflectAmount = sm.material.reflectIntensity > 0.f
                                ? sm.material.reflectIntensity : 1.0f;
                b.reflectMasked = sm.material.reflectionMasked();
            }
            if (tIll) b.texIllum = tIll;
            b.blend = seeThrough;
            b.alphaTest = !seeThrough && tf != nullptr;
            b.constantAlpha = seeThrough ? sm.material.diffuse[3] : 1.0f;
            b.vertexColour = false;
            for (int q = 0; q < 3; q++) b.paint[q] = pc3[q];
            b.paintUnderAlpha = pkey != 0 && !sprayed;
            // The skin's alpha is the detail MASK, so it must not also be a
            // cutout.
            if (pkey) b.alphaTest = false;
            const uint32_t base2 = (uint32_t)b.verts.size();
            const float zero[3] = {0, 0, 0};
            for (const ScxVertex& v : sm.verts) {
                RVertex rv;
                transformPoint(full, origin, v.pos, rv.pos);
                const float n0[3] = {v.nrm[0], v.nrm[1], v.nrm[2]};
                transformPoint(full, zero, n0, rv.nrm);
                const int ds = std::min(2, (int)sm.material.baseMap().channel);
                rv.uv[0] = v.uv[ds][0];
                rv.uv[1] = v.uv[ds][1];
                // The second UV set. Car vertices never carried one, so every
                // second diffuse layer sampled one texel and showed nothing -
                // which is why car bodies had no panel detail even once the
                // layer was wired up.
                rv.uv2[0] = v.uv[b.uv2Set][0];
                rv.uv2[1] = v.uv[b.uv2Set][1];
                if (grow && *grow) (*grow)(rv.pos);
                b.verts.push_back(rv);
            }
            for (size_t t = 0; t + 2 < sm.indices.size(); t += 3) {
                const uint32_t a0 = sm.indices[t], a1 = sm.indices[t+1],
                               a2 = sm.indices[t+2];
                if (a0 >= sm.verts.size() || a1 >= sm.verts.size()
                    || a2 >= sm.verts.size()) continue;
                b.idx.push_back(base2 + a0);
                b.idx.push_back(base2 + a1);
                b.idx.push_back(base2 + a2);
                tris++;
            }
        }

        // The lamps this part carries, for whichever states are on.
        if (!lampMask) continue;
        for (const CarLamp& cl : cp.lamps) {
            if (!(cl.flags & lampMask)) continue;
            // Where the lamp sits, in the world: the part's own place plus
            // the slot's offset, both turned by the car's heading.
            float lp[3];
            {
                float local[3];
                apply3x3(cp.mat, cl.pos, local);
                for (int k = 0; k < 3; k++) local[k] += cp.pos[k];
                transformPoint(ym, base, local, lp);
            }
            if (cl.isLight && getenv("SLRR_LAMPDUMP"))
                std::fprintf(stderr, "[lamp] %s rng %.1f atten %.4f %.4f %.4f"
                             " theta %.3f phi %.3f\n", cl.type.c_str(),
                             cl.range, cl.atten[0], cl.atten[1], cl.atten[2],
                             cl.theta, cl.phi);
            if (cl.isLight) {
                if (cl.fake) {
                    if (!glowsOut || getenv("SLRR_NO_CARGLOW")) continue;
                    Glow g;
                    for (int k = 0; k < 3; k++) {
                        g.pos[k] = lp[k];
                        g.colour[k] = cl.glowColour[k];
                    }
                    if (cl.glowMax > 0.f) { g.minSize = cl.glowMin;
                                            g.maxSize = cl.glowMax; }
                    else { g.minSize = 1.f; g.maxSize = 7.f; }
                    if (cl.range > 0.f) g.range = cl.range * 20.f;
                    g.tex = flareTex;
                    g.uv[0] = 0.f; g.uv[1] = 0.f; g.uv[2] = 0.5f; g.uv[3] = 0.5f;
                    glowsOut->push_back(g);
                } else if (spotsOut && !getenv("SLRR_NO_CARSPOT")) {
                    PointLight pl;
                    for (int k = 0; k < 3; k++) {
                        pl.pos[k] = lp[k];
                        pl.colour[k] = cl.colour[k];
                    }
                    pl.range = cl.range > 0.f ? cl.range : 100.f;
                    for (int k = 0; k < 3; k++) pl.atten[k] = cl.atten[k];
                    pl.strength = 1.0f;
                    pl.spot = true;
                    // The record's direction is in the part's frame; the car
                    // points -z, so the beam turns with the car like
                    // everything else on it.
                    float d0[3], d1[3];
                    apply3x3(cp.mat, cl.dir, d0);
                    apply3x3(ym, d0, d1);
                    const float dl = std::sqrt(d1[0]*d1[0] + d1[1]*d1[1]
                                             + d1[2]*d1[2]);
                    for (int k = 0; k < 3; k++)
                        pl.dir[k] = dl > 1e-5f ? d1[k] / dl : 0.f;
                    if (cl.theta > 0.f) pl.cosInner = std::cos(0.5f * cl.theta);
                    if (cl.phi   > 0.f) pl.cosOuter = std::cos(0.5f * cl.phi);
                    if (pl.cosOuter > pl.cosInner)
                        std::swap(pl.cosOuter, pl.cosInner);
                    spotsOut->push_back(pl);
                }
                continue;
            }
            // A lens mesh: the lit cover over the lamp.
            if (cl.meshPath.empty() || getenv("SLRR_NO_CARLENS")) continue;
            auto lit2 = cc.meshes->find(cl.meshPath);
            if (lit2 == cc.meshes->end()) {
                ScxFile sf; std::string e;
                loadScx(cl.meshPath, sf, &e);
                lit2 = cc.meshes->emplace(cl.meshPath, std::move(sf)).first;
            }
            float lorigin[3];
            {
                float local[3];
                apply3x3(cp.mat, cl.pos, local);
                for (int k = 0; k < 3; k++) local[k] += cp.pos[k];
                transformPoint(ym, base, local, lorigin);
            }
            float lfull[9];
            mul3x3s(ym, cp.mat, lfull);
            for (const ScxMesh& sm : lit2->second.meshes) {
                if (sm.physics || sm.verts.empty() || sm.indices.empty()) continue;
                const TextureFile* tf = nullptr;
                std::string tp;
                const uint32_t di2 = sm.material.diffuseMap.index;
                if (sm.material.diffuseMap.present && di2 < cl.texPaths.size())
                    tp = cl.texPaths[di2];
                if (tp.empty() && !cl.texPaths.empty()) tp = cl.texPaths.back();
                if (!tp.empty()) {
                    auto tit = cc.textures->find(tp);
                    if (tit == cc.textures->end()) {
                        TextureFile t2; std::string te;
                        if (loadTexture(tp, t2, &te)) buildMipChain(t2);
                        tit = cc.textures->emplace(tp, std::move(t2)).first;
                    }
                    if (tit->second.ok()) tf = &tit->second;
                }
                CarBatchKey lk;
                lk.tex = tf;
                lk.variant = 1000;                    // its own key: self-lit
                SceneBatch& b = out[lk];
                b.texFile = tf;
                b.tex = tf ? &tf->levels[0].image : nullptr;
                b.selfLit = true;
                b.vertexColour = false;
                b.alphaTest = false;
                b.blend = false;
                const uint32_t base3 = (uint32_t)b.verts.size();
                for (const ScxVertex& v : sm.verts) {
                    RVertex rv;
                    transformPoint(lfull, lorigin, v.pos, rv.pos);
                    rv.nrm[0] = 0; rv.nrm[1] = 1; rv.nrm[2] = 0;
                    rv.uv[0] = v.uv[0][0];
                    rv.uv[1] = v.uv[0][1];
                    if (grow && *grow) (*grow)(rv.pos);
                    b.verts.push_back(rv);
                }
                for (size_t t = 0; t + 2 < sm.indices.size(); t += 3) {
                    const uint32_t a0 = sm.indices[t], a1 = sm.indices[t+1],
                                   a2 = sm.indices[t+2];
                    if (a0 >= sm.verts.size() || a1 >= sm.verts.size()
                        || a2 >= sm.verts.size()) continue;
                    b.idx.push_back(base3 + a0);
                    b.idx.push_back(base3 + a1);
                    b.idx.push_back(base3 + a2);
                    tris++;
                }
            }
        }
    }
    return tris;
}

// Apply what a texture's alpha channel actually holds to a batch.
//
// Shared by the terrain and the placed objects, which both used to call
// every alpha channel a cutout - the object path unconditionally, for every
// building, sign and railing in the city.
static void applyAlphaKind(SceneBatch& b, const TextureFile* tf) {
    if (!tf || !tf->ok()) return;
    // SLRR_ALPHA_LEGACY restores the old blanket rule - any alpha channel
    // is a cutout - so the two can be compared frame against frame.
    if (getenv("SLRR_ALPHA_LEGACY")) {
        b.alphaTest = tf->levels[0].image.hasAlpha();
        return;
    }
    const AlphaKind ak = classifyAlpha(tf->levels[0].image).kind;
    if (getenv("SLRR_ALPHA_PAINT")) {
        // cutout blue, decal green, modulate magenta, everything else grey.
        const float t[4][3] = {{0.5f,0.5f,0.5f}, {0.2f,0.4f,1.f},
                               {0.2f,1.f,0.3f}, {1.f,0.1f,0.9f}};
        const int k = ak == AlphaKind::kNone ? 0 : (ak == AlphaKind::kCutout ? 1
                    : (ak == AlphaKind::kDecal ? 2 : 3));
        for (int q = 0; q < 3; q++) b.paint[q] = t[k][q];
    }
    switch (ak) {
        case AlphaKind::kNone:     b.alphaTest = false; break;
        case AlphaKind::kCutout:   b.alphaTest = true;  break;
        case AlphaKind::kDecal:    b.alphaTest = false; b.blend = true; break;
        case AlphaKind::kModulate:
            // Baked into the image once, texel by texel. Deciding it per
            // PIXEL, after filtering, read every blend between a white and a
            // black texel as "decal" and left a wall of light specks.
            b.alphaTest = false;
            bakeModulate(*const_cast<TextureFile*>(tf));
            break;
    }
}

// ---------------------------------------------------------- in-game menu
//
// The same toolkit the options screen is built from, raised over a running
// game. Everything here is shipped bytecode: `Osd`, `Group`, `Menu`,
// `Button`, their hit boxes and their handlers. The host builds the Osd
// once, keeps it, and draws whatever the scene graph says is there.
//
// While it is up the world is PAUSED. That is not only what a pause menu
// should do - it is also what makes the overlay affordable on the GL path,
// where the frame has to be read back before anything can be composited
// over it. Nothing is moving, so reading it back costs nothing that matters.
struct GameMenu {
    Value osd;                       // java.render.Osd
    bool  built = false;
    bool  shown = false;
    // Every resource the overlay has resolved, keyed as in uiDemo.
    std::map<std::pair<uint32_t,uint32_t>, UiResource> cache;
    float uiSx = 1.469f, uiSy = 1.469f;
};

// Build the Osd and one menu on it. Returns false if the toolkit would not
// run, in which case the caller simply never shows a menu.
static bool gameMenuBuild(VM& vm, const char* root, GameMenu& m,
                          int vw, int vh) {
    (void)root;
    Class* osdC = vm.find("java.render.Osd");
    Class* vpC  = vm.find("java.render.Viewport");
    if (!osdC || !vpC) return false;

    auto construct = [&](Class* c, std::vector<Value> args) -> Value {
        if (!c) return Value::nil();
        vm.runStaticInit(c);
        Obj* o = vm.alloc(c);
        vm.runFieldInit(c, o);
        Method* mm = vm.resolveByArgs(c, "<init>", args);
        if (!mm) return Value::nil();
        std::vector<Value> a2 = args;
        vm.invoke(mm, Value::ofObj(o), a2);
        return Value::ofObj(o);
    };
    auto statik = [&](const char* cls, const char* name) -> Value {
        Class* k = vm.find(cls);
        if (!k) return Value::nil();
        vm.runStaticInit(k);
        for (Class* sc = k; sc; sc = sc->super) {
            auto it = sc->statics.find(name);
            if (it != sc->statics.end()) return it->second;
        }
        return Value::nil();
    };

    // The frontend picks its fonts by resolution, so tell it the real one
    // before asking for them.
    if (Class* cfg = vm.find("java.util.Config")) {
        vm.runStaticInit(cfg);
        auto sx = cfg->statics.find("video_x");
        auto sy = cfg->statics.find("video_y");
        if (sx != cfg->statics.end()) sx->second = Value::ofInt(vw);
        if (sy != cfg->statics.end()) sy->second = Value::ofInt(vh);
    }
    if (Class* fe = vm.find("java.render.Frontend")) {
        vm.runStaticInit(fe);
        if (Method* sf = vm.resolve(fe, "setFonts", "()V")) {
            std::vector<Value> none;
            vm.invoke(sf, Value::nil(), none);
        }
    }

    const Value vp = construct(vpC, {});
    if (vp.t != VT::Obj) return false;
    m.osd = construct(osdC, {vp});
    if (m.osd.t != VT::Obj || !m.osd.o) return false;

    auto call = [&](const char* name, std::vector<Value> args) -> Value {
        Method* mm = vm.resolveByArgs(osdC, name, args);
        if (!mm) return Value::nil();
        std::vector<Value> a2 = args;
        return vm.invoke(mm, m.osd, a2);
    };

    call("beginGroup", {});
    const Value alignCentre = statik("java.render.Text", "ALIGN_CENTER");
    const Value medium      = statik("java.render.Frontend", "mediumFont");
    const Value rrt         = statik("java.render.Osd", "RRT_TEST");
    call("createHeader", {Value::ofStr(vm.intern("paused"))});
    const Value style = construct(vm.find("java.render.osd.Style"),
        {Value::ofFlt(0.45f), Value::ofFlt(0.12f), medium, alignCentre, rrt});
    // An explicit row spacing rather than the toolkit's computed one: the
    // default comes out of the style height and the viewport, and on a
    // 640x360 window that is tight enough for the rows to touch.
    if (Method* cm = vm.resolveByName(osdC, "createMenu", 4)) {
        std::vector<Value> ma{style, Value::ofFlt(0.f), Value::ofFlt(-0.35f),
                              Value::ofFlt(0.17f)};
        const Value menu = vm.invoke(cm, m.osd, ma);
        if (menu.t == VT::Obj && menu.o) {
            int cmd = 0x20000;
            for (const char* t : {"resume", "camera", "put me back", "quit"}) {
                std::vector<Value> ia{Value::ofStr(vm.intern(t)),
                                      Value::ofInt(cmd++)};
                if (Method* ai = vm.resolveByArgs(menu.o->cls, "addItem", ia))
                    vm.invoke(ai, menu, ia);
            }
        }
    }
    call("endGroup", {});

    uiNodeScale(vm, m.osd.o, m.uiSx, m.uiSy);
    m.built = true;
    return true;
}

// Draw whatever the toolkit built, over a frame that is already rendered.
static size_t gameMenuDraw(VM& vm, const char* root, GameMenu& m,
                           Framebuffer& fb) {
    if (!m.built) return 0;
    std::vector<SceneNode> snap;
    sceneSnapshot(vm, snap);
    const std::string fe = std::string(root) + "/frontend.rpk";
    const float px = 2.0f / (float)fb.h;
    size_t drawn = 0;
    auto resourceFor = [&](uint32_t id, uint32_t texOverride) -> const UiResource* {
        const auto key = std::make_pair(id, texOverride);
        auto it = m.cache.find(key);
        if (it != m.cache.end()) return it->second.meshId ? &it->second : nullptr;
        UiResource r;
        std::string e;
        if (!loadUiResource(root, fe, id, texOverride, r, &e)) {
            m.cache[key] = UiResource{};
            return nullptr;
        }
        m.cache[key] = std::move(r);
        return &m.cache[key];
    };
    for (int pass = 0; pass < 2; pass++)
        for (const SceneNode& n : snap) {
            if (!n.assigned) continue;
            uint32_t texOverride = 0;
            float sx = 1.f, sy = 1.f, substFrom = 0;
            uint32_t sFrom = 0;
            for (const SceneSubst& sb : n.subst) {
                if (sb.toId && sb.scale[0] != 1.f) { sx = sb.scale[0]; sy = sb.scale[1]; }
                else if (sb.toId) texOverride = sb.toId;
                if (sb.fromId && !sFrom) sFrom = sb.fromId;
            }
            (void)substFrom;
            uint32_t baseId = n.ridId;
            if (n.ridPack == 0 && n.ridId == 0) {
                if (!sFrom) continue;
                baseId = sFrom;
            }
            const UiResource* r = resourceFor(baseId, texOverride);
            if (!r) continue;
            uint8_t col[4] = {(uint8_t)((n.colour >> 16) & 0xFF),
                              (uint8_t)((n.colour >> 8) & 0xFF),
                              (uint8_t)(n.colour & 0xFF),
                              (uint8_t)((n.colour >> 24) & 0xFF)};
            if (col[3] == 0) { col[0] = col[1] = col[2] = col[3] = 255; }
            if (r->isAtlas) {
                if (pass == 0 || n.name.empty()) continue;
                const float scale = 24.0f * px /
                                    (r->lineHeight > 0 ? r->lineHeight : 1.f);
                uiDrawResText(fb, *r, n.name, n.pos[0] / m.uiSx,
                              n.pos[1] / m.uiSy, scale, n.align, col);
            } else {
                if (pass == 1) continue;
                uiDrawQuad(fb, *r, n.pos[0] / m.uiSx, n.pos[1] / m.uiSy,
                           sx / m.uiSx, sy / m.uiSy, col);
            }
            drawn++;
        }
    return drawn;
}

// One pedestrian model: the mesh and the skin that goes with it.
// The rig is the walk the mesh was exported with: <name>.skl, the bind pose
// the vertices are in, and <name>.matrixdata, the loop. See skeleton.h.
struct PedModel { ScxFile mesh; const TextureFile* tex = nullptr; Rig rig; };

// Stamp the crowd into a batch map. Shared by the still view, which does it
// once, and the play loop, which does it every frame because they walk.
static size_t stampPedsInto(const std::vector<PedModel>& models,
                            const std::vector<Pedestrian>& peds,
                            std::map<CarBatchKey, SceneBatch>& out,
                            const std::function<void(const float*)>* grow,
                            float eyeX, float eyeZ, float far,
                            size_t* drawnOut) {
    size_t tris = 0, drawn = 0;
    const float far2 = far > 0.f ? far * far : 0.f;
    for (const Pedestrian& pd : peds) {
        if (far2 > 0.f) {
            const float dx = pd.pos[0] - eyeX, dz = pd.pos[2] - eyeZ;
            if (dx*dx + dz*dz > far2) continue;
        }
        const PedModel& pm = models[(size_t)pd.id % models.size()];
        const float cy = std::cos(pd.yaw), sy = std::sin(pd.yaw);
        const float ym[9] = { cy, 0, sy,  0, 1, 0,  -sy, 0, cy };
        // The walk cycle, locked to the distance covered so the planted foot
        // stays planted; each pedestrian starts somewhere else in it.
        static thread_local std::vector<Xf> skin;
        const bool skinned = pm.rig.skel && pm.rig.clip && !getenv("SLRR_PED_NOSKIN");
        if (skinned) {
            const float dur = pm.rig.clip->duration;
            const float phase = (float)((uint32_t)pd.id * 2654435761u % 1000u) * 0.001f * dur;
            const float t = pm.rig.naturalSpeed > 0.f
                ? pd.walked / pm.rig.naturalSpeed + phase : phase;
            pm.rig.pose(t, skin);
        }
        bool any2 = false;
        for (const ScxMesh& sm : pm.mesh.meshes) {
            if (sm.physics || sm.verts.empty() || sm.indices.empty()) continue;
            SceneBatch& b = out[{pm.tex, 0}];
            b.texFile = pm.tex;
            b.tex = pm.tex ? &pm.tex->levels[0].image : nullptr;
            // No alpha test. A character skin's alpha channel is not a cutout
            // mask, and testing against it discards the whole figure.
            b.alphaTest = false;
            b.vertexColour = false;
            const uint32_t base3 = (uint32_t)b.verts.size();
            const float zero[3] = {0, 0, 0};
            const bool skinThis = skinned && !sm.bonePalette.empty();
            for (const ScxVertex& v : sm.verts) {
                RVertex rv;
                float sp[3] = {v.pos[0], v.pos[1], v.pos[2]};
                float n0[3] = {v.nrm[0], v.nrm[1], v.nrm[2]};
                if (skinThis) skinVertex(skin, sm.bonePalette, v.bone, v.weight, v.pos, v.nrm, sp, n0);
                transformPoint(ym, pd.pos, sp, rv.pos);
                transformPoint(ym, zero, n0, rv.nrm);
                rv.uv[0] = v.uv[0][0];
                rv.uv[1] = v.uv[0][1];
                if (grow) (*grow)(rv.pos);
                b.verts.push_back(rv);
            }
            for (size_t t = 0; t + 2 < sm.indices.size(); t += 3) {
                const uint32_t a0 = sm.indices[t], a1 = sm.indices[t+1],
                               a2 = sm.indices[t+2];
                if (a0 >= sm.verts.size() || a1 >= sm.verts.size()
                    || a2 >= sm.verts.size()) continue;
                b.idx.push_back(base3 + a0);
                b.idx.push_back(base3 + a1);
                b.idx.push_back(base3 + a2);
                tris++;
            }
            any2 = true;
        }
        if (any2) drawn++;
    }
    if (drawnOut) *drawnOut = drawn;
    return tris;
}

static int viewDemo(VM& vm, const char* root, const char* want, const char* outPath,
                    int argc, char** argv, int argAt) {
    const std::string rootStr = root ? root : ".";
    ResourceDB& db = resourceDB();
    db.loadAll(rootStr);
    const RpkPack* pk = db.pack(want);
    if (!pk) { std::printf("no such pack: %s\n", want); return 1; }
    MapFile mf;
    if (!readMap(*pk, mf, &db, rootStr)) { std::printf("%s holds no map section\n", want); return 1; }
    // A city can be split across packs: Valo City's north is city.rpk and
    // its south - where the career's garages stand - is city2.rpk, which
    // city.rpk lists as a dependency. Every dependency that is itself a map
    // of real size is part of the same world, in the same coordinates.
    std::vector<std::unique_ptr<MapFile>> companionMaps;
    std::vector<std::pair<const RpkPack*, const MapFile*>> mapParts;
    mapParts.push_back({pk, &mf});
    for (const auto& dep : pk->deps) {
        const RpkPack* dp = db.pack(dep.second);
        if (!dp || dp == pk) continue;
        std::unique_ptr<MapFile> m2(new MapFile);
        if (!readMap(*dp, *m2, &db, rootStr) || m2->totalTris() < 50000) continue;
        std::printf("   companion map: %s (%zu triangles, %zu placements)\n", dep.second.c_str(),
                    m2->totalTris(), m2->instances.size());
        mapParts.push_back({dp, m2.get()});
        companionMaps.push_back(std::move(m2));
    }

    int W = 1280, H = 720;
    float fov = 60.0f;
    float eye[3] = {0, 0, 0}, at[3] = {0, 0, 0};
    bool haveCam = false;
    std::string mode = "overview";
    bool skipFlagged = true;
    // The only two flags values in the install.
    const uint32_t kFlagsDay = 68, kFlagsNight = 4;
    bool atNight = false;
    // How hard a placed lamp drives the surfaces around it. The record's own
    // attenuation (1.0, 0.03, 0.0) over a 500 m range falls off so slowly
    // that eight lamps saturate every surface in frame, so the absolute
    // level is NOT settled by the data alone and wants a reference
    // screenshot to calibrate against. Faithful is `lampgain 1`.
    //
    // A reference screenshot of the real game settles the balance: the road
    // under a line of street lamps is essentially BLACK, and what reads as
    // lighting is the glow sprite at each lamp head. So the surface term is
    // small and the flares carry the scene.
    float lampGain = 0.03f;
    float glowGain = 1.0f;
    // Which of the sixteen shipped skies to put up. Empty keeps the flat
    // clear colour.
    std::string skyName;
    std::string envName;
    float reflectGain = 1.0f;
    // `time <hours>` hands the whole look to the game's own schedule.
    float gameHour = -1.f;
    float sunAmbient = -1.f, sunStrength = -1.f;
    float sunTint[3] = {1, 1, 1};
    bool variantsOn = true;
    bool headlights = false;
    float headGain = 1.6f;
    float headTilt = 6.0f;      // degrees below horizontal
    bool drawObjects = true, drawTerrain = true;
    bool noVertexColour = false;
    bool layer2Invert = false;
    float illumScale = 0.0f, dayScale = 1.0f;
    uint8_t skyR = 118, skyG = 150, skyB = 178;
    // Traffic: the demo's other half. Valocity.enter asks the engine for 80,
    // 20, 12, 30, 55 ... cars of various types between 04:00 and 22:00, and
    // the engine drives them. `traffic N` spawns N on the map's own .trc
    // network, `trafficwarm S` lets them disperse before the frame is taken,
    // and `trafficcar a,b,c` picks which models to draw.
    // Pedestrians. The demo registers six types and a density; here `peds N`
    // puts N of them on the pavements decoded from city.walk.
    int pedCount = 0;
    int trafficCars = 0;
    // Raise the menu on this frame, so a headless run can exercise it.
    long playMenuAt = 0;
    // --play: the same scene, driven instead of photographed.
    std::string playMode, playCar, playRecordDir;
    int playCamMode = 0;   // `camera <n>`: 0 chase, 1 bumper, 2 far, 3 wheel
    // `gl <out.png>` renders the SAME still a second time on the card and
    // diffs the two. The software rasteriser is the reference - it is what
    // decoded the material model - so this is the shader being graded, not
    // the fill loop.
    std::string glOut;
    // `hw` on --play: render the frame on the card instead of in raster.cpp.
    bool playHw = false;
    long  playFrames = 0;       // 0 = until the window closes
    float playFar = 220.f;      // how far the culling grid reaches, metres
    float playDetail = 1.6f;    // smallest triangle worth drawing, in pixels
    float playObjPx = 5.0f;     // smallest OBJECT worth drawing, in pixels
    float playBias = 0.f;       // headless steering, for driving into things
    float playClipFar = 0.f;    // 0 = follow playFar
    bool  playAllParts = false; // `allparts` keeps the engine bay in the car
    bool  playWalls = true;     // `nowalls` turns world collision off
    // How many cores to rasterise on. 0 asks the machine.
    int   playThreads = 0;
    float trafficWarm = 20.f;
    float trafficRadius = 400.f;
    // The demo's own call list is several different cars, not one repeated.
    std::string trafficCarName = "taxi,wagon,Civilvan,coach,erbilac";
    // out = a * b, both row-major 3x3.
    auto mul3x3 = [](const float a[9], const float b[9], float out[9]) {
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                out[r*3+c] = a[r*3+0]*b[0*3+c] + a[r*3+1]*b[1*3+c] + a[r*3+2]*b[2*3+c];
    };
    for (int i = argAt; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "play") playMode = (i + 1 < argc && argv[i+1][0] != '-'
                                     && std::string(argv[i+1]).find('=') == std::string::npos
                                     && (std::string(argv[i+1]) == "drive"
                                         || std::string(argv[i+1]) == "quickrace"
                                         || std::string(argv[i+1]) == "demo"))
                                  ? argv[++i] : "drive";
        else if (a == "hw") playHw = true;
        else if (a == "gl" && i + 1 < argc) glOut = argv[++i];
        else if (a == "car" && i + 1 < argc) playCar = argv[++i];
        else if (a == "frames" && i + 1 < argc) playFrames = std::atol(argv[++i]);
        else if (a == "record" && i + 1 < argc) playRecordDir = argv[++i];
        else if (a == "camera" && i + 1 < argc) playCamMode = std::atoi(argv[++i]);
        else if (a == "far" && i + 1 < argc) playFar = (float)std::atof(argv[++i]);
        else if (a == "detail" && i + 1 < argc) playDetail = (float)std::atof(argv[++i]);
        else if (a == "objpx" && i + 1 < argc) playObjPx = (float)std::atof(argv[++i]);
        else if (a == "bias" && i + 1 < argc) playBias = (float)std::atof(argv[++i]);
        else if (a == "clipfar" && i + 1 < argc) playClipFar = (float)std::atof(argv[++i]);
        else if (a == "carparts") playAllParts = true;
        else if (a == "nowalls") playWalls = false;
        else if (a == "threads" && i + 1 < argc) playThreads = std::atoi(argv[++i]);
        else if (a == "peds" && i + 1 < argc) pedCount = std::atoi(argv[++i]);
        else if (a == "traffic" && i + 1 < argc) trafficCars = std::atoi(argv[++i]);
        else if (a == "menuat" && i + 1 < argc) playMenuAt = std::atol(argv[++i]);
        else if (a == "trafficwarm" && i + 1 < argc) trafficWarm = (float)std::atof(argv[++i]);
        else if (a == "trafficradius" && i + 1 < argc) trafficRadius = (float)std::atof(argv[++i]);
        else if (a == "trafficcar" && i + 1 < argc) trafficCarName = argv[++i];
        else if (a == "street" || a == "overview") mode = a;
        else if (a == "allparts") skipFlagged = false;
        else if (a == "novc") noVertexColour = true;
        else if (a == "l2inv") layer2Invert = true;
        else if (a == "night") {
            illumScale = 1.0f;
            dayScale = 0.18f;
            skyR = 14; skyG = 18; skyB = 34;
            atNight = true;
            if (skyName.empty()) skyName = "stary_night_02";
        }
        else if (a == "dusk") {
            illumScale = 0.75f;
            dayScale = 0.45f;
            skyR = 58; skyG = 60; skyB = 84;
            atNight = true;
            if (skyName.empty()) skyName = "dusk_03";
        }
        else if (a == "lampgain" && i + 1 < argc) lampGain = (float)std::atof(argv[++i]);
        else if (a == "glowgain" && i + 1 < argc) glowGain = (float)std::atof(argv[++i]);
        else if (a == "sky" && i + 1 < argc) skyName = argv[++i];
        else if (a == "time" && i + 1 < argc) gameHour = (float)std::atof(argv[++i]);
        else if (a == "env" && i + 1 < argc) envName = argv[++i];
        else if (a == "reflectgain" && i + 1 < argc) reflectGain = (float)std::atof(argv[++i]);
        else if (a == "novariants") variantsOn = false;
        else if (a == "headlights") headlights = true;
        else if (a == "headgain" && i + 1 < argc) headGain = (float)std::atof(argv[++i]);
        else if (a == "headtilt" && i + 1 < argc) headTilt = (float)std::atof(argv[++i]);
        else if (a == "noobjects") drawObjects = false;
        else if (a == "noterrain") drawTerrain = false;
        else if (a == "size" && i + 2 < argc) { W = std::atoi(argv[i+1]); H = std::atoi(argv[i+2]); i += 2; }
        else if (a == "cam" && i + 6 < argc) {
            for (int k = 0; k < 3; k++) eye[k] = (float)std::atof(argv[i + 1 + k]);
            for (int k = 0; k < 3; k++) at[k]  = (float)std::atof(argv[i + 4 + k]);
            haveCam = true;
            i += 6;
        }
    }

    // If the card is going to draw, keep the DDS blocks as they came off
    // disk. This has to be decided BEFORE anything is loaded, which is why it
    // sits here rather than next to the renderer that benefits from it.
    if (playHw || !glOut.empty()) setKeepTextureBlocks(true);

    std::map<std::string, TextureFile> texCache;
    std::vector<SceneBatch> batches;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    auto grow = [&](const float p[3]) {
        for (int k = 0; k < 3; k++) {
            if (p[k] < lo[k]) lo[k] = p[k];
            if (p[k] > hi[k]) hi[k] = p[k];
        }
    };

    // --- terrain -------------------------------------------------------
    size_t terrainTris = 0;
    progress("terrain: %zu sections", mf.sections.size());
    size_t secDone = 0;
    for (const auto& mapPart : mapParts) {
    const RpkPack* pk = mapPart.first;
    const MapFile& mf = *mapPart.second;
    for (const MapSection& sec : mf.sections) {
        if (!drawTerrain) break;
        // Textures are decoded in here, which is most of the terrain's cost.
        if ((secDone++ % 8) == 0)
            progress("terrain %zu/%zu  (%zu textures so far)",
                     secDone, mf.sections.size(), texCache.size());
        std::vector<SceneBatch> byMat(sec.materials.names.size() + 1);
        for (size_t m = 0; m < sec.materials.names.size(); m++) {
            const int di = sec.materials.diffuse[m];
            if (di >= 0 && (size_t)di < sec.materials.texturePaths.size())
                byMat[m].texFile = cachedTexture(texCache, rootStr, sec.materials.texturePaths[(size_t)di]);
            byMat[m].tex = byMat[m].texFile ? &byMat[m].texFile->levels[0].image : nullptr;
            // What the alpha channel actually holds, classified from the
            // data. Calling every alpha channel a cutout is only right for
            // a billboard or a railing: city's road strips are soft decals
            // (alpha-tested they came out as smeared bands) and its
            // building facades keep the WALL in the alpha with the window
            // in the RGB, so drawing the RGB alone gives a window floating
            // on a flat slab. See AlphaKind in texture.h.
            if (byMat[m].tex) {
                const AlphaStats as = classifyAlpha(*byMat[m].tex);
                if (getenv("SLRR_ALPHA_DEBUG") && as.kind != AlphaKind::kNone) {
                    const int di2 = sec.materials.diffuse[m];
                    std::fprintf(stderr, "  alpha %-9s soft %4.1f%% flat %5.1f%%"
                        "  %s\n", alphaKindName(as.kind), 100.f * as.softFrac,
                        100.f * as.flatRgbFrac,
                        (di2 >= 0 && (size_t)di2 < sec.materials.texturePaths.size())
                            ? sec.materials.texturePaths[(size_t)di2].c_str() : "?");
                }
                applyAlphaKind(byMat[m], byMat[m].texFile);
            }
            // Vertex colour is only multiplied in when the material asks for
            // it: bit 1 of the SCX v3 flags is VertexColorBlend, and NOT ONE
            // of the 449 map materials in this install sets it. Multiplying
            // it in unconditionally is what put black bands along every
            // shoreline -- those vertices carry RGB 0 with alpha 0, unused
            // data that the engine never reads.
            byMat[m].vertexColour = (m < sec.materials.matFlags.size())
                                  && (sec.materials.matFlags[m] & 0x2) != 0;
            // Reflection is a material property; WHAT is reflected comes
            // from the sky's environment map, not from here.
            if (m < sec.materials.reflection.size() && sec.materials.reflection[m] >= 0) {
                byMat[m].reflectAmount = (m < sec.materials.reflectAmount.size())
                                       ? sec.materials.reflectAmount[m] : 1.f;
                // A map material names its OWN environment map - city's
                // `ablak` (Hungarian for window) points at
                // maps\textures\general_env_map.dds. Only when it does not
                // does the sky's env map stand in, which is the case that
                // matters for cars.
                const size_t ri = (size_t)sec.materials.reflection[m];
                if (ri < sec.materials.texturePaths.size()
                    && !sec.materials.texturePaths[ri].empty())
                    byMat[m].texEnv = cachedTexture(texCache, rootStr,
                                                    sec.materials.texturePaths[ri]);
            }
            if (m < sec.materials.illum.size() && sec.materials.illum[m] >= 0)
                byMat[m].texIllum = cachedTexture(
                    texCache, rootStr,
                    sec.materials.texturePaths[(size_t)sec.materials.illum[m]]);
            // The second diffuse layer. The weight is the vertex colour when
            // L2VertexColorBlend (0x1000) is set, or layer 1's own alpha when
            // Layer2BlendByAlpha (0x40) is. 46 of the install's map materials
            // carry a layer 2; city's are its road begin/centre strips, the
            // motorway verge (`autopalyaszele`) and the canal sides.
            if (m < sec.materials.layer2.size() && sec.materials.layer2[m] >= 0) {
                byMat[m].tex2File = cachedTexture(
                    texCache, rootStr,
                    sec.materials.texturePaths[(size_t)sec.materials.layer2[m]]);
                byMat[m].uv2Set = std::min(2, std::max(0, sec.materials.layer2Channel[m]));
                const uint32_t fl = sec.materials.matFlags[m];
                if (fl & 0x40)        byMat[m].layer2Mode = 2;
                else if (fl & 0x1000) byMat[m].layer2Mode = 1;
            }
            byMat[m].uvSet = (m < sec.materials.diffuseChannel.size())
                                 ? std::min(2, std::max(0, sec.materials.diffuseChannel[m])) : 0;
            // Bit 0 of the SCX v3 material flags is AlphaOpacity: the diffuse
            // alpha drives transparency. 15 of city.scy's 108 materials set
            // it, and drawing them opaque is what put dark slabs over the
            // rooflines.
            if (m < sec.materials.matFlags.size() && (sec.materials.matFlags[m] & 1)) {
                byMat[m].blend = true;
                byMat[m].alphaTest = false;
                byMat[m].constantAlpha = sec.materials.matAlpha[m];
            }
        }
        auto addPoly = [&](const MapPoly& p) {
            for (const MapMesh& m : p.meshes) {
                const size_t slot = (m.material >= 0 && (size_t)m.material < byMat.size() - 1)
                                        ? (size_t)m.material : byMat.size() - 1;
                SceneBatch& b = byMat[slot];
                const uint32_t base = (uint32_t)b.verts.size();
                const unsigned char* src = pk->raw.data() + m.fileOffset;
                for (uint32_t v = 0; v < m.vertexCount; v++) {
                    RVertex rv;
                    std::memcpy(rv.pos, src + (size_t)v * 56, 12);
                    std::memcpy(rv.nrm, src + (size_t)v * 56 + 12, 12);
                    std::memcpy(rv.rgba, src + (size_t)v * 56 + 24, 4);
                    std::memcpy(rv.uv, src + (size_t)v * 56 + 32 + b.uvSet * 8, 8);
                    std::memcpy(rv.uv2, src + (size_t)v * 56 + 32 + b.uv2Set * 8, 8);
                    // The colour channel is stored BGRA; swap into RGBA.
                    std::swap(rv.rgba[0], rv.rgba[2]);
                    if (b.vertexColour && rv.rgba[3] != 255) b.vertexAlpha = true;
                    grow(rv.pos);
                    b.verts.push_back(rv);
                }
                const unsigned char* ix = src + (size_t)m.vertexCount * 56;
                for (uint32_t t = 0; t < m.triangleCount; t++) {
                    uint32_t a[3];
                    std::memcpy(a, ix + (size_t)t * 12, 12);
                    if (a[0] >= m.vertexCount || a[1] >= m.vertexCount || a[2] >= m.vertexCount) continue;
                    b.idx.push_back(base + a[0]);
                    b.idx.push_back(base + a[1]);
                    b.idx.push_back(base + a[2]);
                    terrainTris++;
                }
            }
        };
        for (const MapPoly& p : sec.polys) addPoly(p);
        forEachNode(sec.nodes, [&](const MapNode& n) {
            for (const MapPoly& p : n.polys) addPoly(p);
        });
        for (size_t bm = 0; bm < byMat.size(); bm++) {
            SceneBatch& b = byMat[bm];
            if (b.idx.empty()) continue;
            if (b.vertexAlpha && !b.blend) { b.blend = true; b.alphaTest = false; }
            // Where every TRANSLUCENT surface actually is. A blended plane
            // does not write depth and is drawn after the opaque geometry,
            // so one that covers a large area at a height above the ground
            // washes over everything under it - which is what a grey veil
            // over a parked car and a see-through pavement both look like.
            // Terrain batches that ended up with NO TEXTURE. They draw
            // flat white times the daylight tint, which reads as a pale
            // blue slab - the "transparent sidewalk".
            if (getenv("SLRR_NOTEX") && !b.texFile) {
                const std::string& mn3 = bm < sec.materials.names.size()
                                       ? sec.materials.names[bm] : std::string();
                const int di3 = bm < sec.materials.diffuse.size()
                              ? sec.materials.diffuse[bm] : -1;
                std::string rel3 = (di3 >= 0
                    && (size_t)di3 < sec.materials.texturePaths.size())
                    ? sec.materials.texturePaths[(size_t)di3] : std::string();
                float lo3[3] = {1e30f,1e30f,1e30f}, hi3[3] = {-1e30f,-1e30f,-1e30f};
                for (const RVertex& v : b.verts)
                    for (int k = 0; k < 3; k++) {
                        lo3[k] = std::min(lo3[k], v.pos[k]);
                        hi3[k] = std::max(hi3[k], v.pos[k]);
                    }
                std::fprintf(stderr,
                    "  NO TEXTURE %-24s diffuse slot %3d  \"%s\"  %6zu tris"
                    "  x %7.0f..%-7.0f z %7.0f..%-7.0f y %6.1f..%-6.1f\n",
                    mn3.c_str(), di3, rel3.c_str(), b.idx.size() / 3,
                    lo3[0], hi3[0], lo3[2], hi3[2], lo3[1], hi3[1]);
            }
            if (getenv("SLRR_BLEND_EXTENT") && b.blend) {
                float lo2[3] = {1e30f,1e30f,1e30f}, hi2[3] = {-1e30f,-1e30f,-1e30f};
                for (const RVertex& v : b.verts)
                    for (int k = 0; k < 3; k++) {
                        lo2[k] = std::min(lo2[k], v.pos[k]);
                        hi2[k] = std::max(hi2[k], v.pos[k]);
                    }
                const std::string& mn = bm < sec.materials.names.size()
                                      ? sec.materials.names[bm] : std::string();
                const int di2 = bm < sec.materials.diffuse.size()
                              ? sec.materials.diffuse[bm] : -1;
                std::string rel2 = (di2 >= 0
                    && (size_t)di2 < sec.materials.texturePaths.size())
                    ? sec.materials.texturePaths[(size_t)di2] : std::string();
                const char* n2 = std::strrchr(rel2.c_str(), '\\');
                std::fprintf(stderr,
                    "  blended %-22s %-20s %7zu tris  x %7.0f..%-7.0f"
                    " z %7.0f..%-7.0f  y %6.1f..%-6.1f  alpha %.2f\n",
                    mn.c_str(), n2 ? n2 + 1 : rel2.c_str(), b.idx.size() / 3,
                    lo2[0], hi2[0], lo2[2], hi2[2], lo2[1], hi2[1],
                    b.constantAlpha);
            }
            batches.push_back(std::move(b));
        }
    }
    }   // each map pack

    // --- time of day, from the game's own schedule ----------------------
    // java.game.Scene.time2Config(seconds) picks a configuration from the
    // clock, and addSceneElements(config) sets fog, sun, environment map and
    // skydome. Running those two gives the renderer the whole look without a
    // single value written by hand here.
    SceneLook look;
    if (gameHour >= 0.f && sceneLookAt(vm, gameHour, look)) {
        atNight = look.night;
        skyName.clear();                 // the dome's own resource decides
        envName.clear();
        skyR = (uint8_t)((look.fogColour >> 16) & 0xFF);
        skyG = (uint8_t)((look.fogColour >> 8) & 0xFF);
        skyB = (uint8_t)(look.fogColour & 0xFF);
        // The schedule gives a sun DIFFUSE and an AMBIENT, and they are not
        // the same quantity: collapsing both into one scalar made midnight
        // look like late dusk, because night's diffuse (#466285) is nowhere
        // near as dark as its ambient (#07121E). Diffuse drives the
        // directional term, ambient is the floor, and the diffuse colour
        // tints what it lights.
        sunAmbient = lum24(look.sunAmbient);
        sunStrength = lum24(look.sunDiffuse);
        sunTint[0] = ((look.sunDiffuse >> 16) & 0xFF) / 255.f;
        sunTint[1] = ((look.sunDiffuse >> 8) & 0xFF) / 255.f;
        sunTint[2] = (look.sunDiffuse & 0xFF) / 255.f;
        const float mx = std::max(sunTint[0], std::max(sunTint[1], sunTint[2]));
        if (mx > 1e-3f) for (int k = 0; k < 3; k++) sunTint[k] /= mx;
        dayScale = 1.0f;
        illumScale = atNight ? 1.0f : 0.0f;
        std::printf("   %.2f h -> config %d, %s, fog #%06X, sun #%06X, %s\n",
                    gameHour, look.config, look.domeName.c_str(),
                    look.fogColour & 0xFFFFFF, look.sunDiffuse & 0xFFFFFF,
                    atNight ? "lamps on" : "daylight");
    } else if (gameHour >= 0.f) {
        std::printf("   could not run the scene schedule for %.2f h\n", gameHour);
    }

    // --- the lights the world places ------------------------------------
    // A render slot holds any render resource, and a light (kind 13) is one.
    // So the street lighting arrives through the same `render` line as the
    // lamp post it hangs on - with `flags 4`, because a light has no daytime
    // counterpart. The city places 1705 of them.
    std::map<uint32_t, PointLight> lightDefs;
    std::map<uint32_t, std::pair<Glow, uint32_t>> glowDefs;
    for (const RpkPack& p : db.packs()) {
        // Match the basename, not a substring: "MP1_objects.rpk" ends with
        // "objects.rpk" too, and it has no light records at all.
        const char* slash = std::strrchr(p.path.c_str(), '/');
        if (std::strcmp(slash ? slash + 1 : p.path.c_str(), "objects.rpk") != 0) continue;
        for (const RpkEntry& e : p.entries) {
            if (e.kind() != 13) continue;
            // A "fake" light is never handed to the hardware - only its
            // flare and glow are drawn - so it must not light anything.
            // That is the whole point of the type: taillights, the NOS
            // flash and the traffic lamp cost nothing. It still gets a GLOW,
            // which is the entire reason it exists.
            const std::string ty = e.value("type");
            const bool fake = ty.compare(0, 4, "fake") == 0;
            {
                Glow gl;
                float gc[4] = {1, 1, 1, 1};
                const std::string gcs = e.value("lf_glow_color");
                if (std::sscanf(gcs.c_str(), "%f %f %f %f",
                                &gc[0], &gc[1], &gc[2], &gc[3]) == 4)
                    for (int k = 0; k < 3; k++) gl.colour[k] = gc[k + 1];
                const std::string mn = e.value("lf_glow_minsize");
                const std::string mx = e.value("lf_glow_maxsize");
                const std::string sz = e.value("lf_glow_size");
                if (!mn.empty()) gl.minSize = (float)std::atof(mn.c_str());
                if (!mx.empty()) gl.maxSize = (float)std::atof(mx.c_str());
                if (!sz.empty()) {           // the older single-size form
                    gl.maxSize = (float)std::atof(sz.c_str());
                    gl.minSize = gl.maxSize * 0.1f;
                }
                const std::string rg2 = e.value("range");
                if (!rg2.empty()) gl.range = (float)std::atof(rg2.c_str());
                uint32_t ltex = 0;
                const std::string lt = e.value("lf_texture");
                if (!lt.empty()) ltex = (uint32_t)std::strtoul(lt.c_str(), nullptr, 0);
                glowDefs[e.id] = std::make_pair(gl, ltex);
            }
            if (fake) continue;
            PointLight pl;
            // "diffuse a r g b" - alpha first, as everywhere in this format.
            const std::string dif = e.value("diffuse");
            float d[4] = {0, 1, 1, 1};
            if (std::sscanf(dif.c_str(), "%f %f %f %f", &d[0], &d[1], &d[2], &d[3]) == 4)
                for (int k = 0; k < 3; k++) pl.colour[k] = d[k + 1];
            const std::string at = e.value("attenuation");
            std::sscanf(at.c_str(), "%f %f %f", &pl.atten[0], &pl.atten[1], &pl.atten[2]);
            const std::string rg = e.value("range");
            if (!rg.empty()) pl.range = (float)std::atof(rg.c_str());
            pl.strength = lampGain;
            if (ty == "spot") {
                pl.spot = true;
                const std::string dr = e.value("direction");
                std::sscanf(dr.c_str(), "%f %f %f", &pl.dir[0], &pl.dir[1], &pl.dir[2]);
                float L = std::sqrt(pl.dir[0]*pl.dir[0] + pl.dir[1]*pl.dir[1]
                                  + pl.dir[2]*pl.dir[2]);
                if (L > 1e-6f) for (int k = 0; k < 3; k++) pl.dir[k] /= L;
                // theta and phi name the FULL cone angle, in radians.
                const std::string th = e.value("theta");
                const std::string ph = e.value("phi");
                if (!th.empty()) pl.cosInner = std::cos(0.5f * (float)std::atof(th.c_str()));
                if (!ph.empty()) pl.cosOuter = std::cos(0.5f * (float)std::atof(ph.c_str()));
                if (pl.cosOuter > pl.cosInner) std::swap(pl.cosOuter, pl.cosInner);
            }
            lightDefs[e.id] = pl;
        }
        break;
    }
    std::vector<PointLight> worldLights;
    std::vector<Glow> worldGlows;
    // The world's collision, collected only when something is going to
    // drive into it.
    std::vector<WallSeg> worldWalls;

    // --- placed objects -------------------------------------------------
    size_t objTris = 0, placed = 0;
    size_t missingPath = 0, failedLoad = 0, emptyMesh = 0, badDef = 0;
    size_t skDay = 0, skNight = 0, skFlag = 0, skLottery = 0, skVariant = 0,
           skNoMesh = 0;
    std::map<uint32_t,int> badDefIds;
    std::map<std::string,int> variantWhy;
    size_t looseHits = 0;
    std::map<std::string,int> missingNames;
    std::map<uint32_t, ObjectDef> defs;
    std::map<std::string, ScxFile> meshes;
    std::map<uint32_t, std::string> variantMesh;
    std::map<const TextureFile*, SceneBatch> objBatches;
    progress("objects: %zu placements", mf.instances.size());
    size_t instDone = 0;
    for (const auto& mapPart : mapParts) {
    const RpkPack* pk = mapPart.first;
    const MapFile& mf = *mapPart.second;
    // Object ids are pack-relative, so the caches are per pack.
    defs.clear();
    variantMesh.clear();
    for (const MapInstance& inst : mf.instances) {
        if ((instDone++ % 1000) == 0)
            progress("objects %zu/%zu  (%zu textures, %zu dir scans)",
                     instDone, mf.instances.size(), texCache.size(),
                     pathCacheDirScans());
        if (!drawObjects) break;
        auto it = defs.find(inst.gametype);
        if (it == defs.end()) {
            ObjectDef dd;
            if (readObjectDef(db, *pk, inst.gametype, rootStr, dd)) keepTopLod(dd);
            it = defs.emplace(inst.gametype, dd).first;
        }
        const ObjectDef& def = it->second;
        if (!def.ok()) {
            // An instance whose object definition would not read. Silently
            // skipping these is how a city block's ground went missing.
            badDef++;
            badDefIds[inst.gametype]++;
            continue;
        }
        float wm[9];
        yprMatrix(inst.rot, wm);
        bool any = false;
        for (const ObjRenderPart& part : def.parts) {
            if (part.meshResolved.empty()) {
                // No mesh on this slot: it may be a LIGHT rather than a gap.
                if ((part.renderId >> 16) != 0) continue;
                const uint32_t lid = part.renderId & 0xFFFFu;
                if (!atNight) continue;        // lights are night slots
                auto gi2 = glowDefs.find(lid);
                if (gi2 != glowDefs.end()) {
                    Glow gl = gi2->second.first;
                    transformPoint(wm, inst.pos, part.pos, gl.pos);
                    worldGlows.push_back(gl);
                }
                auto li = lightDefs.find(lid);
                if (li == lightDefs.end()) continue;
                PointLight pl = li->second;
                transformPoint(wm, inst.pos, part.pos, pl.pos);
                worldLights.push_back(pl);
                continue;
            }
            // `flags` on a render slot is the TIME-OF-DAY gate, and it is
            // the whole gate: only two values exist anywhere in the install,
            // and they come in matched pairs.
            //
            //     flags 68  the daylight slot
            //     flags 4   the night slot, at the SAME position
            //     (no line) always drawn
            //
            // 54 of 54 slots carrying flags 68 have a flags 4 slot at exactly
            // the same offset, none is unpaired, and the only 8 night slots
            // without a day partner are the 8 that place a LIGHT - which has
            // no daytime counterpart by definition. krthaz02 is the plain
            // case: the day slot names the building, the night slot names
            // krthaz02_night from objects\meshes\_krthaz_selfillum\, the
            // same mesh with its windows lit.
            //
            // So SLRR's night city is fully authored and was simply never
            // being drawn: every flagged slot used to be skipped outright.
            if (part.flags == kFlagsDay && atNight) { skDay++; continue; }
            if (part.flags == kFlagsNight && !atNight) { skNight++; continue; }
            if (part.flags != 0 && part.flags != kFlagsDay
                && part.flags != kFlagsNight && skipFlagged) { skFlag++; continue; }

            // Draw this placement's ticket from the slot's lottery. The
            // engine's own seed is not known, so the draw is a hash of the
            // placement's position: stable for a given building, different
            // between neighbours, which is the behaviour that matters.
            std::string meshPath = part.meshResolved;
            if (!part.variants.empty() && variantsOn) {
                uint32_t hsh = 2166136261u;
                for (int k = 0; k < 3; k++) {
                    uint32_t bits;
                    const float q = std::floor(inst.pos[k] * 16.0f);
                    std::memcpy(&bits, &q, 4);
                    hsh = (hsh ^ bits) * 16777619u;
                }
                hsh ^= (uint32_t)part.renderId * 2654435761u;
                const uint32_t pick = part.variants[hsh % part.variants.size()];
                if (pick == 0) { skLottery++; continue; }   // an empty slot
                if (pick != part.renderId) {
                    // Resolve the chosen variant's own mesh.
                    auto vit = variantMesh.find(pick);
                    if (vit == variantMesh.end()) {
                        std::string mp;
                        const RpkPack* vp = nullptr;
                        const char* why = "ok";
                        const RpkPack& vFrom = def.ownerPack ? *def.ownerPack : *pk;
                        const RpkEntry* ro = db.resolve(vFrom, pick, &vp);
                        if (!ro) why = "variant id does not resolve";
                        else {
                            const std::string mr = ro->value("mesh");
                            // A lottery slot may name a RENDER OBJECT, which
                            // has a `mesh` line, or a MESH ENTRY outright,
                            // whose whole body is its sourcefile. city.rpk's
                            // area_* and water records are the second kind,
                            // and demanding a `mesh` line threw every one of
                            // them away.
                            const RpkEntry* me2 = ro;
                            if (!mr.empty() && vp)
                                me2 = db.resolve(*vp,
                                    (uint32_t)std::strtoul(mr.c_str(), nullptr, 0));
                            if (!me2) why = "mesh id does not resolve";
                            else if (me2->sourceFile().empty())
                                why = "entry has no sourcefile";
                            else {
                                // Only ever treat a .scx/.scy as geometry. An
                                // entry with no `mesh` line may be a TEXTURE
                                // record (city.rpk's falak19_regi.png names a
                                // .dds), and feeding that to the mesh loader -
                                // or worse, letting a basename search answer
                                // it with some unrelated mesh - puts a
                                // building-sized smear where a wall should be.
                                const std::string sfp = me2->sourceFile();
                                std::string ext = sfp.size() > 4
                                    ? sfp.substr(sfp.size() - 4) : std::string();
                                for (char& c : ext) c = (char)std::tolower((unsigned char)c);
                                if (ext != ".scx" && ext != ".scy")
                                    why = "entry is not geometry";
                                else {
                                    mp = resolveAssetLoose(rootStr, sfp, &looseHits);
                                    if (mp.empty())
                                        why = "file is nowhere in the install";
                                    else if (getenv("SLRR_LOOSE_LOG")
                                             && resolveCaseInsensitive(rootStr, sfp).empty())
                                        std::fprintf(stderr,
                                            "   recovered %s -> %s\n",
                                            sfp.c_str(), mp.c_str());
                                }
                            }
                        }
                        if (mp.empty()) {
                            // Group by the record's name stem, so the report
                            // says WHAT is missing rather than how often.
                            std::string stem = ro ? ro->name : std::string("?");
                            while (!stem.empty()
                                   && (std::isdigit((unsigned char)stem.back())
                                       || stem.back() == '_'))
                                stem.pop_back();
                            variantWhy[stem + "*  (" + why + ")"]++;
                        }
                        vit = variantMesh.emplace(pick, mp).first;
                    }
                    if (vit->second.empty()) { skVariant++; continue; }
                    meshPath = vit->second;
                }
            }
            if (meshPath.empty()) { skNoMesh++; missingPath++; missingNames["(unresolved render " + std::to_string(part.renderId) + ")"]++; continue; }
            auto mit = meshes.find(meshPath);
            if (mit == meshes.end()) {
                ScxFile sf;
                std::string e2;
                if (!loadScx(meshPath, sf, &e2)) { failedLoad++; missingNames[meshPath]++; }
                mit = meshes.emplace(meshPath, std::move(sf)).first;
            }
            if (mit->second.meshes.empty()) emptyMesh++;
            float pm[9];
            yprMatrix(part.rot, pm);
            for (const ScxMesh& sm : mit->second.meshes) {
                // The PHYSICS meshes are the world's own collision, shipped
                // beside the visible geometry and skipped by every render
                // path. A planar car model only needs the near-vertical ones,
                // as ground-plane segments with the height band they span.
                if (sm.physics && !playMode.empty() && !sm.verts.empty()
                    && !sm.indices.empty()) {
                    const float zero[3] = {0, 0, 0};
                    for (size_t t = 0; t + 2 < sm.indices.size(); t += 3) {
                        const uint32_t ix[3] = { sm.indices[t], sm.indices[t+1],
                                                 sm.indices[t+2] };
                        if (ix[0] >= sm.verts.size() || ix[1] >= sm.verts.size()
                            || ix[2] >= sm.verts.size()) continue;
                        float w3[3][3];
                        for (int k = 0; k < 3; k++) {
                            float a2[3];
                            transformPoint(pm, part.pos, sm.verts[ix[k]].pos, a2);
                            transformPoint(wm, inst.pos, a2, w3[k]);
                        }
                        // Face normal; a floor is not a wall.
                        const float e1[3] = { w3[1][0]-w3[0][0], w3[1][1]-w3[0][1],
                                              w3[1][2]-w3[0][2] };
                        const float e2[3] = { w3[2][0]-w3[0][0], w3[2][1]-w3[0][1],
                                              w3[2][2]-w3[0][2] };
                        const float nx2 = e1[1]*e2[2] - e1[2]*e2[1];
                        const float ny2 = e1[2]*e2[0] - e1[0]*e2[2];
                        const float nz2 = e1[0]*e2[1] - e1[1]*e2[0];
                        const float nl = std::sqrt(nx2*nx2 + ny2*ny2 + nz2*nz2);
                        if (nl < 1e-6f) continue;
                        if (std::fabs(ny2 / nl) > 0.6f) continue;   // a floor
                        // Its footprint: the longest edge in plan.
                        int bi2 = 0, bj2 = 1; float best2 = -1.f;
                        for (int q = 0; q < 3; q++) {
                            const int q2 = (q + 1) % 3;
                            const float dx2 = w3[q][0] - w3[q2][0];
                            const float dz2 = w3[q][2] - w3[q2][2];
                            const float l2 = dx2*dx2 + dz2*dz2;
                            if (l2 > best2) { best2 = l2; bi2 = q; bj2 = q2; }
                        }
                        if (best2 < 0.04f) continue;         // 20 cm of nothing
                        WallSeg wsg;
                        wsg.x0 = w3[bi2][0]; wsg.z0 = w3[bi2][2];
                        wsg.x1 = w3[bj2][0]; wsg.z1 = w3[bj2][2];
                        wsg.yLo = std::min(std::min(w3[0][1], w3[1][1]), w3[2][1]);
                        wsg.yHi = std::max(std::max(w3[0][1], w3[1][1]), w3[2][1]);
                        worldWalls.push_back(wsg);
                    }
                    (void)zero;
                }
                if (sm.physics || sm.verts.empty() || sm.indices.empty()) continue;
                const TextureFile* tf = nullptr;
                const ScxTexMap& baseSlot = sm.material.baseMap();
                const uint32_t di = baseSlot.index;
                if (baseSlot.present && di < part.texturePaths.size())
                    tf = cachedTexture(texCache, rootStr, part.texturePaths[di]);
                SceneBatch& b = objBatches[tf];
                const uint32_t objFirst = (uint32_t)(b.idx.size() / 3);
                const uint32_t objVert0 = (uint32_t)b.verts.size();
                b.texFile = tf;
                b.tex = tf ? &tf->levels[0].image : nullptr;
                // What this texture's alpha actually holds. Blanket
                // alpha-testing every object was punching holes in every
                // facade in the city.
                applyAlphaKind(b, tf);
                b.vertexColour = false;
                const uint32_t base = (uint32_t)b.verts.size();
                for (const ScxVertex& v : sm.verts) {
                    RVertex rv;
                    float a[3];
                    transformPoint(pm, part.pos, v.pos, a);
                    transformPoint(wm, inst.pos, a, rv.pos);
                    float n0[3] = {v.nrm[0], v.nrm[1], v.nrm[2]}, n1[3];
                    const float zero[3] = {0, 0, 0};
                    transformPoint(pm, zero, n0, n1);
                    transformPoint(wm, zero, n1, rv.nrm);
                    rv.uv[0] = v.uv[0][0];
                    rv.uv[1] = v.uv[0][1];
                    grow(rv.pos);
                    b.verts.push_back(rv);
                }
                for (size_t t = 0; t + 2 < sm.indices.size(); t += 3) {
                    const uint32_t a0 = sm.indices[t], a1 = sm.indices[t+1], a2 = sm.indices[t+2];
                    if (a0 >= sm.verts.size() || a1 >= sm.verts.size() || a2 >= sm.verts.size()) continue;
                    b.idx.push_back(base + a0);
                    b.idx.push_back(base + a1);
                    b.idx.push_back(base + a2);
                    objTris++;
                }
                // The sphere around what this mesh just added.
                {
                    const uint32_t nTri = (uint32_t)(b.idx.size() / 3) - objFirst;
                    if (nTri) {
                        float lo2[3] = {1e30f, 1e30f, 1e30f};
                        float hi2[3] = {-1e30f, -1e30f, -1e30f};
                        for (size_t q = objVert0; q < b.verts.size(); q++)
                            for (int k = 0; k < 3; k++) {
                                lo2[k] = std::min(lo2[k], b.verts[q].pos[k]);
                                hi2[k] = std::max(hi2[k], b.verts[q].pos[k]);
                            }
                        SceneBatch::ObjRange orr;
                        orr.first = objFirst;
                        orr.count = nTri;
                        float rr = 0.f;
                        for (int k = 0; k < 3; k++) {
                            orr.c[k] = (lo2[k] + hi2[k]) * 0.5f;
                            const float h = (hi2[k] - lo2[k]) * 0.5f;
                            rr += h * h;
                        }
                        orr.r = std::sqrt(rr);
                        b.objects.push_back(orr);
                    }
                }
                any = true;
            }
        }
        if (any) placed++;
    }
    }   // each map pack
    for (auto& kv : objBatches)
        if (!kv.second.idx.empty()) batches.push_back(std::move(kv.second));
    if (looseHits)
        std::printf("   stale asset paths recovered by basename: %zu\n", looseHits);
    std::printf("   parts skipped: day %zu, night %zu, flag-gate %zu,"
                " lottery-empty %zu, variant-unresolved %zu, no-mesh %zu\n",
                skDay, skNight, skFlag, skLottery, skVariant, skNoMesh);
    if (!variantWhy.empty()) {
        std::printf("   variants that resolved to nothing:\n");
        size_t sv = 0;
        for (const auto& kv : variantWhy) {
            if (sv++ >= 16) { std::printf("      ...\n"); break; }
            std::printf("      x%-5d %s\n", kv.second, kv.first.c_str());
        }
    }
    if (badDef) {
        std::printf("   instances with NO OBJECT DEFINITION: %zu of %zu"
                    " (%zu distinct ids)\n",
                    badDef, mf.instances.size(), badDefIds.size());
        size_t sh = 0;
        for (const auto& kv : badDefIds) {
            if (sh++ >= 14) { std::printf("      ...\n"); break; }
            const RpkPack* wp = nullptr;
            const RpkEntry* ee = db.resolve(*pk, kv.first, &wp);
            std::printf("      id %#010x  x%-5d  %-24s %s\n", kv.first,
                        kv.second, ee ? ee->name.c_str() : "(unresolved)",
                        ee ? ee->sourceFile().c_str() : "");
        }
    }
    if (missingPath || failedLoad || emptyMesh) {
        std::printf("   placements with NO MESH: %zu unresolved path, %zu"
                    " failed to load, %zu loaded empty\n",
                    missingPath, failedLoad, emptyMesh);
        size_t shown = 0;
        for (const auto& kv : missingNames) {
            if (shown++ >= 12) { std::printf("      ...\n"); break; }
            std::printf("      %-60s x%d\n", kv.first.c_str(), kv.second);
        }
    }

    if (lo[0] > hi[0]) { std::printf("nothing to draw\n"); return 1; }
    float centre[3];
    for (int k = 0; k < 3; k++) centre[k] = (lo[k] + hi[k]) * 0.5f;
    const float span = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});

    if (!haveCam) {
        if (mode == "street") {
            // Stand on an actual road. The map's traffic network gives the
            // centreline, so the camera sits where a car would and looks
            // along the lane rather than at an arbitrary patch of ground.
            std::string base = mapBasename(want);
            const size_t dot = base.find_last_of('.');
            if (dot != std::string::npos) base = base.substr(0, dot);
            const std::string trc = resolveCaseInsensitive(
                rootStr, "maps/" + base + "/ai/" + base + ".trc");
            GroundNet& net = groundNet();
            std::string gerr;
            bool onRoad = false;
            if (!trc.empty() && net.loadTrc(trc, &gerr)) {
                // city.trc covers city2 as well, so a road has to be inside
                // THIS pack's terrain to be worth standing on -- and of
                // those, the interesting one is where the buildings are, so
                // pick the road nearest the centroid of the placements.
                float hub[3] = {centre[0], centre[1], centre[2]};
                if (!mf.instances.empty()) {
                    double sx = 0, sy = 0, sz = 0;
                    for (const MapInstance& in2 : mf.instances) {
                        sx += in2.pos[0]; sy += in2.pos[1]; sz += in2.pos[2];
                    }
                    hub[0] = (float)(sx / (double)mf.instances.size());
                    hub[1] = (float)(sy / (double)mf.instances.size());
                    hub[2] = (float)(sz / (double)mf.instances.size());
                }
                const RoadPath* best = nullptr;
                float bestD = 1e30f;
                for (const RoadPath& rp : net.paths) {
                    if (rp.length < 40.f) continue;
                    const GVec& m = rp.pts[rp.pts.size() / 2];
                    if (m.x < lo[0] || m.x > hi[0] || m.z < lo[2] || m.z > hi[2]) continue;
                    if (m.y < lo[1] - 5.f || m.y > hi[1]) continue;
                    const float dd = (m.x - hub[0]) * (m.x - hub[0])
                                   + (m.z - hub[2]) * (m.z - hub[2]);
                    if (dd < bestD) { bestD = dd; best = &rp; }
                }
                if (best && best->pts.size() >= 2) {
                    const size_t i = best->pts.size() / 3;
                    const GVec& a = best->pts[i];
                    const GVec& b = best->pts[i + 1 < best->pts.size() ? i + 1 : i];
                    eye[0] = a.x; eye[1] = a.y + 1.6f; eye[2] = a.z;
                    float d[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
                    const float l = std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
                    if (l > 1e-3f) { d[0] /= l; d[1] /= l; d[2] /= l; }
                    at[0] = a.x + d[0] * 200.f;
                    at[1] = a.y + 1.2f;
                    at[2] = a.z + d[2] * 200.f;
                    onRoad = true;
                    std::printf("   standing on the traffic network (%zu paths loaded)\n",
                                net.paths.size());
                }
            }
            if (!onRoad) {
                eye[0] = centre[0];
                eye[1] = lo[1] + 2.0f;
                eye[2] = centre[2] - span * 0.22f;
                at[0] = centre[0];
                at[1] = lo[1] + 2.0f;
                at[2] = centre[2] + span * 0.5f;
            }
            fov = 65.0f;
        } else {
            eye[0] = centre[0] - span * 0.55f;
            eye[1] = lo[1] + span * 0.42f;
            eye[2] = centre[2] - span * 0.55f;
            at[0] = centre[0];
            at[1] = centre[1];
            at[2] = centre[2];
        }
    }

    // --- traffic ---------------------------------------------------------
    // Placed AFTER the camera, because the cars have to be spawned around it:
    // 300 cars over 375 km of road is one car every 1.25 km, so a street view
    // sees none of them. The engine keeps its traffic near the player for the
    // same reason.
    // Hosting the career: the population belongs round the player's car.
    if (gCityHost && gCityHost->haveStart)
        for (int k = 0; k < 3; k++) eye[k] = gCityHost->startPos[k] + (k == 1 ? 1.6f : 0.f);
    std::map<CarBatchKey, SceneBatch> trafficBatches;
    // Hoisted out of the traffic block so the play loop can keep stamping
    // them. Baked once into static batches they are parked cars, which is
    // what the city has had until now: the fleet was simulated in its own
    // harness and frozen in the playable scene.
    std::vector<Car> trafficFleet;
    std::map<std::string, ScxFile> trafficMesh;
    // Same for the crowd: stamped once they are statues, and they were.
    std::vector<PedModel> pedModels;
    size_t trafficDrawn = 0, trafficTris = 0;
    if (trafficCars > 0) {
        // `want` is the pack name, which may carry the .rpk suffix; the ai
        // directory is named after the map, not the file.
        std::string mapName = want;
        if (mapName.size() > 4
            && mapName.compare(mapName.size() - 4, 4, ".rpk") == 0)
            mapName.resize(mapName.size() - 4);
        const std::string trc = rootStr + "/maps/" + mapName + "/ai/"
                              + mapName + ".trc";
        std::string terr;
        if (!groundNet().loadTrc(trc, &terr)) {
            std::printf("   traffic: no road network at %s (%s)\n",
                        trc.c_str(), terr.c_str());
        } else {
            TrafficSim& sim = trafficSim();
            sim.clear();
            sim.bind(groundNet());
            sim.spawnNear(eye, trafficRadius, trafficCars, 0, 0, 7.f, 14.f);
            const int warmSteps = (int)(trafficWarm / 0.1f);
            for (int k = 0; k < warmSteps; k++) sim.step(0.1f);

            // Each model built once and stamped wherever it is needed.
            std::vector<std::string> wantCars;
            for (size_t p0 = 0; p0 <= trafficCarName.size(); ) {
                const size_t c0 = trafficCarName.find(',', p0);
                const std::string one = trafficCarName.substr(
                    p0, c0 == std::string::npos ? std::string::npos : c0 - p0);
                if (!one.empty()) wantCars.push_back(one);
                if (c0 == std::string::npos) break;
                p0 = c0 + 1;
            }
            std::vector<Car>& fleet = trafficFleet;
            const std::vector<CarEntry> allCars = findCars(db);
            for (const std::string& nm : wantCars) {
                const CarEntry* pick = nullptr;
                for (const CarEntry& ce2 : allCars)
                    if (ce2.name.find(nm) != std::string::npos) { pick = &ce2; break; }
                if (!pick) continue;
                Car one;
                std::string cerr;
                if (buildCar(db, *pick->pack, pick->id, rootStr, one, &cerr, &vm)
                    && !one.pieces.empty())
                    fleet.push_back(std::move(one));
            }
            if (fleet.empty())
                std::printf("   traffic: none of %s built\n", trafficCarName.c_str());
            else {
                std::map<std::string, ScxFile>& tmesh = trafficMesh;
                std::string fleetNames;
                for (const Car& f : fleet)
                    fleetNames += (fleetNames.empty() ? "" : ", ") + f.name;
                // Both the ride height and the stamping itself are shared
                // with the play loop; see stampCarAt.
                CarStamp cs{ &tmesh, &texCache };
                const std::function<void(const float*)> growFn =
                    [&](const float* q) { grow(q); };
                // When the play loop is going to run, the fleet is
                // stamped every frame instead, because it MOVES.
                for (const TrafficCar& tc : (playMode.empty() ? sim.cars
                                             : std::vector<TrafficCar>())) {
                    const size_t fi = (size_t)tc.id % fleet.size();
                    const float cpos[3] = { tc.pos[0], tc.pos[1], tc.pos[2] };
                    // Traffic is a FLEET, so the palette index comes from the
                    // car's own id and the street gets sixteen different
                    // Erbilacs instead of sixteen of the same one.
                    const size_t n = stampCarAt(fleet[fi], cpos, tc.yaw,
                                                (int)((uint32_t)tc.id), cs,
                                                trafficBatches, &growFn);
                    trafficTris += n;
                    if (n) trafficDrawn++;
                }
                if (playMode.empty())
                    std::printf("   traffic: %zu cars within %.0f m (%s),"
                                " %zu triangles\n",
                                trafficDrawn, trafficRadius, fleetNames.c_str(),
                                trafficTris);
                else
                    std::printf("   traffic: %zu cars on the network (%s),"
                                " stamped per frame\n",
                                sim.cars.size(), fleetNames.c_str());
            }
        }
    }
    for (auto& kv : trafficBatches)
        if (!kv.second.idx.empty()) batches.push_back(std::move(kv.second));

    // --- pedestrians -----------------------------------------------------
    // The walk cells are small, so these spawn on whatever pavement is near
    // the camera. The meshes are skinned to their walk (skeleton.h): each
    // pedestrian is posed at its own point of the loop, which advances with
    // the distance it covers.
    size_t pedsDrawn = 0, pedTris = 0;
    if (pedCount > 0) {
        std::string mapName = want;
        if (mapName.size() > 4
            && mapName.compare(mapName.size() - 4, 4, ".rpk") == 0)
            mapName.resize(mapName.size() - 4);
        const std::string wpath = rootStr + "/maps/" + mapName + "/ai/"
                                + mapName + ".walk";
        std::string werr;
        if (!walkNet().load(wpath, &werr)) {
            std::printf("   pedestrians: no walkable mesh (%s)\n", werr.c_str());
        } else {
            PedSim& ps = pedSim();
            ps.clear();
            ps.bind(walkNet());
            // SLRR_PED_RADIUS: spawn the crowd within that many metres and
            // keep it there (for looking at them up close).
            static const float kPedR = getenv("SLRR_PED_RADIUS") ? (float)std::atof(getenv("SLRR_PED_RADIUS")) : 0.f;
            ps.spawnNear(eye, kPedR > 0.f ? kPedR : trafficRadius, pedCount);
            for (int k = 0; k < 60; k++) ps.step(0.1f);

            // The decoder puts the walk height at the slab floor plus 2.5 m,
            // which is right to a few centimetres everywhere. Here there is
            // real geometry to stand on, so refine it: take the highest
            // triangle inside the cell's own slab, which is the surface the
            // cell describes and never a bridge deck or a floor above. That
            // also follows a sloped pavement, which one height per cell
            // cannot.
            auto groundAt = [&](float gx, float gz, float lo, float hi,
                                float* outY) {
                float best = -1e30f;
                for (const SceneBatch& b : batches) {
                    for (size_t t = 0; t + 2 < b.idx.size(); t += 3) {
                        const float* A = b.verts[b.idx[t]].pos;
                        const float* B = b.verts[b.idx[t+1]].pos;
                        const float* C = b.verts[b.idx[t+2]].pos;
                        const float mnx = std::min(A[0], std::min(B[0], C[0]));
                        if (gx < mnx) continue;
                        const float mxx = std::max(A[0], std::max(B[0], C[0]));
                        if (gx > mxx) continue;
                        const float mnz = std::min(A[2], std::min(B[2], C[2]));
                        if (gz < mnz) continue;
                        const float mxz = std::max(A[2], std::max(B[2], C[2]));
                        if (gz > mxz) continue;
                        const float mxy = std::max(A[1], std::max(B[1], C[1]));
                        if (mxy < best || mxy < lo) continue;
                        // Barycentric test in the xz plane.
                        const float v0x = C[0]-A[0], v0z = C[2]-A[2];
                        const float v1x = B[0]-A[0], v1z = B[2]-A[2];
                        const float v2x = gx -A[0], v2z = gz -A[2];
                        const float d00 = v0x*v0x + v0z*v0z;
                        const float d01 = v0x*v1x + v0z*v1z;
                        const float d02 = v0x*v2x + v0z*v2z;
                        const float d11 = v1x*v1x + v1z*v1z;
                        const float d12 = v1x*v2x + v1z*v2z;
                        const float den = d00*d11 - d01*d01;
                        if (std::fabs(den) < 1e-12f) continue;
                        const float u = (d11*d02 - d01*d12) / den;
                        const float v = (d00*d12 - d01*d02) / den;
                        if (u < 0 || v < 0 || u + v > 1) continue;
                        const float y = A[1] + u*(C[1]-A[1]) + v*(B[1]-A[1]);
                        if (y >= lo && y <= hi && y > best) best = y;
                    }
                }
                if (best < -1e29f) return false;
                *outY = best;
                return true;
            };
            size_t landed = 0;
            double deltaSum = 0;
            for (Pedestrian& pd : ps.peds) {
                const WalkCell& wc = walkNet().cells[(size_t)pd.cell];
                float gy = 0;
                if (groundAt(pd.pos[0], pd.pos[2], wc.box[1] - 1.f,
                             wc.box[1] + 3.2f, &gy)) {
                    deltaSum += gy - pd.pos[1];
                    pd.pos[1] = gy;
                    landed++;
                }
            }
            if (getenv("SLRR_PED_DEBUG"))
                std::fprintf(stderr, "   ped ground: %zu/%zu landed,"
                             " mean lift %.2f m\n", landed, ps.peds.size(),
                             landed ? deltaSum / (double)landed : 0.0);

            // One mesh per model, paired with its skin by name.
            static const char* kModels[][2] = {
                {"humans/pedestrians/meka_walk.SCX",    "humans/pedestrians/Meka.dds"},
                {"humans/pedestrians/kim_walk.SCX",     "humans/pedestrians/kim.dds"},
                {"humans/pedestrians/hooley_walk.SCX",  "humans/pedestrians/Hooley.dds"},
                {"humans/pedestrians/gambler_walk.SCX", "humans/pedestrians/Gambler.dds"},
                {"humans/pedestrians/kilos_walk.SCX",   "humans/pedestrians/kilos.dds"},
                {"humans/pedestrians/golgoth_walk.SCX", "humans/pedestrians/golgoth.dds"},
            };
            std::vector<PedModel>& models = pedModels;
            for (const auto& m : kModels) {
                PedModel pm;
                const std::string mp = resolveCaseInsensitive(rootStr, m[0]);
                std::string e4;
                if (mp.empty() || !loadScx(mp, pm.mesh, &e4)) continue;
                {
                    const std::string base = mp.substr(0, mp.size() - 4);
                    std::string sk = resolveCaseInsensitive(rootStr, std::string(m[0]).substr(0, std::strlen(m[0]) - 4) + ".skl");
                    std::string an = resolveCaseInsensitive(rootStr, std::string(m[0]).substr(0, std::strlen(m[0]) - 4) + ".matrixdata");
                    if (sk.empty()) sk = base + ".skl";
                    if (an.empty()) an = base + ".matrixdata";
                    if (pm.rig.bind(skeletonCached(sk), animClipCached(an)))
                        std::printf("   ped rig %s: %zu bones, %.1f s loop, walks %.2f m/s\n",
                                    m[0], pm.rig.skel->bones.size(), pm.rig.clip->duration,
                                    pm.rig.naturalSpeed);
                    else pm.rig = Rig();
                }
                const std::string tp = resolveCaseInsensitive(rootStr, m[1]);
                if (!tp.empty()) {
                    auto it = texCache.find(tp);
                    if (it == texCache.end()) {
                        TextureFile t2; std::string e5;
                        if (loadTexture(tp, t2, &e5)) buildMipChain(t2);
                        it = texCache.emplace(tp, std::move(t2)).first;
                    }
                    if (it->second.ok()) pm.tex = &it->second;
                }
                if (getenv("SLRR_PED_DEBUG")) {
                    float lo2[3]={1e9f,1e9f,1e9f}, hi2[3]={-1e9f,-1e9f,-1e9f};
                    size_t nv=0;
                    for (const ScxMesh& sm : pm.mesh.meshes) {
                        if (sm.physics) continue;
                        for (const ScxVertex& v : sm.verts) {
                            nv++;
                            for (int q=0;q<3;q++){ lo2[q]=std::min(lo2[q],v.pos[q]);
                                                   hi2[q]=std::max(hi2[q],v.pos[q]); }
                        }
                    }
                    std::fprintf(stderr, "   ped model %s: %zu meshes %zu verts"
                        " bounds (%.2f %.2f %.2f)-(%.2f %.2f %.2f) tex=%d\n",
                        m[0], pm.mesh.meshes.size(), nv,
                        lo2[0],lo2[1],lo2[2],hi2[0],hi2[1],hi2[2], pm.tex?1:0);
                }
                models.push_back(std::move(pm));
            }
            if (getenv("SLRR_PED_DEBUG")) {
                std::fprintf(stderr, "   eye (%.1f %.1f %.1f)\n",
                             eye[0], eye[1], eye[2]);
                size_t n8 = 0;
                for (const Pedestrian& pd : ps.peds) {
                    if (n8++ >= 8) break;
                    const WalkCell& wc = walkNet().cells[(size_t)pd.cell];
                    std::fprintf(stderr, "   ped %zu cell idx %d id %d pos"
                                 " (%.1f %.1f %.1f) box y %.2f..%.2f\n",
                                 n8, pd.cell, wc.id, pd.pos[0], pd.pos[1],
                                 pd.pos[2], wc.box[1], wc.box[4]);
                }
            }
            if (models.empty()) {
                std::printf("   pedestrians: no models loaded\n");
            } else {
                std::map<CarBatchKey, SceneBatch> pedBatches;
                const std::function<void(const float*)> growP =
                    [&](const float* q) { grow(q); };
                // In the play loop they are stamped every frame instead,
                // because they WALK.
                if (playMode.empty())
                    pedTris = stampPedsInto(models, ps.peds, pedBatches, &growP,
                                            eye[0], eye[2], 0.f, &pedsDrawn);
                for (auto& kv : pedBatches)
                    if (!kv.second.idx.empty()) batches.push_back(std::move(kv.second));
                float nearest = 1e9f;
                for (const Pedestrian& pd : ps.peds) {
                    const float dx = pd.pos[0]-eye[0], dz = pd.pos[2]-eye[2];
                    const float dd = std::sqrt(dx*dx + dz*dz);
                    if (dd < nearest && getenv("SLRR_PED_DEBUG"))
                        std::fprintf(stderr, "   nearer ped id %d at (%.2f %.2f %.2f) yaw %.2f\n",
                                     pd.id, pd.pos[0], pd.pos[1], pd.pos[2], pd.yaw);
                    nearest = std::min(nearest, dd);
                }
                if (playMode.empty())
                    std::printf("   pedestrians: %zu on %zu cells, %zu models,"
                                " %zu triangles (nearest %.0f m)\n",
                                pedsDrawn, walkNet().cells.size(), models.size(),
                                pedTris, nearest > 1e8f ? -1.f : nearest);
                else
                    std::printf("   pedestrians: %zu on %zu cells, %zu models,"
                                " stamped per frame (nearest %.0f m)\n",
                                ps.peds.size(), walkNet().cells.size(),
                                models.size(), nearest > 1e8f ? -1.f : nearest);
            }
        }
    }

    Framebuffer fb;
    fb.resize(W, H);

    // --- one frame, from one camera --------------------------------------
    //
    // Everything above builds the city once; this draws it. It was a straight
    // run of statements writing a single PNG, and is a lambda now only so the
    // play loop can call it thirty times a second with a moving camera and
    // the cars of the moment. `cull` is what makes that affordable: with a
    // TriGrid per batch a frame submits the few thousand triangles around the
    // camera instead of the city's whole 1.5 million.
    std::vector<TriGrid> grids;
    std::vector<uint32_t> cullIdx;
    // The parallel draw path's scratch. mats must not reallocate once items
    // point into it, so it is reserved once and reused.
    struct Pend { size_t off, cnt; const SceneBatch* b; size_t mi; bool culled; };
    std::vector<Pend> pend;
    std::vector<Material> mats;
    std::vector<DrawItem> items;
    size_t glowsDrawn = 0;
    size_t lastObjsKept = 0;
    bool chatty = true;
    RasterStats st;
    double skyMs = 0, batchMs = 0, glowMs = 0, clearMs = 0;
    double lightMs = 0, envMs = 0, domeMs = 0;
    auto nowS = []() {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
    };
    // The lamps a car is showing this frame: real spots that light the road,
    // and the fake ones that are only a glow.
    std::vector<PointLight> carSpots;
    std::vector<Glow> carGlows;
    // A lit lamp lens emits; it is not lit by anything, so it gets a light
    // of its own that the hour never dims.
    Light selfLit;
    selfLit.strength = 0.f;
    selfLit.ambient = 1.f;
    // What the last software frame actually used, so --glview can replay that
    // same frame on the card. Replaying it is the whole point: a GL render set
    // up independently would differ for a dozen uninteresting reasons, and the
    // only question worth asking is whether the SHADER agrees with the fill
    // loop given identical inputs. The light vectors are copied because the
    // originals are locals inside drawFrame.
    struct FrameRecord {
        Mat4 mvp;
        float eye[3] = {0, 0, 0};
        LookParams look;
        Light lit, unlit, selfLit;
        std::vector<PointLight> points, spots;
        uint8_t clear[3] = {0, 0, 0};
        bool valid = false;
        void repoint() {
            lit.points = unlit.points = points.empty() ? nullptr : points.data();
            lit.pointCount = unlit.pointCount = points.size();
            lit.spots = unlit.spots = spots.empty() ? nullptr : spots.data();
            lit.spotCount = unlit.spotCount = spots.size();
        }
    } lastFrame;
    struct SkyRecord {
        const RVertex* verts = nullptr; size_t vcount = 0;
        const uint32_t* idx = nullptr;  size_t icount = 0;
        Mat4 mvp;
        const TextureFile* tex = nullptr;
    } lastSky;
    // Non-null when the frame is to be drawn on the card instead. drawFrame
    // still does everything that is not rasterising - culling is skipped
    // (GL draws the lot), but the lights, the sky geometry and the glow list
    // are all worked out exactly as before, because the hardware path is a
    // different rasteriser, not a different renderer.
    GlRenderer* glr = nullptr;
    // Sun shadows (shadow.h): the placed objects and the cars, cast onto
    // whatever the frame drew. Software path only for now.
    SunShadow sunShadow;
    const bool sunShadowsOn = !getenv("SLRR_NO_SUNSHADOW");
    double shadowMs = 0.0;
    auto drawFrame = [&](const float* eye, const float* at,
                         const std::vector<SceneBatch>* extra,
                         bool cull, float viewFar) {
        size_t submitted = 0;
        size_t objsKept = 0;
        double ts0 = nowS();
        if (cull) {
            cullIdx.clear();
            pend.clear();
            mats.clear();
            mats.reserve(batches.size() * 2 + 64);
        }
        // SLRR_CLEAR=r,g,b paints the background a colour nothing in the
        // scene uses, so a HOLE in the geometry is unmistakable. The city's
        // pale blue slabs along the foot of its buildings turned out to be
        // exactly the sky colour, which is what a hole looks like when the
        // sky is blue.
        if (const char* cc = getenv("SLRR_CLEAR")) {
            int cr = 255, cg = 0, cb = 255;
            std::sscanf(cc, "%d,%d,%d", &cr, &cg, &cb);
            fb.clear((uint8_t)cr, (uint8_t)cg, (uint8_t)cb);
        } else if (!glr)
        fb.clear(skyR, skyG, skyB);
        clearMs += (nowS() - ts0) * 1000.0; ts0 = nowS();
        LookParams look2;
        look2.illumScale = illumScale;
        look2.dayScale = dayScale;
        for (int k = 0; k < 3; k++) look2.sunTint[k] = sunTint[k];
        look2.reflectGain = reflectGain;
        look2.layer2Invert = layer2Invert;
        look2.noVertexColour = noVertexColour;
        const float up[3] = {0, 1, 0};
        // The far plane is the SAME in play as in a still. Pulling it in to
        // the cull distance looked like a saving and was not: nothing in the
        // rasteriser reads the projected z - depth is 1/w - so a short far
        // plane buys nothing, and it drags the skydome in with it. See
        // want2 below for what that cost.
        const float farPlane = playClipFar > 0.f ? playClipFar
                                                 : span * 4.0f + 500.0f;
        const Mat4 mvp = perspective(fov, (float)W / (float)H, 0.25f, farPlane)
                       * lookAt(eye, at, up);

        // Terrain already carries baked lighting in its vertex colour, so it is
        // drawn unlit; object meshes have none, so they get a directional term.
        Light lit;
        Light unlit;
        unlit.strength = 0.0f;
        unlit.ambient = 1.0f;
        // Only the lamps near the camera can reach anything on screen, and
        // testing 1705 of them per vertex would cost more than it shows. The
        // shipped street lamp is (1.0, 0.03, 0.0) over 500 m, which is already
        // down to a few percent by 300 m.
        //
        // Direct3D 9's fixed-function pipeline takes EIGHT simultaneous lights,
        // so the engine cannot have lit a scene with more than that at once
        // either - and summing 436 street lamps with the shipped attenuation
        // (1.0, 0.03, 0.0) blows every surface to white, which is what happens
        // if you forget the limit. Nearest eight, as the hardware would.
        std::vector<PointLight> nearLights;
        if (atNight) {
            std::vector<std::pair<float, const PointLight*>> cand;
            for (const PointLight& pl : worldLights) {
                const float dx = pl.pos[0] - eye[0], dy = pl.pos[1] - eye[1],
                            dz = pl.pos[2] - eye[2];
                const float d2 = dx*dx + dy*dy + dz*dz;
                if (d2 < pl.range * pl.range) cand.emplace_back(d2, &pl);
            }
            std::sort(cand.begin(), cand.end(),
                      [](const std::pair<float, const PointLight*>& a,
                         const std::pair<float, const PointLight*>& b) {
                          return a.first < b.first; });
            for (size_t i = 0; i < cand.size() && i < 8; i++)
                nearLights.push_back(*cand[i].second);
            if (chatty) {
                std::printf("   placed lights %zu, in range %zu, lit by the nearest %zu\n",
                            worldLights.size(), cand.size(), nearLights.size());
                if (!cand.empty())
                    std::printf("      nearest at %.1f m, lamp gain %.2f\n",
                                std::sqrt(cand[0].first), lampGain);
            }
            lit.points = unlit.points = nearLights.data();
            lit.pointCount = unlit.pointCount = nearLights.size();
        }
        // Headlights: the shipped racer record, aimed where the camera looks.
        // racers.rpk 0x0008 is `type spot`, range 250, theta 1.896 / phi 2.020,
        // and it carries the two beam textures. This is what a car will hand the
        // renderer once cars are placed, so it is wired the same way now.
        std::vector<PointLight> spotLights;
        static TextureFile attHTex, attVTex;
        if (headlights) {
            PointLight hl;
            hl.spot = true;
            hl.range = 250.f;
            hl.strength = headGain;
            for (int k = 0; k < 3; k++) hl.colour[k] = 1.0f;
            hl.atten[0] = 1.0f; hl.atten[1] = 0.03f; hl.atten[2] = 0.f;
            hl.cosInner = std::cos(0.5f * 1.896f);
            hl.cosOuter = std::cos(0.5f * 2.020f);
            float d[3] = {at[0] - eye[0], at[1] - eye[1], at[2] - eye[2]};
            const float dl = std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
            for (int k = 0; k < 3; k++) hl.dir[k] = dl > 1e-5f ? d[k] / dl : 0.f;
            // A headlight is aimed DOWN. Horizontal and the beam grazes the road
            // all the way to the horizon, spreading over so much surface that it
            // never forms a pool; the N.L term alone kills it. `headtilt` is the
            // depression in degrees.
            {
                const float t = headTilt * 3.14159265f / 180.0f;
                const float ch = std::cos(t), sh2 = std::sin(t);
                float flat[3] = {hl.dir[0], 0.f, hl.dir[2]};
                const float fl = std::sqrt(flat[0]*flat[0] + flat[2]*flat[2]);
                if (fl > 1e-5f) {
                    flat[0] /= fl; flat[2] /= fl;
                    hl.dir[0] = flat[0] * ch; hl.dir[2] = flat[2] * ch;
                    hl.dir[1] = -sh2;
                }
            }
            // Sit them at bumper height, a little ahead of the eye.
            for (int k = 0; k < 3; k++) hl.pos[k] = eye[k] + hl.dir[k] * 2.0f;
            hl.pos[1] = eye[1] - 0.6f;
            std::string he;
            const std::string beams = rootStr + "/cars/racers/textures/light_beams/";
            if (loadTexture(beams + "attH.dds", attHTex, &he)) {
                buildMipChain(attHTex);
                hl.attH = &attHTex.levels[0].image;
            }
            if (loadTexture(beams + "attV.ptx", attVTex, &he)) {
                buildMipChain(attVTex);
                hl.attV = &attVTex.levels[0].image;
            }
            prepareSpot(hl);
            spotLights.push_back(hl);
            std::printf("   headlights: beam textures %s / %s, gain %.2f\n",
                        hl.attH ? "attH" : "(none)", hl.attV ? "attV" : "(none)",
                        headGain);
            lit.spots = unlit.spots = spotLights.data();
            lit.spotCount = unlit.spotCount = spotLights.size();
        }

        // The environment map that goes with the sky. maps\skydome\envmaps
        // carries one per sky and one per garage, which is the whole answer to
        // "what does a reflective surface reflect": the time of day decides.
        lightMs += (nowS() - ts0) * 1000.0; ts0 = nowS();
        static TextureFile envTex;
        const Image* envImage = nullptr;
        if (!skyName.empty() || !envName.empty() || look.ok) {
            static const std::pair<const char*, const char*> kEnvFor[] = {
                {"am_01", "Am_01_envmap"},       {"am_02", "Am_02_envmap"},
                {"am_03", "AM_03_envmap"},       {"cloudy_day01", "Cloudy_day01_envmap"},
                {"dawn_01", "Dawn_01_envmap"},   {"dawn_02", "Dawn_02_envmap"},
                {"dawn_03", "Dawn_03_envmap"},   {"dawn_04", "Dawn_04_envmap"},
                {"dusk_01", "Dusk_01_evmap"},    {"dusk_02", "Dusk_02_evmap"},
                {"dusk_03", "Dusk_03_envmap"},   {"dusk_04", "Dusk_04_envmap"},
                {"dusk_05", "Dusk_05_envmap"},   {"Morning_01", "Morning_01_envmap"},
                {"night_01", "Night_01_envmap"}, {"stary_night_02", "Stary_sky_envmap"},
            };
            std::string envFile = envName;
            if (envFile.empty() && look.ok) {
                for (const RpkPack& p : db.packs()) {
                    if (p.path.find("skydome.rpk") == std::string::npos) continue;
                    if (const RpkEntry* e = p.byId(look.envId)) {
                        const std::string sf = e->sourceFile();
                        const size_t sl = sf.find_last_of("\\/");
                        std::string base = sl == std::string::npos ? sf : sf.substr(sl + 1);
                        const size_t dot = base.find_last_of('.');
                        if (dot != std::string::npos) base = base.substr(0, dot);
                        envFile = base;
                    }
                    break;
                }
            }
            if (envFile.empty())
                for (const auto& kv : kEnvFor)
                    if (skyName == kv.first) { envFile = kv.second; break; }
            if (envFile.empty()) envFile = "General_envMap2";
            std::string ee;
            const std::string envPath = rootStr + "/maps/skydome/envmaps/" + envFile + ".dds";
            // Decoded ONCE. --play draws this frame after frame, and
            // re-decoding a DXT3 env map every time is pure waste.
            static std::string envLoaded;
            static bool envOk = false;
            if (envLoaded != envPath) {
                envLoaded = envPath;
                envOk = loadTexture(envPath, envTex, &ee);
                if (envOk) buildMipChain(envTex);
                if (envOk)
                    std::printf("   env map %s (%ux%u %s)\n", envFile.c_str(),
                                envTex.width, envTex.height, envTex.format.c_str());
                else
                    std::printf("   env map %s: %s\n", envFile.c_str(), ee.c_str());
            }
            if (envOk) envImage = &envTex.levels[0].image;
        }
        envMs += (nowS() - ts0) * 1000.0; ts0 = nowS();
        look2.envImage = envImage;
        for (int k = 0; k < 3; k++)
            lit.eye[k] = unlit.eye[k] = selfLit.eye[k] = eye[k];
        if (!carSpots.empty()) {
            // Headlights are spots and go in the per-pixel list: a beam
            // falls across a road built of a few very large triangles, and
            // per-vertex would interpolate the whole pool away.
            lit.spots = unlit.spots = carSpots.data();
            lit.spotCount = unlit.spotCount = carSpots.size();
        }
        if (sunAmbient >= 0.f) {
            lit.ambient = sunAmbient;
            lit.strength = sunStrength;
            // Terrain carries baked daylight in its vertex colour, so it is drawn
            // "unlit" - but at night that baked light has to come down too, or
            // the road stays as bright as noon.
            unlit.ambient = sunAmbient + sunStrength;
            if (unlit.ambient > 1.f) unlit.ambient = 1.f;
        }


        // The sky goes down first. maps/skydome.rpk is a whole time-of-day set:
        // ONE dome mesh (skydome.SCX) shared by sixteen kind-14 objects, each
        // naming its own texture - am_01..03, dawn_01..04, Morning_01,
        // cloudy_day01, dusk_01..05, night_01, stary_night_02 - and each with a
        // matching environment map beside it in skydome\envmaps for whatever
        // reflects the sky.
        //
        // It is drawn centred on the camera, unlit, before anything else, so the
        // scene simply paints over it.
        // When the schedule ran, the dome node carries the resource id of the
        // Skydome_* object it put up, and that record names the texture. Nothing
        // has to map a name to a file.
        std::string skyFromLook;
        if (look.ok) {
            for (const RpkPack& p : db.packs()) {
                if (p.path.find("skydome.rpk") == std::string::npos) continue;
                if (const RpkEntry* obj = p.byId(look.domeId)) {
                    const std::string tr = obj->value("texture");
                    if (!tr.empty())
                        if (const RpkEntry* te = p.byId((uint32_t)std::strtoul(
                                tr.c_str(), nullptr, 0)))
                            skyFromLook = te->sourceFile();
                }
                break;
            }
        }
        if (!skyName.empty() || !skyFromLook.empty()) {
            // The mesh and its texture load ONCE. Re-reading skydome.SCX off
            // disk and rebuilding the sky's mip chain every frame cost about
            // 120 ms a frame - the single largest thing --play was doing, and
            // invisible because it looked exactly right.
            static ScxFile dome;
            static TextureFile skyTex;
            static std::string domeLoaded, skyLoaded;
            static bool domeOk = false, skyOk = false;
            std::string de;
            const std::string domePath = rootStr + "/maps/skydome/meshes/skydome.SCX";
            std::string skyPath = skyFromLook.empty()
                ? rootStr + "/maps/skydome/textures/" + skyName + ".ptx"
                : resolveCaseInsensitive(rootStr, skyFromLook);
            if (skyName.empty() && !skyFromLook.empty()) skyName = look.domeName;
            if (domeLoaded != domePath) {
                domeLoaded = domePath;
                domeOk = loadScx(domePath, dome, &de);
            }
            if (skyLoaded != skyPath) {
                skyLoaded = skyPath;
                skyOk = loadTexture(skyPath, skyTex, &de);
                if (skyOk) buildMipChain(skyTex);
            }
            if (!domeOk) {
                if (chatty) std::printf("   skydome mesh: %s\n", de.c_str());
            } else if (!skyOk) {
                if (chatty) std::printf("   sky %s: %s\n", skyName.c_str(), de.c_str());
            } else {
                buildMipChain(skyTex);
                float lo[3], hi[3];
                dome.bounds(lo, hi);
                float r = 0.f;
                for (int k = 0; k < 3; k++) r = std::max(r, std::max(std::fabs(lo[k]), std::fabs(hi[k])));
                // Sit it comfortably inside the far plane, centred on the eye.
                // "The far plane" is the one THIS frame is using: --play
                // pulls it in to a few hundred metres, and a dome still
                // scaled to the whole map's span then sat entirely beyond it,
                // so every one of its triangles was clipped away - 147 ms a
                // frame spent drawing nothing. A sky has no real distance, so
                // it simply moves in with the far plane.
                // Sit it comfortably inside the far plane, centred on the
                // eye - and keep it BIG. The dome surrounds the camera, so
                // it always has a great circle at w = 0 whose triangles get
                // cut at the near plane; the closer the dome, the more
                // violent that cut, and at a few hundred metres it threw
                // screen-wide slivers across the road that read as a slab of
                // blue stripes beside the car. The large radius the still
                // path has always used is also the well-conditioned one.
                const float want2 = span * 2.0f + 200.0f;
                const float s = (r > 1e-3f) ? want2 / r : 1.0f;
                // Built ONCE, in the dome's own space, and centred on the
                // camera by the matrix instead of by rewriting every vertex.
                // Rebuilding it per frame cost 156 ms of a 264 ms frame - by
                // far the most expensive thing --play did - because the dome
                // is a big mesh and the loop touched all of it every time.
                static std::vector<RVertex> dv;
                static std::vector<uint32_t> di;
                static float dvScale = 0.f;
                if (dv.empty() || dvScale != s) {
                    dvScale = s;
                    dv.clear(); di.clear();
                    for (const ScxMesh& m : dome.meshes) {
                        if (m.physics) continue;
                        const uint32_t base = (uint32_t)dv.size();
                        for (const ScxVertex& v : m.verts) {
                            RVertex o;
                            for (int k = 0; k < 3; k++) o.pos[k] = v.pos[k] * s;
                            o.uv[0] = v.uv[0][0]; o.uv[1] = v.uv[0][1];
                            o.rgba[0] = o.rgba[1] = o.rgba[2] = o.rgba[3] = 255;
                            o.nrm[0] = 0; o.nrm[1] = 1; o.nrm[2] = 0;
                            dv.push_back(o);
                        }
                        for (uint32_t ix : m.indices) di.push_back(base + ix);
                    }
                }
                // model = translate(eye), so the dome rides with the camera.
                Mat4 domeM;
                domeM.m[3] = eye[0]; domeM.m[7] = eye[1]; domeM.m[11] = eye[2];
                const Mat4 skyMvp = mvp * domeM;
                lastSky.verts = dv.data(); lastSky.vcount = dv.size();
                lastSky.idx = di.data();   lastSky.icount = di.size();
                lastSky.mvp = skyMvp;      lastSky.tex = &skyTex;
                if (!di.empty()) {
                    Material sm;
                    sm.levels = skyTex.levels.data();
                    sm.levelCount = skyTex.levels.size();
                    sm.texture = &skyTex.levels[0].image;
                    sm.twoSided = true;
                    sm.useVertexColour = false;
                    sm.tintScale = 1.0f;        // the sky IS the light level
                    Light sl; sl.strength = 0.f; sl.ambient = 1.f;
                    // The dome is 350 triangles that between them cover the
                    // whole frame twice, so it is all fill and wants the
                    // bands as much as the city does.
                    if (!getenv("SLRR_NO_SKY") && !glr) {
                        if (cull) {
                            DrawItem sd;
                            sd.verts = dv.data(); sd.vertexCount = dv.size();
                            sd.idx = di.data();   sd.indexCount = di.size();
                            sd.mat = &sm;         sd.light = &sl;
                            drawBatches(fb, skyMvp, &sd, 1, playThreads, &st);
                        } else {
                            drawTriangles(fb, skyMvp, dv.data(), dv.size(),
                                          di.data(), di.size(), sm, sl, &st);
                        }
                    }
                    if (chatty)
                        std::printf("   sky %s: dome %zu tris, radius %.0f m scaled to %.0f\n",
                                    skyName.c_str(), di.size() / 3, r, want2);
                }
            }
        }

        skyMs += (nowS() - ts0) * 1000.0; ts0 = nowS();
        for (int pass = 0; pass < 2 && !glr; pass++)
            for (size_t bi = 0; bi < batches.size() + (extra ? extra->size() : 0); bi++) {
                const SceneBatch& b = bi < batches.size()
                                        ? batches[bi]
                                        : (*extra)[bi - batches.size()];
                if ((pass == 1) != b.blend) continue;      // opaque first, blended after
                const Material m = materialFor(b, look2);
                const uint32_t* ib = b.idx.data();
                size_t ic = b.idx.size();
                // The cars and anything else handed in for this frame are small
                // and always near, so only the static city goes through the grid.
                size_t cullOff = 0;
                if (cull && bi < batches.size() && bi < grids.size()) {
                    float fwd[3] = { at[0] - eye[0], 0.f, at[2] - eye[2] };
                    const float fl = std::sqrt(fwd[0]*fwd[0] + fwd[2]*fwd[2]);
                    if (fl > 1e-4f) { fwd[0] /= fl; fwd[2] /= fl; }
                    // The half-angle of the view's DIAGONAL, which is the
                    // widest direction anything can be and still be on
                    // screen. The first version used a flat -0.35 - a 110
                    // degree half-angle, so it kept two thirds of the city
                    // and ran at 3 fps.
                    const float tanV = std::tan(fov * 0.5f * 3.14159265f / 180.f);
                    const float tanH = tanV * (float)W / (float)H;
                    const float halfDiag = std::atan(std::sqrt(tanV*tanV + tanH*tanH));
                    const float cosHalf = std::cos(std::min(halfDiag + 0.20f, 1.5f));
                    const float pxScale = (float)H * 0.5f / tanV;
                    cullOff = cullIdx.size();
                    if (!b.objects.empty())
                        objsKept += gatherObjects(b, eye, fwd, viewFar, cosHalf,
                                                  pxScale, playObjPx,
                                                  playDetail, cullIdx);
                    else
                        gatherTris(b, grids[bi], eye, fwd, viewFar, cosHalf,
                                   pxScale, playDetail, cullIdx);
                    ic = cullIdx.size() - cullOff;
                    if (!ic) continue;
                    ib = nullptr;              // resolved below; cullIdx may grow
                }
                submitted += ic / 3;
                if (cull) {
                    // Collected now and drawn in ONE parallel pass at the end
                    // of the frame. Calling drawTriangles 576 times a frame -
                    // 288 batches, two passes - leaves no room to split the
                    // work: a thread pool per call would cost more than it
                    // saved, and the real cost is spread evenly across them.
                    mats.push_back(m);
                    pend.push_back({ cullOff, ic, &b, mats.size() - 1,
                                     ib == nullptr });
                } else {
                    drawTriangles(fb, mvp, b.verts.data(), b.verts.size(),
                                  ib, ic, m,
                                  b.selfLit ? selfLit
                                            : (b.vertexColour ? unlit : lit), &st);
                }
            }
        if (cull && !glr) {
            items.clear();
            items.reserve(pend.size());
            for (const Pend& q : pend) {
                DrawItem di;
                di.verts = q.b->verts.data();
                di.vertexCount = q.b->verts.size();
                di.idx = q.culled ? cullIdx.data() + q.off : q.b->idx.data();
                di.indexCount = q.cnt;
                di.mat = &mats[q.mi];
                di.light = q.b->selfLit ? &selfLit
                                        : (q.b->vertexColour ? &unlit : &lit);
                items.push_back(di);
            }
            drawBatches(fb, mvp, items.data(), items.size(), playThreads, &st);
            if (sunShadowsOn && gSunShadowsWanted && !atNight) {
                const double sh0 = nowS();
                sunShadow.setLight(lit.dir);
                sunShadow.update(batches, eye);
                float fw[3] = {at[0] - eye[0], 0.f, at[2] - eye[2]};
                const float fl = std::sqrt(fw[0]*fw[0] + fw[2]*fw[2]);
                if (fl > 1e-4f) { fw[0] /= fl; fw[2] /= fl; }
                const float dc[3] = {eye[0] + fw[0] * 24.f, eye[1], eye[2] + fw[2] * 24.f};
                SunShadow::init(sunShadow.dyn, 1536, 46.f, dc);
                if (extra)
                    for (const SceneBatch& eb : *extra) sunShadow.add(sunShadow.dyn, eb, 0, eb.idx.size() / 3);
                Mat4 inv;
                if (invertMat4(mvp, inv))
                    sunShadow.apply(fb, mvp, inv, eye, 0.42f, std::max(1, (int)playThreads));
                shadowMs += (nowS() - sh0) * 1000.0;
            }
        }

        // ------------------------------------------------- the hardware path
        // Everything above worked out WHAT to draw; this draws it on the
        // card. The static city went up once at load, so a frame uploads
        // only the cars.
        GlFrame gf;
        if (glr) {
            gf.mvp = mvp;
            for (int k = 0; k < 3; k++) gf.eye[k] = eye[k];
            gf.lit = &lit; gf.unlit = &unlit; gf.selfLit = &selfLit;
            gf.clear[0] = skyR; gf.clear[1] = skyG; gf.clear[2] = skyB;
            gf.skyVerts = lastSky.verts;
            gf.skyVertexCount = lastSky.vcount;
            gf.skyIdx = lastSky.idx;
            gf.skyIndexCount = lastSky.icount;
            gf.skyMvp = lastSky.mvp;
            gf.skyTex = lastSky.tex;
            if (cull) {
                // The same frustum the software path culls with: the
                // half-angle of the view's DIAGONAL, widened a little.
                float fw[3] = { at[0] - eye[0], 0.f, at[2] - eye[2] };
                const float fl = std::sqrt(fw[0]*fw[0] + fw[2]*fw[2]);
                if (fl > 1e-4f) { fw[0] /= fl; fw[2] /= fl; }
                const float tanV = std::tan(fov * 0.5f * 3.14159265f / 180.f);
                const float tanH = tanV * (float)W / (float)H;
                const float halfDiag = std::atan(std::sqrt(tanV*tanV + tanH*tanH));
                gf.cull = true;
                gf.farDist = viewFar;
                gf.cosHalf = std::cos(std::min(halfDiag + 0.20f, 1.5f));
                for (int k = 0; k < 3; k++) gf.fwd[k] = fw[k];
            }
            if (extra) glr->uploadDynamic(*extra);
            glr->draw(gf, look2);
            submitted = glr->drawnTriangles();
        }

        // Glows go through whichever rasteriser drew the scene: on the card
        // they are depth-tested per pixel instead of once at the centre, so
        // a lamp half behind a pillar is half occluded rather than all or
        // nothing.
        auto emitGlows = [&](const Glow* g, size_t n) -> size_t {
            if (glr) { glr->drawGlowsGl(gf, g, n, glowGain); return n; }
            return drawGlows(fb, mvp, eye, g, n, glowGain);
        };

        // The flares go on last, over the finished frame, additively. Every glow
        // in range is drawn - they are a sprite each, not a light - and the
        // "fake" lights contribute here and nowhere else.
        batchMs += (nowS() - ts0) * 1000.0; ts0 = nowS();
        glowsDrawn = 0;
        if (atNight && !(worldGlows.empty() && carGlows.empty())) {
            // One atlas serves them all: maps\skydome\lensflare\Flares.ptx,
            // whose top-left quadrant is the glow and whose right and bottom
            // hold the rays and the ghost discs.
            static TextureFile flareTex;
            static std::string flareLoaded;
            static bool haveFlare = false;
            std::string fe2;
            const std::string flarePath = rootStr + "/maps/skydome/lensflare/Flares.ptx";
            if (flareLoaded != flarePath) {
                flareLoaded = flarePath;
                haveFlare = loadTexture(flarePath, flareTex, &fe2);
            }
            if (!haveFlare && chatty)
                std::printf("   flare atlas: %s\n", fe2.c_str());
            for (Glow& g : worldGlows) {
                if (haveFlare) g.tex = &flareTex.levels[0].image;
                g.uv[0] = 0.0f; g.uv[1] = 0.0f; g.uv[2] = 0.5f; g.uv[3] = 0.5f;
            }
            if (!carGlows.empty()) {
                const size_t keep = worldGlows.size();
                worldGlows.insert(worldGlows.end(), carGlows.begin(),
                                  carGlows.end());
                glowsDrawn = emitGlows(worldGlows.data(), worldGlows.size());
                worldGlows.resize(keep);
            } else
            glowsDrawn = emitGlows(worldGlows.data(), worldGlows.size());
            if (chatty)
                std::printf("   glows placed %zu, drawn %zu (gain %.2f)\n",
                            worldGlows.size(), glowsDrawn, glowGain);
        }
        // The sun's glow and its lens ghosts, by day, when the sun is in
        // front of the camera and nothing stands between them. The elements
        // are glows placed a metre in front of the eye along the ray through
        // their screen point, so they pass the depth test wherever they land;
        // whether the SUN is hidden is tested once, at its own pixel.
        static TextureFile sunFlareTex;
        static int sunFlareState = 0;                 // 0 untried, 1 loaded, -1 missing
        if (sunFlareState == 0) {
            std::string fe3;
            sunFlareState = loadTexture(rootStr + "/maps/skydome/lensflare/Flares.ptx", sunFlareTex, &fe3) ? 1 : -1;
        }
        const Image* playFlare = sunFlareState > 0 ? &sunFlareTex.levels[0].image : nullptr;
        if (getenv("SLRR_SUNFLARE_FORCE")) {
            sceneSunFlareRef().set = true;
            static bool said = false;
            if (!said) { said = true; std::printf("[flare] sun dir %.3f %.3f %.3f night %d\n", -lit.dir[0], -lit.dir[1], -lit.dir[2], (int)atNight); }
        }
        if (!atNight && playFlare && sceneSunFlareRef().set && !getenv("SLRR_NO_SUNFLARE")) {
            const SunFlare& sf = sceneSunFlareRef();
            float sd[3] = {-lit.dir[0], -lit.dir[1], -lit.dir[2]};
            const float sl = std::sqrt(sd[0]*sd[0] + sd[1]*sd[1] + sd[2]*sd[2]);
            Mat4 inv;
            if (sl > 1e-4f && sd[1] / sl > 0.02f && invertMat4(mvp, inv)) {
                for (float& q : sd) q /= sl;
                const float sp[3] = {eye[0] + sd[0] * 300.f, eye[1] + sd[1] * 300.f, eye[2] + sd[2] * 300.f};
                const float* m = mvp.m;
                const float cx = m[0]*sp[0] + m[1]*sp[1] + m[2]*sp[2] + m[3];
                const float cy = m[4]*sp[0] + m[5]*sp[1] + m[6]*sp[2] + m[7];
                const float cw = m[12]*sp[0] + m[13]*sp[1] + m[14]*sp[2] + m[15];
                if (cw > 1e-4f) {
                    const float nx = cx / cw, ny = cy / cw;
                    if (std::fabs(nx) < 1.3f && std::fabs(ny) < 1.3f) {
                        const int px = (int)((nx * 0.5f + 0.5f) * fb.w), py = (int)((0.5f - ny * 0.5f) * fb.h);
                        bool open = true;
                        if (px >= 0 && py >= 0 && px < fb.w && py < fb.h) {
                            if (glr) { const float d = glr->depthAt(px, py); if (d >= 0.f) open = d > 0.9999f; }
                            // The sky dome is drawn ~3 km out; anything nearer than 600 m is in the way.
                            else if (!fb.depth.empty()) open = fb.depth[(size_t)py * fb.w + px] < 1.f / 600.f;
                        }
                        // Fading out as the sun leaves the frame.
                        const float edge = std::max(std::fabs(nx), std::fabs(ny));
                        const float vis = open ? std::max(0.f, std::min(1.f, (1.3f - edge) / 0.4f)) : 0.f;
                        if (getenv("SLRR_SUNFLARE_FORCE"))
                            std::printf("[flare] ndc %.2f %.2f px %d %d open %d depth %g vis %.2f\n", nx, ny, px, py, (int)open,
                                        (!glr && px >= 0 && py >= 0 && px < fb.w && py < fb.h && !fb.depth.empty()) ? fb.depth[(size_t)py * fb.w + px] : -1.f, vis);
                        if (vis > 0.f) {
                            auto worldAt = [&](float x, float y, float out[3]) {
                                const float* q = inv.m;
                                float p4[4];
                                for (int r = 0; r < 4; r++) p4[r] = q[r*4]*x + q[r*4+1]*y + q[r*4+2]*0.5f + q[r*4+3];
                                if (std::fabs(p4[3]) < 1e-9f) return false;
                                float d[3] = {p4[0]/p4[3] - eye[0], p4[1]/p4[3] - eye[1], p4[2]/p4[3] - eye[2]};
                                const float dl = std::sqrt(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
                                if (dl < 1e-6f) return false;
                                for (int k = 0; k < 3; k++) out[k] = eye[k] + d[k] / dl * 1.0f;
                                return true;
                            };
                            const float cr = ((sf.colour >> 24) & 255) / 255.f, cg = ((sf.colour >> 16) & 255) / 255.f,
                                        cb = ((sf.colour >> 8) & 255) / 255.f;
                            std::vector<Glow> fl;
                            Glow g;
                            g.tex = playFlare; g.range = 1e6f;
                            if (worldAt(nx, ny, g.pos)) {
                                g.uv[0] = 0.f; g.uv[1] = 0.f; g.uv[2] = 0.5f; g.uv[3] = 0.5f;
                                g.minSize = g.maxSize = fb.h * 0.05f * std::max(1.f, sf.glowMax);
                                g.colour[0] = cr * vis; g.colour[1] = cg * vis; g.colour[2] = cb * vis;
                                fl.push_back(g);
                            }
                            // The ghosts: along the line from the sun through
                            // the centre of the view, each one of the atlas's
                            // eight discs, smaller and fainter than the glow.
                            const int n = std::max(0, std::min(24, sf.flares));
                            for (int i = 0; i < n; i++) {
                                const float t = 0.35f + 1.9f * (float)i / std::max(1, n - 1);
                                const float gx = nx * (1.f - t), gy = ny * (1.f - t);
                                Glow h;
                                h.tex = playFlare; h.range = 1e6f;
                                if (!worldAt(gx, gy, h.pos)) continue;
                                const int cell = (i * 5) % 8;
                                h.uv[0] = (cell % 4) * 0.25f; h.uv[1] = 0.5f + (cell / 4) * 0.25f;
                                h.uv[2] = h.uv[0] + 0.25f; h.uv[3] = h.uv[1] + 0.25f;
                                h.minSize = h.maxSize = fb.h * (0.04f + 0.09f * (float)((i * 7) % 5) / 4.f);
                                const float a = 0.55f * vis;
                                h.colour[0] = cr * a; h.colour[1] = cg * a; h.colour[2] = cb * a;
                                fl.push_back(h);
                            }
                            if (!fl.empty()) emitGlows(fl.data(), fl.size());
                        }
                    }
                }
            }
        }
        glowMs += (nowS() - ts0) * 1000.0;
        if (glr && !glr->windowed()) glr->readbackInto(fb);
        lastFrame.mvp = mvp;
        for (int k = 0; k < 3; k++) lastFrame.eye[k] = eye[k];
        lastFrame.look = look2;
        lastFrame.lit = lit;
        lastFrame.unlit = unlit;
        lastFrame.selfLit = selfLit;
        lastFrame.points.clear();
        lastFrame.spots.clear();
        if (lit.points) lastFrame.points.assign(lit.points, lit.points + lit.pointCount);
        if (lit.spots) lastFrame.spots.assign(lit.spots, lit.spots + lit.spotCount);
        lastFrame.repoint();
        lastFrame.clear[0] = skyR; lastFrame.clear[1] = skyG; lastFrame.clear[2] = skyB;
        lastFrame.valid = true;
        lastObjsKept = objsKept;
        return submitted;
    };
    // ----------------------------------------------------------------- play
    //
    // The whole point of the rasteriser, finally: the city above, drawn thirty
    // times a second from behind a car the keyboard is driving.
    if (!playMode.empty()) {
        std::printf("\n--- play: %s ---\n", playMode.c_str());
        if (playThreads <= 0)
            playThreads = (int)std::max(1u, std::thread::hardware_concurrency());
        std::printf("   rasterising on %d thread%s\n", playThreads,
                    playThreads == 1 ? "" : "s");
        // One grid per static batch. This is the only reason a frame is
        // affordable; see TriGrid.
        const double gt0 = (double)clock() / CLOCKS_PER_SEC;
        grids.resize(batches.size());
        size_t gridded = 0;
        size_t objBatches2 = 0, objCount = 0;
        for (size_t i = 0; i < batches.size(); i++) {
            // A batch that knows its placements culls by them; only the
            // terrain, which is one undivided sheet, still needs the grid.
            if (!batches[i].objects.empty()) {
                objBatches2++;
                objCount += batches[i].objects.size();
                SceneBatch& b2 = batches[i];
                const size_t nt2 = b2.idx.size() / 3;
                b2.triRad.resize(nt2);
                for (size_t t = 0; t < nt2; t++) {
                    const uint32_t a = b2.idx[t*3], c = b2.idx[t*3+1],
                                   d = b2.idx[t*3+2];
                    float r = 0.f;
                    if (a < b2.verts.size() && c < b2.verts.size()
                        && d < b2.verts.size()) {
                        const float* P[3] = { b2.verts[a].pos, b2.verts[c].pos,
                                              b2.verts[d].pos };
                        for (int e = 0; e < 3; e++) {
                            const float* u = P[e];
                            const float* v = P[(e + 1) % 3];
                            const float dx = u[0]-v[0], dy = u[1]-v[1],
                                        dz = u[2]-v[2];
                            r = std::max(r, dx*dx + dy*dy + dz*dz);
                        }
                        r = std::sqrt(r) * 0.5f;
                    }
                    b2.triRad[t] = r;
                }
                gridded += nt2;
                continue;
            }
            buildTriGrid(batches[i], grids[i]);
            gridded += grids[i].tri.size();
        }
        if (const char* ta = getenv("SLRR_TRI_AT")) {
            // What lies over one point of the map, top to bottom.
            float qx0 = 0, qz0 = 0, span = 0; int steps = 0;
            std::sscanf(ta, "%f %f %f %d", &qx0, &qz0, &span, &steps);
            for (int gi = 0; gi <= steps; gi++)
            for (int gj = 0; gj <= steps; gj++) {
            const float qx = qx0 + (steps ? span * (gi / (float)steps - 0.5f) : 0.f);
            const float qz = qz0 + (steps ? span * (gj / (float)steps - 0.5f) : 0.f);
            for (size_t bi = 0; bi < batches.size(); bi++) {
                const SceneBatch& b = batches[bi];
                for (size_t t = 0; t + 2 < b.idx.size(); t += 3) {
                    const RVertex& A = b.verts[b.idx[t]], &B = b.verts[b.idx[t+1]], &C = b.verts[b.idx[t+2]];
                    const float d = (B.pos[0]-A.pos[0])*(C.pos[2]-A.pos[2]) - (C.pos[0]-A.pos[0])*(B.pos[2]-A.pos[2]);
                    if (std::fabs(d) < 1e-6f) continue;
                    const float w1 = ((qx-A.pos[0])*(C.pos[2]-A.pos[2]) - (C.pos[0]-A.pos[0])*(qz-A.pos[2])) / d;
                    const float w2 = ((B.pos[0]-A.pos[0])*(qz-A.pos[2]) - (qx-A.pos[0])*(B.pos[2]-A.pos[2])) / d;
                    if (w1 < 0 || w2 < 0 || w1 + w2 > 1) continue;
                    const float y = A.pos[1] + w1 * (B.pos[1]-A.pos[1]) + w2 * (C.pos[1]-A.pos[1]);
                    std::printf("   [tri] at %.1f %.1f batch %zu y %.3f %s%s%s rgba %d %d %d %d  %s\n", qx, qz, bi, y,
                                b.objects.empty() ? (b.reflectAmount > 0.f ? "terrain-reflect" : (b.tex2File ? "terrain-layer2" : (b.vertexAlpha ? "terrain-valpha" : "terrain"))) : "object", b.blend ? " blend" : "", b.alphaTest ? " cutout" : "",
                                A.rgba[0], A.rgba[1], A.rgba[2], A.rgba[3],
                                b.texFile ? b.texFile->path.c_str() : "(no texture)");
                }
            }
            }
        }
        std::printf("   culling: %zu placements across %zu batches cull by"
                    " object; %zu triangles bucketed for the rest (%.1f s)\n",
                    objCount, objBatches2, gridded,
                    (double)clock() / CLOCKS_PER_SEC - gt0);
        {
            size_t texBytes = 0, texN = 0;
            for (const auto& kv : texCache) {
                for (const TexLevel& l : kv.second.levels)
                    texBytes += l.image.rgba.size();
                if (kv.second.ok()) texN++;
            }
            size_t vtxBytes = 0, idxBytes = 0, radBytes = 0, objBytes = 0;
            for (const SceneBatch& b2 : batches) {
                vtxBytes += b2.verts.size() * sizeof(RVertex);
                idxBytes += b2.idx.size() * sizeof(uint32_t);
                radBytes += b2.triRad.size() * sizeof(float);
                objBytes += b2.objects.size() * sizeof(SceneBatch::ObjRange);
            }
            size_t gridBytes = 0;
            for (const TriGrid& g2 : grids)
                gridBytes += g2.tri.size() * 4 + g2.rad.size() * 4
                           + g2.start.size() * 4 + g2.always.size() * 4;
            size_t rawMesh = 0, rawN = 0;
            for (const auto& kv : meshes)
                for (const ScxMesh& m2 : kv.second.meshes) {
                    rawMesh += m2.verts.size() * sizeof(ScxVertex)
                             + m2.indices.size() * sizeof(uint32_t);
                    rawN++;
                }
            std::printf("   memory: raw meshes %zu MB in %zu of them (kept"
                        " after baking)\n", rawMesh >> 20, rawN);
            std::printf("   memory: textures %zu MB in %zu images, vertices"
                        " %zu MB, indices %zu MB, grid %zu MB, LOD %zu MB\n",
                        texBytes >> 20, texN, vtxBytes >> 20, idxBytes >> 20,
                        gridBytes >> 20, (radBytes + objBytes) >> 20);
        }
        std::printf("   world collision: %s\n", playWalls
                    ? "walls read from the geometry around each car, per frame"
                    : "off");
        // The car. `car <name>` picks it; the default is whatever the racer
        // pack lists first.
        // The shipped script picks the race. `quickrace` runs exactly the
        // menu's CMD_QUICKRACE path - loadDefaults, a night clock, a car for
        // the player, the track picker, the grid - and hands back the two
        // cars and the finish line; `demo` is the same city with two bots and
        // nobody driving. `drive` skips all of it and just puts a car on the
        // road.
        QrHandoff ho;
        bool racing = false;
        // The game's own countdown decides when the cars go: City.startRace
        // parks them, "3", "2", "1" are timers, and "GO!" is startRace2
        // sending each bot its AI_race. Until then both stand on the brakes.
        int raceCmdsAtGrid = 0;
        if (gCityHost && gCityHost->haveRace) {
            ho = gCityHost->race;
            racing = true;
            raceCmdsAtGrid = botRaceCommandsSeen();
            std::printf("   the race the game set up: %s vs %s, finish (%.0f, %.0f)%s\n",
                        ho.me.label.c_str(), ho.rival.label.c_str(), ho.finish[0], ho.finish[2],
                        gCityHost->autopilot ? ", nobody driving" : "");
        } else
        if (playMode != "drive") {
            std::printf("   setting the race up from the game's own script...\n");
            std::fflush(stdout);
            if (quickRaceDemo(vm, rootStr.c_str(), -1.f, 0, nullptr, 0, &ho) == 0
                && ho.ok)
                racing = true;
            else
                std::printf("   the script did not hand back a race;"
                            " free driving instead\n");
        }

        // findCars lists everything the packs call a vehicle, and some of
        // those are not cars at all - the first entry is "Weight". So try
        // candidates in order and keep the first that actually assembles.
        const std::vector<CarEntry> allCars = findCars(db);
        Car pc, rc;
        const CarEntry* pick = nullptr;
        std::string cerr, lastErr;
        size_t tried = 0;
        if (racing) {
            if (!buildCar(db, *ho.me.pack, ho.me.entry, rootStr, pc, &cerr, &vm)
                || pc.pieces.empty()) {
                std::printf("   cannot assemble the player's car: %s\n", cerr.c_str());
                return 1;
            }
            if (!buildCar(db, *ho.rival.pack, ho.rival.entry, rootStr, rc, &cerr, &vm)
                || rc.pieces.empty()) {
                std::printf("   cannot assemble the rival: %s\n", cerr.c_str());
                return 1;
            }
            std::printf("   %s  vs  %s\n", pc.name.c_str(), rc.name.c_str());
        }
        // Two passes: the racer packs first, so free driving starts in a
        // proper car rather than the first traffic shell in the list.
        for (int pass2 = 0; pass2 < 2 && !pick && !racing; pass2++)
        for (const CarEntry& ce : allCars) {
            if (racing || pick) break;
            const bool isRacer = ce.pack
                && ce.pack->path.find("racers") != std::string::npos;
            if (pass2 == 0 && !isRacer) continue;
            if (!playCar.empty() && ce.name.find(playCar) == std::string::npos)
                continue;
            // Hosting the career: the car is the one the player is in.
            if (gCityHost && gCityHost->carPack
                && (ce.pack != gCityHost->carPack || ce.id != gCityHost->carId))
                continue;
            tried++;
            Car one;
            // "A vehicle" in the packs covers badges and trim as well as
            // cars - a badge assembles cleanly into 1,392 triangles with no
            // wheels under it. Four wheels and a chassis is the test.
            const bool built2 = buildCar(db, *ce.pack, ce.id, rootStr, one,
                                         &cerr, &vm);
            bool hasChassis = false;
            for (const CarPiece& cp2 : one.pieces)
                if (cp2.isChassis) { hasChassis = true; break; }
            if (getenv("SLRR_CARPICK"))
                std::printf("      cand %-28s built=%d pieces=%zu wheels=%zu"
                            " chassis=%d colours=%zu\n", ce.name.c_str(),
                            (int)built2, one.pieces.size(),
                            one.cfg.wheels.size(), (int)hasChassis,
                            one.cfg.colours.size());
            // "badge" passes all of those - 5 pieces, 4 wheels, a chassis
            // and 16 colours - and is a 1,392-triangle stub. A real car is
            // assembled from dozens of parts.
            if (built2 && one.cfg.wheels.size() >= 4 && hasChassis
                && one.pieces.size() >= 12) {
                pc = std::move(one);
                pick = &ce;
                break;
            }
            if (!cerr.empty()) lastErr = ce.name + ": " + cerr;
        }
        if (!pick && !racing) {
            std::printf("   no drivable car%s%s (tried %zu; last: %s)\n",
                        playCar.empty() ? "" : " matching ", playCar.c_str(),
                        tried, lastErr.empty() ? "none assembled" : lastErr.c_str());
            return 1;
        }
        VehicleSpec spec = VehicleSpec::fromCfg(pc.cfg, pc.name, rootStr);
        std::string terr;
        spec.loadTyre("tyres/semi_slick.tyre", &terr);
        std::printf("   driving %s (%zu gears, redline %.0f, mu %.2f)\n",
                    pc.name.c_str(), spec.gears.size(), spec.redline, spec.mu);
        // Damage, live. `pc` is the ASSEMBLED car, so an impulse can be
        // attributed to the parts that were near the contact, and their own
        // `damage` strength decides how much of it each one takes.
        CarDamage pdmg;
        pdmg.init(pc);
        const DamageConfig dcfg = DamageConfig::fromEnv();
        long dmgHits = 0;
        // The wheels. Until now they were four meshes bolted to the body:
        // the car drove, turned and braked and the wheels sat still, which
        // is the first thing anybody notices.
        WheelPose wpose[4];
        float wheelSpin = 0.f;
        std::vector<float> trafficSpin;     // one rolled angle per traffic car
        std::vector<uint8_t> pieceHidden(pc.pieces.size(), 0);
        if (getenv("SLRR_LAMPS")) {
            size_t nr = 0;
            for (const CarPiece& cp3 : pc.pieces) nr += cp3.renders.size();
            std::printf("      %zu pieces, %zu render slots in all\n",
                        pc.pieces.size(), nr);
            for (const CarPiece& cp3 : pc.pieces)
                for (const CarCfg::Render& rr : cp3.renders)
                    if (rr.hasFlags)
                        std::printf("      %-26s render %#010x flags %u\n",
                                    cp3.name.c_str(), rr.id, rr.flags);
            for (const CarPiece& cp3 : pc.pieces)
                for (const CarLamp& cl : cp3.lamps)
                    std::printf("      %-26s flags %3u  %s %-10s"
                                " rng %6.1f  rgb %.2f %.2f %.2f  at (%.2f %.2f %.2f)%s\n",
                                cp3.name.c_str(), cl.flags,
                                cl.isLight ? "LIGHT" : "mesh ",
                                cl.isLight ? cl.type.c_str() : "",
                                cl.range, cl.colour[0], cl.colour[1], cl.colour[2],
                                cl.pos[0], cl.pos[1], cl.pos[2],
                                cl.meshPath.empty() ? ""
                                  : ("  " + cl.meshPath).c_str());
        }

        // The rival, when there is one, and its brain - the same BotBrain the
        // headless harness races, given the same commands the script sent it.
        VehicleSpec rspec;
        VehicleState rs;
        BotBrain rbot, pbot;              // pbot drives the player in `demo`
        if (racing) {
            rspec = VehicleSpec::fromCfg(rc.cfg, rc.name, rootStr);
            rspec.loadTyre("tyres/semi_slick.tyre", &terr);
        }
        // The engines the game built, as its dyno measured them.
        if (gCityHost && !gCityHost->torque.empty()) {
            spec.setTorqueCurve(gCityHost->torque, gCityHost->torqueStep);
            std::printf("   engine: the game's dyno, %.0f Nm at %.0f rpm\n", spec.peakTorque, spec.peakTorqueRpm);
        }
        if (racing && gCityHost && !gCityHost->rivalTorque.empty())
            rspec.setTorqueCurve(gCityHost->rivalTorque, gCityHost->rivalTorqueStep);
        const CarShape pshape = carShapeOf(spec, pc.cfg);
        const CarShape rshape = racing ? carShapeOf(rspec, rc.cfg) : CarShape{};
        std::printf("   footprint: player %.2f x %.2f m%s\n",
                    pshape.halfF * 2.f, pshape.halfL * 2.f,
                    racing ? ", rival sized the same way" : "");

        GroundNet& net = groundNet();
        VehicleState vs;
        if (racing) {
            // Both cars start where City.startRace parked them, pointing the
            // way the route goes.
            const float f0[3] = { std::sin(ho.startYaw), 0.f, std::cos(ho.startYaw) };
            vs.placeOn(ho.me.pos, f0, 0.f);
            rs.placeOn(ho.rival.pos, f0, 0.f);
            vs.gear = rs.gear = 1;
            char cmd[192];
            for (BotBrain* bb : { &rbot, &pbot }) {
                const float pSkill = getenv("SLRR_PSKILL") ? (float)atof(getenv("SLRR_PSKILL")) : 1.0f;
                std::snprintf(cmd, sizeof cmd, "AI_level %.3f",
                              bb == &rbot ? ho.botSkill : pSkill);
                bb->command(cmd);
                bb->command("AI_BeginRace 0");
                std::snprintf(cmd, sizeof cmd, "AI_race %.3f,%.3f,%.3f 1",
                              ho.finish[0], ho.finish[1], ho.finish[2]);
                bb->command(cmd);
            }
            if (!rbot.planRoute(groundRouter(), ho.rival.pos))
                std::printf("   the rival has no route from its slot\n");
            if (!pbot.planRoute(groundRouter(), ho.me.pos))
                std::printf("   no route from the player's slot\n");
            std::printf("   %.0f m to the finish at (%.0f, %.0f)\n",
                        rbot.spline.length, ho.finish[0], ho.finish[2]);
            if (getenv("SLRR_PLAN_DUMP")) {
                pbot.buildPlan(spec);
                for (size_t q = 0; q < pbot.spline.pts.size() && q < pbot.plan.size(); q++) {
                    const auto& sp = pbot.spline.pts[q];
                    if (sp.arc > 120.f && sp.arc < 320.f)
                        std::printf("   [plan] s %.1f pos (%.1f, %.1f) k %.4f cap %.1f\n", sp.arc, sp.pos[0], sp.pos[2], sp.curvature, pbot.plan[q]);
                }
            }
            for (BotBrain* bb : { &pbot, &rbot }) {
                float sp[3], st[3], sp2[3];
                bb->spline.sample(0.f, sp, st);
                bb->spline.sample(60.f, sp2, st);
                const float* slot = bb == &pbot ? ho.me.pos : ho.rival.pos;
                std::printf("   %s: slot (%.1f, %.1f), line starts (%.1f, %.1f), 60 m on (%.1f, %.1f), %.0f m\n",
                            bb == &pbot ? "player" : "rival", slot[0], slot[2], sp[0], sp[2], sp2[0], sp2[2], bb->spline.length);
            }
        } else {
            const Projection pr = net.project(GVec{eye[0], eye[1], eye[2]});
            float p0[3] = {eye[0], eye[1], eye[2]}, t0[3] = {0, 0, 1};
            if (gCityHost && gCityHost->haveStart) {
                // Where the script stood the car: a garage forecourt, not a road.
                for (int k = 0; k < 3; k++) { p0[k] = gCityHost->startPos[k]; t0[k] = gCityHost->startDir[k]; }
            } else
            if (pr.ok) {
                p0[0] = pr.point.x; p0[1] = pr.point.y; p0[2] = pr.point.z;
                t0[0] = pr.tangent.x; t0[1] = pr.tangent.y; t0[2] = pr.tangent.z;
            }
            vs.placeOn(p0, t0, 0.f);
            vs.gear = 1;
        }

        // `hw` draws on the card instead. The static city goes up once here
        // and never again; after that a frame uploads only the cars, which is
        // the whole reason a hardware backend is worth having.
        // The window comes up FIRST when the card is going to draw, because a
        // GL context that owns the window draws straight into it - no
        // offscreen buffer, no readback, no CPU blit. That ordering is not a
        // tidiness point: on a phone the readback is the single most
        // expensive thing a frame can do.
        Window ownWin;
        Window& win = (gCityHost && gCityHost->win) ? *gCityHost->win : ownWin;
        const bool shown = gCityHost ? win.isOpen() : win.open(W, H, "SLRR - " + pc.name);
        const float kHeadlessThrottle = 0.45f;
        std::printf("   window: %s\n", shown ? "open"
                    : "no display, recording frames instead");
        if (!shown)
            std::printf("   input: headless, so the throttle is held at %.2f"
                        " - nothing is steering\n", kHeadlessThrottle);
        if (!shown && playFrames <= 0 && !gCityHost) playFrames = 300;

        GlRenderer glOwn;
        GlRenderer* const hostGl = gCityHost ? gCityHost->gl : nullptr;
        GlRenderer& glPlay = hostGl ? *hostGl : glOwn;
        struct DropCity { GlRenderer* g; ~DropCity() { if (g) g->dropStatic(); } } dropCity{hostGl};
        if (playHw) {
            std::string ge;
            GlTarget tgt;
            if (shown && win.nativeWindow()) {
#if defined(__ANDROID__)
                tgt.platform = GlTarget::kAndroid;
                tgt.nativeWindow = (void*)(uintptr_t)win.nativeWindow();
#elif defined(_WIN32)
                tgt.platform = GlTarget::kWin32;
                tgt.nativeWindow = (void*)(uintptr_t)win.nativeWindow();
#else
                if (win.nativeDisplay()) {
                    tgt.platform = GlTarget::kX11;
                    tgt.nativeDisplay = win.nativeDisplay();
                    tgt.nativeWindow = (void*)(uintptr_t)win.nativeWindow();
                }
#endif
            }
            if (!hostGl && !glPlay.init(W, H, &ge, &tgt)) {
                std::printf("   hw: %s - staying on the software rasteriser\n",
                            ge.c_str());
            } else {
                const double hu0 = nowS();
                glPlay.upload(batches);
                glr = &glPlay;
                std::printf("   hw: %s\n", glPlay.info().c_str());
                std::printf("   hw: city uploaded once - %zu batches, %zu tris,"
                            " %.1f MB in %.0f ms\n",
                            glPlay.uploadedBatches(), glPlay.uploadedTriangles(),
                            glPlay.uploadedBytes() / 1048576.0,
                            (nowS() - hu0) * 1000.0);
                std::printf("   hw: target %s\n", glPlay.windowed()
                            ? "the window's own buffer (eglSwapBuffers)"
                            : "offscreen, read back and blitted");
                std::printf("   hw: textures %zu as compressed blocks, %zu as RGBA8%s\n",
                            glPlay.compressedTextures(), glPlay.plainTextures(),
                            glPlay.haveS3tc() ? "" : " (no S3TC on this driver)");
                // The decoded copies are the card's problem now. On a phone
                // this is the difference between fitting and not: the GPU
                // reads the same RAM the host allocated from.
                const size_t freedTex = glPlay.releaseUploadedImages(texCache);
                if (freedTex)
                    std::printf("   hw: released %.1f MB of decoded texture"
                                " the card now holds\n", freedTex / 1048576.0);
            }
        }

        std::map<std::string, ScxFile> pmesh;
        CarStamp pcs{ &pmesh, &texCache };
        // The same atlas the street lamps use; a car's fake lights are
        // glows and nothing else, so without it they would not show at all.
        static TextureFile playFlareTex;
        const Image* playFlare = nullptr;
        {
            std::string fe;
            if (loadTexture(rootStr + "/maps/skydome/lensflare/Flares.ptx",
                            playFlareTex, &fe)) {
                playFlare = &playFlareTex.levels[0].image;
                if (const char* fd = getenv("SLRR_FLARE_DUMP")) writePng(fd, *playFlare);
            }
            else
                std::printf("   flare atlas: %s\n", fe.c_str());
        }
        std::vector<SceneBatch> carBatches;
        std::map<CarBatchKey, SceneBatch> carMap;

        const float dt = 1.f / 60.f;
        // Reading an axis the way the engine does: through the registered
        // native, not out of the host's table directly. It costs a VM call
        // per axis per frame and it is the difference between modelling the
        // input path and bypassing it.
        Class* ctrlCls = vm.find("java.io.Controller");
        Method* getAxis = ctrlCls
            ? vm.resolve(ctrlCls, "user_GetAxisVal", "(I)F") : nullptr;
        // user_GetAxisVal is an INSTANCE method, so it needs the player's
        // own Controller as the receiver - GameLogic.controllers[0], which
        // is what GameLogic's constructor assigns to player.controller.
        // Calling it on nothing gets as far as the host's nil-receiver guard
        // and no further, which reads as a dead throttle.
        Value ctrlObj = Value::nil();
        if (Class* glc = vm.find("java.game.GameLogic")) {
            auto it = glc->statics.find("controllers");
            if (it != glc->statics.end() && it->second.t == VT::Arr
                && it->second.a && !it->second.a->v.empty()
                && it->second.a->v[0].t == VT::Obj)
                ctrlObj = it->second.a->v[0];
        }
        auto axisNow = [&](int ax) -> float {
            // `drive` never boots the script, so there is no Controller to
            // call it on; the table is the same table the native reads.
            if (!getAxis || ctrlObj.t != VT::Obj) return controllerGetAxis(ax);
            std::vector<Value> aa{ Value::ofInt(ax) };
            return vm.invoke(getAxis, ctrlObj, aa).asF();
        };
        if (getenv("SLRR_BINDINGS")) {
            const int want[] = { AXIS_TURN_LEFTRIGHT, AXIS_THROTTLE,
                                 AXIS_BRAKE, AXIS_HANDBRAKE, AXIS_GEAR_UPDOWN };
            const char* nm[] = { "steer", "throttle", "brake", "handbrake",
                                 "gear" };
            for (size_t q = 0; q < sizeof want / sizeof *want; q++) {
                int k[8], dv[8]; float a[8], b2[8], c2[8], d2[8];
                const size_t n = controllerAxisKeys(want[q], k, dv, a, b2, c2,
                                                    d2, 8);
                for (size_t m = 0; m < n; m++)
                    std::printf("      %-10s dev %d key %3d (0x%02x)"
                                "  %.2f %.2f %.2f %.2f\n",
                                nm[q], dv[m], k[m], k[m], a[m], b2[m], c2[m], d2[m]);
            }
        }
        std::printf("   input: %s (%zu binding(s), %zu smoothing record(s))\n",
                    (getAxis && ctrlObj.t == VT::Obj)
                      ? "through the player's own java.io.Controller"
                      : "straight off the axis table - no Controller to call",
                    controllerBindingCount(), controllerSmoothCount());
        float steer = 0.f;
        float gearAxisWas = 0.f;
        int   camMode = playCamMode;
        double worst = 0.0, total = 0.0;
        double stampMs = 0, drawMs = 0, imgMs = 0;
        DriverControls rdc;                 // the rival's, kept for its lamps
        long contacts = 0, wallHits = 0, wallsSeen = 0, wallsMax = 0, trafficHits = 0;
        // The in-game menu, built from the shipped toolkit the first time it
        // is asked for. Tab or M raises it; while it is up the world holds
        // still and taps go to the gadgets instead of the car.
        GameMenu menu;
        long menuFrames = 0;
        bool menuWantsReset = false, quitRequested = false;
        bool scriptedTapDone = false;
        std::vector<WallSeg> nearWalls;
        double playerTime = -1.0, rivalTime = -1.0;
        bool   finished = false;
        long   finishFrame = 0;
        long frames = 0;
        auto nowSec = []() {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
        };
        const double t0 = nowSec();
        (void)t0;
        double next = nowSec();
        for (;;) {
            if (shown && !win.pump()) break;
            if (quitRequested) break;
            if (playFrames > 0 && frames >= playFrames) break;

            // --- the pointer ----------------------------------------------
            // Taps reach the UI toolkit whether or not a menu is up: with no
            // gadget under the finger the hit test finds nothing and the tap
            // costs a comparison per box. On the phone a tap only arrives
            // here at all if it was outside every driving zone, which is why
            // the middle of the screen is kept clear of controls.
            {
                // Hosting the career: its own step reads the pointer.
                const std::vector<Window::Tap> taps = gCityHost ? std::vector<Window::Tap>() : win.takeTaps();
                if (!taps.empty()) {
                    float uiSx = 1.469f, uiSy = 1.469f;
                    uiNodeScale(vm, nullptr, uiSx, uiSy);
                    for (const Window::Tap& t : taps) {
                        const float nx = (t.x * 2.f - 1.f) * uiSx;
                        const float ny = (1.f - t.y * 2.f) * uiSy;
                        if (!gameHitBoxAt(vm, nx, ny)) continue;
                        // What the gadget is for, read off the gadget the
                        // script's own findGadget returns. Synchronous: it
                        // only reads a field and cannot block.
                        const int cmd = gameGadgetCommandAt(vm, nx, ny);
                        // The script side goes on a task. A handler may
                        // reach Dialog.display(), which blocks until the
                        // player answers, and a handler called from inside
                        // the frame loop would have nowhere to park.
                        gameCursorClickAsync(vm, nx, ny);
                        if (getenv("SLRR_UI_TRACE"))
                            std::printf("[tap] %.3f %.3f -> command %#x\n",
                                        t.x, t.y, (unsigned)cmd);
                        switch (cmd) {
                            case 0x20000: menu.shown = false; break;   // resume
                            case 0x20001: camMode = (camMode + 1) % 4; break;
                            case 0x20002: menuWantsReset = true; break;
                            case 0x20003: menu.shown = false; quitRequested = true; break;
                            default: break;
                        }
                    }
                }
            }

            // Script threads. GameLogic's time refresher, anything a script
            // started, and any UI handler parked in a dialog - none of them
            // ran in this loop before, because nothing ticked the scheduler.
            if (gCityHost) { if (!gCityHost->step()) break; }
            else schedOf(vm).tick(dt);
            const bool hostWants = !gCityHost || gCityHost->wantFrame();

            // --- the menu --------------------------------------------------
            if (!gCityHost && (win.pressed(KEY_MENU) || (frames == playMenuAt && playMenuAt > 0))) {
                if (!menu.built) gameMenuBuild(vm, rootStr.c_str(), menu, W, H);
                if (menu.built) menu.shown = !menu.shown;
            }
            if (menu.shown) menuFrames++;
            // A scripted tap, so the whole chain - hit test, Group, gadget,
            // command, and what the game does with it - runs without a
            // finger. SLRR_PLAY_TAP="0.5 0.42" aims one at the next frame
            // the menu is up.
            if (menu.shown && menu.built && !scriptedTapDone) {
                if (const char* pt = getenv("SLRR_PLAY_TAP")) {
                    float tx = 0.5f, ty = 0.5f;
                    if (std::sscanf(pt, "%f %f", &tx, &ty) == 2)
                        win.notifyTap(tx, ty);
                    // Once. unsetenv is not portable to the MSVC/mingw CRT,
                    // and a flag says what it means anyway.
                    scriptedTapDone = true;
                }
            }

            // --- the pedals ----------------------------------------------
            DriverControls dc;
            const bool raceGreen = !gCityHost || !racing || botRaceCommandsSeen() > raceCmdsAtGrid || botRaceIsGreen();
            const bool kUp = win.held(KEY_UP), kDn = win.held(KEY_DOWN);
            // In `demo` nobody is driving, and in a headless run nobody can,
            // so the player's car gets a brain of its own on the same line.
            const bool autoPlayer = (playMode == "demo") || !shown || (gCityHost && gCityHost->autopilot);
            if (autoPlayer && racing) {
                dc = pbot.drive(vs, spec, &rs, dt);
                steer = dc.steer;
            } else {
                // The keyboard goes in through the ENGINE'S OWN AXES, not
                // straight into the vehicle model. java.io.Input names them
                // and java.io.Controller.user_GetAxisVal is how they are
                // read; nothing in the corpus reads that native, because the
                // engine drives the car from these values itself once the
                // script has said `controllable <carId>`. So this is the
                // real shape of the input path, with the host standing in
                // for the engine's own reader.
                // What the player's OWN control set says each axis is
                // worth right now. A binding is (axis, device, key, f0..f3)
                // and f3 is what the axis reads while that key is down:
                //     steer      key 203 LEFT  +1      key 205 RIGHT  -1
                //     throttle   key 200 UP    +1
                //     brake      key 208 DOWN  +1
                //     handbrake  key  57 SPACE +1
                //     gear       key  30 A     +1      key  44 Z      -1
                // which is the shipped save/controls/active_control_set, 51
                // bindings of it. Entries with device -1 are the unbound
                // joystick slots. Falling back to the arrow keys only
                // matters for `drive`, which never boots the script and so
                // never loads a control set.
                bool analogAxis = false;
                auto axisFromKeys = [&](int axis, float dflt) {
                    int k[8], dv[8]; float f0[8], f1[8], f2[8], f3[8];
                    const size_t n = controllerAxisKeys(axis, k, dv, f0, f1,
                                                        f2, f3, 8);
                    if (!n) return dflt;
                    float v = 0.f;
                    for (size_t m = 0; m < n; m++) {
                        if (dv[m] < 0 || k[m] < 0) continue;
                        if (dv[m] >= 2) {
                            // A controller: its value through the binding's
                            // own ranges, (from_min, from_max) -> (to_min, to_max).
                            const float span = f1[m] - f0[m];
                            if (std::fabs(span) < 1e-6f) continue;
                            float t = (hostInputAxis(dv[m], k[m]) - f0[m]) / span;
                            t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
                            const float out = f2[m] + (f3[m] - f2[m]) * t;
                            if (std::fabs(out) > 0.02f) analogAxis = true;
                            v += out;
                        } else if (dv[m] == 0 && win.heldDik(k[m])) v += f3[m];
                    }
                    if (v >  1.f) v =  1.f;
                    if (v < -1.f) v = -1.f;
                    return v;
                };
                // Headless runs hold a part throttle so a recording or a
                // benchmark actually goes somewhere; with a window, the
                // throttle is whatever the player is pressing and nothing
                // else. The log says which, because a benchmark that drives
                // itself is easy to mistake for a car with a mind of its own.
                const float wantT = shown
                    ? axisFromKeys(AXIS_THROTTLE, kUp ? 1.f : 0.f)
                    : kHeadlessThrottle;
                // `bias` steers a headless run, so world collision can be
                // driven into on purpose rather than waited for.
                const float wantB = shown
                    ? axisFromKeys(AXIS_BRAKE, kDn ? 1.f : 0.f) : 0.f;
                analogAxis = false;
                float wantS = axisFromKeys(AXIS_TURN_LEFTRIGHT, 0.f);
                const bool wheelSteer = analogAxis;
                if (!shown && playBias != 0.f) wantS = playBias;
                else if (!controllerBindingCount()) {
                    wantS = 0.f;
                    if (win.held(KEY_LEFT))  wantS += 1.f;
                    if (win.held(KEY_RIGHT)) wantS -= 1.f;
                }
                // A key is on or off and a wheel is not, so the axis ramps.
                // The control set can say how fast - that is what
                // Input.setAxisSmooth is for - and the first of its four
                // numbers is the rate that fits what a keyboard needs.
                float sm[5];
                float onRate = 3.0f, offRate = 6.0f;
                if (controllerSmoothFor(AXIS_TURN_LEFTRIGHT, sm)
                    && sm[0] > 0.05f && sm[0] < 100.f) {
                    onRate = sm[0];
                    offRate = sm[1] > 0.05f ? sm[1] : sm[0] * 2.f;
                }
                const float rate = (wantS == 0.f) ? offRate : onRate;
                // A wheel or a stick is already analogue: it goes straight in.
                if (wheelSteer) steer = wantS;
                else steer += (wantS - steer) * std::min(1.f, rate * dt);

                controllerSetAxis(AXIS_THROTTLE,        wantT);
                controllerSetAxis(AXIS_BRAKE,           wantB);
                controllerSetAxis(AXIS_TURN_LEFTRIGHT,  steer);
                controllerSetAxis(AXIS_HANDBRAKE,
                                  axisFromKeys(AXIS_HANDBRAKE,
                                               win.held(KEY_SPACE) ? 1.f : 0.f));
                controllerSetAxis(AXIS_GEAR_UPDOWN,
                                  axisFromKeys(AXIS_GEAR_UPDOWN, 0.f));

                // ... and read back out the way the engine would.
                dc.throttle  = axisNow(AXIS_THROTTLE);
                dc.brake     = axisNow(AXIS_BRAKE);
                dc.steer     = axisNow(AXIS_TURN_LEFTRIGHT);
                dc.handbrake = axisNow(AXIS_HANDBRAKE);
            }

            // Automatic box: the shipped cars list their ratios and a
            // redline, so the shift points come straight out of the cfg. A
            // brain picks its own gear and is left alone.
            int g = dc.gear;
            if (!(autoPlayer && racing)) {
                g = vs.gear;
                // Reverse on the automatic box, the way the game does it:
                // stopped, brake held, no throttle - it goes into reverse,
                // and from then the brake pedal is what drives. Throttle
                // when stopped in reverse is forward again.
                if (g >= 1 && vs.vx < 0.5f && dc.brake > 0.5f && dc.throttle < 0.1f) g = -1;
                else if (g < 0 && vs.vx > -0.5f && dc.throttle > 0.5f) g = 1;
                if (g >= 1 && !spec.gears.empty()) {
                    if (vs.rpm > spec.redline * 0.93f
                        && g < (int)spec.gears.size()) g++;
                    else if (vs.rpm < spec.redline * 0.42f && g > 1) g--;
                }
                // A manual shift, from the gear axis rather than a key of
                // this harness's own choosing: the control set binds A and Z.
                const float gx = axisNow(AXIS_GEAR_UPDOWN);
                if (gx > 0.5f && gearAxisWas <= 0.5f
                    && g < (int)spec.gears.size()) g++;
                if (gx < -0.5f && gearAxisWas >= -0.5f && g > 1) g--;
                gearAxisWas = gx;
                if (win.pressed(KEY_SHIFT_UP) && g < (int)spec.gears.size()) g = g < 0 ? 1 : g + 1;
                if (win.pressed(KEY_SHIFT_DOWN) && g > 1) g--;
                else if (win.pressed(KEY_SHIFT_DOWN) && g == 1 && vs.vx < 1.f) g = -1;
                if (g < 0) std::swap(dc.throttle, dc.brake);
            }
            // The horn: the control set's AXIS_HORN, or H. Honking at a
            // street racer is how the career challenges one.
            if (gCityHost && !autoPlayer) {
                bool horn = false;
                int hk[8], hd[8];
                const size_t nh = controllerAxisKeys(54, hk, hd, nullptr, nullptr, nullptr, nullptr, 8);
                for (size_t q = 0; q < nh && !horn; q++) {
                    if (hd[q] == 0) horn = win.heldDik(hk[q]);
                    else if (hd[q] >= 2) horn = hostInputAxis(hd[q], hk[q]) > 0.5f;
                }
                if (!nh) horn = win.heldDik(35);
                if (horn) hostSetDrivenHorn(true);
                audioWorldHorn(horn);
            }
            // On the grid before the green light, and stopping once over the
            // line when nobody is driving: the script says "brake" to the
            // winner's car itself, and a bot past the end of its route has
            // nowhere left to steer to.
            if (racing && gCityHost && (!raceGreen || (autoPlayer && pbot.arrived))) {
                dc.throttle = 0.f; dc.brake = 1.f;
                if (g < 1) g = 1;
                if (pbot.arrived) dc.steer = 0.f;
            }
            dc.gear = g;
            vs.gear = g;
            if (getenv("SLRR_DRIVETRACE") && (frames % 60) == 0)
                std::printf("[drive] thr %.2f brk %.2f steer %.2f hb %.2f"
                            " gear %d vx %.2f rpm %.0f pos %.1f %.1f %.1f\n",
                            dc.throttle, dc.brake, dc.steer, dc.handbrake,
                            dc.gear, vs.vx, vs.rpm, vs.pos[0], vs.pos[1],
                            vs.pos[2]);
            if (getenv("SLRR_DRIVETRACE") && (frames % 60) == 0 && racing)
                std::printf("[race]  me lat %.1f want %.1f arc %.0f%s | rival pos %.1f %.1f %.1f v %.1f lat %.1f arc %.0f\n",
                            pbot.lateral, pbot.targetSpeed, pbot.arc, pbot.recovering ? " LOST" : "",
                            rs.pos[0], rs.pos[1], rs.pos[2], rs.speed(), rbot.lateral, rbot.arc);
            // A menu PAUSES the world. The pedals are read and the brain
            // still thinks, but nothing integrates, so the car is exactly
            // where it was when the menu goes away. It is also what makes
            // the overlay affordable on the GL path, where a frame has to
            // come back from the card before anything can be drawn over it.
            if (!menu.shown) {
                const float vxWas = vs.vx;
                vs.step(spec, dc, dt);
                if (getenv("SLRR_FX_TRACE") && vs.vx < -6.f && dc.gear > 0 && (frames % 30) == 0)
                    std::printf("[vx] frame %ld before %.3f after step %.3f\n", frames, vxWas, vs.vx);
                // Wear: the dissipated power the model just computed, spent
                // against each part's own `intdamage` budget.
                DamageLoad dl;
                for (int k = 0; k < 4; k++) {
                    dl.tyreW[k] = vs.tyreW[k];
                    dl.brakeW[k] = vs.brakeW[k];
                    dl.damperW[k] = vs.damperW[k];
                }
                dl.engineW = vs.engineW;
                damageWear(pdmg, pc, dcfg, dl, dt);
                // And the condition feeds straight back into the model, so a
                // bent corner steers and brakes like one from the next frame.
                damageApply(pdmg, spec);
            }

            // The model is planar, so the road supplies the height - and,
            // when asked, puts the car back on it.
            const Projection pr = net.project(GVec{vs.pos[0], vs.pos[1], vs.pos[2]});
            {
                // The terrain itself where there is some under the car (a
                // kerb is a step up, a drop of more than a couple of metres
                // is not the same ground); the road's own height otherwise.
                float gy = 0.f;
                if (terrainHeightAt(batches, grids, vs.pos[0], vs.pos[2], vs.pos[1], 0.8f, 2.5f, &gy))
                    vs.setHeight(gy);
                else if (pr.ok) vs.setHeight(pr.point.y);
            }
            if ((win.pressed(KEY_RESET) || menuWantsReset) && pr.ok) {
                menuWantsReset = false;
                const float p0[3] = {pr.point.x, pr.point.y, pr.point.z};
                const float t1[3] = {pr.tangent.x, pr.tangent.y, pr.tangent.z};
                vs.placeOn(p0, t1, 0.f);
                vs.gear = 1;
                steer = 0.f;
            }
            if (win.pressed(KEY_CAM)) camMode = (camMode + 1) % 4;

            // --- the camera ----------------------------------------------
            const float fx = std::sin(vs.yaw), fz = std::cos(vs.yaw);
            float ceye[3], cat[3];
            if (camMode == 1) {            // bumper
                ceye[0] = vs.pos[0] + fx * 1.6f;
                ceye[1] = vs.pos[1] + 1.05f;
                ceye[2] = vs.pos[2] + fz * 1.6f;
            } else if (camMode == 2) {     // a long way back
                ceye[0] = vs.pos[0] - fx * 14.f;
                ceye[1] = vs.pos[1] + 5.0f;
                ceye[2] = vs.pos[2] - fz * 14.f;
            } else {                       // chase
                ceye[0] = vs.pos[0] - fx * 6.2f;
                ceye[1] = vs.pos[1] + 2.3f;
                ceye[2] = vs.pos[2] - fz * 6.2f;
            }
            cat[0] = vs.pos[0] + fx * 10.f;
            cat[1] = vs.pos[1] + 1.0f;
            cat[2] = vs.pos[2] + fz * 10.f;
            if (camMode == 3) {
                // The front-left wheel, from outside and slightly ahead.
                // There is no other way to see whether a wheel is turning,
                // steering, leaning or sitting in its arch.
                const float lx = fz, lz = -fx;          // the model's own left
                ceye[0] = vs.pos[0] + lx * 2.6f + fx * 1.0f;
                ceye[1] = vs.pos[1] + 0.9f;
                ceye[2] = vs.pos[2] + lz * 2.6f + fz * 1.0f;
                cat[0] = vs.pos[0] + lx * 0.7f + fx * 1.35f;
                cat[1] = vs.pos[1] + 0.25f;
                cat[2] = vs.pos[2] + lz * 0.7f + fz * 1.35f;
            }

            // --- the car, stamped where it is now ------------------------
            // The rival drives itself, on its own route, with the player as
            // the car it is racing.
            if (racing && !menu.shown) {
                DriverControls rc2;
                if (raceGreen && !rbot.arrived) rc2 = rbot.drive(rs, rspec, &vs, dt);
                else { rc2.brake = 1.f; rc2.gear = std::max(rs.gear, 1); }
                rdc = rc2;
                rs.gear = rc2.gear;
                rs.step(rspec, rc2, dt);
                float rp[3], rt[3];
                rbot.spline.sample(rbot.arc, rp, rt);
                rs.setHeight(rp[1]);
                if (gCityHost && gCityHost->rivalPose) gCityHost->rivalPose(rs.pos, rs.yaw);
            }

            // --- collision ----------------------------------------------
            // Both cars have moved; now they are not allowed to be in the
            // same place. Several passes because one impulse can push a car
            // into the next thing.
            if (racing) {
                for (int it = 0; it < 3; it++) {
                    float cp[3] = {0, 0, 0};
                    const float j = collideCars(vs, spec, pshape,
                                                rs, rspec, rshape,
                                                0.15f, 0.45f, cp);
                    if (j <= 0.f) break;
                    if (it == 0) { contacts++; audioWorldImpact(j / spec.mass); }
                    if (damageImpact(pdmg, pc, dcfg, cp, j, spec.mass)) dmgHits++;
                }
            }
            // Traffic. Sixty cars on the road that could be driven clean
            // through until now: the fleet was simulated, placed and drawn,
            // and nothing ever asked whether the player was inside one.
            //
            // And they MOVE now. The fleet was being stamped once into the
            // static city batches, so every car in the playable scene was
            // parked - the simulation that drives them ran only in its own
            // harness.
            if (!menu.shown) {
                TrafficSim& ts = trafficSim();
                ts.obstacles.clear();
                ts.obstacles.push_back({vs.pos[0], vs.pos[1], vs.pos[2]});
                if (racing) ts.obstacles.push_back({rs.pos[0], rs.pos[1], rs.pos[2]});
                ts.step(dt);
            }
            // The career's city: the fleet and the crowd stay round the car.
            if (gCityHost && frames % 30 == 0) {
                trafficSim().follow(vs.pos, 330.f, 300.f, 90.f);
                {
                    static const float kPedR = getenv("SLRR_PED_RADIUS") ? (float)std::atof(getenv("SLRR_PED_RADIUS")) : 0.f;
                    if (kPedR > 0.f) pedSim().follow(vs.pos, kPedR * 1.5f, kPedR, 0.f);
                    else pedSim().follow(vs.pos, 220.f, 200.f, 40.f);
                }
            }
            if (!trafficSim().cars.empty()) {
                const CarShape tshape{2.2f, 0.9f};
                for (TrafficCar& t : trafficSim().cars) {
                    if (!t.alive) continue;
                    const float dx = t.pos[0] - vs.pos[0];
                    const float dz = t.pos[2] - vs.pos[2];
                    if (dx*dx + dz*dz > 64.f) continue;     // 8 m, then the box test
                    float cp[3] = {0, 0, 0};
                    const float j = collideTraffic(vs, spec, pshape,
                                                   t.pos[0], t.pos[1], t.pos[2],
                                                   t.yaw, t.speed, tshape,
                                                   1400.f, 0.2f, 0.5f, cp);
                    if (j > 0.f) {
                        trafficHits++;
                        audioWorldImpact(j / spec.mass);
                        if (t.speed < t.cruise) t.waiting = false;
                        if (damageImpact(pdmg, pc, dcfg, cp, j, spec.mass)) dmgHits++;
                    }
                }
            }
            if (playWalls) {
                wallsNear(batches, grids, vs.pos[0], vs.pos[1], vs.pos[2],
                          6.f, nearWalls);
                wallsSeen += nearWalls.size();
                wallsMax = std::max(wallsMax, (long)nearWalls.size());
                {
                    float cp[3] = {0, 0, 0}, big = 0.f;
                    const long wh0 = wallHits;
                    wallHits += collideWalls(vs, spec, pshape, nearWalls.data(),
                                             nearWalls.size(), 0.1f, 0.6f,
                                             cp, &big);
                    if (wallHits > wh0 && getenv("SLRR_WALL_TRACE") && (frames % 15) == 0) {
                        // Which wall: the segment nearest the contact.
                        int bestI = -1; float bestD = 1e9f;
                        for (size_t wi = 0; wi < nearWalls.size(); wi++) {
                            const WallSeg& w = nearWalls[wi];
                            const float ex = w.x1 - w.x0, ez = w.z1 - w.z0;
                            const float l2 = std::max(ex*ex + ez*ez, 1e-6f);
                            float t = ((vs.pos[0]-w.x0)*ex + (vs.pos[2]-w.z0)*ez) / l2;
                            t = std::max(0.f, std::min(1.f, t));
                            const float dx = w.x0 + t*ex - vs.pos[0], dz = w.z0 + t*ez - vs.pos[2];
                            const float d = dx*dx + dz*dz;
                            if (d < bestD) { bestD = d; bestI = (int)wi; }
                        }
                        if (bestI >= 0) {
                            const WallSeg& w = nearWalls[bestI];
                            const SceneBatch& b = batches[(size_t)w.src];
                            std::printf("[wall] car (%.1f %.2f %.1f) hit (%.1f %.1f) seg (%.1f,%.1f)-(%.1f,%.1f) y %.2f..%.2f %s\n",
                                        vs.pos[0], vs.pos[1], vs.pos[2], cp[0], cp[2],
                                        w.x0, w.z0, w.x1, w.z1, w.yLo, w.yHi,
                                        b.texFile ? b.texFile->path.c_str() : "?");
                        }
                    }
                    if (big > 0.f) audioWorldImpact(big / spec.mass);
                    if (big > 0.f && damageImpact(pdmg, pc, dcfg, cp, big, spec.mass))
                        dmgHits++;
                }
                if (racing) {
                    wallsNear(batches, grids, rs.pos[0], rs.pos[1], rs.pos[2],
                              6.f, nearWalls);
                    const long rh = collideWalls(rs, rspec, rshape, nearWalls.data(),
                                 nearWalls.size());
                    if (rh && getenv("SLRR_WALL_TRACE") && (frames % 15) == 0) {
                        for (const WallSeg& w : nearWalls) {
                            const float ex = w.x1 - w.x0, ez = w.z1 - w.z0;
                            const float l2 = std::max(ex*ex + ez*ez, 1e-6f);
                            float t = ((rs.pos[0]-w.x0)*ex + (rs.pos[2]-w.z0)*ez) / l2;
                            t = std::max(0.f, std::min(1.f, t));
                            const float dx = w.x0 + t*ex - rs.pos[0], dz = w.z0 + t*ez - rs.pos[2];
                            if (dx*dx + dz*dz > 6.f) continue;
                            const SceneBatch& b = batches[(size_t)w.src];
                            std::printf("[wallR] car (%.1f %.2f %.1f) seg (%.1f,%.1f)-(%.1f,%.1f) y %.2f..%.2f %s\n",
                                        rs.pos[0], rs.pos[1], rs.pos[2],
                                        w.x0, w.z0, w.x1, w.z1, w.yLo, w.yHi,
                                        b.texFile ? b.texFile->path.c_str() : "?");
                        }
                    }
                }
            }

            const double cs0 = nowSec(); (void)cs0;
            carMap.clear();
            carSpots.clear();
            carGlows.clear();
            // What each car's lamps are doing. Lights on whenever the world
            // is dark, brakes on the pedal, reverse when it is rolling
            // backwards.
            auto lampsOf = [&](const DriverControls& c, const VehicleState& v) {
                uint32_t m = atNight ? LAMP_ON : 0u;
                if (c.brake > 0.05f) m |= LAMP_BRAKE;
                if (v.vx < -0.4f)    m |= LAMP_REVERSE;
                return m;
            };
            const uint32_t pmask = lampsOf(dc, vs);
            // Roll, steer and lean. The roll angle is the road speed over
            // the rolling radius - the same relation the drivetrain uses -
            // and the steer is the input through the car's own maxsteer,
            // applied only to the wheels the cfg's `wheel` flags say are
            // steered. Camber and toe come from the damage model, so a bent
            // corner is visible from outside rather than only in the numbers.
            {
                const float rr = spec.wheelRadius > 0.05f ? spec.wheelRadius : 0.31f;
                // MINUS: the car's own model space has -z forward, which
                // is why the stamp turns everything by yaw + pi. A wheel
                // rolling forward therefore turns its top toward -z, and
                // Rx(+t) takes the top toward +z.
                if (!menu.shown) wheelSpin -= vs.vx / rr * dt;
                const float twoPi = 6.28318531f;
                if (wheelSpin > twoPi || wheelSpin < -twoPi)
                    wheelSpin = std::fmod(wheelSpin, twoPi);
                const float sIn = dc.steer < -1.f ? -1.f : (dc.steer > 1.f ? 1.f : dc.steer);
                const float delta = sIn * spec.maxSteer;
                const float d2r = 0.0174532925f;
                // A forced pose, for looking at the geometry: degrees of
                // extra spin per frame, steer and camber.
                static float dbgSpin = 0.f, dbgSteer = 0.f, dbgCamber = 0.f;
                static bool dbgRead = false;
                if (!dbgRead) {
                    dbgRead = true;
                    if (const char* e2 = getenv("SLRR_WHEEL_DEBUG"))
                        std::sscanf(e2, "%f,%f,%f", &dbgSpin, &dbgSteer, &dbgCamber);
                }
                if (dbgSpin != 0.f) wheelSpin += dbgSpin * d2r;
                for (int k = 0; k < 4; k++) {
                    const bool steered = (size_t)k < pc.cfg.wheels.size()
                                       && pc.cfg.wheels[(size_t)k].drive[0] != 0.f;
                    wpose[k].spin = wheelSpin;
                    wpose[k].steer = (steered ? delta : 0.f)
                                   + (pdmg.toeDeg[k] + dbgSteer) * d2r;
                    wpose[k].camber = (pdmg.camberDeg[k] + dbgCamber) * d2r;
                    wpose[k].hide = false;
                }
                for (int k : pdmg.detached)
                    if (k >= 0 && (size_t)k < pieceHidden.size()) pieceHidden[(size_t)k] = 1;
            }
            CarStamp pcsMe = pcs;
            if (gCityHost) pcsMe.look = gCityHost->look;
            const size_t carTris = stampCarAt(pc, vs.pos, vs.yaw, 0, pcsMe,
                                              carMap, nullptr, !playAllParts,
                                              pmask, &carSpots, &carGlows,
                                              playFlare, wpose, &pieceHidden);
            // The fleet, where it is this frame, with its wheels turning at
            // its own speed. Body panels only (`bodyOnly`): a traffic car's
            // engine bay is never seen and there are sixty of them.
            size_t trafficTrisF = 0;
            if (!trafficFleet.empty() && !trafficSim().cars.empty()) {
                CarStamp tcs{ &trafficMesh, &texCache };
                const std::vector<TrafficCar>& tcars = trafficSim().cars;
                if (trafficSpin.size() != tcars.size())
                    trafficSpin.assign(tcars.size(), 0.f);
                for (size_t ti = 0; ti < tcars.size(); ti++) {
                    const TrafficCar& tc = tcars[ti];
                    if (!tc.alive) continue;
                    const size_t fi = (size_t)tc.id % trafficFleet.size();
                    const Car& tf = trafficFleet[fi];
                    float rrT = 0.31f;
                    if (!tf.cfg.wheels.empty() && tf.cfg.wheels[0].radius > 0.05f)
                        rrT = tf.cfg.wheels[0].radius;
                    if (!menu.shown) trafficSpin[ti] -= tc.speed / rrT * dt;
                    const float dxT = tc.pos[0] - vs.pos[0];
                    const float dzT = tc.pos[2] - vs.pos[2];
                    if (dxT*dxT + dzT*dzT > playFar * playFar) continue;
                    WheelPose tp[4];
                    for (int k = 0; k < 4; k++) tp[k].spin = trafficSpin[ti];
                    const float cpos2[3] = { tc.pos[0], tc.pos[1], tc.pos[2] };
                    trafficTrisF += stampCarAt(tf, cpos2, tc.yaw,
                                               (int)((uint32_t)tc.id), tcs,
                                               carMap, nullptr, true, 0,
                                               nullptr, nullptr, nullptr, tp);
                }
            }
            // The crowd, where it is this frame.
            size_t pedTrisF = 0, pedDrawnF = 0;
            if (!pedModels.empty() && !pedSim().peds.empty()) {
                if (!menu.shown) {
                    // Each pedestrian walks at its own model's pace, give or
                    // take a tenth, so the feet do not skate.
                    for (Pedestrian& pd : pedSim().peds) {
                        const PedModel& pm = pedModels[(size_t)pd.id % pedModels.size()];
                        if (pm.rig.naturalSpeed > 0.f)
                            pd.speed = pm.rig.naturalSpeed
                                * (0.9f + 0.2f * (float)((uint32_t)pd.id * 40503u % 1000u) * 0.001f);
                    }
                    pedSim().step(dt);
                }
                pedTrisF = stampPedsInto(pedModels, pedSim().peds, carMap,
                                         nullptr, vs.pos[0], vs.pos[2],
                                         playFar, &pedDrawnF);
            }
            if (frames == 0 && !pedSim().peds.empty())
                std::printf("   pedestrians: %zu live, %zu within %.0f m,"
                            " %zu triangles in frame 0 (walking)\n",
                            pedSim().peds.size(), pedDrawnF, playFar, pedTrisF);
            if (frames == 0 && !trafficSim().cars.empty())
                std::printf("   traffic: %zu cars live, %zu triangles in frame 0"
                            " (stamped every frame, wheels turning)\n",
                            trafficSim().cars.size(), trafficTrisF);
            if (frames == 0) {
                size_t n2 = 0, nr = 0, ni = 0;
                for (const auto& kv : carMap) {
                    n2 += kv.second.tex2File != nullptr;
                    nr += kv.second.reflectAmount > 0.f;
                    ni += kv.second.texIllum != nullptr;
                }
                std::printf("   car materials: %zu with a second layer, %zu"
                            " reflective, %zu emissive\n", n2, nr, ni);
            }
            if (frames == 0)
                std::printf("   the car is %zu triangles in %zu batches\n",
                            carTris, carMap.size());
            if (racing && !getenv("SLRR_NO_RIVAL"))
                stampCarAt(rc, rs.pos, rs.yaw, 1, pcs, carMap, nullptr,
                           !playAllParts, lampsOf(rdc, rs), &carSpots,
                           &carGlows, playFlare);
            carBatches.clear();
            for (auto& kv : carMap)
                if (!kv.second.idx.empty()) carBatches.push_back(std::move(kv.second));

            const double fs = nowSec();
            chatty = false;
            st = RasterStats{};
            const double f0 = nowSec();
            const size_t sub = hostWants ? drawFrame(ceye, cat, &carBatches, true, playFar) : 0;
            const double f1 = nowSec();
            if (gCityHost)
                gCityHost->pose(vs.pos, vs.yaw, vs.speed(), vs.rpm, vs.gear, dc.throttle);
            {
                // The world's own sounds round the car, heard from the camera.
                const float fx = cat[0] - ceye[0], fz = cat[2] - ceye[2];
                const float fl = std::sqrt(fx*fx + fz*fz);
                const float right[3] = { fl > 1e-4f ? -fz / fl : 1.f, 0.f, fl > 1e-4f ? fx / fl : 0.f };
                audioSetListener(ceye, right);
                WorldCar me;
                for (int k = 0; k < 3; k++) me.pos[k] = vs.pos[k];
                me.speed = vs.speed(); me.rpm = vs.rpm; me.gear = vs.gear;
                me.slip = std::max(std::fabs(vs.slipRear), std::max(std::fabs(vs.slipFront), vs.sideslip));
                WorldCar other;
                if (racing) {
                    for (int k = 0; k < 3; k++) other.pos[k] = rs.pos[k];
                    other.speed = rs.speed(); other.rpm = rs.rpm; other.gear = rs.gear;
                }
                if (!menu.shown) audioWorldUpdate(me, racing ? &other : nullptr, dt);
            }
            stampMs += (f0 - fs) * 1000.0;
            drawMs  += (f1 - f0) * 1000.0;
            worst = std::max(worst, f1 - f0);
            total += f1 - f0;

            const double i0 = nowSec();
            // With a GL window surface the frame is already where it belongs;
            // all that is left is to show it. The readback-and-blit path
            // below is for the software rasteriser and for an offscreen GL
            // context, which is what a headless run gets.
            // The menu goes on TOP of the finished frame, which means the
            // frame has to be in the software buffer first. On the GL window
            // path it is on the card, so it comes back - once per paused
            // frame, which costs nothing that matters because nothing is
            // moving - and then the blit presents the composited result
            // rather than the swap.
            // The career's UI is such an overlay on every frame.
            const bool overlay = (menu.shown && menu.built) || (gCityHost != nullptr);
            const bool swapped = !overlay && glr && glPlay.windowed()
                              && glPlay.present();
            Image img;
            if (hostGl && glr) {
                // The career draws its UI over the frame and shows it.
                if (hostWants) gCityHost->overlay(fb);
            } else
            if (hostWants && (!swapped || !playRecordDir.empty())) {
                if (glr && glPlay.windowed() && overlay) glPlay.readbackInto(fb);
                else if (swapped) glPlay.readbackInto(fb);
                if (gCityHost) gCityHost->overlay(fb);
                else if (overlay) gameMenuDraw(vm, rootStr.c_str(), menu, fb);
                img = fb.toImage();
                if (!swapped && shown)
                    win.present(img.rgba.data(), (int)img.width, (int)img.height);
            }
            imgMs += (nowSec() - i0) * 1000.0;
            if (!playRecordDir.empty()) {
                char fn[512];
                std::snprintf(fn, sizeof fn, "%s/f%05ld.png",
                              playRecordDir.c_str(), frames);
                writePng(fn, img);
            }
            // The finish line. City.startRace hangs a 20 m sphere on it, so
            // that is the radius a car has to reach.
            if (racing) {
                // SIM time, not wall time: a headless record runs slower
                // than real time and a fast machine faster, and the race is
                // the same race either way.
                const double tNow = (double)frames * dt;
                auto atFinish = [&](const VehicleState& v) {
                    const float dx = v.pos[0] - ho.finish[0];
                    const float dz = v.pos[2] - ho.finish[2];
                    return dx*dx + dz*dz < 20.f * 20.f;
                };
                // A brain stops when its own route runs out, which can be a
                // few metres short of the sphere, so take either.
                if (playerTime < 0.0 && (atFinish(vs)
                                         || (autoPlayer && racing && pbot.arrived))) {
                    playerTime = tNow;
                    std::printf("   >>> %s crosses the line at %.1f s\n",
                                autoPlayer ? "the demo car" : "YOU", tNow);
                }
                if (rivalTime < 0.0 && (atFinish(rs) || rbot.arrived)) {
                    rivalTime = tNow;
                    std::printf("   >>> the rival crosses the line at %.1f s\n", tNow);
                }
                if (playerTime >= 0.0 && rivalTime >= 0.0 && !finished) {
                    finished = true;
                    std::printf("   *** %s by %.2f s ***\n",
                                playerTime < rivalTime
                                  ? (autoPlayer ? "the demo car wins" : "YOU WIN")
                                  : "the rival wins",
                                std::fabs(playerTime - rivalTime));
                    finishFrame = frames;
                }
                // Let the result sit on screen for a couple of seconds.
                // In the career the script ends it (a result screen, or the
                // demo going back to the menu) by leaving the section.
                if (finished && frames > finishFrame + 120 && !gCityHost) break;
            }
            if (frames == 0)
                std::printf("   lamps: %zu spot(s), %zu glow(s), flare atlas %s\n",
                            carSpots.size(), carGlows.size(),
                            playFlare ? "loaded" : "MISSING");
            if (getenv("SLRR_PLAY_CAM"))
                std::printf("[cam] frame %ld  cam %.2f %.2f %.2f %.2f %.2f %.2f\n",
                            frames, ceye[0], ceye[1], ceye[2],
                            cat[0], cat[1], cat[2]);
            if (frames == 0 || (frames % 60) == 0)
                std::printf("   frame %4ld  %6.1f ms  %6zu tris submitted, "
                            "%6zu drawn   %5.0f km/h  gear %d  %6.0f rpm\n",
                            frames, (f1 - f0) * 1000.0, sub, st.drawn,
                            vs.speed() * 3.6f, vs.gear, vs.rpm);
            // One marker, once, when a frame has actually reached the
            // screen. The Android loading overlay watches for it; on desktop
            // the sink is null and this costs a null check.
            if (frames == 0) progress("running");
            frames++;
            // Keep real time when there is a person watching.
            if (shown) {
                next += dt;
                const double slack = next - nowSec();
                if (slack > 0) {
                    struct timespec ts;
                    ts.tv_sec = (time_t)slack;
                    ts.tv_nsec = (long)((slack - (double)ts.tv_sec) * 1e9);
                    nanosleep(&ts, nullptr);
                } else next = nowSec();
            }
        }
        if (frames && playWalls)
            std::printf("   walls: %ld within reach on an average frame,"
                        " %ld at most\n", wallsSeen / frames, wallsMax);
        if (menuFrames)
            std::printf("   menu: up for %ld of %ld frames\n", menuFrames, frames);
        if (dmgHits || !pdmg.pristine()) {
            std::printf("   damage          : %ld impacts landed on parts;"
                        " body %.2f, engine %.2f\n", dmgHits, pdmg.bodyCond,
                        pdmg.engineCond);
            static const char* dcn[4] = {"FL", "FR", "RL", "RR"};
            std::printf("      per corner   :");
            for (int k = 0; k < 4; k++)
                std::printf("  %s tyre %.2f brake %.2f susp %.2f (camber %+.1f)",
                            dcn[k], pdmg.tyreCond[k], pdmg.brakeCond[k],
                            pdmg.suspCond[k], pdmg.camberDeg[k]);
            std::printf("\n");
            if (!pdmg.detached.empty()) {
                std::printf("      fell off     :");
                for (int k : pdmg.detached)
                    std::printf(" %s", pc.pieces[(size_t)k].name.c_str());
                std::printf("\n");
            }
        }
        if (contacts || wallHits || trafficHits)
            std::printf("   contact: %ld car-to-car, %ld traffic, %ld wall\n",
                        contacts, trafficHits, wallHits);
        std::printf("   %ld frames, %.1f ms average, %.1f ms worst (%.1f fps)\n",
                    frames, frames ? total / frames * 1000.0 : 0.0, worst * 1000.0,
                    frames && total > 0 ? frames / total : 0.0);
        if (frames)
            std::printf("   per frame: stamp %.1f, clear %.1f, lights %.1f, env %.1f,"
                        " sky %.1f, batches %.1f, glows %.1f, present %.1f ms\n",
                        stampMs / frames, clearMs / frames, lightMs / frames,
                        envMs / frames, skyMs / frames, batchMs / frames,
                        glowMs / frames, imgMs / frames);
        if (frames && shadowMs > 0.0)
            std::printf("   sun shadows: %.1f ms a drawn frame\n", shadowMs / std::max(1L, (long)frames));
        return 0;
    }

    const double stillT0 = nowS();
    const size_t framesTris = drawFrame(eye, at, nullptr, false, 0.f);
    const double stillMs = (nowS() - stillT0) * 1000.0;
    (void)framesTris;


    const Image img = fb.toImage();
    if (!writePng(outPath, img)) { std::printf("cannot write %s\n", outPath); return 1; }
    std::printf("%s -> %s  (%dx%d, %s view)\n", want, outPath, W, H, mode.c_str());
    std::printf("   software: %.0f ms for the frame (%d thread%s, no culling)\n",
                stillMs, playThreads ? playThreads : 1,
                (playThreads ? playThreads : 1) == 1 ? "" : "s");
    // --------------------------------------------------------- the same frame,
    // on the card. `gl out.png` replays exactly what the software path just
    // drew: same matrix, same lights, same LookParams, and the same two-pass
    // order. The two cannot match byte for byte - the software path picks a
    // mip level per TRIANGLE and GL picks one per PIXEL - so the test is a
    // mean error and a share of pixels within a tolerance, not equality.
    if (!glOut.empty()) {
        if (!lastFrame.valid) {
            std::printf("gl: nothing recorded to replay\n");
        } else {
            GlRenderer gl;
            std::string ge;
            if (!gl.init(W, H, &ge)) {
                std::printf("gl: %s\n", ge.c_str());
            } else {
                std::printf("   gl: %s\n", gl.info().c_str());
                double t0 = nowS();
                gl.upload(batches);
                const double upMs = (nowS() - t0) * 1000.0;
                GlFrame gf;
                gf.mvp = lastFrame.mvp;
                for (int k = 0; k < 3; k++) gf.eye[k] = lastFrame.eye[k];
                gf.lit = &lastFrame.lit;
                gf.unlit = &lastFrame.unlit;
                gf.selfLit = &lastFrame.selfLit;
                for (int k = 0; k < 3; k++) gf.clear[k] = lastFrame.clear[k];
                gf.skyVerts = lastSky.verts;
                gf.skyVertexCount = lastSky.vcount;
                gf.skyIdx = lastSky.idx;
                gf.skyIndexCount = lastSky.icount;
                gf.skyMvp = lastSky.mvp;
                gf.skyTex = lastSky.tex;
                gl.draw(gf, lastFrame.look);          // warm: shaders compile here
                t0 = nowS();
                const int reps = 4;
                for (int r = 0; r < reps; r++) gl.draw(gf, lastFrame.look);
                const double drawMs = (nowS() - t0) * 1000.0 / reps;
                Image gimg;
                gl.readback(gimg);
                if (!writePng(glOut.c_str(), gimg))
                    std::printf("gl: cannot write %s\n", glOut.c_str());
                std::printf("   gl: uploaded %zu batches, %zu tris, %.1f MB in %.0f ms;"
                            " drew %zu batches in %.1f ms a frame\n",
                            gl.uploadedBatches(), gl.uploadedTriangles(),
                            gl.uploadedBytes() / 1048576.0, upMs,
                            gl.drawnBatches(), drawMs);
                if (gimg.width == img.width && gimg.height == img.height) {
                    double sum = 0;
                    size_t n = 0, within4 = 0, within16 = 0, worstAt = 0;
                    int worst = 0;
                    Image dimg;
                    dimg.width = img.width; dimg.height = img.height;
                    dimg.rgba.assign(img.rgba.size(), 255);
                    for (size_t p = 0; p + 3 < img.rgba.size(); p += 4) {
                        int mx = 0;
                        for (int k = 0; k < 3; k++) {
                            const int d = (int)img.rgba[p + k] - (int)gimg.rgba[p + k];
                            const int ad = d < 0 ? -d : d;
                            sum += ad; n++;
                            if (ad > mx) mx = ad;
                        }
                        if (mx <= 4) within4++;
                        if (mx <= 16) within16++;
                        if (mx > worst) { worst = mx; worstAt = p / 4; }
                        // x8, so a difference of 32 saturates and anything
                        // structural is visible at a glance.
                        const int amp = mx * 8 > 255 ? 255 : mx * 8;
                        dimg.rgba[p + 0] = (uint8_t)amp;
                        dimg.rgba[p + 1] = (uint8_t)(amp / 2);
                        dimg.rgba[p + 2] = (uint8_t)(255 - amp);
                    }
                    const size_t px = img.rgba.size() / 4;
                    std::string dpath = glOut + ".diff.png";
                    writePng(dpath.c_str(), dimg);
                    std::printf("   gl vs software: mean |d| %.2f/255, worst %d at"
                                " (%zu,%zu); %.1f%% of pixels within 4, %.1f%% within 16\n",
                                n ? sum / (double)n : 0.0, worst,
                                px ? worstAt % img.width : 0,
                                px ? worstAt / img.width : 0,
                                px ? 100.0 * (double)within4 / (double)px : 0.0,
                                px ? 100.0 * (double)within16 / (double)px : 0.0);
                    std::printf("   gl: %s, diff %s\n", glOut.c_str(), dpath.c_str());
                }
            }
        }
    }

    std::printf("   batches %zu, terrain %zu tris, objects %zu tris from %zu placements\n",
                batches.size(), terrainTris, objTris, placed);
    std::printf("   textures loaded %zu\n", texCache.size());
    std::printf("   path lookups %zu, %zu directory scans (uncached: %zu)\n",
                pathCacheLookups(), pathCacheDirScans(), pathCacheComponents());
    std::printf("   rasterised: %zu triangles submitted, %zu drawn, %zu near-clipped, "
                "%zu pixels shaded\n", st.triangles, st.drawn, st.clipped, st.pixels);
    std::printf("   camera eye (%.1f, %.1f, %.1f) -> (%.1f, %.1f, %.1f)\n",
                eye[0], eye[1], eye[2], at[0], at[1], at[2]);
    return 0;
}

// ------------------------------------------------------------- --fixpaths
// 715 of this install's resource records name a sourcefile that is not
// there. 117 of them are path drift: the file exists under the same name in
// another directory. This finds those and writes repaired packs.
namespace {

void indexFiles(const std::string& dir, const std::string& rel,
                std::map<std::string, std::vector<std::string>>& byBase) {
    DIR* dp = opendir(dir.c_str());
    if (!dp) return;
    while (struct dirent* de = readdir(dp)) {
        const std::string nm = de->d_name;
        if (nm == "." || nm == "..") continue;
        const std::string full = dir + "/" + nm;
        const std::string r = rel.empty() ? nm : rel + "\\" + nm;
        struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { indexFiles(full, r, byBase); continue; }
        std::string low = nm;
        for (char& c : low) c = (char)std::tolower((unsigned char)c);
        byBase[low].push_back(r);
    }
    closedir(dp);
}

// The parent directory name, lowercased.
std::string parentLower(const std::string& p) {
    const size_t at = p.find_last_of("/\\");
    if (at == std::string::npos) return "";
    const std::string head = p.substr(0, at);
    const size_t at2 = head.find_last_of("/\\");
    std::string d = at2 == std::string::npos ? head : head.substr(at2 + 1);
    for (char& c : d) c = (char)std::tolower((unsigned char)c);
    return d;
}

// A repair is only safe when the candidate is unambiguous. A unique basename
// in the whole install is unambiguous; otherwise the candidate must sit in a
// directory of the same name as the record's. Matching on the basename alone
// happily "repairs" MW_Mod\Textures\Mask.png into
// decals\textures\catalog\misc\mask.png, which is a different file.
const std::string* pickCandidate(const std::vector<std::string>& cands,
                                 const std::string& want) {
    if (cands.size() == 1) return &cands[0];
    const std::string parent = parentLower(want);
    for (const std::string& c : cands)
        if (parentLower(c) == parent) return &c;
    return nullptr;
}

std::string baseLower(const std::string& p) {
    const size_t at = p.find_last_of("/\\");
    std::string b = at == std::string::npos ? p : p.substr(at + 1);
    for (char& c : b) c = (char)std::tolower((unsigned char)c);
    return b;
}

} // namespace

static int fixPathsDemo(VM&, const char* root, const char* outDir) {
    const std::string rootStr = root ? root : ".";
    ResourceDB& db = resourceDB();
    db.loadAll(rootStr);

    std::map<std::string, std::vector<std::string>> byBase;
    indexFiles(rootStr, "", byBase);
    std::printf("files indexed : %zu\n", byBase.size());

    size_t absent = 0, repairable = 0, gone = 0, ambiguous = 0;
    size_t packsWritten = 0, packsBlocked = 0;
    std::map<std::string,size_t> goneByExt;
    std::vector<std::string> examples;

    for (const RpkPack& pk : db.packs()) {
        std::vector<std::string> bodies;
        bodies.reserve(pk.entries.size());
        size_t changed = 0;
        for (const RpkEntry& e : pk.entries) {
            std::string body = e.body;
            const std::string sf = e.sourceFile();
            if (!sf.empty() && resolveCaseInsensitive(rootStr, sf).empty()) {
                absent++;
                auto it = byBase.find(baseLower(sf));
                const std::string* cand = it == byBase.end()
                                            ? nullptr : pickCandidate(it->second, sf);
                if (!cand) {
                    if (it != byBase.end()) ambiguous++;
                    gone++;
                    const size_t dot = sf.find_last_of('.');
                    std::string ext = dot == std::string::npos ? "" : sf.substr(dot);
                    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
                    goneByExt[ext]++;
                } else {
                    repairable++;
                    const size_t at = body.find(sf);
                    if (at != std::string::npos) {
                        body = body.substr(0, at) + *cand + body.substr(at + sf.size());
                        changed++;
                        if (examples.size() < 10)
                            examples.push_back(mapBasename(pk.path) + "  " + e.name
                                               + "\n        " + sf + "\n     -> " + *cand);
                    }
                }
            }
            bodies.push_back(std::move(body));
        }
        if (!changed) continue;
        const std::string out = std::string(outDir) + "/" + mapBasename(pk.path);
        std::string err;
        if (writePack(pk, bodies, out, &err)) {
            packsWritten++;
            std::printf("   %-22s %zu records repaired %s\n", mapBasename(pk.path).c_str(),
                        changed, packIsContiguous(pk) ? "(rebuilt)" : "(patched in place)");
        } else {
            packsBlocked++;
            std::printf("   %-22s %zu records NOT repaired: %s\n",
                        mapBasename(pk.path).c_str(), changed, err.c_str());
        }
    }

    std::printf("\nabsent sourcefile rows : %zu\n", absent);
    std::printf("   repairable by path   : %zu\n", repairable);
    std::printf("   no such file anywhere: %zu  (of which %zu had a same-named\n"
                "                           file somewhere but in an unrelated place)\n",
                gone, ambiguous);
    std::printf("packs written          : %zu  (%zu could not be rebuilt)\n",
                packsWritten, packsBlocked);
    std::printf("missing-for-real by extension:");
    for (const auto& kv : goneByExt) std::printf(" %s=%zu", kv.first.c_str(), kv.second);
    std::printf("\n\nexample repairs:\n");
    for (const std::string& e : examples) std::printf("   %s\n", e.c_str());
    return 0;
}

// ---------------------------------------------------------- --verifyfix
// Reads the repaired packs back and compares them with the originals. A
// writer is only as good as the reader's verdict on what it wrote.
static int verifyFixDemo(VM&, const char* root, const char* fixedDir) {
    const std::string rootStr = root ? root : ".";
    ResourceDB orig;
    orig.loadAll(rootStr);

    size_t packs = 0, entriesChecked = 0, fieldMismatch = 0;
    size_t bodiesSame = 0, bodiesChanged = 0;
    size_t resolvedBefore = 0, resolvedAfter = 0, rowsBefore = 0, rowsAfter = 0;
    std::vector<std::string> problems;

    DIR* dp = opendir(fixedDir);
    if (!dp) { std::printf("cannot open %s\n", fixedDir); return 1; }
    std::vector<std::string> files;
    while (struct dirent* de = readdir(dp)) {
        const std::string nm = de->d_name;
        if (nm.size() > 4 && nm.substr(nm.size() - 4) == ".rpk") files.push_back(nm);
    }
    closedir(dp);
    std::sort(files.begin(), files.end());

    for (const std::string& nm : files) {
        const RpkPack* a = orig.pack(nm);
        if (!a) { problems.push_back(nm + ": no original"); continue; }
        ResourceDB one;
        std::string err;
        if (!one.loadPack(std::string(fixedDir) + "/" + nm, &err)) {
            problems.push_back(nm + ": repaired pack does not parse: " + err);
            continue;
        }
        const RpkPack& b = one.packs().front();
        packs++;
        if (a->entries.size() != b.entries.size()) {
            problems.push_back(nm + ": entry count changed");
            continue;
        }
        for (size_t i = 0; i < a->entries.size(); i++) {
            const RpkEntry& x = a->entries[i];
            const RpkEntry& y = b.entries[i];
            entriesChecked++;
            if (x.typeId != y.typeId || x.id != y.id || x.tag != y.tag
                || x.name != y.name || x.hasBox != y.hasBox
                || std::memcmp(x.boxCentre, y.boxCentre, 12) != 0
                || std::memcmp(x.boxHalf, y.boxHalf, 12) != 0) {
                fieldMismatch++;
                if (problems.size() < 10)
                    problems.push_back(nm + ": entry '" + x.name + "' changed");
            }
            if (x.body == y.body) bodiesSame++; else bodiesChanged++;

            const std::string sa = x.sourceFile(), sb = y.sourceFile();
            if (!sa.empty()) { rowsBefore++; if (!resolveCaseInsensitive(rootStr, sa).empty()) resolvedBefore++; }
            if (!sb.empty()) { rowsAfter++;  if (!resolveCaseInsensitive(rootStr, sb).empty()) resolvedAfter++; }
        }
    }

    std::printf("repaired packs re-read : %zu\n", packs);
    std::printf("entries compared       : %zu\n", entriesChecked);
    std::printf("   id/name/tag/box differences : %zu\n", fieldMismatch);
    std::printf("   bodies identical            : %zu\n", bodiesSame);
    std::printf("   bodies changed              : %zu\n", bodiesChanged);
    std::printf("sourcefile rows in those packs : %zu before, %zu after\n", rowsBefore, rowsAfter);
    std::printf("   resolving on disk           : %zu before, %zu after  (+%zu)\n",
                resolvedBefore, resolvedAfter,
                resolvedAfter > resolvedBefore ? resolvedAfter - resolvedBefore : 0);
    if (problems.empty()) std::printf("\nno structural differences.\n");
    else for (const std::string& p2 : problems) std::printf("   %s\n", p2.c_str());
    return problems.empty() && fieldMismatch == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- --class
// What one shipped class is made of: its fields, its methods, and the string
// constants it carries. For a class with no source -- and java.render.Osd,
// the biggest in the renderer package at 57 KB, has none -- the constants
// are the fastest way to see which resources and commands it drives.
static int classDemo(VM& vm, const char* want) {
    Class* c = vm.find(want);
    if (!c) { std::printf("no such class: %s\n", want); return 1; }
    std::printf("class %s\n", c->name.c_str());
    if (c->super) std::printf("   extends %s\n", c->super->name.c_str());
    std::printf("   fields  : %zu\n", c->fieldOrder.size());
    for (size_t i = 0; i < c->fieldOrder.size(); i++)
        std::printf("      %3zu %s\n", i, c->fieldOrder[i].c_str());

    // Statics only exist once the class initialiser has run, and plenty of
    // them hold the values that matter - the font resource ids on
    // java.render.Text, every graphics setting on java.util.Config.
    vm.runStaticInit(c);
    std::printf("   statics : %zu\n", c->statics.size());
    std::vector<std::string> sn;
    for (const auto& kv : c->statics) sn.push_back(kv.first);
    std::sort(sn.begin(), sn.end());
    for (const std::string& n : sn) {
        const Value& v = c->statics[n];
        std::printf("      %-28s", n.c_str());
        switch (v.t) {
        case VT::Int: std::printf(" = %d\n", v.i); break;
        case VT::Flt: std::printf(" = %g\n", (double)v.f); break;
        case VT::Str: std::printf(" = \"%s\"\n", v.s ? v.s->c_str() : ""); break;
        case VT::Rid: std::printf(" = rid %04x:%04x\n", v.ridPack, v.ridId); break;
        default: std::printf("\n"); break;
        }
    }

    std::printf("   methods : %zu\n", c->methods.size());
    for (const Method& m : c->methods)
        std::printf("      %s%-30s %s%s\n", m.isStatic ? "static " : "       ",
                    m.name.c_str(), m.desc.c_str(), m.isNative ? "   [native]" : "");

    // String constants, which is where the resource names and commands live.
    std::vector<std::string> strs;
    for (const Const& k : c->mod.cons)
        if (const std::string* t = c->mod.str((uint32_t)(&k - c->mod.cons.data())))
            if (t->size() >= 3) strs.push_back(*t);
    std::sort(strs.begin(), strs.end());
    strs.erase(std::unique(strs.begin(), strs.end()), strs.end());
    std::printf("   string constants: %zu\n", strs.size());
    for (const std::string& t : strs) {
        bool interesting = t.find('.') != std::string::npos
                        || t.find('\\') != std::string::npos
                        || t.find('/') != std::string::npos
                        || t.find('_') != std::string::npos;
        if (interesting) std::printf("      %s\n", t.c_str());
    }
    return 0;
}


// ------------------------------------------------------------------ --tree
// A disassembler for the TUFA node stream. The interpreter has read these
// trees since the start, but nothing could PRINT one, so every question
// about what a shipped method actually does was answered by guessing from
// its name and then watching the VM. That is how the RenderRef.create
// recursion stayed hidden: the fault was one unresolved overload inside a
// three-line method nobody could read.
static const char* opName(uint8_t op) {
    switch (op) {
        case 0x01: return "load.local";
        case 0x02: return "decl.local";
        case 0x03: return "stmt";
        case 0x04: return "andand";
        case 0x05: return "oror";
        case 0x06: return "typeref";
        case 0x07: return "op";
        case 0x08: return "assign";
        case 0x09: return "const.str";
        case 0x0A: return "const.flt";
        case 0x0B: return "const.int";
        case 0x0C: return "const.null";
        case 0x0D: return "const.bool";
        case 0x0E: return "const.rid";
        case 0x10: return "field.init.store";
        case 0x11: return "member";
        case 0x12: return "invoke.name";
        case 0x14: return "jump";
        case 0x15: return "jump.false";
        case 0x16: return "jump.back";
        case 0x17: return "case";
        case 0x18: return "case.end";
        case 0x19: return "classref";
        case 0x1A: return "invoke.ref";
        case 0x1B: return "field.ref";
        case 0x1C: return "field.name";
        case 0x20: return "elem";
        case 0x21: return "new";
        case 0x22: return "this.ctor";
        case 0x23: return "super.ctor";
        case 0x24: return "call";
        case 0x25: return "invoke.name2";
        case 0x26: return "invoke.super";
        case 0x27: return "argc";
        case 0x28: return "return";
        case 0x29: return "break";
        case 0x2A: return "continue";
        case 0x2B: return "goto?";
        case 0x2C: return "declinit.open";
        case 0x2D: return "declinit.close";
        case 0x30: return "mark.new";
        case 0x31: return "mark.newarr";
        case 0x32: return "mark.instanceof";
        case 0x33: return "mark.cast";
        default:   return "?";
    }
}

// What the immediate of a given op points at, in words.
static std::string immText(const Module& mod, const Node& nd) {
    char buf[256];
    switch (nd.op) {
        case 0x09: {
            const std::string* s = mod.str(nd.imm);
            std::snprintf(buf, sizeof buf, "\"%s\"", s ? s->c_str() : "?");
            return buf;
        }
        case 0x0A: { float f; std::memcpy(&f, &nd.imm, 4);
            std::snprintf(buf, sizeof buf, "%g", f); return buf; }
        case 0x0B: std::snprintf(buf, sizeof buf, "%d", (int32_t)nd.imm); return buf;
        case 0x0D: return nd.imm ? "true" : "false";
        case 0x0E: {
            if (nd.imm < mod.cons.size() && mod.cons[nd.imm].k == Const::Rid) {
                std::snprintf(buf, sizeof buf, "rid %04x:%04x",
                              mod.cons[nd.imm].a, mod.cons[nd.imm].b);
                return buf;
            }
            return "rid ?";
        }
        case 0x06: case 0x19: case 0x21: case 0x32: case 0x33:
            return mod.cname(nd.imm);
        case 0x12: case 0x25: case 0x1C: {
            const std::string* s = mod.str(nd.imm);
            return s ? *s : std::string("?");
        }
        case 0x1A: case 0x26: case 0x1B: case 0x22: case 0x23: {
            if (nd.imm < mod.cons.size() && mod.cons[nd.imm].k == Const::Ref) {
                const Const& rf = mod.cons[nd.imm];
                std::string cn = mod.cname(rf.a), mn, md;
                if (rf.b < mod.cons.size() && mod.cons[rf.b].k == Const::Nat) {
                    if (const std::string* a1 = mod.str(mod.cons[rf.b].a)) mn = *a1;
                    if (const std::string* b1 = mod.str(mod.cons[rf.b].b)) md = *b1;
                }
                return cn + "." + mn + md;
            }
            const std::string* s = mod.str(nd.imm);
            return s ? *s : std::string("?");
        }
        default:
            std::snprintf(buf, sizeof buf, "%u", nd.imm);
            return buf;
    }
}

// One session on a line: place the car at the start, release it and drive.
// Shared by the single run and the sweeps, so the sweep numbers come from
// exactly the same driver and the same vehicle model.
struct RaceResult {
    std::vector<float> lapTimes;
    float topSpeed = 0.f, peakLatG = 0.f, worstLat = 0.f, worstOutside = 0.f;
    // What the suspension did. The inside wheel's share of its own static
    // load is the number that says whether the car is using its springs or
    // standing on two wheels: at 0 it has lifted, and everything that axle
    // was carrying is on one tyre at twice the load, where the compound
    // gives back less than its share.
    float peakRollDeg = 0.f, minInsideShare = 1.f;
    float worstSlip = 0.f, elapsed = 0.f;
    size_t outsideSteps = 0, steps = 0, spins = 0, spinSteps = 0;
    bool  ok() const { return !lapTimes.empty() && spins == 0
                           && outsideSteps * 50 < steps; }
};

static RaceResult runLaps(const VehicleSpec& spec, BotBrain& bot,
                          const Spline& sp, int laps, bool trace) {
    RaceResult R;
    VehicleState st;
    float p0[3], t0[3];
    sp.sample(0.f, p0, t0);
    st.placeOn(p0, t0, 0.f);
    st.gear = 1;

    const float dt = 1.f / 200.f;
    float t = 0.f, lapStart = 0.f, lastArc = 0.f, progress = 0.f;
    bool  haveLast = false, wasSpun = false;
    int   lapsDone = 0;
    const float limitT = 240.f * (float)laps + 60.f;

    while (t < limitT && lapsDone < laps) {
        if (bot.countdown > 0.f) {
            bot.countdown -= dt;
            if (bot.countdown <= 0.f) bot.countdown = 0.f;
        }
        const DriverControls c = bot.drive(st, spec, nullptr, dt);
        st.gear = c.gear;
        st.step(spec, c, dt);
        {   // Planar model: the height is the line's.
            float rp[3], rt[3];
            sp.sample(bot.arc, rp, rt);
            st.setHeight(rp[1]);
        }
        t += dt;
        R.steps++;

        float lat = 0.f;
        const float arc = sp.project(st.pos, &lat, haveLast ? lastArc : -1.f);
        const float corr = sp.corridorAt(arc);
        if (std::fabs(lat) > std::fabs(R.worstLat)) R.worstLat = lat;
        if (std::fabs(lat) > corr) {
            R.outsideSteps++;
            R.worstOutside = std::max(R.worstOutside, std::fabs(lat) - corr);
        }
        R.peakLatG = std::max(R.peakLatG, std::fabs(st.latAccel) / 9.81f);
        R.peakRollDeg = std::max(R.peakRollDeg, std::fabs(st.rollDeg));
        {
            const float fzSum = st.fz[0] + st.fz[1] + st.fz[2] + st.fz[3];
            if (fzSum > 1.f) {
                float lo = st.fz[0];
                for (int q = 1; q < 4; q++) lo = std::min(lo, st.fz[q]);
                R.minInsideShare = std::min(R.minInsideShare, lo / (fzSum * 0.25f));
            }
        }
        R.topSpeed = std::max(R.topSpeed, st.speed());
        // Count EPISODES, not steps: one slide at 200 Hz is one mistake,
        // not four hundred.
        if (st.spun && !wasSpun) R.spins++;
        if (st.spun) R.spinSteps++;
        wasSpun = st.spun;
        R.worstSlip = std::max(R.worstSlip, st.sideslip);

        // Lap counting from MONOTONIC progress, not from the arc wrapping.
        // Sitting on the start line the projection flips between 0 and the
        // lap length every step, so a wrap test scores a lap per frame.
        if (haveLast) {
            float d = arc - lastArc;
            if (d >  sp.length * 0.5f) d -= sp.length;
            if (d < -sp.length * 0.5f) d += sp.length;
            progress += d;
            if (progress >= sp.length * (float)(lapsDone + 1)) {
                lapsDone++;
                R.lapTimes.push_back(t - lapStart);
                lapStart = t;
            }
        }
        lastArc = arc;
        haveLast = true;

        if (trace && R.steps % 100 == 0)
            std::printf("   t=%5.1f  s=%6.0f  v=%5.1f (want %5.1f)  lat=%+5.1f"
                        "  steer=%+5.2f  thr=%.2f brk=%.2f  g%d %5.0frpm"
                        " slip%+4.0f\n",
                        t, arc, st.speed() * 3.6f, bot.targetSpeed * 3.6f,
                        lat, c.steer, c.throttle, c.brake, c.gear, st.rpm,
                        st.sideslip * 57.2958f);
    }
    R.elapsed = t;
    return R;
}

// ------------------------------------------------------------- --alphaaudit
// What every map texture's alpha channel actually CONTAINS.
//
// The renderer classified any map texture with an alpha channel as a
// cutout - `alphaTest = tex->hasAlpha()` - and that is only right for a
// billboard or a railing. An alpha channel can equally be an opacity ramp
// or a detail mask, and alpha-testing either one punches holes in it. This
// counts the histogram so the classification can be made from the data
// rather than from the presence of a channel.
static int alphaAuditDemo(VM&, const char* root, const char* want) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const std::string rootStr = root;
    const RpkPack* pk = db.pack(want);
    if (!pk) { std::printf("no such pack: %s\n", want); return 1; }
    MapFile mf;
    if (!readMap(*pk, mf, &db, rootStr)) {
        std::printf("%s holds no map section\n", want);
        return 1;
    }
    std::map<std::string, TextureFile> texCache;
    struct Row {
        std::string path;
        size_t opaque = 0, clear = 0, mid = 0, total = 0;
        size_t hist[8] = {0,0,0,0,0,0,0,0};
        double meanA = 0;
        size_t users = 0;
        bool   layer2 = false, opacityFlag = false;
        uint32_t flagsOr = 0, flagsAnd = 0xFFFFFFFFu;
        std::string mats;
    };
    std::map<std::string, Row> rows;
    for (const MapSection& sec : mf.sections) {
        for (size_t m = 0; m < sec.materials.names.size(); m++) {
            const int di = sec.materials.diffuse[m];
            if (di < 0 || (size_t)di >= sec.materials.texturePaths.size()) continue;
            const std::string& rel = sec.materials.texturePaths[(size_t)di];
            if (rel.empty()) continue;
            const TextureFile* tf = cachedTexture(texCache, rootStr, rel);
            if (!tf || !tf->ok()) continue;
            Row& r = rows[rel];
            r.users++;
            if (m < sec.materials.matFlags.size()
                && (sec.materials.matFlags[m] & 1)) r.opacityFlag = true;
            if (m < sec.materials.layer2.size()
                && sec.materials.layer2[m] >= 0) r.layer2 = true;
            if (m < sec.materials.matFlags.size()) {
                r.flagsOr |= sec.materials.matFlags[m];
                r.flagsAnd &= sec.materials.matFlags[m];
            }
            if (r.total) continue;                 // histogram once per file
            r.path = rel;
            const Image& im = tf->levels[0].image;
            r.meanA = 0;
            for (size_t i = 3; i < im.rgba.size(); i += 4) {
                const uint8_t a = im.rgba[i];
                r.total++;
                if (a >= 250)      r.opaque++;
                else if (a <= 5)   r.clear++;
                else               r.mid++;
                r.hist[a >> 5]++;
                r.meanA += a;
            }
        }
    }
    // Materials the engine is told to BLEND: AlphaOpacity (flag bit 0).
    // A blended surface does not write depth and is drawn after the opaque
    // ones, so anything declared translucent that should not be washes
    // over whatever is behind it - including a car parked on it.
    std::printf("map %s: materials with AlphaOpacity (flag bit 0) set\n", want);
    std::printf("%-26s %-10s %6s  %-22s %s\n",
                "material", "flags", "alpha", "texture", "its alpha channel");
    size_t blendNoNeed = 0, blendTotal = 0;
    for (const MapSection& sec : mf.sections) {
        for (size_t m = 0; m < sec.materials.names.size(); m++) {
            if (m >= sec.materials.matFlags.size()) continue;
            if (!(sec.materials.matFlags[m] & 1)) continue;
            blendTotal++;
            const int di = sec.materials.diffuse[m];
            std::string rel = (di >= 0 && (size_t)di < sec.materials.texturePaths.size())
                            ? sec.materials.texturePaths[(size_t)di] : std::string();
            const TextureFile* tf = rel.empty() ? nullptr
                                  : cachedTexture(texCache, rootStr, rel);
            const char* kind = "(no texture)";
            if (tf && tf->ok()) kind = alphaKindName(classifyAlpha(tf->levels[0].image).kind);
            const float ma = m < sec.materials.matAlpha.size()
                           ? sec.materials.matAlpha[m] : 1.f;
            const bool pointless = (!tf || !tf->ok()
                || classifyAlpha(tf->levels[0].image).kind == AlphaKind::kNone)
                && ma > 0.995f;
            if (pointless) blendNoNeed++;
            const char* nm2 = std::strrchr(rel.c_str(), '\\');
            std::printf("%-26s %#010x %6.2f  %-22s %s%s\n",
                        sec.materials.names[m].c_str(),
                        sec.materials.matFlags[m], ma,
                        nm2 ? nm2 + 1 : rel.c_str(), kind,
                        pointless ? "   <- OPAQUE, blended for nothing" : "");
        }
    }
    std::printf("\n%zu materials ask to be blended; %zu of them are fully"
                " opaque and gain nothing by it\n\n", blendTotal, blendNoNeed);

    std::printf("map %s: %zu distinct diffuse textures\n", want, rows.size());
    std::printf("%-40s %7s %7s %7s  %-10s %s\n",
                "texture", "opaque", "clear", "soft", "flags", "reading");
    size_t nCut = 0, nSoft = 0, nOpaque = 0;
    for (const auto& kv : rows) {
        const Row& r = kv.second;
        if (!r.total) continue;
        const double op = 100.0 * (double)r.opaque / (double)r.total;
        const double cl = 100.0 * (double)r.clear  / (double)r.total;
        const double md = 100.0 * (double)r.mid    / (double)r.total;
        const char* reading;
        if (op > 99.9)            { reading = "no alpha";          nOpaque++; }
        else if (md < 2.0)        { reading = "CUTOUT (binary)";   nCut++; }
        else if (cl < 1.0)        { reading = "soft, never clear"; nSoft++; }
        else                      { reading = "soft + holes";      nSoft++; }
        const char* nm = std::strrchr(kv.first.c_str(), '\\');
        if (!nm) nm = std::strrchr(kv.first.c_str(), '/');
        char hb[80]; size_t hp = 0;
        for (int q = 0; q < 8; q++)
            hp += (size_t)std::snprintf(hb + hp, sizeof hb - hp, "%3.0f",
                       100.0 * (double)r.hist[q] / (double)r.total);
        std::printf("%-30s %5.1f%% %5.1f%% %5.1f%% a%3.0f |%s| f%#07x%s %s%s\n",
                    nm ? nm + 1 : kv.first.c_str(), op, cl, md,
                    r.meanA / (double)r.total, hb,
                    r.flagsOr,
                    r.flagsAnd != r.flagsOr ? "*" : " ", reading,
                    r.layer2 ? " [L2]" : "");
    }
    std::printf("\n%zu fully opaque, %zu binary cutouts, %zu with soft alpha\n",
                nOpaque, nCut, nSoft);
    std::printf("A soft one alpha-tested loses every texel under 0.5 -"
                " that is the bug this looks for.\n");
    return 0;
}

// --------------------------------------------------------------- --options
// `save/game/options`, decoded.
//
// java.util.Config.loadConfig("save/game/options") is a flat sequence of
// File.readInt/readFloat into named statics, so the file has no keys at
// all - the field ORDER is the format. This reads it back in that order.
//
// The three that matter for the grey rectangle a shadow leaves on the
// ground are shadow_size, shadow_detail and shadows, at byte offsets 32,
// 36 and 40.
static int optionsDemo(VM&, const char* root, const char* argPath) {
    std::string path = argPath && *argPath ? argPath
                     : (std::string(root) + "/save/game/options");
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        std::printf("no options file at %s\n", path.c_str());
        std::printf("It is written by the game, not shipped: run the game "
                    "once, or pass the path.\n");
        return 1;
    }
    std::vector<uint8_t> buf;
    uint8_t chunk[4096];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof chunk, f)) > 0)
        buf.insert(buf.end(), chunk, chunk + got);
    std::fclose(f);

    struct Fld { const char* name; char type; };
    // Exactly the order loadConfig reads them in.
    static const Fld kF[] = {
        {"SAVEFILEID",'i'},{"SAVEFILEVERSION",'i'},
        {"video_windowed",'i'},{"video_x",'i'},{"video_y",'i'},
        {"video_depth",'i'},{"video_gamma",'f'},{"texture_size",'i'},
        {"shadow_size",'i'},{"shadow_detail",'f'},{"shadows",'i'},
        {"cameras_viewrange",'f'},{"camera_mirror_viewrange",'f'},
        {"mirror",'i'},{"flares",'i'},{"headlight_rays",'i'},{"BgScene",'i'},
        {"particle_density",'f'},{"skidmark_max",'i'},
        {"resource_refreshrate",'i'},{"resource_loadrate",'i'},
        {"object_detail",'f'},{"object_detail_amp",'f'},
        {"player_transmission",'i'},{"player_steeringhelp",'f'},
        {"player_asr",'f'},{"player_abs",'f'},
        {"player_damage_multiplier",'f'},{"deformation",'f'},
        {"internal_damage",'f'},{"trafficDensity",'f'},
        {"pedestrianDensity",'f'},{"mouseSensitivity",'f'},
    };
    std::printf("%s  (%zu bytes)\n\n", path.c_str(), buf.size());
    for (size_t i = 0; i < sizeof kF / sizeof kF[0]; i++) {
        const size_t off = i * 4;
        if (off + 4 > buf.size()) break;
        uint32_t raw;
        std::memcpy(&raw, buf.data() + off, 4);
        const char* mark = (i >= 8 && i <= 10) ? "   <-- shadows" : "";
        if (kF[i].type == 'f') {
            float fv; std::memcpy(&fv, &raw, 4);
            std::printf("  %3zu  %-26s %12.4f%s\n", off, kF[i].name, fv, mark);
        } else {
            std::printf("  %3zu  %-26s %12d%s\n", off, kF[i].name,
                        (int32_t)raw, mark);
        }
    }
    std::printf("\nThe shadow quality slider writes BOTH shadow_size and"
                " shadows:\n");
    std::printf("   slider 0 -> size   64, shadows 0   (off)\n");
    std::printf("   slider 1 -> size  128, shadows 1\n");
    std::printf("   slider 2 -> size  256, shadows 1   <- the shipped default\n");
    std::printf("   slider 3 -> size  512, shadows 2\n");
    std::printf("   slider 4 -> size 1024, shadows 2\n");
    std::printf("   slider 5 -> size 2048, shadows 2\n");
    std::printf("   slider 6 -> size 4096, shadows 2\n");
    std::printf("   slider 7 -> size 8192, shadows 2\n");
    return 0;
}

// ------------------------------------------------------------ --blendaudit
// Every mesh material in the install that asks to be DRAWN TRANSLUCENT.
//
// A blended surface does not write depth and is drawn after the opaque
// ones, so one that should be solid washes over whatever is behind it -
// a car parked on it, the ground under it. SCX v3 material flag bit 0 is
// AlphaOpacity and the material's own diffuse alpha is the strength, so
// (flags & 1) with an alpha under 1 is the exact signature. This lists
// them by mesh so a suspect can be found by name rather than by eye.
static int blendAuditDemo(VM&, const char* root) {
    const std::string rootStr = root;
    std::vector<std::string> files;
    std::function<void(const std::string&)> walk = [&](const std::string& dir) {
        DIR* d = opendir(dir.c_str());
        if (!d) return;
        while (struct dirent* e = readdir(d)) {
            const std::string n = e->d_name;
            if (n == "." || n == "..") continue;
            const std::string full = dir + "/" + n;
            struct stat st;
            if (stat(full.c_str(), &st)) continue;
            if (S_ISDIR(st.st_mode)) { walk(full); continue; }
            if (n.size() > 4) {
                std::string ext = n.substr(n.size() - 4);
                for (char& c : ext) c = (char)std::tolower((unsigned char)c);
                if (ext == ".scx" || ext == ".scy") files.push_back(full);
            }
        }
        closedir(d);
    };
    walk(rootStr);
    std::printf("scanning %zu meshes for materials that ask to be blended\n\n",
                files.size());

    struct Hit { std::string file, mat; uint32_t flags; float alpha; };
    std::vector<Hit> hits;
    size_t mats = 0, blendFlag = 0;
    for (const std::string& f : files) {
        ScxFile sf;
        std::string e;
        if (!loadScx(f, sf, &e)) continue;
        for (const ScxMesh& m : sf.meshes) {
            if (m.physics) continue;
            mats++;
            if (!(m.material.flags & 1)) continue;
            blendFlag++;
            if (m.material.diffuse[3] > 0.995f) continue;   // opaque anyway
            Hit h;
            h.file = f.substr(rootStr.size() + 1);
            h.mat = m.material.name;
            h.flags = m.material.flags;
            h.alpha = m.material.diffuse[3];
            hits.push_back(std::move(h));
        }
    }
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        return a.alpha < b.alpha;
    });
    std::printf("%-54s %-22s %-10s %s\n", "mesh", "material", "flags", "alpha");
    for (const Hit& h : hits)
        std::printf("%-54s %-22s %#010x %.2f\n",
                    h.file.c_str(), h.mat.c_str(), h.flags, h.alpha);
    std::printf("\n%zu materials, %zu with AlphaOpacity set, %zu of those"
                " actually translucent\n", mats, blendFlag, hits.size());
    return 0;
}

// ------------------------------------------------------------ --streetrace
// A street race, driven the way java.game.City starts one.
//
// City.startRace2 sends `bot.startRace(raceFinish, opponent)`, which becomes
// `AI_race <x,y,z> <carId>` - a POINT, not a line. The way there is the
// road network, so the brain routes over city.trc and follows that route
// with the same controller a race line uses. Driving the straight line to
// the point instead goes through the buildings, which is what it used to
// do.
//
// What this checks is that the route exists, that the car follows it, and
// that it stops at the finish rather than driving on past it.
static int streetRaceDemo(VM& vm, const char* root, int argc, char** argv,
                          int argAt) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const std::string rootStr = root;

    std::string trc = rootStr + "/maps/city/ai/city.trc";
    std::string carWant = "Nonus_Street_GT", tyreName = "semi_slick";
    float aiLevel = 0.75f;
    int   races = 6;
    bool  trace = false;
    for (int i = argAt; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "car" && i + 1 < argc) carWant = argv[++i];
        else if (a == "tyre" && i + 1 < argc) tyreName = argv[++i];
        else if (a == "ai" && i + 1 < argc) aiLevel = (float)std::atof(argv[++i]);
        else if (a == "races" && i + 1 < argc) races = std::atoi(argv[++i]);
        else if (a == "trc" && i + 1 < argc) trc = argv[++i];
        else if (a == "trace") trace = true;
    }

    GroundNet& net = groundNet();
    std::string gerr;
    if (!net.loadTrc(trc, &gerr)) {
        std::printf("%s: %s\n", trc.c_str(), gerr.c_str());
        return 1;
    }
    if (const char* jt = getenv("SLRR_ROAD_JOIN")) kRoadJoinTol = (float)atof(jt);
    RoadRouter router;
    router.bind(net);
    std::printf("road network   : %zu lanes, %zu junctions\n",
                net.paths.size(), router.junctionEnds.size());
    // How much of the network is actually reachable. A .trc lane is a
    // ONE-WAY lane and nothing guarantees the graph is connected, so a
    // route that cannot be found may be the map's shape rather than a bug
    // in the search. Components are computed once and the harness only
    // counts a missing route as a failure when both ends share one.
    std::vector<int> comp(net.paths.size() * 2, -1);
    {
        int nc = 0;
        size_t biggest = 0;
        for (size_t seed = 0; seed < comp.size(); seed++) {
            if (comp[seed] != -1 || net.paths[seed/2].pts.empty()) continue;
            std::vector<int> stack{(int)seed};
            size_t size = 0;
            while (!stack.empty()) {
                const int e = stack.back(); stack.pop_back();
                if (comp[(size_t)e] != -1) continue;
                comp[(size_t)e] = nc; size++;
                const int j = router.endJunction[(size_t)e];
                if (j < 0) continue;
                for (int o : router.junctionEnds[(size_t)j]) {
                    if (o == e) continue;
                    if (comp[(size_t)(o ^ 1)] == -1) stack.push_back(o ^ 1);
                }
            }
            biggest = std::max(biggest, size);
            nc++;
        }
        std::printf("   %d components, largest %zu of %zu path ends (%.0f%%)\n",
                    nc, biggest, comp.size(),
                    100.0 * (double)biggest / (double)comp.size());
    }

    const std::vector<CarEntry> cars = findCars(db);
    const CarEntry* pick = nullptr;
    for (const CarEntry& c : cars)
        if (c.name.find(carWant) != std::string::npos) { pick = &c; break; }
    if (!pick) { std::printf("no car matching %s\n", carWant.c_str()); return 1; }
    Car car;
    std::string e;
    if (!buildCar(db, *pick->pack, pick->id, rootStr, car, &e, &vm)) {
        std::printf("%s: %s\n", pick->name.c_str(), e.c_str());
        return 1;
    }
    VehicleSpec spec = VehicleSpec::fromCfg(car.cfg, car.name, rootStr);
    std::string terr;
    spec.loadTyre("tyres/" + tyreName + ".tyre", &terr);
    std::printf("car            : %s on %s, mu %.2f\n",
                spec.name.c_str(), tyreName.c_str(), spec.mu);

    // Start and finish points taken from the network itself, well apart,
    // so the route has junctions in it rather than being one straight lane.
    uint32_t rng = 0xC0FFEEu;
    auto rnd = [&]() { rng = rng * 1664525u + 1013904223u;
                       return (float)((rng >> 8) & 0xFFFF) / 65535.f; };

    size_t done = 0, failedRoute = 0, offRoad = 0, didNotArrive = 0;
    size_t unreachable = 0;
    float  worstOff = 0.f, worstRoadAll = 0.f;
    double totalLen = 0, totalTime = 0;
    for (int r = 0; r < races; r++) {
        const RoadPath& pa = net.paths[(size_t)(rnd() * (float)(net.paths.size() - 1))];
        const RoadPath& pb = net.paths[(size_t)(rnd() * (float)(net.paths.size() - 1))];
        if (pa.pts.empty() || pb.pts.empty()) { r--; continue; }
        const GVec start = pa.pts[pa.pts.size() / 2];
        const GVec fin   = pb.pts[pb.pts.size() / 2];
        const float dx = fin.x - start.x, dz = fin.z - start.z;
        if (std::sqrt(dx*dx + dz*dz) < 300.f) { r--; continue; }

        BotBrain bot;
        char cmd[160];
        std::snprintf(cmd, sizeof cmd, "AI_level %.3f", aiLevel);
        bot.command(cmd);
        bot.command("controllable 3");
        std::snprintf(cmd, sizeof cmd, "AI_race %.3f,%.3f,%.3f 4",
                      fin.x, fin.y, fin.z);
        bot.command(cmd);                       // City.startRace2's own call

        float from[3] = {start.x, start.y, start.z};
        if (!bot.planRoute(router, from)) {
            GVec ga; ga.x = start.x; ga.y = start.y; ga.z = start.z;
            GVec gb; gb.x = fin.x;   gb.y = fin.y;   gb.z = fin.z;
            const Projection qa = net.project(ga), qb = net.project(gb);
            const bool sameComp = qa.ok && qb.ok
                && (comp[(size_t)qa.path*2] == comp[(size_t)qb.path*2]
                 || comp[(size_t)qa.path*2] == comp[(size_t)qb.path*2+1]);
            if (sameComp) failedRoute++; else unreachable++;
            std::printf("  race %d: no route (%s)\n", r + 1,
                        sameComp ? "SAME COMPONENT - a real failure"
                                 : "endpoints are in different components");
            continue;
        }

        // How far the ROUTE itself strays from the lanes. If the car is on
        // the route and the route is on the lanes, the car is on a road.
        float routeOff = 0.f;
        for (float ss = 0.f; ss < bot.spline.length; ss += 3.f) {
            float rp[3], rt[3];
            bot.spline.sample(ss, rp, rt);
            GVec g; g.x = rp[0]; g.y = rp[1]; g.z = rp[2];
            const Projection pq = net.project(g);
            if (pq.ok) routeOff = std::max(routeOff, pq.dist);
        }
        VehicleState st;
        float t0[3];
        {
            float p0[3];
            bot.spline.sample(0.f, p0, t0);
            st.placeOn(p0, t0, 0.f);
        }
        st.gear = 1;
        const float dt = 1.f / 120.f;
        float t = 0.f;
        const float limitT = bot.spline.length / 6.f + 90.f;
        float worst = 0.f, worstRoad = 0.f;
        size_t outside = 0, steps = 0;
        while (t < limitT && !bot.arrived) {
            const DriverControls c = bot.drive(st, spec, nullptr, dt);
            st.gear = c.gear;
            st.step(spec, c, dt);
            {   // Planar model: the height is the road's.
                float rp[3], rt[3];
                bot.spline.sample(bot.arc, rp, rt);
                st.setHeight(rp[1]);
            }
            t += dt; steps++;
            float lat = 0.f;
            bot.spline.project(st.pos, &lat, -1.f);
            worst = std::max(worst, std::fabs(lat));
            // The question is not "did it hold the chosen lane" - cutting a
            // junction onto the opposite carriageway is what a racer does -
            // it is "is it still on a road". So the check is the distance
            // to the NEAREST lane in the whole network, not to the route.
            GVec gp; gp.x = st.pos[0]; gp.y = st.pos[1]; gp.z = st.pos[2];
            const Projection pn = net.project(gp);
            const float off = pn.ok ? pn.dist : 1e9f;
            worstRoad = std::max(worstRoad, off);
            if (off > 8.f) outside++;
            if (trace && steps % 30 == 0)
                std::printf("      t=%5.1f s=%6.0f/%6.0f v=%5.1f lat=%+5.1f"
                            " st=%+5.2f th=%.2f br=%.2f slip%+4.0f k=%.3f\n",
                            t, bot.arc, bot.spline.length, st.speed() * 3.6f, lat,
                            c.steer, c.throttle, c.brake,
                            st.sideslip * 57.2958f,
                            bot.spline.curvatureAt(bot.arc));
        }
        const bool got = bot.arrived;
        if (!got) didNotArrive++;
        if (outside * 50 > steps) offRoad++;
        worstOff = std::max(worstOff, worst);
        worstRoadAll = std::max(worstRoadAll, worstRoad);
        totalLen += bot.spline.length;
        totalTime += t;
        done++;
        std::printf("  race %2d: %5.0f m route, %2zu lanes, %5.1f s,"
                    " %5.1f km/h, %4.1f m off the route, %4.1f m off the"
                    " nearest road (route itself %4.1f m), %s\n",
                    r + 1, bot.spline.length, bot.spline.nodes.size(), t,
                    bot.spline.length / std::max(t, 0.01f) * 3.6f, worst,
                    worstRoad, routeOff, got ? "arrived" : "DID NOT ARRIVE");
    }

    // AI_GoToTraffic: the bot rejoins the flow and the simulation takes it.
    TrafficSim& sim = trafficSim();
    sim.bind(net);
    sim.clear();
    BotBrain merger;
    merger.command("AI_level 0.6");
    merger.command("AI_GoToTraffic");
    VehicleState ms;
    {
        const RoadPath& p0 = net.paths[7 % net.paths.size()];
        const GVec g = p0.pts[p0.pts.size() / 2];
        // Start it 25 m OFF the road, so the hand-off has to drive it back.
        const float ft[3] = {0, 0, 1};
        float at[3] = {g.x + 25.f, g.y, g.z + 25.f};
        ms.placeOn(at, ft, 0.f);
    }
    int joined = 0;
    for (int k = 0; k < 4000 && !joined; k++) {
        joined = merger.joinTraffic(router, sim, ms, 0, 0);
        if (joined) break;
        const DriverControls c = merger.drive(ms, spec, nullptr, 1.f / 120.f);
        ms.gear = c.gear;
        ms.step(spec, c, 1.f / 120.f);
        if (merger.haveSpline && !merger.spline.pts.empty()) {
            float rp[3], rt[3];
            merger.spline.sample(merger.arc, rp, rt);
            ms.setHeight(rp[1]);
        }
    }
    std::printf("\nAI_GoToTraffic : %s (traffic id %d, fleet %zu, brain mode %s)\n",
                joined ? "merged" : "did not merge", joined,
                sim.aliveCount(), botModeName(merger.mode));

    std::printf("\nstreet races   : %zu driven, %zu never arrived, %zu off"
                " the road\n", done, didNotArrive, offRoad);
    std::printf("   no route: %zu because the endpoints are in different"
                " components, %zu unexplained\n", unreachable, failedRoute);
    if (done)
        std::printf("   mean %.0f m at %.1f km/h; worst %.1f m off the chosen"
                    " route, %.1f m off the nearest road\n",
                    totalLen / (double)done,
                    totalLen / totalTime * 3.6, worstOff, worstRoadAll);
    const bool ok = done >= 1 && failedRoute == 0
                 && didNotArrive == 0 && offRoad == 0 && joined != 0;
    std::printf("\n%s\n", ok
        ? "PASS - AI_race routes over the roads, arrives, and AI_GoToTraffic"
          " hands the car to the traffic simulation"
        : "FAIL - see the counts above");
    return ok ? 0 : 1;
}

// ------------------------------------------------------------------ --race
// Drive the racing AI and see whether it can actually get round.
//
// The brain is handed exactly the command sequence java.game.Bot and
// java.game.ROCTrack send it, in that order, so what is being exercised is
// the scripts' own interface and not a convenience API:
//
//     AI_level <f> / renderinstance <id> / controllable <id> / AI_suspend
//     AI_params <p1> <p2>          (java.game.Roc, per round)
//     AI_spline <rivalCar> <name> <aggression>
//     AI_BeginRace 1.0             (the countdown release)
//
// Then the vehicle model is stepped at 200 Hz and the lap is measured. The
// numbers that say whether the driver is any good are: did it stay inside
// the corridor the line declares, did it ever spin, and what lateral
// acceleration did it use - a controller cheating its way round shows up as
// cornering forces no tyre could make.
// --- damage ---------------------------------------------------------------
//
// What this proves, in order: the six damage fields are read off every car;
// an impact lands on the parts that are actually near it and divides by their
// own `damage` strength; the per-corner condition that comes out of that
// reaches the tyre model; and the wear channel consumes real dissipated
// power rather than a timer.
namespace {

struct DmgMeasure { float latG; float brakeM; float drift; float topSpeed; };

// Peak sustained lateral g, by sweeping steering at a fixed speed.
// Turning both ways, and the car is only as good as its weaker side: a hurt
// front-left is the inside wheel in a left-hander, where it carries little
// load and costs nothing, and the outside one in a right-hander.
float measureLatG(const VehicleSpec& spec) {
    float side[2] = {0.f, 0.f};
    for (int d = 0; d < 2; d++)
    for (float st = 0.05f; st <= 1.0f; st += 0.05f) {
        VehicleState v;
        v.vx = 25.f; v.gear = 3;
        DriverControls c; c.steer = d ? -st : st; c.throttle = 0.35f; c.gear = 3;
        for (int i = 0; i < 1200; i++) {
            v.step(spec, c, 1.f / 120.f);
            if (v.vx < 8.f || v.spun) break;
            if (i > 600) { const float g = std::fabs(v.latAccel) / 9.81f;
                           if (g > side[d]) side[d] = g; }
        }
    }
    return std::min(side[0], side[1]);
}

// Braking from 100 km/h: the distance, and how far it wandered sideways.
void measureBrake(const VehicleSpec& spec, float& metres, float& drift) {
    VehicleState v;
    v.vx = 27.78f; v.gear = 4;
    DriverControls c; c.brake = 1.f; c.gear = 4;
    const float x0 = v.pos[0];
    int n = 0;
    // The PATH, not the straight line between the ends: a car that brakes
    // crooked covers more ground, and measuring the displacement made a
    // damaged car look as though it stopped shorter.
    float path = 0.f;
    while (v.vx > 0.5f && n < 6000) {
        const float px = v.pos[0], pz = v.pos[2];
        v.step(spec, c, 1.f / 200.f);
        const float ddx = v.pos[0] - px, ddz = v.pos[2] - pz;
        path += std::sqrt(ddx * ddx + ddz * ddz);
        n++;
    }
    metres = path;
    drift = std::fabs(v.pos[0] - x0);
}

DmgMeasure measureCar(const VehicleSpec& spec) {
    DmgMeasure m{};
    m.latG = measureLatG(spec);
    measureBrake(spec, m.brakeM, m.drift);
    VehicleState v; DriverControls c; c.throttle = 1.f;
    // The best speed reached anywhere in the sweep, not the speed left in
    // top gear: a car down on power cannot pull its top gear at all and
    // coasts to a stop in it, which reported 0 km/h for a car that still
    // did 150 in third.
    float bestV = 0.f;
    for (int g = 1; g <= (int)spec.gears.size(); g++) {
        c.gear = g; v.gear = g;
        for (int i = 0; i < 2000; i++) {
            v.step(spec, c, 1.f / 100.f);
            if (v.vx > bestV) bestV = v.vx;
        }
    }
    m.topSpeed = bestV * 3.6f;
    return m;
}

void dmgPrintData(const Car& car) {
    std::map<int, int> byKind;
    std::map<int, int> byCorner;
    size_t withStrength = 0, withBudget = 0, withDeform = 0, noData = 0;
    for (const CarPiece& p : car.pieces) {
        if (p.strength > 0.f) withStrength++;
        if (p.wearBudget > 0.f) withBudget++;
        if (p.deform > 0.f) withDeform++;
        if (p.dmgKind) byKind[p.dmgKind]++;
        if (p.dmgCorner >= 0) byCorner[p.dmgCorner]++;
        if (p.strength <= 0.f && !p.dmgKind) noData++;
    }
    std::printf("damage data     : %zu pieces, %zu with a strength, %zu with a wear"
                " budget, %zu with slotdeform\n",
                car.pieces.size(), withStrength, withBudget, withDeform);
    std::printf("   kinds       :");
    for (auto& kv : byKind)
        std::printf(" %s x%d", dmgKindName(kv.first), kv.second);
    std::printf("\n   corners     :");
    static const char* cn[4] = {"FL", "FR", "RL", "RR"};
    for (auto& kv : byCorner) std::printf(" %s x%d", cn[kv.first], kv.second);
    std::printf("\n   silent      : %zu pieces carry neither (trim, glass, interior)\n",
                noData);
    if (car.cfg.hasDeformable)
        std::printf("   deformable  : mesh 0x%08X%s\n", car.cfg.deformableId,
                    car.cfg.damageDef >= 0 ? "" : " (no damagedef)");
    if (car.cfg.damageDef >= 0)
        std::printf("   damagedef   : %d\n", car.cfg.damageDef);
}

}  // namespace

static int damageDemo(VM& vm, const char* root, int argc, char** argv, int argAt) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const std::string rootStr = root;
    std::string carWant = "Nonus_Street_GT";
    std::string tyreName = "semi_slick";
    bool all = false;
    float hitP[3] = {-0.75f, 0.1f, -1.6f};   // the front-left corner
    float hitJ = 9000.f;
    for (int i = argAt; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "car" && i + 1 < argc) carWant = argv[++i];
        else if (a == "tyre" && i + 1 < argc) tyreName = argv[++i];
        else if (a == "all") all = true;
        else if (a == "hit" && i + 4 < argc) {
            for (int k = 0; k < 3; k++) hitP[k] = (float)std::atof(argv[++i]);
            hitJ = (float)std::atof(argv[++i]);
        }
    }

    const std::vector<CarEntry> cars = findCars(db);
    const DamageConfig cfg = DamageConfig::fromEnv();

    if (all) {
        // Coverage. Every car in the install, and whether its damage data is
        // complete enough to drive a model from.
        size_t total = 0, noKind = 0, noStrength = 0, bad = 0, traffic = 0;
        std::printf("%-34s %6s %6s %6s %6s %6s\n",
                    "car", "pieces", "kinds", "corner", "streng", "budget");
        for (const CarEntry& ce : cars) {
            Car car; std::string e;
            if (!buildCar(db, *ce.pack, ce.id, rootStr, car, &e, &vm)) { bad++; continue; }
            size_t k = 0, cr = 0, st = 0, bu = 0;
            for (const CarPiece& p : car.pieces) {
                if (p.dmgKind) k++;
                if (p.dmgCorner >= 0) cr++;
                if (p.strength > 0.f) st++;
                if (p.wearBudget > 0.f) bu++;
            }
            total++;
            // A traffic car is a chassis and four wheels with no part tree
            // at all, and it carries its whole damage model on one `damage
            // 10.0` line. Only an assembled car can be missing slotdmgmode.
            const bool assembled = car.pieces.size() > 20;
            if (assembled && !k) noKind++;
            if (assembled && !st) noStrength++;
            if (!assembled) traffic++;
            std::printf("%-34s %6zu %6zu %6zu %6zu %6zu\n",
                        ce.name.c_str(), car.pieces.size(), k, cr, st, bu);
        }
        std::printf("\n%zu cars read (%zu of them traffic, which have no part"
                    " tree and carry damage only on the chassis),\n"
                    "%zu assembled cars with no slotdmgmode, %zu with no part"
                    " strength, %zu would not build\n",
                    total, traffic, noKind, noStrength, bad);
        std::printf("\n%s\n", (noKind == 0 && noStrength == 0 && total > 0)
            ? "PASS - every assembled car carries the damage data"
            : "FAIL");
        return (noKind == 0 && total > 0) ? 0 : 1;
    }

    const CarEntry* pick = nullptr;
    for (const CarEntry& c : cars)
        if (c.name.find(carWant) != std::string::npos) { pick = &c; break; }
    if (!pick) { std::printf("no car matching %s\n", carWant.c_str()); return 1; }
    Car car; std::string e;
    if (!buildCar(db, *pick->pack, pick->id, rootStr, car, &e, &vm)) {
        std::printf("%s: %s\n", pick->name.c_str(), e.c_str()); return 1;
    }
    std::printf("car             : %s\n", car.name.c_str());
    dmgPrintData(car);
    {
        // Duplicate pieces: same name, same place. A part emitted more than
        // once is damaged more than once.
        std::map<std::string, int> seen; int dup = 0;
        for (const CarPiece& p : car.pieces) {
            char key[256];
            std::snprintf(key, sizeof key, "%s|%.3f|%.3f|%.3f", p.name.c_str(),
                          p.pos[0], p.pos[1], p.pos[2]);
            if (++seen[key] > 1) dup++;
        }
        std::printf("   duplicates  : %d pieces repeat a name and a position\n", dup);
        int shown = 0;
        for (auto& kv : seen) if (kv.second > 1 && shown++ < 6)
            std::printf("      x%d %s\n", kv.second, kv.first.c_str());
        if (dup) { std::printf("      slots:");
            for (const CarPiece& p : car.pieces)
                if (p.name.find("block") != std::string::npos)
                    std::printf(" %s@%d(%.2f,%.2f,%.2f)", p.name.c_str(), p.slotId, p.pos[0],p.pos[1],p.pos[2]);
            std::printf("\n"); }
    }

    VehicleSpec spec = VehicleSpec::fromCfg(car.cfg, car.name, rootStr);
    std::string terr;
    spec.loadTyre(tyreName.find('/') == std::string::npos
                  ? ("tyres/" + tyreName + ".tyre") : tyreName, &terr);

    CarDamage dmg; dmg.init(car);
    std::printf("\nundamaged       : slot strings %s (an untouched slot is null)\n",
                dmg.pristine() ? "all null" : "NOT all null - BUG");
    const DmgMeasure base = measureCar(spec);
    std::printf("   peak lateral %.2f g, 100-0 km/h in %.1f m (%.2f m of pull),"
                " top %.0f km/h\n", base.latG, base.brakeM, base.drift, base.topSpeed);

    // --- the impact -------------------------------------------------------
    std::printf("\nimpact          : %.0f N s at (%.2f, %.2f, %.2f) in body space,"
                " x%.2f external x%.2f multiplier\n",
                hitJ, hitP[0], hitP[1], hitP[2], cfg.external, cfg.multiplier);
    const int touched = damageImpact(dmg, car, cfg, hitP, hitJ, spec.mass);
    std::printf("   %d pieces damaged\n", touched);
    // The worst ten, with the strength that divided the hit.
    std::vector<std::pair<float, size_t>> order;
    for (size_t i = 0; i < dmg.part.size(); i++)
        if (dmg.part[i].tear < 1.f) order.push_back({dmg.part[i].tear, i});
    std::sort(order.begin(), order.end());
    for (size_t n = 0; n < order.size() && n < 10; n++) {
        const size_t i = order[n].second;
        const CarPiece& p = car.pieces[i];
        const float d = std::sqrt((p.pos[0]-hitP[0])*(p.pos[0]-hitP[0])
                                + (p.pos[1]-hitP[1])*(p.pos[1]-hitP[1])
                                + (p.pos[2]-hitP[2])*(p.pos[2]-hitP[2]));
        std::printf("   %-28s strength %5.2f  %4.2f m away  tear %.3f  %s\n",
                    p.name.c_str(), p.strength > 0.f ? p.strength : 3.f,
                    p.isChassis ? 0.f : d, dmg.part[i].tear,
                    dmgKindName(p.dmgKind));
    }
    static const char* cn[4] = {"FL", "FR", "RL", "RR"};
    std::printf("   per corner  :");
    for (int i = 0; i < 4; i++)
        std::printf("  %s tyre %.2f brake %.2f susp %.2f", cn[i],
                    dmg.tyreCond[i], dmg.brakeCond[i], dmg.suspCond[i]);
    std::printf("\n   alignment   :");
    for (int i = 0; i < 4; i++)
        std::printf("  %s %+.1f deg camber %+.2f toe", cn[i],
                    dmg.camberDeg[i], dmg.toeDeg[i]);
    std::printf("\n   engine %.2f  clutch %.2f  gearbox %.2f  body %.2f\n",
                dmg.engineCond, dmg.clutchCond, dmg.gearboxCond, dmg.bodyCond);
    if (!dmg.detached.empty()) {
        std::printf("   fell off    :");
        for (int i : dmg.detached) std::printf(" %s", car.pieces[(size_t)i].name.c_str());
        std::printf("\n");
    }
    // The round trip the scripts do: getSlotDamage -> save -> setSlotDamage.
    {
        size_t nonNull = 0; bool ok = true;
        CarDamage back; back.init(car);
        for (size_t i = 0; i < dmg.part.size(); i++) {
            const std::string s = dmg.slotString((int)i);
            if (!s.empty()) nonNull++;
            if (!back.setSlotString((int)i, s)) ok = false;
        }
        back.refresh(car);
        for (size_t i = 0; i < dmg.part.size() && ok; i++)
            if (std::fabs(back.part[i].tear - dmg.part[i].tear) > 1e-4f) ok = false;
        std::printf("   save/load   : %zu slots non-null, round trip %s\n",
                    nonNull, ok ? "exact" : "FAILED");
    }

    VehicleSpec hurt = spec;
    damageApply(dmg, hurt);
    const DmgMeasure after = measureCar(hurt);
    std::printf("\nafter the hit   : peak lateral %.2f g (%+.0f%%), 100-0 in %.1f m"
                " (%+.1f m), pull %.2f m, top %.0f km/h\n",
                after.latG, 100.f * (after.latG - base.latG) / base.latG,
                after.brakeM, after.brakeM - base.brakeM, after.drift,
                after.topSpeed);

    // --- a corner written off ---------------------------------------------
    // The same hit an order of magnitude harder, which is a 60 km/h impact
    // into something solid rather than a 30 km/h one.
    {
        CarDamage hard; hard.init(car);
        damageImpact(hard, car, cfg, hitP, hitJ * 2.f, spec.mass);
        VehicleSpec wreck = spec;
        damageApply(hard, wreck);
        const DmgMeasure w = measureCar(wreck);
        std::printf("\nFL written off  : tyre %.2f brake %.2f susp %.2f,"
                    " camber %+.1f deg, toe %+.2f deg\n",
                    hard.tyreCond[0], hard.brakeCond[0], hard.suspCond[0],
                    hard.camberDeg[0], hard.toeDeg[0]);
        std::printf("                  engine %.2f clutch %.2f gearbox %.2f"
                    " -> power x%.2f, roll drag %.0f N\n",
                    hard.engineCond, hard.clutchCond, hard.gearboxCond,
                    wreck.powerScale,
                    wreck.rollDrag[0] + wreck.rollDrag[1] + wreck.rollDrag[2]
                    + wreck.rollDrag[3]);
        std::printf("                  peak lateral %.2f g (%+.0f%%), 100-0 in"
                    " %.1f m (%+.1f m), pull %.2f m, top %.0f km/h\n",
                    w.latG, 100.f * (w.latG - base.latG) / base.latG,
                    w.brakeM, w.brakeM - base.brakeM, w.drift, w.topSpeed);
    }

    // --- wear -------------------------------------------------------------
    // Ten minutes of hard driving, with the dissipation the model itself
    // computes feeding the intdamage budgets.
    CarDamage worn; worn.init(car);
    VehicleState v; v.vx = 20.f; v.gear = 3;
    DriverControls c; c.gear = 3;
    const float dt = 1.f / 100.f;
    double joules[5] = {0, 0, 0, 0, 0};
    for (int i = 0; i < 60000; i++) {
        // A lap-like cycle: accelerate, corner, brake.
        const int ph = (i / 300) % 3;
        c.throttle = ph == 0 ? 1.f : (ph == 1 ? 0.5f : 0.f);
        c.brake    = ph == 2 ? 0.9f : 0.f;
        c.steer    = ph == 1 ? 0.55f : 0.f;
        v.step(hurt, c, dt);
        if (v.vx < 6.f) { v.vx = 12.f; }
        DamageLoad L;
        for (int k = 0; k < 4; k++) {
            L.tyreW[k] = v.tyreW[k]; L.brakeW[k] = v.brakeW[k];
            L.damperW[k] = v.damperW[k];
            joules[1] += v.tyreW[k] * dt; joules[2] += v.brakeW[k] * dt;
            joules[3] += v.damperW[k] * dt;
        }
        L.engineW = v.engineW; joules[4] += v.engineW * dt;
        damageWear(worn, car, cfg, L, dt);
    }
    std::printf("\nwear, 10 min    : tyres %.3g J, brakes %.3g J, dampers %.3g J,"
                " engine %.3g J dissipated\n",
                joules[1], joules[2], joules[3], joules[4]);
    {
        // Which parts moved, grouped by kind, against their own budget.
        std::map<int, std::pair<float, float>> byKind;  // kind -> (min wear, budget)
        for (size_t i = 0; i < worn.part.size(); i++) {
            const CarPiece& p = car.pieces[i];
            if (p.wearBudget <= 0.f) continue;
            auto& e2 = byKind[p.dmgKind];
            if (e2.first == 0.f && e2.second == 0.f) e2 = {worn.part[i].wear, p.wearBudget};
            else if (worn.part[i].wear < e2.first) e2.first = worn.part[i].wear;
        }
        for (auto& kv : byKind)
            std::printf("   %-16s worst wear %.4f  of a %.3g J budget\n",
                        dmgKindName(kv.first), kv.second.first, kv.second.second);
    }
    damageRepair(worn, car);
    std::printf("   after repair: worst condition %.3f (Part.java caps a repair"
                " at repair_max_wear = 0.95)\n",
                [&]{ float w = 1.f; for (auto& p : worn.part) if (p.condition() < w) w = p.condition(); return w; }());

    const bool pass = touched > 0 && after.latG < base.latG && order.size() > 0;
    std::printf("\n%s\n", pass
        ? "PASS - the data is read, an impact lands where it is aimed, and it"
          " changes how the car drives"
        : "FAIL");
    return pass ? 0 : 1;
}

static int raceDemo(VM& vm, const char* root, int argc, char** argv, int argAt) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const std::string rootStr = root;

    std::string carWant = "Nonus_Street_GT";
    std::string splName = "maps/ROC_track/race.spl";
    std::string tyreName = "semi_slick";
    float  aiLevel = 0.75f;
    float  p1 = 8.0f, p2 = 0.4f;
    int    laps = 2;
    bool   trace = false, sweep = false;
    for (int i = argAt; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "car" && i + 1 < argc) carWant = argv[++i];
        else if (a == "spline" && i + 1 < argc) splName = argv[++i];
        else if (a == "tyre" && i + 1 < argc) tyreName = argv[++i];
        else if (a == "ai" && i + 1 < argc) aiLevel = (float)std::atof(argv[++i]);
        else if (a == "params" && i + 2 < argc) {
            p1 = (float)std::atof(argv[++i]); p2 = (float)std::atof(argv[++i]);
        }
        else if (a == "laps" && i + 1 < argc) laps = std::atoi(argv[++i]);
        else if (a == "trace") trace = true;
        else if (a == "sweep") sweep = true;
    }

    // --- the car ----------------------------------------------------------
    const std::vector<CarEntry> cars = findCars(db);
    const CarEntry* pick = nullptr;
    for (const CarEntry& c : cars)
        if (c.name.find(carWant) != std::string::npos) { pick = &c; break; }
    if (!pick) { std::printf("no car matching %s\n", carWant.c_str()); return 1; }
    Car car;
    std::string e;
    if (!buildCar(db, *pick->pack, pick->id, rootStr, car, &e, &vm)) {
        std::printf("%s: %s\n", pick->name.c_str(), e.c_str());
        return 1;
    }
    VehicleSpec spec = VehicleSpec::fromCfg(car.cfg, car.name, rootStr);
    std::string terr;
    const std::string tyreFile = tyreName.find('/') == std::string::npos
        ? ("tyres/" + tyreName + ".tyre") : tyreName;
    const bool gotTyre = spec.loadTyre(tyreFile, &terr);
    std::printf("car            : %s\n", spec.name.c_str());
    std::printf("   mass %.0f kg, yaw inertia %.0f kg m^2, wheelbase %.3f m"
                " (%.3f front / %.3f rear)\n",
                spec.mass, spec.yawInertia, spec.a + spec.b, spec.a, spec.b);
    std::printf("   drive %s, max steer %.3f rad, brakes %.0f/%.0f Nm,"
                " %zu gears, final %.2f\n",
                spec.driveFront && spec.driveRear ? "4WD"
                    : (spec.driveFront ? "FWD" : "RWD"),
                spec.maxSteer, spec.brakeFront, spec.brakeRear,
                spec.gears.size(), spec.finalDrive);
    std::printf("   tyre %s\n", gotTyre ? tyreFile.c_str()
                                        : ("NONE - " + terr).c_str());
    std::printf("   track %.3f / %.3f m, wheel rate %.0f / %.0f N/m,"
                " roll centre %s\n",
                spec.trackF, spec.trackR, spec.springF, spec.springR,
                spec.rollCentreF >= 0.f || spec.rollCentreR >= 0.f
                    ? (std::to_string((int)(spec.rollCentreF * 1000)) + " / "
                     + std::to_string((int)(spec.rollCentreR * 1000)) + " mm").c_str()
                    : "disabled (stock)");

    // --- the brain, created and driven THROUGH THE SCRIPTS ----------------
    // Not by calling into the host. A GameRef is allocated and its
    // four-argument constructor run in the interpreter with the same
    // arguments java.game.Bot.enterCar passes - world, the sl.rpk resource,
    // "", "BOTBRAIN" - which reaches the native create() and is where the
    // host decides this object is a brain. Every command then goes through
    // java.util.resource.GameRef.command(String), a SCRIPT method that
    // builds the EVENT_COMMAND call itself. So what is exercised below is
    // the shipped interface, and a brain exists only because a script
    // asked for one.
    Class* grCls = vm.find("java.util.resource.GameRef");
    if (!grCls) { std::printf("no java.util.resource.GameRef\n"); return 1; }
    Obj* brainObj = vm.alloc(grCls);
    {
        Method* ctor = vm.resolve(grCls, "<init>",
            "(Ljava.util.resource.GameRef;ILjava.lang.String;Ljava.lang.String;)");
        if (!ctor) { std::printf("no GameRef 4-arg constructor\n"); return 1; }
        std::vector<Value> ca = {
            Value::nil(),                       // world
            Value::ofInt(0x006e),               // sl.rpk entry 0x6e, "botbrain"
            Value::ofStr(vm.intern("")),
            Value::ofStr(vm.intern("BOTBRAIN")),
        };
        vm.invoke(ctor, Value::ofObj(brainObj), ca);
    }
    BotBrain* bp = botBrainFor(brainObj);
    if (!bp) {
        std::printf("the script created a GameRef but no brain was attached\n");
        return 1;
    }
    BotBrain& bot = *bp;
    Method* cmd = vm.resolve(grCls, "command", "(Ljava.lang.String;)V");
    auto say = [&](const std::string& text) {
        if (cmd) {
            std::vector<Value> ar = { Value::ofStr(vm.intern(text)) };
            vm.invoke(cmd, Value::ofObj(brainObj), ar);
        } else {
            bot.command(text);
        }
    };
    char buf[256];
    std::snprintf(buf, sizeof buf, "AI_level %.3f", aiLevel);
    say(buf);                               // Bot.enterCar
    say("renderinstance 7");
    say("controllable 3");
    say("AI_suspend");
    std::snprintf(buf, sizeof buf, "AI_params %.4g %.4g", p1, p2);
    say(buf);                               // java.game.Roc, per round
    std::string serr;
    if (!bot.loadSpline(rootStr, splName, &serr)) {
        std::printf("%s\n", serr.c_str());
        return 1;
    }
    std::snprintf(buf, sizeof buf, "AI_spline 3 %s 0.5", splName.c_str());
    say(buf);                               // ROCTrack.followSplineTrack
    const Spline& sp = bot.spline;
    std::printf("line           : %s\n", sp.path.c_str());
    std::printf("   %zu nodes, %.0f m lap, speed profile %s\n",
                sp.nodes.size(), sp.length,
                sp.hasSpeeds ? "present" : "absent (corner radius only)");

    // --- start on the line ------------------------------------------------
    say("AI_BeginRace 1.0");                // held for the countdown
    const RaceResult R = runLaps(spec, bot, sp, laps, trace);

    std::printf("\nbrain          : mode %s after %zu commands,"
                " %zu brain(s) the scripts asked for\n",
                botModeName(bot.mode), bot.history.size(), botBrainCount());
    std::printf("   car %d, driver figure %d, level %.2f, params %.4g %.4g\n",
                bot.controllable, bot.renderInstance, bot.aiLevel,
                bot.param1, bot.param2);
    std::printf("\nlaps completed : %zu of %d in %.1f s\n",
                R.lapTimes.size(), laps, R.elapsed);
    for (size_t i = 0; i < R.lapTimes.size(); i++)
        std::printf("   lap %zu  %6.2f s   %5.1f km/h average\n",
                    i + 1, R.lapTimes[i], sp.length / R.lapTimes[i] * 3.6f);
    std::printf("   top speed        %.0f km/h\n", R.topSpeed * 3.6f);
    std::printf("   peak lateral     %.2f g\n", R.peakLatG);
    std::printf("   peak body roll   %.2f deg, inside wheel down to %.0f%% of"
                " its static load\n", R.peakRollDeg, 100.f * R.minInsideShare);
    std::printf("   furthest off     %.1f m from the line\n", std::fabs(R.worstLat));
    std::printf("   outside corridor %zu of %zu steps (%.2f%%), worst by %.1f m\n",
                R.outsideSteps, R.steps,
                R.steps ? 100.0 * (double)R.outsideSteps / (double)R.steps : 0.0,
                R.worstOutside);
    std::printf("   spins            %zu (%.1f s sideways, worst slip %.0f deg)\n",
                R.spins, (float)R.spinSteps / 200.f, R.worstSlip * 57.2958f);

    bool allOk = R.ok() && (int)R.lapTimes.size() >= laps;
    if (sweep) {
        // The same car and the same line, swept over the compounds the
        // project ships and over the band java.game.GameLogic actually
        // hands out (INITIAL_OPPONENT_AI_MIN 0.51 to MAX 1). Lap time has
        // to fall as grip rises and as the level rises, or the driver is
        // not responding to either.
        static const char* kTyres[] = {
            "racing_slick", "touring_slick", "semi_slick", "drift",
            "drag_radial", "sport_medium", "street_hard", "winter",
        };
        std::printf("\ncompound sweep (level %.2f)\n", aiLevel);
        std::printf("   %-14s %5s  %7s  %7s  %8s  %6s\n",
                    "tyre", "mu", "lap", "top", "outside", "spins");
        // Lap time is compared against GRIP, not against the order the
        // compounds are listed in: mu is not the only thing that sets a
        // lap time - the shape factor and where the tyre peaks matter too -
        // so two compounds within a tenth of a mu of each other may swap
        // without anything being wrong. What has to hold is that the
        // grippiest is the quickest and the slipperiest is not.
        std::vector<std::pair<float,float>> muLap;   // (mu, lap)
        bool monotone = true;
        for (const char* tn : kTyres) {
            VehicleSpec s2 = spec;
            std::string e2;
            if (!s2.loadTyre(std::string("tyres/") + tn + ".tyre", &e2)) continue;
            BotBrain b2;
            b2.aiLevel = aiLevel; b2.param1 = p1; b2.param2 = p2;
            b2.spline = sp; b2.haveSpline = true;
            b2.mode = BotMode::FollowSpline;
            const RaceResult r2 = runLaps(s2, b2, sp, 1, false);
            const float lap = r2.lapTimes.empty() ? 0.f : r2.lapTimes[0];
            std::printf("   %-14s %5.2f  %6.1fs  %5.0fkm/h  %6.2f%%  %6zu%s\n",
                        tn, s2.mu, lap, r2.topSpeed * 3.6f,
                        r2.steps ? 100.0 * (double)r2.outsideSteps / (double)r2.steps : 0.0,
                        r2.spins, lap > 0.f ? "" : "   DID NOT FINISH");
            if (lap <= 0.f) allOk = false;
            else muLap.push_back({s2.mu, lap});
        }
        if (muLap.size() >= 3) {
            size_t fastest = 0, slowest = 0, grippiest = 0, slipperiest = 0;
            for (size_t q = 1; q < muLap.size(); q++) {
                if (muLap[q].second < muLap[fastest].second) fastest = q;
                if (muLap[q].second > muLap[slowest].second) slowest = q;
                if (muLap[q].first  > muLap[grippiest].first) grippiest = q;
                if (muLap[q].first  < muLap[slipperiest].first) slipperiest = q;
            }
            size_t inversions = 0;
            for (size_t a = 0; a < muLap.size(); a++)
                for (size_t b = a + 1; b < muLap.size(); b++)
                    if (std::fabs(muLap[a].first - muLap[b].first) > 0.10f
                        && ((muLap[a].first > muLap[b].first)
                            == (muLap[a].second > muLap[b].second)))
                        inversions++;
            monotone = (fastest == grippiest)
                    && muLap[slowest].first <= muLap[slipperiest].first + 0.15f;
            std::printf("   fastest is the grippiest: %s;"
                        " slowest mu %.2f vs lowest mu %.2f;"
                        " %zu inverted pairs beyond 0.10 mu\n",
                        fastest == grippiest ? "yes" : "NO",
                        muLap[slowest].first, muLap[slipperiest].first,
                        inversions);
            if (!monotone) allOk = false;
        }

        std::printf("\nlevel sweep (%s), the game's own 0.51..1 band\n",
                    tyreFile.c_str());
        float prev = 1e9f;
        bool falling = true;
        for (float lv : {0.51f, 0.6f, 0.75f, 0.9f, 1.0f}) {
            BotBrain b2;
            b2.aiLevel = lv; b2.param1 = p1; b2.param2 = p2;
            b2.spline = sp; b2.haveSpline = true;
            b2.mode = BotMode::FollowSpline;
            const RaceResult r2 = runLaps(spec, b2, sp, 1, false);
            const float lap = r2.lapTimes.empty() ? 0.f : r2.lapTimes[0];
            std::printf("   level %.2f   %6.1fs  %6.2f%% outside  %zu spins%s\n",
                        lv, lap,
                        r2.steps ? 100.0 * (double)r2.outsideSteps / (double)r2.steps : 0.0,
                        r2.spins, lap > 0.f ? "" : "   DID NOT FINISH");
            if (lap <= 0.f || lap > prev + 0.5f) falling = false;
            prev = lap;
        }
        std::printf("   lap time %s with skill\n",
                    falling ? "falls monotonically" : "DOES NOT fall");
        if (!falling) allOk = false;
    }

    std::printf("\n%s\n", allOk
        ? "PASS - the scripts' own commands reach the brain, and it laps the"
          " line inside its corridor without spinning"
        : "FAIL - see the counts above");
    return allOk ? 0 : 1;
}

// ------------------------------------------------------------------ --xref
// Who touches a name. Every method body in every shipped class is scanned
// for an operand whose printed form contains the needle - a method
// reference, an invoke-by-name, a string constant, a field or a class - so
// a question like "who starts a race" is answered from the corpus instead
// of guessed. The printed form is what --tree shows, so a hit here can be
// read straight away with --tree <class> <method>.
static int xrefDemo(VM& vm, const char* needle) {
    const std::string want = needle;
    size_t hits = 0, methods = 0;
    for (const std::string& cn : vm.classNames()) {
        Class* c = vm.find(cn);
        if (!c) continue;
        for (const Method& m : c->methods) {
            if (m.isNative || m.tree == NOTREE || m.tree >= c->mod.trees.size())
                continue;
            const Tree& t = c->mod.trees[m.tree];
            std::vector<std::string> found;
            for (const Node& nd : t.nodes) {
                if (!nd.hasImm) continue;
                const std::string im = immText(c->mod, nd);
                if (im.find(want) == std::string::npos) continue;
                bool dup = false;
                for (const std::string& f : found) if (f == im) { dup = true; break; }
                if (!dup) found.push_back(im);
                hits++;
            }
            if (found.empty()) continue;
            methods++;
            std::printf("%s.%s%s\n", c->name.c_str(), m.name.c_str(),
                        m.desc.c_str());
            for (const std::string& f : found)
                std::printf("      %s\n", f.c_str());
        }
    }
    std::printf("\n%zu operands in %zu methods mention \"%s\"\n",
                hits, methods, want.c_str());
    return 0;
}

// Every method in the corpus that uses a given opcode, with the nodes around
// each use. Opcode semantics are decoded from how the shipped code uses them,
// so the first question about any opcode is always "where does it appear".
static int opScanDemo(VM& vm, uint8_t op, int ctx, long immLo = -1,
                      long immHi = -1) {
    size_t uses = 0, methods = 0;
    for (const std::string& cn : vm.classNames()) {
        Class* c = vm.find(cn);
        if (!c) continue;
        for (const Method& m : c->methods) {
            if (m.isNative || m.tree == NOTREE || m.tree >= c->mod.trees.size())
                continue;
            const Tree& t = c->mod.trees[m.tree];
            std::vector<size_t> at;
            for (size_t i = 0; i < t.nodes.size(); i++) {
                if (t.nodes[i].op != op) continue;
                if (immLo >= 0 && ((long)t.nodes[i].imm < immLo
                                   || (long)t.nodes[i].imm > immHi)) continue;
                at.push_back(i);
            }
            if (at.empty()) continue;
            methods++;
            uses += at.size();
            std::printf("\n%s.%s%s\n", c->name.c_str(), m.name.c_str(),
                        m.desc.c_str());
            for (size_t k : at) {
                const size_t lo = (k > (size_t)ctx) ? k - ctx : 0;
                const size_t hi = std::min(t.nodes.size(), k + ctx + 1);
                for (size_t i = lo; i < hi; i++) {
                    const Node& nd = t.nodes[i];
                    std::printf("   %s%5zu %-16s %s\n", i == k ? ">>" : "  ", i,
                                opName(nd.op),
                                nd.hasImm ? immText(c->mod, nd).c_str() : "");
                }
                std::printf("   ---\n");
            }
        }
    }
    std::printf("\nopcode 0x%02X: %zu uses in %zu methods\n", op, uses, methods);
    return 0;
}

static int treeDemo(VM& vm, const char* cls, const char* meth) {
    Class* c = vm.find(cls);
    if (!c) { std::printf("no such class %s\n", cls); return 1; }
    size_t shown = 0;
    for (const Method& m : c->methods) {
        if (meth && *meth && m.name != meth) continue;
        std::printf("\n%s.%s%s%s  nlocals %u\n", c->name.c_str(), m.name.c_str(),
                    m.desc.c_str(), m.isStatic ? "  [static]" : "",
                    m.nlocals);
        if (m.isNative) { std::printf("   [native]\n"); shown++; continue; }
        if (m.tree == NOTREE || m.tree >= c->mod.trees.size()) {
            std::printf("   [no body]\n"); continue;
        }
        const Tree& t = c->mod.trees[m.tree];
        // Indent by call nesting so the argument of a call reads as inside it.
        int depth = 0;
        for (size_t i = 0; i < t.nodes.size(); i++) {
            const Node& nd = t.nodes[i];
            if (nd.op == 0x24 || nd.op == 0x2C) depth++;
            int d = depth < 0 ? 0 : depth;
            std::printf("   %4zu %*s%-16s", i, d * 2, "", opName(nd.op));
            if (nd.op == 0x01 || nd.op == 0x02)
                std::printf(" slot %u", nd.slot);
            if (nd.hasImm) std::printf(" %s", immText(c->mod, nd).c_str());
            else if (nd.op == 0x07 || nd.op == 0x08 || nd.op == 0x11
                     || nd.op == 0x27)
                std::printf(" (%u)", nd.imm);
            std::printf("\n");
            if (nd.op == 0x1A || nd.op == 0x12 || nd.op == 0x25 || nd.op == 0x26
                || nd.op == 0x21 || nd.op == 0x2D) depth--;
        }
        shown++;
    }
    if (!shown) std::printf("no method %s on %s\n", meth ? meth : "", cls);
    return 0;
}


// ------------------------------------------------------------------- --rid
// Resolve a script resource id against the whole install. Script constants
// carry ids like 0x006F0025 (java.render.Text.RID_SLII24) and nothing could
// say which pack entry that is, so every question about what the UI draws
// with had to be answered by grepping pack files for names.
static int ridDemo(VM&, const char* root, const char* arg) {
    uint32_t want = (uint32_t)std::strtoul(arg, nullptr, 16);
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const uint32_t hi = want >> 16, lo = want & 0xFFFFu;
    std::printf("looking for %08x  (high %04x, low %04x)\n", want, hi, lo);
    size_t hits = 0;
    for (const RpkPack& p : db.packs()) {
        for (const RpkEntry& e : p.entries) {
            const bool exact = e.id == want;
            const bool lowOnly = (e.id & 0xFFFFu) == lo && (e.id >> 16) == hi;
            const bool loose = (e.id & 0xFFFFu) == lo && !lowOnly;
            if (!exact && !lowOnly && !loose) continue;
            const char* how = exact ? "exact" : (lowOnly ? "same-halves" : "low-half");
            const char* slash = std::strrchr(p.path.c_str(), '/');
            std::printf("   %-7s %-16s id %08x  kind %2u  %s%s\n", how,
                        slash ? slash + 1 : p.path.c_str(), e.id, e.kind(),
                        e.name.c_str(),
                        e.sourceFile().empty() ? "" : ("  <- " + e.sourceFile()).c_str());
            hits++;
            if (hits > 40) { std::printf("   ...\n"); return 0; }
        }
    }
    if (!hits) std::printf("   nothing carries that id\n");
    return 0;
}


// ------------------------------------------------------------------ --rids
// Every resource-id constant in every shipped class, grouped by the high
// half. Script rids are a different namespace from the ids inside pack
// bodies - those resolve through the referring pack's dependency table,
// which tops out at seven slots, while script rids carry high halves like
// 0x0333 - so the mapping had to be fitted from the whole corpus rather
// than assumed.
// --kids <hex id>: every pack holding an entry with that id, and what hangs
// under it in the RESOURCE tree (an entry's typeId is its parent link). A
// script resource id's high half does not name a pack, so this is how a
// handle's real parent entry is identified: by which candidate actually has
// children.
static int kidsDemo(const char* root, const char* arg) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const uint32_t want = (uint32_t)strtoul(arg, nullptr, 16);
    std::printf("entries with id %08x:\n", want);
    for (const RpkPack& p : db.packs()) {
        const RpkEntry* e = p.byId(want);
        if (!e) continue;
        const char* sl = std::strrchr(p.path.c_str(), '/');
        const auto kids = db.childrenOf(p, want);
        std::printf("   %-34s kind %-3d %-28s %zu children\n",
                    sl ? sl + 1 : p.path.c_str(), e->kind(), e->name.c_str(),
                    kids.size());
        for (size_t i = 0; i < kids.size() && i < 8; i++) {
            const char* ks = std::strrchr(kids[i].pack->path.c_str(), '/');
            std::printf("        %-26s kind %-3d  %s\n",
                        ks ? ks + 1 : kids[i].pack->path.c_str(),
                        kids[i].entry->kind(), kids[i].entry->name.c_str());
        }
        if (kids.size() > 8) std::printf("        ... %zu more\n", kids.size() - 8);
    }
    // Raw: any entry whose typeId's low half is this id, resolvable or not.
    int raw = 0;
    for (const RpkPack& p : db.packs())
        for (const RpkEntry& e : p.entries)
            if (e.typeId && (e.typeId & 0xFFFF) == (want & 0xFFFF) && raw++ < 12) {
                const char* sl = std::strrchr(p.path.c_str(), '/');
                std::printf("   raw: %-30s %-28s typeId %08x kind %d\n", sl ? sl + 1 : p.path.c_str(),
                            e.name.c_str(), e.typeId, e.kind());
            }
    std::printf("   raw typeId matches: %d\n", raw);
    return 0;
}

static int ridsDemo(VM& vm, const char* root) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    // high half -> (low half -> classes that name it)
    std::map<uint32_t, std::map<uint32_t, std::vector<std::string>>> byHi;
    for (const std::string& cn : vm.classNames()) {
        Class* c = vm.find(cn);
        if (!c) continue;
        vm.runStaticInit(c);
        for (const auto& kv : c->statics)
            if (kv.second.t == VT::Rid)
                byHi[kv.second.ridPack][kv.second.ridId].push_back(cn + "." + kv.first);
        for (const Const& k : c->mod.cons)
            if (k.k == Const::Rid) byHi[k.a][k.b].push_back(cn);
    }
    std::printf("distinct high halves: %zu\n", byHi.size());
    for (const auto& hi : byHi) {
        // Which packs could host every low half in this group, and with what
        // kinds? A high half that means one pack+kind will show exactly one.
        std::map<std::string, std::map<int,int>> fit;   // pack -> kind -> hits
        for (const auto& lo : hi.second) {
            for (const RpkPack& p : db.packs()) {
                const char* s = std::strrchr(p.path.c_str(), '/');
                const std::string pn = s ? s + 1 : p.path;
                for (const RpkEntry& e : p.entries)
                    if (e.id == lo.first) fit[pn][e.kind()]++;
            }
        }
        // report the best-covering pack+kind
        std::string bestPack; int bestKind = -1, bestHits = 0;
        for (const auto& pk : fit)
            for (const auto& kk : pk.second)
                if (kk.second > bestHits) {
                    bestHits = kk.second; bestKind = kk.first; bestPack = pk.first;
                }
        // A pack+collection that covers EVERY low half in the group is the
        // real meaning of the high half; a partial cover is coincidence.
        for (const auto& pk : fit) {
            size_t tot = 0;
            for (const auto& kk : pk.second) tot += kk.second;
            if (tot >= hi.second.size() && hi.second.size() > 2)
                std::printf("   %04x : covered by %s\n", hi.first, pk.first.c_str());
        }
        std::printf("   %04x : %3zu ids, best fit %-20s kind %-3d %d/%zu",
                    hi.first, hi.second.size(), bestPack.c_str(), bestKind,
                    bestHits, hi.second.size());
        const auto& first = hi.second.begin()->second;
        if (!first.empty()) std::printf("   e.g. %s", first[0].c_str());
        std::printf("\n");
    }
    return 0;
}


// ------------------------------------------------------------------ --font
// SLRR renders text with a glyph ATLAS MESH, not with a font engine. The
// kind-14 render object for a font names a mesh and a texture:
//     slii24  ->  mesh 0x0000004A   frontend\meshes\Fonts\slii24.scx
//                 texture 0x00000026 frontend\textures\Fonts\SLII24.png
// and the mesh is one quad per character cell, so a string is drawn by
// picking the quads for its characters and advancing along x. This dumps the
// atlas so the cell order and the per-glyph widths can be read off it.
struct Glyph {
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;      // texture rect
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;      // quad extent, mesh units
    bool  present = false;
};

// Split a font mesh into per-cell quads. Each cell is 4 verts / 2 tris in
// order, which is what 1024 verts / 512 tris over 256 cells means.
static size_t fontGlyphs(const ScxFile& f, std::vector<Glyph>& out) {
    out.clear();
    for (const ScxMesh& m : f.meshes) {
        if (m.physics) continue;
        const size_t quads = m.verts.size() / 4;
        for (size_t q = 0; q < quads; q++) {
            Glyph g;
            g.u0 = g.u1 = m.verts[q * 4].uv[0][0];
            g.v0 = g.v1 = m.verts[q * 4].uv[0][1];
            g.x0 = g.x1 = m.verts[q * 4].pos[0];
            g.y0 = g.y1 = m.verts[q * 4].pos[1];
            for (size_t k = 1; k < 4; k++) {
                const ScxVertex& v = m.verts[q * 4 + k];
                g.u0 = std::min(g.u0, v.uv[0][0]); g.u1 = std::max(g.u1, v.uv[0][0]);
                g.v0 = std::min(g.v0, v.uv[0][1]); g.v1 = std::max(g.v1, v.uv[0][1]);
                g.x0 = std::min(g.x0, v.pos[0]); g.x1 = std::max(g.x1, v.pos[0]);
                g.y0 = std::min(g.y0, v.pos[1]); g.y1 = std::max(g.y1, v.pos[1]);
            }
            g.present = (g.u1 > g.u0) && (g.v1 > g.v0);
            out.push_back(g);
        }
    }
    return out.size();
}

static int fontDemo(VM&, const char* root, const char* name) {
    std::string path = std::string(root) + "/frontend/meshes/Fonts/" + name + ".scx";
    ScxFile f;
    std::string err;
    if (!loadScx(path, f, &err)) { std::printf("%s: %s\n", path.c_str(), err.c_str()); return 1; }
    std::printf("%s\n   version %u, meshes %zu, verts %zu, tris %zu\n",
                path.c_str(), f.version, f.meshes.size(), f.totalVerts(), f.totalTris());
    if (!f.meshes.empty()) {
        const ScxMaterial& mt = f.meshes[0].material;
        std::printf("   material %-18s flags %#x\n", mt.name.c_str(), mt.flags);
        std::printf("      diffuse map: %s index %#x channel %u\n",
                    mt.diffuseMap.present ? "present" : "absent",
                    mt.diffuseMap.index, mt.diffuseMap.channel);
    }
    std::vector<Glyph> g;
    const size_t n = fontGlyphs(f, g);
    size_t used = 0;
    for (const Glyph& q : g) if (q.present) used++;
    std::printf("   cells %zu, carrying a texture rect %zu\n", n, used);
    // The cell index is the character's own code: cells 33..126 carry a
    // texture rect, which is exactly the 94 printable ASCII characters, with
    // 32 (space) left blank. Per-glyph widths vary and the height does not,
    // so this is a proportional font with the advance baked into each quad.
    size_t lo = 256, hi = 0;
    for (size_t i = 0; i < n; i++)
        if (g[i].present) { lo = std::min(lo, i); hi = std::max(hi, i); }
    std::printf("   populated cells %zu..%zu", lo, hi);
    if (lo <= 126 && hi <= 126)
        std::printf("  -> '%c'..'%c'", (char)lo, (char)hi);
    std::printf("\n   cell  char            u range           v range        width   height\n");
    for (size_t i = 0; i < n; i++) {
        const Glyph& q = g[i];
        if (!q.present) continue;
        if (i > 70 && i < 97) continue;        // keep the dump short
        std::printf("   %4zu  %-4s  %7.4f..%7.4f  %7.4f..%7.4f  %7.3f  %7.3f\n",
                    i, (i >= 33 && i < 127) ? std::string(1, (char)i).c_str() : "?",
                    q.u0, q.u1, q.v0, q.v1, q.x1 - q.x0, q.y1 - q.y0);
    }
    return 0;
}


// ---------------------------------------------------------------- --lights
// Every kind-13 (typ_render_object's sibling, `typ_render_light`) record in
// the install. The record is plain text and maps one-to-one onto D3DLIGHT9:
//
//     type        directional | point | spot | fakepoint | fakespot
//     diffuse     a r g b                 (alpha first, as elsewhere here)
//     specular    a r g b
//     ambient     a r g b
//     position    x y z
//     direction   x y z
//     range       f
//     attenuation const linear quadratic
//     theta       f    spot inner cone, radians  (1.396 = 80 degrees)
//     phi         f    spot outer cone, radians  (1.920 = 110 degrees)
//
// plus SLRR's own lens-flare fields, which D3D has no notion of:
//
//     lf_texture  0x........      lf_glow_color a r g b     lf_glow_size f
//
// The "fake" types are the interesting ones: a fakepoint/fakespot is a light
// the engine does not feed to the hardware at all, only its flare and glow.
static int lightsDemo(VM&, const char* root) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    std::map<std::string, int> byType;
    size_t total = 0, withFlare = 0;
    std::printf("%-22s %-8s %-11s %-22s %8s  %s\n",
                "pack", "id", "type", "diffuse a r g b", "range", "name");
    for (const RpkPack& p : db.packs()) {
        const char* s = std::strrchr(p.path.c_str(), '/');
        const std::string pn = s ? s + 1 : p.path;
        for (const RpkEntry& e : p.entries) {
            if (e.kind() != 13) continue;
            total++;
            std::string ty = e.value("type");
            if (ty.empty()) ty = "(none)";
            byType[ty]++;
            if (!e.value("lf_texture").empty()) withFlare++;
            const std::string dif = e.value("diffuse");
            const std::string rng = e.value("range");
            if (total <= 60)
                std::printf("%-22s %#06x  %-11s %-22s %8s  %s\n",
                            pn.c_str(), e.id, ty.c_str(), dif.c_str(),
                            rng.empty() ? "-" : rng.c_str(), e.name.c_str());
        }
    }
    std::printf("\n%zu light records, %zu carrying a lens flare\n", total, withFlare);
    for (const auto& kv : byType)
        std::printf("   %-12s %d\n", kv.first.c_str(), kv.second);
    return 0;
}


// ---------------------------------------------------------- --placedlights
// Where the world's lights actually come from.
//
// There is no light block in a map and only ONE `light` line in every object
// config in the install (the traffic lamp). The street lighting is placed
// through the ordinary `render` line instead - because a render slot holds
// any RENDER RESOURCE, and a light (kind 13) is one just as much as a mesh
// object (kind 14):
//
//     lamp_a   render 0x00000112  -0.005 5.233 -1.923  0 0 0   <- the lamp mesh
//              render 0x00000016   0.0   5.48  -2.7           <- a fake point light
//              flags 4
//
// So the city's lighting is already in the data, one light per lamp post,
// positioned at the bulb. This counts them and checks what `flags` means
// beside them.
static int placedLightsDemo(VM&, const char* root) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const RpkPack* objs = nullptr;
    for (const RpkPack& p : db.packs())
        if (p.path.size() >= 11
            && p.path.compare(p.path.size() - 11, 11, "objects.rpk") == 0) objs = &p;
    if (!objs) { std::printf("objects.rpk not loaded\n"); return 1; }

    // Which ids in objects.rpk are lights, and which are meshes.
    std::map<uint32_t, const RpkEntry*> lights, meshes;
    for (const RpkEntry& e : objs->entries) {
        if (e.kind() == 13) lights[e.id] = &e;
        else if (e.kind() == 14) meshes[e.id] = &e;
    }
    std::printf("objects.rpk: %zu light records, %zu render objects\n",
                lights.size(), meshes.size());

    size_t defs = 0, lightSlots = 0, meshSlots = 0, unknownSlots = 0;
    std::map<uint32_t, int> flagsOnLightDefs, flagsOnPlainDefs;
    std::map<std::string, int> byLight;
    for (const RpkEntry& e : objs->entries) {
        if (e.kind() != 8) continue;
        ObjectDef def;
        if (!readObjectDef(db, *objs, e.id, root, def)) continue;
        defs++;
        bool anyLight = false;
        uint32_t defFlags = 0;
        for (const ObjRenderPart& pt : def.parts) {
            const uint32_t id = pt.renderId & 0xFFFFu;
            auto li = lights.find(id);
            if (li != lights.end() && (pt.renderId >> 16) == 0) {
                lightSlots++; anyLight = true;
                byLight[li->second->name + " (" + li->second->value("type") + ")"]++;
            } else if (meshes.count(id)) meshSlots++;
            else unknownSlots++;
            if (pt.flags) defFlags = pt.flags;
        }
        if (anyLight) flagsOnLightDefs[defFlags]++;
        else flagsOnPlainDefs[defFlags]++;
    }
    std::printf("gametypes read %zu\n"
                "   render slots naming a LIGHT  : %zu\n"
                "   render slots naming a mesh   : %zu\n"
                "   render slots resolving to neither: %zu\n",
                defs, lightSlots, meshSlots, unknownSlots);
    std::printf("\nlights placed, by record:\n");
    for (const auto& kv : byLight)
        std::printf("   %-34s %d\n", kv.first.c_str(), kv.second);
    std::printf("\nflags on definitions that place a light:\n");
    for (const auto& kv : flagsOnLightDefs)
        std::printf("   flags %-6u %d\n", kv.first, kv.second);
    std::printf("flags on definitions that do not:\n");
    for (const auto& kv : flagsOnPlainDefs)
        std::printf("   flags %-6u %d\n", kv.first, kv.second);

    // flags 4 is on every definition that places a light, but also on 32 that
    // do not - so it is not "this is a light". Name them, so what they share
    // can be read off rather than guessed.
    std::printf("\ndefinitions carrying flags 4 WITHOUT a light:\n");
    size_t shown = 0;
    for (const RpkEntry& e : objs->entries) {
        if (e.kind() != 8) continue;
        ObjectDef def;
        if (!readObjectDef(db, *objs, e.id, root, def)) continue;
        bool anyLight = false; uint32_t f = 0;
        for (const ObjRenderPart& pt : def.parts) {
            if (lights.count(pt.renderId & 0xFFFFu) && (pt.renderId >> 16) == 0)
                anyLight = true;
            if (pt.flags) f = pt.flags;
        }
        if (anyLight || f != 4) continue;
        if (++shown > 34) break;
        std::printf("   %-28s %s\n", def.name.c_str(), def.type.c_str());
    }

    // How many of those lamps the CITY actually places is the number that
    // matters for a night render.
    const RpkPack* city = nullptr;
    for (const RpkPack& p : db.packs())
        if (p.path.find("city.rpk") != std::string::npos) city = &p;
    if (city) {
        std::set<uint32_t> lampDefs;
        for (const RpkEntry& e : objs->entries) {
            if (e.kind() != 8) continue;
            ObjectDef def;
            if (!readObjectDef(db, *objs, e.id, root, def)) continue;
            for (const ObjRenderPart& pt : def.parts)
                if (lights.count(pt.renderId & 0xFFFFu) && (pt.renderId >> 16) == 0)
                    lampDefs.insert(e.id);
        }
        std::printf("\n%zu gametypes place a light. ids:", lampDefs.size());
        for (uint32_t id : lampDefs) std::printf(" %#x", id);
        std::printf("\n");
        // How often the city places them is the number that decides whether
        // drawing the lights is worth doing at all.
        MapFile mf;
        if (readMap(*city, mf, &db, root)) {
            std::map<uint32_t, int> hits;
            for (const MapInstance& in : mf.instances)
                if (lampDefs.count(in.gametype & 0xFFFFu)) hits[in.gametype]++;
            size_t lamps = 0;
            for (const auto& kv : hits) lamps += kv.second;
            std::printf("city.rpk: %zu placements, %zu of them place a light\n",
                        mf.instances.size(), lamps);
            for (const auto& kv : hits)
                std::printf("   gametype %#010x  x%d\n", kv.first, kv.second);
        }
    }
    return 0;
}



// ------------------------------------------------------------- --scenecfg
// The game's own time-of-day schedule, extracted by RUNNING it.
//
// java.game.Scene.time2Config(seconds) picks a configuration from the clock
// and a per-hour random seed, and addSceneElements(config) then sets the
// whole look: fog colour and range, the sun's diffuse/ambient/specular, the
// global environment map, and which skydome goes up. All of it is shipped
// bytecode, so rather than reading fifteen branches by hand the host just
// executes each one and records what the natives were handed.
//
//     if (h < 3 || h >= 22)  config 0
//     else if (h < 4)        1 or 2            by the hour's random seed
//     else if (h < 8)        3, 4 or 5
//     else if (h < 10)       6
//     else if (h < 19)       7, 8, 9 or 10
//     else if (h < 20.5)     11
//     else                   12, 13 or 14
static int sceneCfgDemo(VM& vm, const char* root) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    Class* sc = vm.find("java.game.Scene");
    if (!sc) { std::printf("no java.game.Scene\n"); return 1; }
    vm.runStaticInit(sc);
    Method* add = nullptr;
    for (Method& m : sc->methods)
        if (m.name == "addSceneElements" && m.desc == "(I)V") add = &m;
    if (!add) { std::printf("no addSceneElements(I)V\n"); return 1; }

    std::printf("%-4s %-24s %-9s %-6s %-6s %-16s %s\n", "cfg", "skydome",
                "fog", "near", "far", "envmap", "sun diffuse / ambient");
    for (int cfg = 0; cfg < 15; cfg++) {
        Obj* o = vm.alloc(sc);
        vm.runFieldInit(sc, o);
        groundResetState();
        // lastConfig must differ or the method early-returns.
        auto lc = sc->fieldSlot.find("lastConfig");
        if (lc != sc->fieldSlot.end()) o->fields[lc->second] = Value::ofInt(-1);
        // It needs a map to call setFog on.
        if (Class* gr = vm.find("java.util.resource.GroundRef")) {
            auto mp = sc->fieldSlot.find("map");
            if (mp != sc->fieldSlot.end()) {
                Obj* g = vm.alloc(gr);
                vm.runFieldInit(gr, g);
                // The skydome hangs under the map, so the map has to hang
                // under the world root or the walk never reaches it.
                nodeReparent(g, nodeWTRoot(vm));
                o->fields[mp->second] = Value::ofObj(g);
            }
        }
        std::vector<Value> a{Value::ofInt(cfg)};
        vm.invoke(add, Value::ofObj(o), a);

        // What went up: walk the scene graph for the node this config made.
        std::vector<SceneNode> snap;
        sceneSnapshot(vm, snap);
        std::string domeName;
        uint32_t domePack = 0, domeId = 0;
        for (const SceneNode& n : snap)
            if (n.name.compare(0, 7, "egbolt-") == 0) {
                domeName = n.name; domePack = n.ridPack; domeId = n.ridId;
            }

        int sd = 0, sa = 0, ss = 0;
        for (const SceneNode& n : snap) (void)n;
        // The sun node carries the light the config set.
        if (Class* rr = vm.find("java.util.resource.RenderRef")) (void)rr;
        auto st2 = sc->fieldSlot.find("suntype");
        if (st2 != sc->fieldSlot.end() && o->fields[st2->second].t == VT::Obj)
            if (NodeState* ns = nodeOf(o->fields[st2->second])) {
                sd = ns->lightDiffuse; sa = ns->lightAmbient; ss = ns->lightSpecular;
            }
        char fog[32] = "-";
        if (groundFogSet()) std::snprintf(fog, sizeof fog, "#%06X",
                                          groundFogColour() & 0xFFFFFF);
        char env[40] = "-";
        if (gfxEnvSet()) {
            const char* nm = "?";
            for (const RpkPack& p : db.packs()) {
                if (p.path.find("skydome.rpk") == std::string::npos) continue;
                if (const RpkEntry* e = p.byId(gfxEnvId())) nm = e->name.c_str();
                break;
            }
            std::snprintf(env, sizeof env, "%s", nm);
        }
        std::printf("%-4d %-24s %-9s %-6.0f %-6.0f %-16s #%06X / #%06X\n",
                    cfg, domeName.empty() ? "(none)" : domeName.c_str(), fog,
                    groundFogSet() ? groundFogNear() : 0.f,
                    groundFogSet() ? groundFogFar() : 0.f,
                    env, sd & 0xFFFFFF, sa & 0xFFFFFF);
        (void)ss;
        (void)domePack; (void)domeId;
    }
    return 0;
}


// ------------------------------------------------------------- --collide
//
// The collision solver on its own, against cases with known answers. Two
// cars on a plane are a closed system: whatever the impulse does, momentum
// is conserved and they must end up apart.
static int collideDemo(VM&) {
    int fails = 0;
    auto check = [&](const char* what, bool ok) {
        std::printf("  %-52s %s\n", what, ok ? "ok" : "FAIL");
        if (!ok) fails++;
    };
    VehicleSpec s;
    s.mass = 1200.f;
    s.yawInertia = 1800.f;
    s.a = 1.2f; s.b = 1.4f;
    CarShape sh; sh.halfF = 2.1f; sh.halfL = 0.85f;

    auto place = [](float x, float z, float yaw, float vx) {
        VehicleState v;
        v.pos[0] = x; v.pos[1] = 0.f; v.pos[2] = z;
        v.yaw = yaw; v.vx = vx; v.vy = 0.f; v.r = 0.f;
        return v;
    };
    auto momentum = [&](const VehicleState& a, const VehicleState& b,
                        float& px, float& pz) {
        auto w = [](const VehicleState& v, float& x, float& z) {
            const float sn = std::sin(v.yaw), cs = std::cos(v.yaw);
            x = v.vx * sn + v.vy * cs;
            z = v.vx * cs - v.vy * sn;
        };
        float ax, az, bx, bz;
        w(a, ax, az); w(b, bx, bz);
        px = (ax + bx) * s.mass;
        pz = (az + bz) * s.mass;
    };

    std::printf("\nseparated cars do not interact:\n");
    {
        VehicleState A = place(0, 0, 0, 10.f);
        VehicleState B = place(0, 20, 0, 0.f);
        check("12 m apart -> no impulse",
              collideCars(A, s, sh, B, s, sh) == 0.f);
        check("  and neither moved", A.vx == 10.f && B.vx == 0.f);
    }

    std::printf("\nnose to tail, one running into the other:\n");
    {
        // Overlapping by 20 cm along the shared heading.
        VehicleState A = place(0, 0, 0, 12.f);
        VehicleState B = place(0, 4.0f, 0, 0.f);
        float p0x, p0z, p1x, p1z;
        momentum(A, B, p0x, p0z);
        const float j = collideCars(A, s, sh, B, s, sh);
        momentum(A, B, p1x, p1z);
        check("they are touching -> an impulse", j > 0.f);
        check("momentum is conserved",
              std::fabs(p1x - p0x) < 1.f && std::fabs(p1z - p0z) < 1.f);
        check("the one behind slowed down", A.vx < 12.f);
        check("the one in front was pushed on", B.vx > 0.f);
        check("neither ends up inside the other",
              std::fabs(B.pos[2] - A.pos[2]) >= 4.0f - 1e-3f);
        check("no energy was created",
              A.vx * A.vx + B.vx * B.vx <= 12.f * 12.f + 1e-2f);
    }

    std::printf("\nalongside at the same speed: separated, but no impulse:\n");
    {
        // Two cars overlapping but with no closing velocity. There is
        // nothing for an impulse to do - they are not approaching - so the
        // only right answer is to push them apart and leave the velocities
        // alone.
        VehicleState A = place(0, 0, 0, 20.f);
        VehicleState B = place(1.5f, 1.0f, 0, 20.f);
        const float j = collideCars(A, s, sh, B, s, sh);
        check("no closing speed -> no impulse", j == 0.f);
        check("but they are pushed apart", std::fabs(B.pos[0] - A.pos[0]) > 1.5f);
        check("and neither was slowed",
              std::fabs(A.vx - 20.f) < 1e-3f && std::fabs(B.vx - 20.f) < 1e-3f);
    }

    std::printf("\na glancing blow turns the car:\n");
    {
        VehicleState A = place(0, 0, 0, 20.f);
        A.vy = 5.f;                       // sliding towards B, which is +x
        VehicleState B = place(1.5f, 1.0f, 0, 20.f);
        const float j = collideCars(A, s, sh, B, s, sh);
        check("contact", j > 0.f);
        check("they are pushed apart sideways",
              std::fabs(B.pos[0] - A.pos[0]) > 1.5f);
        check("the one that slid in loses that sideways speed", A.vy < 5.f);
        check("and at least one of them is turning",
              std::fabs(A.r) > 1e-4f || std::fabs(B.r) > 1e-4f);
    }

    std::printf("\na traffic car is on rails:\n");
    {
        // Running into the back of slow traffic. The traffic car is at
        // z = +3, doing 5 m/s on the same heading; the player arrives at 20.
        VehicleState A = place(0, 0, 0, 20.f);
        A.pos[2] = 0.f;
        float tspeed = 5.f;
        const CarShape ts{2.2f, 0.9f};
        const float before = tspeed;
        const float j = collideTraffic(A, s, sh, 0.f, 0.f, 3.6f, 0.f, tspeed, ts);
        check("contact", j > 0.f);
        check("the player is slowed", A.vx < 20.f);
        check("the traffic car is shoved along its lane", tspeed > before);
        check("and it is not pushed into reverse", tspeed >= 0.f);
    }
    {
        // Side-swiping it. A traffic car cannot be pushed sideways or spun,
        // so all of that has to be absorbed - but the player must still feel
        // it, or the fleet is scenery.
        VehicleState A = place(0, 0, 0, 20.f);
        A.vy = 6.f;                       // sliding towards +x
        float tspeed = 12.f;
        const CarShape ts{2.2f, 0.9f};
        const float j = collideTraffic(A, s, sh, 1.5f, 0.f, 1.0f, 0.f, tspeed, ts);
        check("a glancing blow is a contact", j > 0.f);
        check("the player loses that sideways speed", A.vy < 6.f);
        check("the traffic car keeps its lane speed within reason",
              tspeed > 0.f && tspeed < 30.f);
    }
    {
        // A flyover above a street is not a contact.
        VehicleState A = place(0, 0, 0, 20.f);
        A.pos[1] = 8.f;
        float tspeed = 10.f;
        const CarShape ts{2.2f, 0.9f};
        const float j = collideTraffic(A, s, sh, 0.f, 0.f, 1.0f, 0.f, tspeed, ts);
        check("traffic eight metres below is not hit", j == 0.f);
        check("and it is undisturbed", std::fabs(tspeed - 10.f) < 1e-5f);
    }

    std::printf("\na wall is immovable:\n");
    {
        // A wall across the road, 2 m ahead of a car heading +z.
        VehicleState A = place(0, 0, 0, 15.f);
        WallSeg w;
        w.x0 = -10.f; w.z0 = 2.0f; w.x1 = 10.f; w.z1 = 2.0f;
        w.yLo = 0.f;  w.yHi = 3.f;
        const int hits = collideWalls(A, s, sh, &w, 1);
        check("the car is in the wall -> a hit", hits == 1);
        check("and it is no longer driving into it", A.vx < 15.f);
        // The positional correction is deliberately partial - a full one
        // every frame makes contacts jitter - so it converges over a few
        // passes rather than in one.
        for (int k = 0; k < 6; k++) collideWalls(A, s, sh, &w, 1);
        check("a few passes push it clear",
              A.pos[2] + sh.halfF <= 2.0f + 1e-2f);
        check("the wall did not move it sideways much",
              std::fabs(A.pos[0]) < 0.5f);
    }

    std::printf("\na wall above the car is not a wall:\n");
    {
        VehicleState A = place(0, 0, 0, 15.f);
        WallSeg w;
        w.x0 = -10.f; w.z0 = 2.0f; w.x1 = 10.f; w.z1 = 2.0f;
        w.yLo = 6.f;  w.yHi = 9.f;          // a bridge soffit
        check("driving under it is free", collideWalls(A, s, sh, &w, 1) == 0);
    }

    std::printf("\n%s\n", fails ? "FAIL" : "all collision checks passed");
    return fails ? 1 : 0;
}

// ------------------------------------------------------------------ --cars
// Every car in the install, and what each one assembles from.
static int carsDemo(VM& vm, const char* root, const char* which) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const std::vector<CarEntry> cars = findCars(db);
    std::printf("cars found: %zu\n", cars.size());
    if (!which || !*which) {
        for (const CarEntry& c : cars) {
            const char* s = std::strrchr(c.pack->path.c_str(), '/');
            std::printf("   %-34s id %#06x  %s\n", c.name.c_str(), c.id,
                        s ? s + 1 : c.pack->path.c_str());
        }
        return 0;
    }
    size_t built = 0, piecesTotal = 0, unresolved = 0;
    for (const CarEntry& c : cars) {
        if (std::strcmp(which, "all") != 0 && c.name.find(which) == std::string::npos)
            continue;
        Car car;
        std::string e;
        if (!buildCar(db, *c.pack, c.id, root, car, &e, &vm)) {
            std::printf("\n%-34s FAILED: %s\n", c.name.c_str(), e.c_str());
            continue;
        }
        built++;
        piecesTotal += car.pieces.size();
        unresolved += car.notes.size();
        std::printf("\n=== %s  (id %#06x)\n", car.name.c_str(), car.id);
        std::printf("   cfg %s\n", car.cfgPath.c_str());
        std::printf("   %zu slots, %zu stockparts, %zu bodies totalling %.0f kg, "
                    "%zu cameras, %zu wheels\n",
                    car.cfg.slots.size(), car.cfg.stockParts.size(),
                    car.cfg.bodies.size(), car.cfg.totalMass(),
                    car.cfg.cameras.size(), car.cfg.wheels.size());
        std::printf("   engine %.0f Nm base, gears", car.cfg.enginePower[0]);
        for (float r : car.cfg.ratios) std::printf(" %.3g", r);
        std::printf(", final %.2f\n", car.cfg.rearEndRatio);
        if (std::strcmp(which, "all") != 0) {
            for (const CarPiece& p : car.pieces) {
                const char* mn = std::strrchr(p.meshPath.c_str(), '/');
                std::printf("      %-18s slot %-4d (%7.3f %7.3f %7.3f)  %s\n",
                            p.name.c_str(), p.slotId, p.pos[0], p.pos[1], p.pos[2],
                            mn ? mn + 1 : p.meshPath.c_str());
            }
        }
        for (const std::string& n : car.notes)
            std::printf("      ! %s\n", n.c_str());
    }
    if (std::strcmp(which, "all") == 0)
        std::printf("\nbuilt %zu cars, %zu pieces placed, %zu unresolved\n",
                    built, piecesTotal, unresolved);
    return 0;
}


// --------------------------------------------------------------- --carview
// Draw an assembled car. Car space has -z forward (headlights sit at
// z = -1.77, taillights at +1.78) and y up (the wheel centres are at
// y = -0.64), so the camera orbits in that frame.

static void buildCarDraw(const Car& car, int colourIndex, const std::string& paint,
                         bool hideBody, CarDraw& out,
                         std::vector<std::string>* matLines,
                         const std::map<std::string, std::string>* piecePaint,
                         const float* sagFR,
                         const std::set<size_t>* skipPieces) {
    float bodyPaint[3] = {1, 1, 1};
    carPaint(car.cfg, colourIndex, bodyPaint);
    out.pieceName.clear(); out.pieceRes.clear();
    for (const CarPiece& pp2 : car.pieces) {
        out.pieceName.push_back(pp2.name);
        out.pieceRes.push_back(pp2.resId);
    }
    for (const CarPiece& p : car.pieces) {
        if (skipPieces && skipPieces->count((size_t)(&p - car.pieces.data()))) continue;
        if (hideBody && (p.category == 2 || p.isChassis)) continue;
        ScxFile sf;
        std::string me;
        if (!loadScx(p.meshPath, sf, &me)) continue;
        out.drawnPieces++;
        if ((matLines != nullptr)) {
            char hl[400];
            std::string joined;
            for (size_t q = 0; q < p.texPaths.size(); q++) {
                const char* n2 = std::strrchr(p.texPaths[q].c_str(), '/');
                joined += "  [" + std::to_string(q) + "] "
                        + (p.texPaths[q].empty() ? "(none)"
                                                 : (n2 ? n2 + 1 : p.texPaths[q]));
            }
            std::snprintf(hl, sizeof hl, "%-16s list:%s", p.name.c_str(),
                          joined.c_str());
            matLines->push_back(hl);
        }
        auto cachedTex = [&](const std::string& path) -> const TextureFile* {
            if (path.empty()) return nullptr;
            auto it = out.texCache.find(path);
            if (it == out.texCache.end()) {
                TextureFile t;
                std::string te;
                if (loadTexture(path, t, &te)) buildMipChain(t);
                it = out.texCache.emplace(path, std::move(t)).first;
            }
            return it->second.ok() ? &it->second : nullptr;
        };
        const float* m = p.mat;
        // Static sag. The cfg places every wheel at full droop; standing, the
        // body sinks by the corner load over the spring rate while the
        // unsprung parts (tyre, rim, brake) stay on the ground. Drawn at
        // droop the car stood on stilts with a hand's width of air in every
        // arch.
        float pieceDrop = 0.f;
        if (sagFR) {
            std::string ln = p.name;
            for (char& ch : ln) ch = (char)std::tolower((unsigned char)ch);
            const bool unsprung = p.dmgKind == 4 || p.dmgKind == 5 || p.dmgKind == 6
                || ln.find("tyre") != std::string::npos || ln.find("tire") != std::string::npos
                || ln.find("rim") != std::string::npos || ln.find("brake") != std::string::npos
                || ln.find("disc") != std::string::npos || ln.find("wheel") != std::string::npos;
            if (!unsprung) pieceDrop = 0.5f * (sagFR[0] + sagFR[1]);
        }
        for (const ScxMesh& mesh : sf.meshes) {
            if (mesh.physics) continue;
            // The material's diffuse slot indexes the part's texture list.
            std::string tpath;
            const ScxTexMap& baseSlot = mesh.material.baseMap();
            const uint32_t ti = baseSlot.index;
            if (baseSlot.present && ti < p.texPaths.size())
                tpath = p.texPaths[ti];
            else if (!p.texPaths.empty()) tpath = skinTexture(p);
            // A used car is painted PART BY PART: the dealer's generator gives
            // each panel its own Descriptor colour (a blue SunStrip with a red
            // bumper and quarterpanel), recorded per part by setTexture.
            const std::string* ppaint = &paint;
            float sprayTint[3] = {1, 1, 1};
            bool sprayed = false;
            if (piecePaint) {
                char key[24]; std::snprintf(key, sizeof key, "@%x", p.resId & 0xFFFF);
                auto pit = piecePaint->find(p.name + key);
                if (pit == piecePaint->end()) pit = piecePaint->find(p.name);
                if (pit != piecePaint->end()) ppaint = &pit->second;
            }
            if (!ppaint->empty() && tpath.find("default_") != std::string::npos) {
                const std::string& paint = *ppaint;
                // A full path is a factory-colour texture (cars.rpk 0x2B
                // Spring_yellow); a bare word is one of the default_<c>.
                if (!paint.empty() && paint[0] == '#') {
                    // A sprayed colour: white paint, tinted below.
                    const size_t sl = tpath.find_last_of('/');
                    tpath = tpath.substr(0, sl + 1) + "default_white.png";
                    const unsigned long rgb = std::strtoul(paint.c_str() + 1, nullptr, 16);
                    sprayTint[0] = ((rgb >> 16) & 0xFF) / 255.f;
                    sprayTint[1] = ((rgb >> 8) & 0xFF) / 255.f;
                    sprayTint[2] = (rgb & 0xFF) / 255.f;
                    sprayed = true;
                }
                else if (paint.find('/') != std::string::npos) tpath = paint;
                else {
                    const size_t sl = tpath.find_last_of('/');
                    tpath = tpath.substr(0, sl + 1) + "default_" + paint + ".png";
                }
            }
            const bool tpathEmpty = tpath.empty();
            // The flag pattern across a whole car names itself:
            //   0x04  dash, interior, seats, tyre     plain textured
            //   0x0c  head and tail lights
            //   0x0d  quarterpanels, bumpers          painted
            //   0x15  chassis, hood, doors, hatch     painted
            //   0x33  windows, rims                   glass and chrome
            // Bit 0 is on every painted surface, so it is not transparency -
            // blending on it turned the body panels see-through. Bits 1 and 5
            // appear together and only on glass and chrome, which is the
            // signature that matters. Where a material carries no texture at
            // all - and the windscreen's render object carries none - its own
            // diffuse colour and alpha are the surface.
            const bool shiny = (mesh.material.flags & 0x22) == 0x22;
            const bool untextured = tpathEmpty;
            const bool seeThrough = shiny && untextured
                                 ? true
                                 : (shiny && mesh.material.diffuse[3] < 0.999f);
            const bool painted = isPaintedMaterial(mesh.material.flags)
                              && (!car.cfg.colours.empty() || sprayed);
            char bk[32];
            std::snprintf(bk, sizeof bk, "|%d%d", seeThrough ? 1 : 0,
                          painted ? 1 : 0);
            float uvlo[2] = {1e9f, 1e9f}, uvhi[2] = {-1e9f, -1e9f};
            if ((matLines != nullptr)) {
                for (const ScxVertex& sv : mesh.verts)
                    for (int q = 0; q < 2; q++) {
                        uvlo[q] = std::min(uvlo[q], sv.uv[0][q]);
                        uvhi[q] = std::max(uvhi[q], sv.uv[0][q]);
                    }
                char ml[360];
                const char* tn = std::strrchr(tpath.c_str(), '/');
                std::snprintf(ml, sizeof ml,
                    "%-14s %-18s f%#06x m%s idx %u of %zu"
                    " diff %.2f %.2f %.2f a%.2f uv %.2f..%.2f/%.2f..%.2f -> %s%s",
                    p.name.c_str(), mesh.material.name.c_str(),
                    mesh.material.flags,
                    mesh.material.diffuseMap.present ? "yes" : "NO ",
                    mesh.material.diffuseMap.index,
                    p.texPaths.size(),
                    mesh.material.diffuse[0], mesh.material.diffuse[1],
                    mesh.material.diffuse[2], mesh.material.diffuse[3],
                    uvlo[0], uvhi[0], uvlo[1], uvhi[1],
                    tn ? tn + 1 : tpath.c_str(),
                    seeThrough ? "  [blend]" : "");
                matLines->push_back(ml);
            }
            // The second layer's own texture, and its own key: two
            // materials sharing a base but not a detail layer are not the
            // same batch.
            std::string t2path;
            if (mesh.material.hasOverlay()
                && mesh.material.diffuseMix2.index < p.texPaths.size())
                t2path = p.texPaths[mesh.material.diffuseMix2.index];

            auto slotPath = [&](const ScxTexMap& t) -> std::string {
                if (!t.present || t.index >= p.texPaths.size()) return "";
                return p.texPaths[t.index];
            };
            const std::string rpath = slotPath(mesh.material.reflectionMap);
            const std::string ipath = slotPath(mesh.material.emissiveMap);

            CarBatch& b = out.batches[tpath + bk + "|" + t2path + "|" + rpath
                               + "|" + ipath];
            if (!b.tex) b.tex = cachedTex(tpath);
            if (!b.tex2 && !t2path.empty()) b.tex2 = cachedTex(t2path);
            if (mesh.material.reflects()) {
                if (!b.texRefl && !rpath.empty()) b.texRefl = cachedTex(rpath);
                b.reflectAmount = mesh.material.reflectIntensity > 0.f
                                ? mesh.material.reflectIntensity : 1.0f;
                b.reflectMasked = mesh.material.reflectionMasked();
            }
            if (!b.texIllum && !ipath.empty()) b.texIllum = cachedTex(ipath);
            b.blend = seeThrough;
            b.alphaTest = !seeThrough && !untextured;
            b.untextured = untextured;
            b.shiny = shiny;
            for (int q = 0; q < 3; q++) b.paint[q] = painted ? (sprayed ? sprayTint[q] : bodyPaint[q]) : 1.f;
            // A sprayed colour multiplies the white paint texture; under-alpha
            // would leave an opaque texture showing white.
            b.paintUnderAlpha = painted && !sprayed;
            if (painted) b.alphaTest = false;
            if (seeThrough) b.alpha = mesh.material.diffuse[3];
            const uint32_t base = (uint32_t)b.v.size();
            for (const ScxVertex& sv : mesh.verts) {
                RVertex rv;
                for (int k = 0; k < 3; k++) {
                    float t = 0;
                    for (int j = 0; j < 3; j++) t += m[k * 3 + j] * sv.pos[j];
                    rv.pos[k] = t + p.pos[k] - (k == 1 ? pieceDrop : 0.f);
                    out.lo[k] = std::min(out.lo[k], rv.pos[k]);
                    out.hi[k] = std::max(out.hi[k], rv.pos[k]);
                }
                for (int k = 0; k < 3; k++) {
                    float t = 0;
                    for (int j = 0; j < 3; j++) t += m[k * 3 + j] * sv.nrm[j];
                    rv.nrm[k] = t;
                }
                rv.uv[0] = sv.uv[0][0]; rv.uv[1] = sv.uv[0][1];
                // Every second layer on a car names channel 0, so it reads
                // the same coordinates as the base.
                rv.uv2[0] = sv.uv[0][0]; rv.uv2[1] = sv.uv[0][1];
                // An untextured surface is its material's own colour.
                for (int k = 0; k < 4; k++)
                    rv.rgba[k] = tpathEmpty
                        ? (uint8_t)(std::min(1.f, std::max(0.f, mesh.material.diffuse[k])) * 255.f + 0.5f)
                        : 255;
                b.v.push_back(rv);
            }
            for (uint32_t ix : mesh.indices) b.i.push_back(base + ix);
            out.tris += mesh.triangles();
            if (!seeThrough) {
                const uint16_t pidx = (uint16_t)(&p - car.pieces.data());
                for (size_t t3 = 0; t3 + 2 < mesh.indices.size(); t3 += 3)
                    for (int c3 = 0; c3 < 3; c3++) {
                        const RVertex& rv = b.v[base + mesh.indices[t3 + c3]];
                        out.pickV.insert(out.pickV.end(), rv.pos, rv.pos + 3);
                        if (c3 == 2) out.pickPiece.push_back(pidx);
                    }
            }
        }
    }
}

static void drawCarDraw(Framebuffer& fb, const Mat4& mvp, const CarDraw& cd,
                        const Light& lit, const float tint[3],
                        const Image* envImage, RasterStats* st) {
    // Opaque first, see-through after, so the glass blends over the interior
    // rather than the interior being depth-rejected behind it.
    std::vector<Material> mats;
    std::vector<DrawItem> ditems;
    if (gCarDrawThreads > 1) mats.reserve(cd.batches.size());
    for (int pass = 0; pass < 2; pass++) {
    mats.clear(); ditems.clear();
    for (const auto& kv : cd.batches) {
        const CarBatch& b = kv.second;
        if (b.i.empty() || (pass == 1) != b.blend) continue;
        Material m;
        if (b.tex) {
            m.levels = b.tex->levels.data();
            m.levelCount = b.tex->levels.size();
            m.texture = &b.tex->levels[0].image;
        }
        // The panel detail layer printed over the paint. Which weight blends
        // the two is set by SLRR_L2, exactly as in stampCarAt, so the same
        // three candidates can be compared here against the real game.
        if (b.tex2) {
            m.levels2 = b.tex2->levels.data();
            m.levelCount2 = b.tex2->levels.size();
            static const int kMode = getenv("SLRR_L2")
                                   ? atoi(getenv("SLRR_L2")) : 3;
            m.layer2Mode = kMode == 1 ? Material::kByVertexColour
                         : kMode == 2 ? Material::kByLayer1Alpha
                                      : Material::kByLayer2Alpha;
        }
        m.useVertexColour = b.untextured;
        m.twoSided = true;
        m.alphaTest = b.alphaTest;
        m.blend = b.blend;
        m.constantAlpha = b.blend ? std::max(0.22f, b.alpha) : 1.f;
        for (int k = 0; k < 3; k++) m.tint[k] = tint[k];
        for (int k = 0; k < 3; k++) m.paint[k] = b.paint[k];
        m.paintMode = b.paintUnderAlpha ? Material::kPaintUnderAlpha
                                        : Material::kPaintMultiply;
        if (b.texIllum) {
            m.levelsIllum = b.texIllum->levels.data();
            m.levelCountIllum = b.texIllum->levels.size();
            m.illumScale = 1.0f;
        }
        // A material that names its own reflection map says what it
        // reflects and how hard. Only where it does not does the old
        // guess stand in: glass and chrome reflect the sky hard, paint a
        // little.
        if (b.reflectAmount > 0.f) {
            m.envMap = b.texRefl ? &b.texRefl->levels[0].image : envImage;
            m.reflectAmount = b.reflectAmount;
            m.reflectMaskedByAlpha = b.reflectMasked;
        } else if (envImage && b.shiny) {
            // No reflection flag at all, but the old glass-and-chrome
            // signature. Kept only for materials the flags do not cover.
            m.envMap = envImage;
            m.reflectAmount = 0.55f;
        }
        if (gCarDrawThreads > 1) {
            mats.push_back(m);
            DrawItem di;
            di.verts = b.v.data(); di.vertexCount = b.v.size();
            di.idx = b.i.data(); di.indexCount = b.i.size();
            di.light = &lit;
            ditems.push_back(di);
            continue;
        }
        drawTriangles(fb, mvp, b.v.data(), b.v.size(), b.i.data(), b.i.size(),
                      m, lit, st);
    }
    if (!ditems.empty()) {
        for (size_t k = 0; k < ditems.size(); k++) ditems[k].mat = &mats[k];
        drawBatches(fb, mvp, ditems.data(), ditems.size(), gCarDrawThreads, st);
    }
    }
}

// One map section - a GroundRef's terrain - as CarDraw batches, so the same
// drawCarDraw renders a garage room as renders a car. A trimmed form of
// --view's terrain path: diffuse texture per .scy material, AlphaOpacity
// blending, alpha-tested cutouts. No layer 2 or illumination yet.
static bool buildMapSectionDraw(const ResourceDB& db, const RpkPack& pk,
                                uint32_t sectionId, const std::string& root,
                                CarDraw& out) {
    MapFile mf;
    if (!readMap(pk, mf, &db, root)) return false;
    const MapSection* sec = nullptr;
    for (const MapSection& s2 : mf.sections) if (s2.id == sectionId) { sec = &s2; break; }
    if (!sec) return false;
    const MapMaterials& mm = sec->materials;
    std::vector<CarBatch*> byMat(mm.names.size() + 1, nullptr);
    std::vector<int> uvSet(mm.names.size() + 1, 0);
    for (size_t m = 0; m <= mm.names.size(); m++) {
        CarBatch& b = out.batches["map|" + std::to_string(sectionId) + "|" + std::to_string(m)];
        byMat[m] = &b;
        if (m == mm.names.size()) { b.untextured = true; continue; }
        const int di = m < mm.diffuse.size() ? mm.diffuse[m] : -1;
        if (di >= 0 && (size_t)di < mm.texturePaths.size())
            b.tex = cachedTexture(out.texCache, root, mm.texturePaths[(size_t)di]);
        b.untextured = !b.tex;
        b.alphaTest = b.tex && b.tex->levels[0].image.hasAlpha();
        if (m < mm.matFlags.size() && (mm.matFlags[m] & 1)) {
            b.blend = true; b.alphaTest = false;
            b.alpha = m < mm.matAlpha.size() ? mm.matAlpha[m] : 1.f;
        }
        if (m < mm.diffuseChannel.size())
            uvSet[m] = std::min(2, std::max(0, mm.diffuseChannel[m]));
    }
    auto addPoly = [&](const MapPoly& p) {
        for (const MapMesh& me : p.meshes) {
            const size_t slot = (me.material >= 0 && (size_t)me.material < mm.names.size())
                              ? (size_t)me.material : mm.names.size();
            CarBatch& b = *byMat[slot];
            const uint32_t base = (uint32_t)b.v.size();
            const unsigned char* src = pk.raw.data() + me.fileOffset;
            if (me.fileOffset + (size_t)me.vertexCount * 56
                + (size_t)me.triangleCount * 12 > pk.raw.size()) continue;
            for (uint32_t v = 0; v < me.vertexCount; v++) {
                RVertex rv;
                std::memcpy(rv.pos, src + (size_t)v * 56, 12);
                std::memcpy(rv.nrm, src + (size_t)v * 56 + 12, 12);
                std::memcpy(rv.uv, src + (size_t)v * 56 + 32 + uvSet[slot] * 8, 8);
                std::memcpy(rv.uv2, rv.uv, 8);
                for (int k = 0; k < 3; k++) {
                    out.lo[k] = std::min(out.lo[k], rv.pos[k]);
                    out.hi[k] = std::max(out.hi[k], rv.pos[k]);
                }
                b.v.push_back(rv);
            }
            const unsigned char* ix = src + (size_t)me.vertexCount * 56;
            for (uint32_t t = 0; t < me.triangleCount; t++) {
                uint32_t a[3];
                std::memcpy(a, ix + (size_t)t * 12, 12);
                if (a[0] >= me.vertexCount || a[1] >= me.vertexCount
                    || a[2] >= me.vertexCount) continue;
                b.i.push_back(base + a[0]); b.i.push_back(base + a[1]);
                b.i.push_back(base + a[2]);
                out.tris++;
            }
        }
    };
    for (const MapPoly& p : sec->polys) addPoly(p);
    forEachNode(sec->nodes, [&](const MapNode& n) { for (const MapPoly& p : n.polys) addPoly(p); });
    return out.tris > 0;
}

static int carViewDemo(VM& vm, const char* root, const char* which,
                       const char* outPath, int argc, char** argv, int argAt) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);
    const std::string rootStr = root ? root : ".";
    int W = 1024, H = 640;
    float yawDeg = 35.f, pitchDeg = 14.f, dist = 0.f, hour = 13.f;
    bool wire = false;
    // A car's paint is a SOLID-COLOUR TEXTURE, not a tint. cars.rpk carries
    // one entry per colour - 0x24 red, 0x25 white, 0x26 yellow, and so on
    // over black/blue/brown/cyan/gold/gray/green/orange/purple/white/yellow -
    // and every body panel ships pointing at `white`. Painting a car is a
    // texture swap, which is the same changeResource mechanism the UI's
    // button template uses.
    std::string paint;
    int colourIndex = 0;
    bool listMats = false, hideBody = false;
    std::vector<std::string> matLines;
    for (int i = argAt; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "size" && i + 2 < argc) { W = std::atoi(argv[i+1]); H = std::atoi(argv[i+2]); i += 2; }
        else if (a == "yaw" && i + 1 < argc) yawDeg = (float)std::atof(argv[++i]);
        else if (a == "pitch" && i + 1 < argc) pitchDeg = (float)std::atof(argv[++i]);
        else if (a == "dist" && i + 1 < argc) dist = (float)std::atof(argv[++i]);
        else if (a == "time" && i + 1 < argc) hour = (float)std::atof(argv[++i]);
        else if (a == "wire") wire = true;
        else if (a == "mats") listMats = true;
        // The garage-lift view: drop the body panels (category 2) and look at
        // the running gear. This is how the suspension linker gets checked.
        else if (a == "gear") hideBody = true;
        else if (a == "colour" && i + 1 < argc) paint = argv[++i];
        else if (a == "paint" && i + 1 < argc) colourIndex = std::atoi(argv[++i]);
        else if (a == "color" && i + 1 < argc) paint = argv[++i];
    }

    const std::vector<CarEntry> cars = findCars(db);
    const CarEntry* pick = nullptr;
    for (const CarEntry& c : cars)
        if (c.name.find(which) != std::string::npos) { pick = &c; break; }
    if (!pick) { std::printf("no car matching %s\n", which); return 1; }

    Car car;
    std::string e;
    if (!buildCar(db, *pick->pack, pick->id, root, car, &e, &vm)) {
        std::printf("%s: %s\n", pick->name.c_str(), e.c_str());
        return 1;
    }
    std::printf("%s: %zu pieces\n", car.name.c_str(), car.pieces.size());

    float bodyPaint[3] = {1, 1, 1};
    carPaint(car.cfg, colourIndex, bodyPaint);
    if (!car.cfg.colours.empty())
        std::printf("   palette %zu colours, wearing #%06X\n",
                    car.cfg.colours.size(),
                    car.cfg.colours[(size_t)(((colourIndex
                        % (int)car.cfg.colours.size())
                        + (int)car.cfg.colours.size())
                        % (int)car.cfg.colours.size())] & 0xFFFFFFu);

    CarDraw cd;
    buildCarDraw(car, colourIndex, paint, hideBody, cd, listMats ? &matLines : nullptr);
    float* lo = cd.lo; float* hi = cd.hi;
    const size_t tris = cd.tris, drawnPieces = cd.drawnPieces;
    auto& batches = cd.batches; auto& texCache = cd.texCache;
    std::printf("   %zu meshes drawn, %zu triangles, %zu batches, %zu textures\n",
                drawnPieces, tris, batches.size(), texCache.size());
    if (listMats) {
        std::printf("   materials:\n");
        for (const std::string& s : matLines) std::printf("      %s\n", s.c_str());
    }
    if (lo[0] > hi[0]) { std::printf("   nothing to draw\n"); return 1; }
    std::printf("   bounds (%.2f %.2f %.2f) to (%.2f %.2f %.2f)\n",
                lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);

    const float ctr[3] = {(lo[0]+hi[0])*0.5f, (lo[1]+hi[1])*0.5f, (lo[2]+hi[2])*0.5f};
    float span = 0;
    for (int k = 0; k < 3; k++) span = std::max(span, hi[k] - lo[k]);
    if (dist <= 0.f) dist = span * 1.9f;
    const float ya = yawDeg * 3.14159265f / 180.f, pa = pitchDeg * 3.14159265f / 180.f;
    const float eye[3] = {ctr[0] + dist * std::cos(pa) * std::sin(ya),
                          ctr[1] + dist * std::sin(pa),
                          ctr[2] + dist * std::cos(pa) * std::cos(ya)};
    const float up[3] = {0, 1, 0};
    const Mat4 mvp = perspective(42.f, (float)W / (float)H, 0.05f, dist * 6.f)
                   * lookAt(eye, ctr, up);

    Framebuffer fb;
    fb.resize(W, H);
    fb.clear(30, 32, 38);

    // Light the car the way the world would at this hour.
    SceneLook look;
    Light lit;
    lit.ambient = 0.45f; lit.strength = 0.75f;
    float tint[3] = {1, 1, 1};
    const Image* envImage = nullptr;
    static TextureFile envTex;
    if (sceneLookAt(vm, hour, look)) {
        lit.ambient = lum24(look.sunAmbient);
        lit.strength = lum24(look.sunDiffuse);
        tint[0] = ((look.sunDiffuse >> 16) & 0xFF) / 255.f;
        tint[1] = ((look.sunDiffuse >> 8) & 0xFF) / 255.f;
        tint[2] = (look.sunDiffuse & 0xFF) / 255.f;
        const float mx = std::max(tint[0], std::max(tint[1], tint[2]));
        if (mx > 1e-3f) for (int k = 0; k < 3; k++) tint[k] /= mx;
        fb.clear((uint8_t)((look.fogColour >> 16) & 0xFF),
                 (uint8_t)((look.fogColour >> 8) & 0xFF),
                 (uint8_t)(look.fogColour & 0xFF));
        // The sky's own environment map is what the paint reflects.
        for (const RpkPack& p : db.packs()) {
            if (p.path.find("skydome.rpk") == std::string::npos) continue;
            if (const RpkEntry* en = p.byId(look.envId)) {
                std::string ee;
                if (loadTexture(resolveCaseInsensitive(rootStr, en->sourceFile()),
                                envTex, &ee)) {
                    buildMipChain(envTex);
                    envImage = &envTex.levels[0].image;
                }
            }
            break;
        }
        std::printf("   %.1f h -> %s, sun #%06X%s\n", hour, look.domeName.c_str(),
                    look.sunDiffuse & 0xFFFFFF, envImage ? ", reflecting it" : "");
    }
    for (int k = 0; k < 3; k++) lit.eye[k] = eye[k];

    RasterStats st;
    drawCarDraw(fb, mvp, cd, lit, tint, envImage, &st);
    (void)wire;
    const Image img = fb.toImage();
    if (!writePng(outPath, img)) { std::printf("cannot write %s\n", outPath); return 1; }
    std::printf("   -> %s  (%dx%d, %zu drawn of %zu)\n", outPath, W, H,
                st.drawn, st.triangles);
    return 0;
}

// ------------------------------------------------------------------- --ui
// Runs the game's own UI toolkit. java.render.Osd is 73 methods of shipped
// script -- createButton, createSlider, createText, menus, dialogs, focus,
// drag and drop -- so SLRR's interface is not engine code at all. The host
// already executes that bytecode and already models the scene graph those
// calls build, which means it can run the real toolkit and then look at what
// it produced.
// --- the dialog round trip ------------------------------------------------
//
// Dialog.display() is five lines of shipped script:
//
//     public int display() {
//         if( !shown ) show();
//         wait();
//         hide();
//         return result;
//     }
//
// and osdCommand(cmd), which the toolkit calls when a button is pressed, is
//
//     result = cmd;
//     notify();
//
// So a dialog is a script that BLOCKS, and 71 call sites in the corpus use
// it that way. The host's Object.wait() parks a scheduler task and does
// nothing at all off one - and nothing off one is where every UI event was
// being dispatched, so display() returned the instant it was called and
// every question in the game answered itself.
//
// The fix is not in wait(). It is that a script which may block has to be
// given a stack of its own, which is what Sched::spawnCall is for.
static int dialogDemo(VM& vm, const char* root) {
    ResourceDB& db = resourceDB();
    db.loadAll(root);

    // Fonts, or every Text node comes out with a null handle.
    if (Class* fe = vm.find("java.render.Frontend")) {
        vm.runStaticInit(fe);
        std::vector<Value> none;
        if (Method* sf = vm.resolveByName(fe, "setFonts", 0))
            vm.invoke(sf, Value::nil(), none);
    }

    Class* wd = vm.find("java.render.osd.dialog.WarningDialog");
    if (!wd) { std::printf("no java.render.osd.dialog.WarningDialog\n"); return 1; }
    vm.runStaticInit(wd);

    // DF_DEFAULTBG only: no MODAL and no FREEZE, so nothing here depends on a
    // Controller or on the physics clock. The controller argument is nil and
    // the script tolerates that - show() and hide() both guard it with
    // `if( controller )`.
    Class* dlgC = vm.find("java.render.osd.dialog.Dialog");
    int DF_DEFAULTBG = 0x04;
    if (dlgC) {
        vm.runStaticInit(dlgC);
        auto it = dlgC->statics.find("DF_DEFAULTBG");
        if (it != dlgC->statics.end()) DF_DEFAULTBG = it->second.asI();
    }
    Obj* d = vm.alloc(wd);
    vm.runFieldInit(wd, d);
    std::vector<Value> ca{ Value::nil(), Value::ofInt(DF_DEFAULTBG),
                           Value::ofStr(vm.intern("REPAIR PART")),
                           Value::ofStr(vm.intern(
                               "This part is so damaged it cannot be repaired.")) };
    Method* ctor = vm.resolveByArgs(wd, "<init>", ca);
    if (!ctor) { std::printf("no WarningDialog(Controller,int,String,String)\n"); return 1; }
    try { vm.invoke(ctor, Value::ofObj(d), ca); }
    catch (const std::exception& e) {
        std::printf("constructing the dialog threw: %s\n", e.what());
        return 1;
    }
    std::printf("dialog          : %s, built by the shipped script\n",
                wd->name.c_str());

    auto fieldOf = [&](Obj* o, const char* nm) -> Value {
        if (!o) return Value::nil();
        for (Class* c = o->cls; c; c = c->super) {
            auto it = c->fieldSlot.find(nm);
            if (it != c->fieldSlot.end() && (size_t)it->second < o->fields.size())
                return o->fields[it->second];
        }
        return Value::nil();
    };

    Sched& S = schedOf(vm);
    const long long waits0 = S.waits;

    // --- the bad way, for the record --------------------------------------
    // display() straight off the scheduler thread. wait() has nowhere to
    // park, so it returns at once and the dialog answers itself.
    {
        Method* disp = vm.resolveByName(d->cls, "display", 0);
        if (!disp) { std::printf("no display()\n"); return 1; }
        std::vector<Value> none;
        const double t0 = 0;
        (void)t0;
        const Value r = vm.invoke(disp, Value::ofObj(d), none);
        std::printf("off a task      : display() returned %d immediately,"
                    " %lld wait(s) recorded\n", r.asI(), S.waits - waits0);
    }

    // The first dialog's boxes are still in the list - Osd.hide() destroys
    // nothing, it deactivates the Group - and they are deliberately NOT
    // cleared here. The cursor has to ignore them on its own, by the same
    // test the engine uses: Group.deactivate() clears EVENT_CURSOR.
    std::printf("after hide      : %zu boxes still exist, %zu of them still"
                " take the cursor\n", uiHitBoxList().size(),
                gameLiveHitBoxCount(vm));

    // --- the right way ----------------------------------------------------
    // Same call on a task of its own. wait() parks it, and the host gets
    // control back with the dialog still up.
    // TWO buttons this time, so the answer is not the default. "OK" alone
    // carries command 0, which is also `result`'s initial value, and a test
    // that cannot tell those apart proves nothing.
    Class* td = vm.find("java.render.osd.dialog.TextDialog");
    if (!td) { std::printf("no TextDialog\n"); return 1; }
    vm.runStaticInit(td);
    Obj* d2 = vm.alloc(td);
    vm.runFieldInit(td, d2);
    std::vector<Value> ca2{ Value::nil(), Value::ofInt(DF_DEFAULTBG),
                            Value::ofStr(vm.intern("REPAIR CAR")),
                            Value::ofStr(vm.intern("no;yes")),
                            Value::ofStr(vm.intern(
                                "This will cost 2,400. Go ahead?")) };
    Method* ctor2 = vm.resolveByArgs(td, "<init>", ca2);
    if (!ctor2) { std::printf("no TextDialog(Controller,int,String,String,String)\n"); return 1; }
    try { vm.invoke(ctor2, Value::ofObj(d2), ca2); }
    catch (const std::exception& e) {
        std::printf("second dialog threw: %s\n", e.what()); return 1;
    }
    std::printf("second dialog   : %s with buttons \"no;yes\"\n", td->name.c_str());
    const long long waits1 = S.waits;
    const int tid = S.spawnCall(d2, "display", {}, "Dialog.display");
    if (!tid) { std::printf("could not spawn display()\n"); return 1; }
    S.tick(1.0 / 60.0);
    const bool parked = S.alive(tid);
    std::printf("on a task       : after one tick the task is %s,"
                " %lld wait(s) recorded\n",
                parked ? "STILL RUNNING (parked in wait())" : "already finished",
                S.waits - waits1);
    for (int i = 0; i < 10 && S.alive(tid); i++) S.tick(1.0 / 60.0);
    const bool stillParked = S.alive(tid);
    std::printf("                  ten more ticks later: %s\n",
                stillParked ? "still parked - the dialog is waiting for an answer"
                            : "FINISHED - it did not wait");

    // --- answer it --------------------------------------------------------
    // Through the toolkit, not by poking the field: the click goes to the
    // box the script created, Group.handleEvent finds the gadget, and
    // Gadget.sendMessage calls osdCommand on the Osd's globalHandler - which
    // the Dialog constructor set to the dialog itself.
    std::printf("hit boxes       : %zu exist, %zu live (the shield and one"
                " per button, on the dialog that is up)\n",
                gameHitBoxCount(), gameLiveHitBoxCount(vm));
    for (Obj* b : uiHitBoxList()) {
        NodeState* ns2 = b ? b->get<NodeState>() : nullptr;
        if (!ns2 || !ns2->hitBox || ns2->destroyed) continue;
        const bool live = gameHitBoxAt(vm, ns2->volPos[0], ns2->volPos[1]) == b;
        std::printf("   box %3u at (%+.3f, %+.3f) half (%.3f, %.3f) z %.3f  %s\n",
                    ns2->id(), ns2->volPos[0], ns2->volPos[1],
                    ns2->volSize[0], ns2->volSize[1], ns2->volPos[2],
                    live ? "live" : "ignored - its dialog is down");
    }
    int clicked = 0, cmd = -1;
    auto prevHook = vm.callHook;
    if (getenv("SLRR_DLG_TRACE"))
        vm.callHook = [&](Method* mm, Value self2, std::vector<Value>& aa,
                          Value&) -> bool {
            if (mm && (mm->name == "osdCommand" || mm->name == "sendMessage"
                       || mm->name == "notify" || mm->name == "click")) {
                std::printf("      [call] %s.%s(", mm->owner
                            ? mm->owner->name.c_str() : "?", mm->name.c_str());
                for (size_t q = 0; q < aa.size(); q++)
                    std::printf("%s%d", q ? ", " : "", aa[q].asI());
                std::printf(")  self=%s\n",
                            self2.t == VT::Obj && self2.o && self2.o->cls
                            ? self2.o->cls->name.c_str() : "nil");
            }
            return false;
        };
    {
        // Press "yes", which is button index 1. Found by asking each box's
        // gadget what command it carries rather than by guessing at a
        // coordinate - and 1 is a value `result` cannot already hold.
        float bx = 0.f, by = 0.f;
        if (gameHitBoxWithCommand(vm, 1, &bx, &by)) {
            cmd = gameGadgetCommandAt(vm, bx, by);
            clicked = gameCursorClick(vm, bx, by);
            std::printf("click           : (%+.3f, %+.3f) carries command %d,"
                        " %d of 3 events reached a handler\n", bx, by, cmd, clicked);
        } else {
            std::printf("click           : no button found\n");
        }
    }
    vm.callHook = prevHook;
    for (int i = 0; i < 10 && S.alive(tid); i++) S.tick(1.0 / 60.0);
    const bool done = !S.alive(tid);
    const int result = fieldOf(d2, "result").asI();
    std::printf("after the click : the task is %s, Dialog.result = %d"
                " (1 = \"yes\", and it was 0 before)\n",
                done ? "finished - display() returned" : "STILL PARKED", result);

    const bool pass = parked && stillParked && done && clicked > 0 && result == 1;
    std::printf("\n%s\n", pass
        ? "PASS - display() blocks on a task, survives the frames in between,"
          " and returns only when the shipped toolkit delivers the answer"
        : "FAIL");
    return pass ? 0 : 1;
}

static int uiDemo(VM& vm, const char* root, bool wantSkin,
                  uint32_t skinId) {
    Class* osdC = vm.find("java.render.Osd");
    Class* vpC  = vm.find("java.render.Viewport");
    if (!osdC || !vpC) { std::printf("missing java.render.Osd / Viewport\n"); return 1; }

    auto construct = [&](Class* c, std::vector<Value> args) -> Value {
        vm.runStaticInit(c);
        Obj* o = vm.alloc(c);
        vm.runFieldInit(c, o);
        Method* m = vm.resolveByArgs(c, "<init>", args);
        if (!m) return Value::nil();
        std::vector<Value> a2 = args;
        vm.invoke(m, Value::ofObj(o), a2);
        return Value::ofObj(o);
    };

    // The toolkit draws with whatever java.render.Frontend put in its font
    // statics, and setFonts() picks them from the configured resolution:
    //     video_y >= 768 -> large/medium slii24, small slii17
    // Running it means the Text nodes come out carrying real font ids instead
    // of a null handle.
    if (Class* fe = vm.find("java.render.Frontend")) {
        vm.runStaticInit(fe);
        std::vector<Value> none;
        if (Method* sf = vm.resolveByName(fe, "setFonts", 0)) {
            vm.invoke(sf, Value::nil(), none);
            for (const char* nm : {"largeFont", "mediumFont", "smallFont", "pointers"}) {
                auto it = fe->statics.find(nm);
                if (it == fe->statics.end() || it->second.t != VT::Obj) continue;
                NodeState* ns = nodeOf(it->second);
                if (ns) std::printf("   Frontend.%-11s rid %04x:%04x\n",
                                    nm, ns->ridPack, ns->ridId);
            }
        }
    }

    // Catalog.java's own call site is the reference for the argument order:
    // new Viewport(flags, left, top, width, height) in normalised fractions.
    std::printf("constructing a Viewport...\n");
    std::fflush(stdout);
    const Value vp = construct(vpC, {Value::ofInt(12), Value::ofFlt(0.0f), Value::ofFlt(0.0f),
                                     Value::ofFlt(1.0f), Value::ofFlt(1.0f)});
    if (vp.t != VT::Obj) { std::printf("could not construct a Viewport\n"); return 1; }
    {
        std::vector<Value> none;
        Value w = vm.callNative("java.render.Viewport.getWidth()F", vp, none);
        Value h = vm.callNative("java.render.Viewport.getHeight()F", vp, none);
        std::printf("   viewport right after construction: %g x %g\n",
                    w.asF(), h.asF());
    }
    std::printf("Viewport ok; constructing an Osd...\n");
    std::fflush(stdout);
    const Value osd = construct(osdC, {vp});
    if (osd.t != VT::Obj) { std::printf("could not construct an Osd\n"); return 1; }
    std::printf("constructed java.render.Osd on a full-screen viewport\n");

    // Where the UI's coordinate maths comes from, so a NaN downstream can be
    // traced to the input that produced it rather than guessed at.
    {
        static const char* f[] = {"vpWidth", "vpHeight", "vpAspect", "vpTop",
                                  "vpLeft", "screenAspect"};
        std::printf("   viewport fields:");
        for (const char* nm : f) {
            auto it = osdC->fieldSlot.find(nm);
            float val = (it != osdC->fieldSlot.end()
                         && (size_t)it->second < osd.o->fields.size())
                        ? osd.o->fields[it->second].asF() : 0.f;
            std::printf("  %s=%g", nm, val);
        }
        std::printf("\n");
        {
            auto it = osdC->fieldSlot.find("vp");
            Value held = (it != osdC->fieldSlot.end()
                          && (size_t)it->second < osd.o->fields.size())
                         ? osd.o->fields[it->second] : Value::nil();
            std::printf("   Osd.vp = %s (same object as ours: %s)\n",
                        held.t == VT::Obj ? (held.o && held.o->cls
                                             ? held.o->cls->name.c_str()
                                             : "object")
                                          : "nil",
                        held.t == VT::Obj && held.o == vp.o ? "yes" : "no");
            if (held.t == VT::Obj) {
                std::vector<Value> none;
                Value w = vm.callNative("java.render.Viewport.getWidth()F", held, none);
                std::printf("   that viewport's width now: %g\n", w.asF());
            }
        }
        if (Class* cfg = vm.find("java.util.Config")) {
            vm.runStaticInit(cfg);
            std::printf("   Config statics: %zu", cfg->statics.size());
            for (const char* nm : {"video_x", "video_y"}) {
                auto it = cfg->statics.find(nm);
                std::printf("  %s=%s", nm,
                            it == cfg->statics.end() ? "(absent)"
                            : (it->second.t == VT::Nil ? "nil" : "set"));
            }
            std::printf("\n");
        }
    }

    // Drive a few of its builders, the way a dialog would.
    size_t okCalls = 0, failed = 0;
    auto call = [&](const char* name, std::vector<Value> args) {
        Method* m = vm.resolveByArgs(osdC, name, args);
        if (!m) { std::printf("   %-18s no overload for %zu args\n", name, args.size()); failed++; return Value::nil(); }
        Value r;
        std::vector<Value> a2 = args;
        try { r = vm.invoke(m, osd, a2); }
        catch (const std::exception& e) {
            std::printf("   %-18s threw: %s\n", name, e.what());
            failed++;
            return Value::nil();
        }
        okCalls++;
        std::printf("   %-18s %s -> %s\n", name, m->desc.c_str(),
                    r.t == VT::Obj ? (r.o && r.o->cls ? r.o->cls->name.c_str() : "object")
                                   : (r.t == VT::Nil ? "nil" : "value"));
        return r;
    };

    // Build the game's real options menu, the way OptionsDialog.java does:
    //
    //     Style butt1 = new Style( 0.45, 0.12, Frontend.mediumFont,
    //                              Text.ALIGN_CENTER, Osd.RRT_TEST );
    //     osd.createBG( RID_GENERALBG );
    //     osd.createHeader( "options" );
    //     m = osd.createMenu( butt1, 0.0, -0.6, 0 );
    //     m.addItem( "video options", CMD_VIDEO_OPTIONS );
    //     ...
    //
    // Nothing here is a reimplementation: every one of those calls lands in
    // the shipped bytecode, and what comes out the other end is whatever the
    // toolkit itself decided to build.
    auto statik = [&](const char* cls, const char* name) -> Value {
        Class* k = vm.find(cls);
        if (!k) return Value::nil();
        vm.runStaticInit(k);
        for (Class* s = k; s; s = s->super) {
            auto it = s->statics.find(name);
            if (it != s->statics.end()) return it->second;
        }
        return Value::nil();
    };
    auto construct2 = [&](const char* cls, std::vector<Value> args) -> Value {
        Class* k = vm.find(cls);
        if (!k) return Value::nil();
        vm.runStaticInit(k);
        Obj* o = vm.alloc(k);
        vm.runFieldInit(k, o);
        Method* m = vm.resolveByArgs(k, "<init>", args);
        if (!m) { std::printf("   no %s constructor for %zu args\n", cls, args.size()); return Value::nil(); }
        std::vector<Value> a2 = args;
        vm.invoke(m, Value::ofObj(o), a2);
        return Value::ofObj(o);
    };

    call("beginGroup", {});
    const Value alignCentre = statik("java.render.Text", "ALIGN_CENTER");
    const Value alignLeft   = statik("java.render.Text", "ALIGN_LEFT");
    // What skin a button's background gets. The shipped Osd.java is
    //
    //     RRT_NONE = new ResourceRef(frontend:0x00000018r);  // transparent
    //     RRT_TEST = RRT_NONE;
    //     //RRT_TEST = new ResourceRef(frontend:0x00D8r);
    //
    // and RectangleTemplate refuses to build anything at all when it is
    // handed RRT_NONE:
    //
    //     if( texture && texture != Osd.RRT_NONE ) { ...duplicate, swap... }
    //
    // so every stock button in SLRR's frontend is a LABEL ON NOTHING, by
    // decision and not by accident. The line that would give it a skin -
    // frontend 0x00D8, `button1`, frontend\textures\Button1.ptx, which does
    // ship - is commented out in the shipped source. `--ui skin` passes that
    // id instead, which is what SLRR 3.0 wants and what the menu looks like
    // with the comment removed.
    //
    // Uncommenting it is not the end of it either: `Button1.ptx` is a 4x4
    // fully transparent image, so the frontend ships NO button art at all.
    // The menu is labels on the page because nothing was ever drawn behind
    // them. SLRR 3.0 has to supply the art; `--ui skin [hex id]` takes any
    // frontend.rpk texture entry so a candidate can be seen in place, and
    // real art does ship elsewhere in the pack:
    //
    //     0x0028  bg_infoline     buttons\Info_holder.png   dark panel
    //     0x0024  bg_icons        buttons\Icon_holder.png   wide holder
    //     0x012b  icon_highlite   buttons\hl.png            orange highlight
    //     0x00cb  textboxbg       TextboxBg.dds             dark box
    Value rrtTest = statik("java.render.Osd", "RRT_TEST");
    if (wantSkin) {
        Value skin;
        skin.t = VT::Rid;
        skin.ridId = skinId;
        skin.i = (int32_t)skinId;
        skin.s = vm.intern("frontend.rpk");
        rrtTest = construct(vm.find("java.util.resource.ResourceRef"), {skin});
        std::printf("   button skin: frontend 0x%04X\n", skinId);
    }
    const Value medium      = statik("java.render.Frontend", "mediumFont");
    const Value generalBg   = statik("java.render.Osd", "RID_GENERALBG");

    call("createBG", {generalBg});
    call("createHeader", {Value::ofStr(vm.intern("options"))});

    const Value butt1 = construct2("java.render.osd.Style",
        {Value::ofFlt(0.45f), Value::ofFlt(0.12f), medium, alignCentre, rrtTest});
    const Value butt0 = construct2("java.render.osd.Style",
        {Value::ofFlt(0.45f), Value::ofFlt(0.12f), medium, alignLeft, rrtTest});

    auto menuItems = [&](Value style, float x, float y,
                         std::initializer_list<const char*> items) {
        Method* cm = vm.resolveByName(osdC, "createMenu", 4);
        if (!cm) { std::printf("   no createMenu\n"); return; }
        std::vector<Value> ma{style, Value::ofFlt(x), Value::ofFlt(y), Value::ofInt(0)};
        Value menu = vm.invoke(cm, osd, ma);
        if (menu.t != VT::Obj || !menu.o) { std::printf("   createMenu gave nothing\n"); return; }
        int cmd = 0x10000;
        for (const char* t : items) {
            std::vector<Value> ia{Value::ofStr(vm.intern(t)), Value::ofInt(cmd++)};
            Method* ai = vm.resolveByArgs(menu.o->cls, "addItem", ia);
            if (!ai) { std::printf("   no addItem(String,int)\n"); return; }
            Value b = vm.invoke(ai, menu, ia);
            std::printf("   addItem %-26s -> %s\n", t,
                        b.t == VT::Obj && b.o && b.o->cls ? b.o->cls->name.c_str() : "nil");
            okCalls++;
        }
    };

    menuItems(butt1, 0.0f, -0.6f, {"video options", "sound options",
                                   "control options", "game options",
                                   "advanced game options"});
    menuItems(butt0, -0.98f, 0.85f, {"DEBUG COMPILE ALL JAVAs"});
    call("endGroup", {});

    // What did that build? Walk the world tree the natives maintain.
    std::printf("\nscene graph after the toolkit ran:\n");
    std::vector<SceneNode> snap;
    sceneSnapshot(vm, snap);
    size_t withRid = 0;
    for (const SceneNode& n : snap) {
        if (n.assigned) withRid++;
        std::printf("   %*s%-30s rid %04x:%04x  pos (%.3f, %.3f, %.3f)  scale %.2f  %s\n",
                    n.depth * 2, "", n.cls.c_str(), n.ridPack, n.ridId,
                    n.pos[0], n.pos[1], n.pos[2], n.scale[0], n.name.c_str());
    }
    std::printf("nodes %zu, carrying a resource id %zu\n", snap.size(), withRid);
    std::printf("calls that ran %zu, calls that did not %zu\n", okCalls, failed);

    // ---- input ---------------------------------------------------------
    // Every gadget carries a hit box the cursor can land on. Clicking the
    // centre of each one in turn is the whole input path exercised end to
    // end: hit test, EVENT_CURSOR to the Group, Group.handleEvent, findGadget
    // by physics id, Gadget.click, sendMessage, and the handler's
    // osdCommand.
    std::printf("\nhit boxes: %zu\n", gameHitBoxCount());
    // The real entry point: a tap in window fractions, exactly as a mouse
    // release or a touch lift delivers it. SLRR_UI_TAP="0.5 0.3" aims one.
    if (const char* t = getenv("SLRR_UI_TAP")) {
        float tx = 0.5f, ty = 0.5f;
        if (std::sscanf(t, "%f %f", &tx, &ty) == 2) {
            float sxN = 1.469f, syN = 1.469f;
            uiNodeScale(vm, osd.t == VT::Obj ? osd.o : nullptr, sxN, syN);
            const int n = gameCursorTap(vm, tx, ty, sxN, syN);
            std::printf("   tap at %.3f, %.3f of the window -> %s\n",
                        tx, ty, n ? "a gadget took it" : "nothing there");
        }
    }
    size_t clicked = 0, landed = 0;
    for (Obj* b : uiHitBoxList()) {
        NodeState* bs = b ? b->get<NodeState>() : nullptr;
        if (!bs || !bs->hitBox) continue;
        clicked++;
        // What the script sees when it asks the same box for its id. A
        // Group matches a gadget by `g.phy.id() == physicsId`, so these two
        // have to agree or no click can ever find its button.
        uint32_t scriptId = 0;
        if (b->cls)
            if (Method* idm = vm.resolve(b->cls, "id", "()I"))
            { std::vector<Value> none;
                  scriptId = (uint32_t)vm.invoke(idm, Value::ofObj(b), none).asI(); }
        // Ask the Group directly whether it can find this box, which
        // separates "the event did not arrive" from "findGadget missed".
        const char* found = "?";
        if (bs->parent && bs->parent->cls)
            if (Method* fg = vm.resolve(bs->parent->cls, "findGadget",
                                        "(I)Ljava.render.osd.Gadget;")) {
                std::vector<Value> fa{Value::ofInt((int32_t)bs->id())};
                const Value g = vm.invoke(fg, Value::ofObj(bs->parent), fa);
                found = (g.t == VT::Obj && g.o) ? "found" : "MISSED";
            }
        const int fired = gameCursorClick(vm, bs->volPos[0], bs->volPos[1]);
        if (fired) landed++;
        std::printf("   click (%+.3f, %+.3f)  %-26s  id %u (script sees %u)"
                    "  -> %s\n",
                    bs->volPos[0], bs->volPos[1], bs->name.c_str(),
                    bs->id(), scriptId,
                    !fired ? "nothing under the cursor"
                           : (std::string("handler ran, findGadget ") + found).c_str());
    }
    std::printf("clicked %zu of %zu boxes, %zu reached a handler\n",
                landed, clicked, landed);

    // Draw it. Every node carries the resource id it was built from, so the
    // renderer asks the pack what that id IS rather than being told: a
    // kind-14 record names a mesh and a texture, a 256-cell mesh is a glyph
    // atlas and therefore a font, and anything else is a plain quad.
    const std::string fe = std::string(root) + "/frontend.rpk";
    std::map<std::pair<uint32_t,uint32_t>, UiResource> cache;
    auto resourceFor = [&](uint32_t pack, uint32_t id, uint32_t texOverride)
                       -> const UiResource* {
        const auto key = std::make_pair(id, texOverride);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second.meshId ? &it->second : nullptr;
        UiResource r;
        std::string e;
        if (!loadUiResource(root, fe, id, texOverride, r, &e)) {
            std::printf("   rid %04x:%04x -> %s\n", pack, id, e.c_str());
            cache[key] = UiResource{};
            return nullptr;
        }
        if (!r.texMissing.empty())
            std::printf("   %s: %s is not in this install, drawn with %s\n",
                        r.name.c_str(), r.texMissing.c_str(),
                        r.texSubstitute.empty()
                            ? "its own texture instead"
                            : ("the sibling entry `" + r.texSubstitute
                               + "`").c_str());
        cache[key] = std::move(r);
        return &cache[key];
    };

    Framebuffer fb;
    fb.resize(1024, 768);
    fb.clear(16, 18, 24);
    const float px = 2.0f / (float)fb.h;
    // Node space is not NDC. The toolkit's own conversion scales a UI
    // coordinate by SCALE_3D and the viewport, so a full screen runs to
    // +-SCALE_3D*vpHeight vertically and +-SCALE_3D*vpAspect*vpWidth
    // across. Drawing node coordinates straight into clip space put the
    // header a third of a screen off the left edge.
    float uiSx = 1.f, uiSy = 1.f;
    {
        auto fld = [&](const char* n, float dflt) -> float {
            if (osd.t != VT::Obj || !osd.o || !osd.o->cls) return dflt;
            auto it = osd.o->cls->fieldSlot.find(n);
            if (it == osd.o->cls->fieldSlot.end()) return dflt;
            const Value& fv = osd.o->fields[it->second];
            return (fv.t == VT::Flt || fv.t == VT::Int) ? fv.asF() : dflt;
        };
        const Value scv = statik("java.render.Osd", "SCALE_3D");
        const float sc = (scv.t == VT::Flt || scv.t == VT::Int) ? scv.asF() : 1.469f;
        const float h = fld("vpHeight", 1.f);
        const float w = fld("vpWidth", 1.f);
        const float as = fld("vpAspect", 1.3333333f);
        uiSy = 1.f / (sc * (h > 1e-4f ? h : 1.f));
        uiSx = 1.f / (sc * as * (w > 1e-4f ? w : 1.f));
    }

    size_t drawnText = 0, drawnQuad = 0;
    // Backgrounds first: the toolkit builds a button's rectangle before its
    // label, and both sit at the same depth.
    for (int pass = 0; pass < 2; pass++) {
        for (const SceneNode& n : snap) {
            if (!n.assigned) continue;
            // A rectangle's size and skin come from what the template swapped
            // into it, not from the stock object its id names.
            uint32_t texOverride = 0;
            float sx = 1.f, sy = 1.f;
            uint32_t substPack = 0, substFrom = 0;
            for (const SceneSubst& s : n.subst) {
                if (s.toId && s.scale[0] != 1.f) { sx = s.scale[0]; sy = s.scale[1]; }
                else if (s.toId) texOverride = s.toId;
                if (s.fromId && !substFrom) { substFrom = s.fromId; substPack = s.fromPack; }
            }
            // A button's background has NO resource id of its own, and that is
            // not a failure to record one. `RectangleTemplate` duplicates the
            // stock `etalon` object and swaps its mesh and texture, so the
            // instance is a runtime object with no pack entry behind it - only
            // the substitutions say what it is. Skipping those nodes is why
            // the options menu drew its five labels floating on nothing.
            //
            // What they replaced still names the stock object, so that is the
            // id to load and the swaps go on top of it exactly as for a node
            // that does carry one.
            uint32_t basePack = n.ridPack, baseId = n.ridId;
            if (getenv("SLRR_UI_TRACE") && pass == 0)
                std::printf("[ui] %-28s rid %04x:%04x subst %zu"
                            " (tex %04x, scale %.3f %.3f, from %04x:%04x)\n",
                            n.cls.c_str(), n.ridPack, n.ridId, n.subst.size(),
                            texOverride, sx, sy, substPack, substFrom);
            if (basePack == 0 && baseId == 0) {
                if (!substFrom) continue;
                basePack = substPack;
                baseId = substFrom;
            }
            const UiResource* r = resourceFor(basePack, baseId, texOverride);
            if (!r) continue;
            uint8_t col[4] = {(uint8_t)((n.colour >> 16) & 0xFF),
                              (uint8_t)((n.colour >> 8) & 0xFF),
                              (uint8_t)(n.colour & 0xFF),
                              (uint8_t)((n.colour >> 24) & 0xFF)};
            if (col[3] == 0) { col[0] = col[1] = col[2] = col[3] = 255; }
            if (r->isAtlas) {
                if (pass == 0) continue;
                if (n.name.empty()) continue;
                const float scale = 24.0f * px /
                                    (r->lineHeight > 0 ? r->lineHeight : 1.f);
                uiDrawResText(fb, *r, n.name, n.pos[0] * uiSx,
                              n.pos[1] * uiSy, scale, n.align, col);
                drawnText++;
            } else {
                if (pass == 1) continue;
                uiDrawQuad(fb, *r, n.pos[0] * uiSx, n.pos[1] * uiSy,
                           sx * uiSx, sy * uiSy, col);
                drawnQuad++;
            }
        }
    }
    const Image img = fb.toImage();
    // Next to whoever ran it, not a path baked in at build time - this runs
    // on Windows as much as here now.
    const char* out = getenv("SLRR_UI_OUT") ? getenv("SLRR_UI_OUT")
                                            : "view_ui.png";
    if (writePng(out, img))
        std::printf("\ndrew %zu labels and %zu panels -> %s\n",
                    drawnText, drawnQuad, out);
    else std::printf("could not write %s\n", out);
    return 0;
}

// ----------------------------------------------------------------- --rpk
// The resource database: every pack in the install, the id graph between
// them, and whether the files those records point at are actually there.
static int rpkDemo(VM&, const char* root) {
    ResourceDB& db = resourceDB();
    const size_t ok = db.loadAll(root);
    std::printf("packs loaded : %zu\n", ok);
    std::printf("parse errors : %zu\n", db.errors().size());
    for (size_t i = 0; i < db.errors().size() && i < 5; i++)
        std::printf("   %s\n", db.errors()[i].c_str());
    std::printf("entries      : %zu\n\n", db.entryCount());

    // Resolve every cross-reference in every record body. A reference is a
    // "key 0x........" line, which is how records name other resources.
    size_t refs = 0, resolved = 0, srcs = 0, srcsPresent = 0;
    std::map<std::string,int> missingKinds;
    for (const RpkPack& pk : db.packs()) {
        for (const RpkEntry& e : pk.entries) {
            // sourcefile -> does the asset exist on disk?
            const std::string sf = e.sourceFile();
            if (!sf.empty()) {
                srcs++;
                const std::string path = resolveCaseInsensitive(root, sf);
                if (!path.empty()) { srcsPresent++; }
                else {
                    const size_t d = sf.find_last_of('.');
                    missingKinds[d == std::string::npos ? "(none)" : sf.substr(d)]++;
                }
            }
            // Only keys that actually name other resources. Counting every
            // 0x token also swept up flag words like "rendertype 0x00000002",
            // which are not ids and dragged the resolve rate down.
            for (const char* key : {"mesh", "texture", "sound", "animation",
                                    "material", "shape", "parent", "child",
                                    "instance", "light", "force_fx"}) {
                const std::string v = e.value(key);
                if (v.size() < 3 || v[0] != '0' || (v[1] != 'x' && v[1] != 'X')) continue;
                refs++;
                if (db.resolve(pk, (uint32_t)std::strtoul(v.c_str(), nullptr, 0))) resolved++;
            }
        }
    }
    std::printf("cross-references : %zu, resolved %zu (%.1f%%)\n",
                refs, resolved, refs ? 100.0 * resolved / refs : 0.0);
    std::printf("sourcefile rows  : %zu, present on disk %zu (%.1f%%)\n",
                srcs, srcsPresent, srcs ? 100.0 * srcsPresent / srcs : 0.0);
    if (!missingKinds.empty()) {
        std::printf("missing assets by extension:\n");
        for (auto& kv : missingKinds)
            std::printf("   %-8s %d\n", kv.first.c_str(), kv.second);
    }

    // Show one fully resolved chain, which is what a loader will walk.
    const RpkPack* fe = db.pack("frontend.rpk");
    if (fe) {
        for (const RpkEntry& e : fe->entries) {
            if (e.name != "box" || e.tag != 14) continue;
            std::printf("\na resolved chain, as a loader would walk it:\n");
            std::printf("   render object '%s' (tag %d)\n", e.name.c_str(), e.tag);
            for (const char* key : {"mesh", "texture"}) {
                const std::string v = e.value(key);
                if (v.empty()) continue;
                const uint32_t rid = (uint32_t)std::strtoul(v.c_str(), nullptr, 0);
                const RpkPack* in = nullptr;
                const RpkEntry* t = db.resolve(*fe, rid, &in);
                std::printf("     %-8s 0x%08X -> %-14s in %-16s  %s\n", key, rid,
                            t ? t->name.c_str() : "(unresolved)",
                            in ? in->path.substr(in->path.find_last_of('/') + 1).c_str() : "?",
                            t ? t->sourceFile().c_str() : "");
            }
            break;
        }
    }
    return db.errors().empty() ? 0 : 1;
}

// On Android there is no main(): the system calls android_main(), and
// androidmain.cpp builds a command line and calls this. Everything from here
// down is identical on all three platforms.
// The registry, from the running VM rather than from grepping the source:
// what is registered, what of it is still a nil stub, and which natives the
// loaded corpus declares that nothing registered at all. This is the number
// that matters when comparing against another host.
static int nativesReport(VM& vm, const char* root) {
    resourceDB().loadAll(root);
    size_t total = vm.nativeMap().size();
    std::vector<std::string> stubList(vm.stubSet().begin(), vm.stubSet().end());
    std::sort(stubList.begin(), stubList.end());

    // Every `native` method of every class the corpus loaded.
    std::vector<std::string> unregistered;
    size_t declared = 0;
    // SLRR_NATIVES_LIST=<file>: every declared native and where it is registered.
    FILE* listOut = getenv("SLRR_NATIVES_LIST") ? std::fopen(getenv("SLRR_NATIVES_LIST"), "w") : nullptr;
    for (auto& kv : vm.classMap()) {
        Class* c = kv.second.get();
        if (!c) continue;
        for (Method& m : c->methods) {
            if (!m.isNative) continue;
            declared++;
            const std::string full = c->name + "." + m.name + m.desc;
            const std::string bare = m.name + m.desc;
            if (!vm.nativeMap().count(full) && !vm.nativeMap().count(bare))
                unregistered.push_back(full);
            if (listOut) {
                const std::string& k = vm.nativeMap().count(full) ? full : bare;
                auto oi = vm.nativeOrigin.find(k);
                std::fprintf(listOut, "%s\t%s\n", full.c_str(),
                             oi != vm.nativeOrigin.end() ? oi->second.c_str() : "-");
            }
        }
    }
    if (listOut) std::fclose(listOut);
    std::sort(unregistered.begin(), unregistered.end());
    unregistered.erase(std::unique(unregistered.begin(), unregistered.end()),
                       unregistered.end());

    std::printf("registered      : %zu signatures, %zu of them still nil"
                " stubs\n", total, stubList.size());
    std::printf("corpus declares : %zu native methods across the loaded"
                " classes\n", declared);
    std::printf("unregistered    : %zu declared natives match nothing\n",
                unregistered.size());
    if (!stubList.empty()) {
        std::printf("\n-- still nil stubs --\n");
        for (auto& k : stubList) std::printf("   %s\n", k.c_str());
    }
    if (!unregistered.empty()) {
        std::printf("\n-- declared but unregistered --\n");
        for (auto& k : unregistered) std::printf("   %s\n", k.c_str());
    }
    return 0;
}


#if defined(__ANDROID__)
namespace slrr { int slrrMain(int argc, char** argv); }
int slrr::slrrMain(int argc, char** argv) {
#else
int main(int argc, char** argv) {
#endif
    // No modal error boxes: a run that dies (out of memory, an abort) says so in its log and exits,
    // instead of waiting on "Application Error ... 0x40000015" for someone to click OK (the
    // check windows on the PC sat on that box and looked hung).
    std::set_terminate([] {
        const char* what = "unknown";
        try { if (auto e = std::current_exception()) std::rethrow_exception(e); }
        catch (const std::bad_alloc&) { what = "out of memory (std::bad_alloc)"; }
        catch (const std::exception& e) { what = e.what(); }
        catch (...) {}
        std::fprintf(stderr, "\n[engine] terminated: %s\n", what);
        std::fflush(stderr); std::fflush(stdout);
        std::_Exit(3);
    });
#ifdef _WIN32
    SetErrorMode(0x0001 | 0x0002 | 0x8000);   // SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX
    std::signal(SIGABRT, [](int) { std::fprintf(stderr, "\n[engine] terminated: abort\n"); std::fflush(stderr); std::_Exit(3); });   // no abort box
#endif
#ifdef _WIN32
    slrrWinSelfStart(argc, argv);   // double-clicked: play, with a log of its own (src/winlaunch.cpp)
#endif
    int stackTop = 0;
    gcThreadBegin(&stackTop);            // the collector scans this thread's stack from here
    if (argc < 2) {
        std::printf("usage: slrr_vm <corpus-dir> [--validate|--loop|...] [class method]\n");
        return 2;
    }
    // The original engine, translated, running the whole game; this program
    // is only its platform (enginehost.cpp). Needs nothing from the host VM.
    //   slrr_vm <install> --engine [size W H] [fullscreen] [fps N] [frames N]
    //                              [record DIR every K] [headless]
    //                              [key FRAME DIK] [hold FRAME DIK FRAMES] [click FRAME X01 Y01] [wav PATH]
    if (argc > 2 && !std::strcmp(argv[2], "--engine")) {
        EngineOptions eo;
        // "@FILE" stands for the options in FILE (a test script: tools/*_script.args)
        std::vector<std::string> opt;
        for (int k = 3; k < argc; k++) {
            if (argv[k][0] == '@') { std::ifstream in(argv[k] + 1); std::string t; while (in >> t) opt.push_back(t); }
            else opt.push_back(argv[k]);
        }
        std::vector<char*> ov(3, argv[0]);   // ov[3..] are the options
        for (auto& o : opt) ov.push_back(o.data());
        argc = (int)ov.size();
        char** const av = ov.data();
        for (int k = 3; k < argc; k++) {
            if (!std::strcmp(av[k], "size") && k + 2 < argc) { eo.width = atoi(av[k + 1]); eo.height = atoi(av[k + 2]); k += 2; }
            else if (!std::strcmp(av[k], "fullscreen")) eo.fullscreen = true;
            else if (!std::strcmp(av[k], "windowed")) eo.windowed = true;
            else if (!std::strcmp(av[k], "nodraw")) eo.nodraw = true;
            else if (!std::strcmp(av[k], "stretch")) eo.stretch = true;
            else if (!std::strcmp(av[k], "headless")) eo.headless = true;
            else if (!std::strcmp(av[k], "wav") && k + 1 < argc) eo.wavPath = argv[++k];
            else if (!std::strcmp(av[k], "fps") && k + 1 < argc) eo.fps = atoi(argv[++k]);
            else if (!std::strcmp(av[k], "frames") && k + 1 < argc) eo.frames = atoi(argv[++k]);
            else if (!std::strcmp(av[k], "record") && k + 1 < argc) { eo.recordDir = argv[++k]; if (eo.recordEvery <= 0) eo.recordEvery = 60; }
            else if (!std::strcmp(av[k], "every") && k + 1 < argc) eo.recordEvery = atoi(argv[++k]);
            else if (!std::strcmp(av[k], "key") && k + 2 < argc) { eo.keys.push_back({atoi(av[k + 1]), (int)std::strtol(av[k + 2], nullptr, 0)}); k += 2; }
            else if (!std::strcmp(av[k], "hold") && k + 3 < argc) { eo.keys.push_back({atoi(av[k + 1]), (int)std::strtol(av[k + 2], nullptr, 0), atoi(av[k + 3])}); k += 3; }
            else if (!std::strcmp(av[k], "click") && k + 3 < argc) { eo.clicks.push_back({atoi(av[k + 1]), (float)atof(av[k + 2]), (float)atof(av[k + 3])}); k += 3; }
            else if (!std::strcmp(av[k], "move") && k + 3 < argc) {   // move <frame> <x> <y>: the pointer only, no button
                EngineOptions::Click c{atoi(av[k + 1]), (float)atof(av[k + 2]), (float)atof(av[k + 3])};
                c.dur = -1; eo.clicks.push_back(c); k += 3;
            }
            else if (!std::strcmp(av[k], "drag") && k + 6 < argc) {   // drag <frame> <x0> <y0> <x1> <y1> <frames>
                EngineOptions::Click c{atoi(av[k + 1]), (float)atof(av[k + 2]), (float)atof(av[k + 3])};
                c.x1 = (float)atof(av[k + 4]); c.y1 = (float)atof(av[k + 5]); c.dur = atoi(av[k + 6]);
                eo.clicks.push_back(c); k += 6;
            }
            else { std::printf("--engine: unknown option %s\n", av[k]); return 2; }
        }
        return runEngine(argv[1], eo);
    }
    // SLRR_LOADLOG=1 narrates the load. Android installs its own sink before
    // getting here, which is why this only fills an empty one - and why the
    // default stays silent, so every harness comparison still holds.
    if (!progressWanted() && getenv("SLRR_LOADLOG"))
        setProgressSink([](const char* line) {
            std::printf("   [load] %s\n", line);
            std::fflush(stdout);
        });
    VM vm;
    struct StubDump {
        VM* v;
        ~StubDump() {
            if (!v || !getenv("SLRR_STUB_TRACE")) return;
            v->dumpStubHits();
            if (!v->misses().empty()) {
                std::printf("natives called with NO registration (%zu):\n",
                            v->misses().size());
                for (auto& kv : v->misses())
                    std::printf("  %8d  %s\n", kv.second, kv.first.c_str());
            }
        }
    } stubDump{&vm};
    installGeneratedDefaults(vm);   // type-correct defaults for all 358
    installNatives(vm);              // real implementations override them
    installCoreNatives(vm);
    installWheelNatives(vm);
    installTyreNatives(vm);
    installSysNatives(vm);
    installAxleTyreNatives(vm);
    installGroundNatives(vm);
    installRenderNatives(vm);
    installSceneNatives(vm);
    installDynoNatives(vm);
    installMiscNatives(vm);
    installPartRestNatives(vm);
    installPartTreeNatives(vm);   // over the payload slot natives: cfg-backed for scene parts
    installRestNatives(vm);
    // Last: the brain's hooks replace the generic GameRef.create and
    // queueEvent, and have to win over both.
    installBotNatives(vm);
    // The control-set file that backs Input.getDeviceName lives under the
    // game directory, same root as the corpus.
    setInputRoot(argv[1]);
    if (getenv("SLRR_CALL_TRACE")) vm.traceCalls = true;
    if (const char* dmax = getenv("SLRR_MAX_DEPTH")) vm.maxDepth = atoi(dmax);
    if (const char* om = getenv("SLRR_OP_METHOD")) vm.opTraceMatch = om;
    vm.loadTree(argv[1]);
    vm.link();
    banner(vm);
    // SLRR_MW_SWEEP: how many parts each MW engine catalog page lists.
    if (getenv("SLRR_MW_SWEEP")) {
        if (!resourceDB().entryCount()) resourceDB().loadAll(argv[1]);
        static const char* lay[7] = {"I4", "I5/I6", "V6", "V8", "V10", "V12", "V16"};
        for (int l = 0; l < 7; l++) {
            std::printf("%-6s", lay[l]);
            for (int c = 0; c < 13; c++)
                std::printf(" %3zu", mwEngineFolderKids(vm, 0x20000u | mwFolderId(l, c)).size());
            std::printf("\n");
        }
        return 0;
    }

    // Shut the script scheduler down on EVERY exit from main, while the VM is
    // still alive. Leaving it to ~Sched meant it ran during static
    // destruction, after main had returned, and a task that woke up then had
    // nothing left to run against. `vm` is declared before this guard, so the
    // guard is destroyed first and the scheduler always sees a live VM.
    struct SchedGuard {
        VM& v;
        ~SchedGuard() { schedOf(v).shutdown(); }
    } schedGuard{vm};

    for (int i = 2; i < argc; i++) {
        if (!std::strcmp(argv[i], "--validate")) return validate(vm);
        if (!std::strcmp(argv[i], "--smoke"))    return smoke(vm);
        if (!std::strcmp(argv[i], "--wheel"))    return wheelDemo(vm);
        if (!std::strcmp(argv[i], "--tyremod"))  return tyremodDemo(vm);
        if (!std::strcmp(argv[i], "--pac94"))    return pac94Demo(vm);
        if (!std::strcmp(argv[i], "--sys"))      return sysDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--tyrec"))    return tyrecDemo(vm);
        if (!std::strcmp(argv[i], "--hostdiff")) return hostdiffDemo(vm);
        if (!std::strcmp(argv[i], "--loop"))     return loopDemo(vm);
        if (!std::strcmp(argv[i], "--scan"))     return scanDemo(vm);
        if (!std::strcmp(argv[i], "--ground"))   return groundDemo(vm);
        if (!std::strcmp(argv[i], "--diff4"))    return diff4Demo(vm);
        if (!std::strcmp(argv[i], "--axes"))     return axesDemo(vm);
        if (!std::strcmp(argv[i], "--gaps"))     return gapsDemo(vm);
        if (!std::strcmp(argv[i], "--cfg"))      return cfgDemo(vm);
        if (!std::strcmp(argv[i], "--render"))   return renderDemo(vm);
        if (!std::strcmp(argv[i], "--scene"))    return sceneDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--rpk"))      return rpkDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--scx"))      return scxDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--map"))      return mapDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--objlib"))   return objLibDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--view")) {
            if (i + 2 >= argc) { std::printf("--view <pack.rpk> <out.png> [overview|street] [size W H] [cam ex ey ez ax ay az]\n"); return 1; }
            return viewDemo(vm, argv[1], argv[i + 1], argv[i + 2], argc, argv, i + 3);
        }
        // --play is --view with a driver. It defaults to the city at night,
        // which is the clock quick race sets anyway.
        if (!std::strcmp(argv[i], "--play")) {
            std::vector<char*> av(argv, argv + argc);
            static char kPlay[] = "play", kStreet[] = "street",
                        kNight[] = "night", kCity[] = "city.rpk",
                        kOut[] = "/dev/null";
            std::vector<char*> extra{ kPlay };
            // Everything the user typed after --play is passed straight
            // through, so `--play quickrace size 800 450 car Focer` works.
            for (int k = i + 1; k < argc; k++) extra.push_back(argv[k]);
            bool haveLook = false;
            for (char* e : extra)
                if (!std::strcmp(e, "street") || !std::strcmp(e, "overview"))
                    haveLook = true;
            if (!haveLook) extra.push_back(kStreet);
            bool haveTime = false;
            for (size_t k = 0; k + 1 < extra.size(); k++)
                if (!std::strcmp(extra[k], "time") || !std::strcmp(extra[k], "night")
                    || !std::strcmp(extra[k], "dusk")) haveTime = true;
            if (!haveTime) extra.push_back(kNight);
            // --view's 1280x720 is a still's resolution. A software
            // rasteriser at thirty frames a second wants rather less, so
            // --play picks its own default and the user can say otherwise.
            static char kSize[] = "size", kW[] = "640", kH[] = "360";
            bool haveSize = false;
            for (char* e : extra) if (!std::strcmp(e, "size")) haveSize = true;
            if (!haveSize) { extra.push_back(kSize); extra.push_back(kW);
                             extra.push_back(kH); }
            std::vector<char*> full{ av[0], av[1], kCity, kOut };
            for (char* e : extra) full.push_back(e);
            return viewDemo(vm, argv[1], kCity, kOut,
                            (int)full.size(), full.data(), 4);
        }
        if (!std::strcmp(argv[i], "--fixpaths")) {
            if (i + 1 >= argc) { std::printf("--fixpaths <out-dir>\n"); return 1; }
            return fixPathsDemo(vm, argv[1], argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--verifyfix")) {
            if (i + 1 >= argc) { std::printf("--verifyfix <dir>\n"); return 1; }
            return verifyFixDemo(vm, argv[1], argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--ui"))
        {
            const bool skin = i + 1 < argc && !std::strcmp(argv[i + 1], "skin");
            const uint32_t sid = skin && i + 2 < argc
                               ? (uint32_t)std::strtoul(argv[i + 2], nullptr, 0)
                               : 0x28;
            return uiDemo(vm, argv[1], skin, sid);
        }
        if (!std::strcmp(argv[i], "--rids")) return ridsDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--kids")) {
            if (i + 1 >= argc) { std::printf("--kids <hex entry id>\n"); return 1; }
            return kidsDemo(argv[1], argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--carview")) {
            if (i + 2 >= argc) { std::printf("--carview <name> <out.png> [size W H] [yaw d] [pitch d] [time h]\n"); return 1; }
            return carViewDemo(vm, argv[1], argv[i + 1], argv[i + 2], argc, argv, i + 3);
        }
        if (!std::strcmp(argv[i], "--collide")) return collideDemo(vm);
        if (!std::strcmp(argv[i], "--cars"))
            return carsDemo(vm, argv[1], i + 1 < argc ? argv[i + 1] : "");
        if (!std::strcmp(argv[i], "--lights")) return lightsDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--scenecfg")) return sceneCfgDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--placedlights")) return placedLightsDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--font")) {
            if (i + 1 >= argc) { std::printf("--font <name>\n"); return 1; }
            return fontDemo(vm, argv[1], argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--rid")) {
            if (i + 1 >= argc) { std::printf("--rid <hex id>\n"); return 1; }
            return ridDemo(vm, argv[1], argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--tree")) {
            if (i + 1 >= argc) { std::printf("--tree <java.pkg.Name> [method]\n"); return 1; }
            return treeDemo(vm, argv[i + 1], i + 2 < argc ? argv[i + 2] : "");
        }
        if (!std::strcmp(argv[i], "--alphaaudit")) {
            if (i + 1 >= argc) { std::printf("--alphaaudit <pack.rpk>\n"); return 1; }
            return alphaAuditDemo(vm, argv[1], argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--options"))
            return optionsDemo(vm, argv[1], i + 1 < argc ? argv[i + 1] : "");
        if (!std::strcmp(argv[i], "--blendaudit"))
            return blendAuditDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--streetrace"))
            return streetRaceDemo(vm, argv[1], argc, argv, i + 1);
        if (!std::strcmp(argv[i], "--dialog")) return dialogDemo(vm, argv[1]);
        if (!std::strcmp(argv[i], "--natives")) return nativesReport(vm, argv[1]);
        if (!std::strcmp(argv[i], "--game"))
            {
                const int rc = gameDemo(vm, argv[1], argc, argv, i + 1);
                if (gRestartRequested) relaunchSelf(argv);
                return rc;
            }
        if (!std::strcmp(argv[i], "--damage"))
            return damageDemo(vm, argv[1], argc, argv, i + 1);
        if (!std::strcmp(argv[i], "--race"))
            return raceDemo(vm, argv[1], argc, argv, i + 1);
        if (!std::strcmp(argv[i], "--opscan")) {
            if (i + 1 >= argc) { std::printf("--opscan <0xNN> [context] [immLo] [immHi]\n"); return 1; }
            const uint8_t op = (uint8_t)strtol(argv[i + 1], nullptr, 0);
            const int ctx = (i + 2 < argc) ? atoi(argv[i + 2]) : 6;
            const long lo = (i + 3 < argc) ? atol(argv[i + 3]) : -1;
            const long hi = (i + 4 < argc) ? atol(argv[i + 4]) : lo;
            return opScanDemo(vm, op, ctx ? ctx : 6, lo, hi);
        }
        if (!std::strcmp(argv[i], "--compiletest")) {
            const char* flt = (i + 1 < argc && argv[i+1][0] != '-') ? argv[i+1] : nullptr;
            return compileTestDemo(vm, argv[1], flt, getenv("SLRR_JC_VERBOSE") != nullptr);
        }
        if (!std::strcmp(argv[i], "--compile")) {
            if (i + 1 >= argc) { std::printf("--compile <file.java | folder>\n"); return 1; }
            setScriptRoot(argv[1]);                  // resource literals resolve against the game
            struct stat st;
            if (stat(argv[i+1], &st) == 0 && S_ISDIR(st.st_mode)) return compileAllUnder(vm, argv[i+1]) == 0 ? 0 : 1;
            std::string err, out;
            if (!compileJavaFile(vm, argv[i+1], &out, err)) { std::printf("!%s\n", err.c_str()); return 1; }
            std::printf("wrote %s\n", out.c_str());
            return 0;
        }
        if (!std::strcmp(argv[i], "--xref")) {
            if (i + 1 >= argc) { std::printf("--xref <text>\n"); return 1; }
            return xrefDemo(vm, argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--class")) {
            if (i + 1 >= argc) { std::printf("--class <java.pkg.Name>\n"); return 1; }
            return classDemo(vm, argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--peds")) {
            const char* w = (i + 1 < argc && argv[i+1][0] != '-')
                          ? argv[i+1] : "maps/city/ai/city.walk";
            std::string full = w;
            if (full.empty() || full[0] != '/')
                full = std::string(argv[1]) + "/" + w;
            int n = 400, steps = 600;
            float dt = 0.1f;
            for (int k = i + 1; k < argc; k++) {
                if (!std::strcmp(argv[k], "peds") && k + 1 < argc) n = atoi(argv[++k]);
                else if (!std::strcmp(argv[k], "steps") && k + 1 < argc) steps = atoi(argv[++k]);
                else if (!std::strcmp(argv[k], "dt") && k + 1 < argc) dt = (float)atof(argv[++k]);
            }
            return pedsDemo(full.c_str(), n, steps, dt);
        }
        if (!std::strcmp(argv[i], "--quickrace")) {
            float hour = 22.f;          // the menu rolls 21:00-05:00
            return quickRaceDemo(vm, argv[1], hour, argc, argv, i + 1);
        }
        if (!std::strcmp(argv[i], "--demo")) {
            float hour = 13.f;
            for (int k = i + 1; k < argc; k++)
                if (!std::strcmp(argv[k], "time") && k + 1 < argc)
                    hour = (float)atof(argv[++k]);
            bool attract = false;
            for (int k = i + 1; k < argc; k++) {
                if (!std::strcmp(argv[k], "attract")) attract = true;
                // The demo rolls its crossing, its two racers and their cars
                // off Math.random(), so the seed is what varies a run.
                else if (!std::strcmp(argv[k], "seed") && k + 1 < argc) {
                    vm.randSeed = (uint32_t)strtoul(argv[++k], nullptr, 10);
                    if (!vm.randSeed) vm.randSeed = 1u;
                    vm.randState = vm.randSeed;
                }
            }
            return demoDemo(vm, argv[1], hour, attract);
        }
        if (!std::strcmp(argv[i], "--traffic")) {
            const char* trc = (i + 1 < argc && argv[i+1][0] != '-')
                            ? argv[i+1] : "maps/city/ai/city.trc";
            std::string full = trc;
            if (full.empty() || full[0] != '/')
                full = std::string(argv[1]) + "/" + trc;
            int nCars = 200, steps = 600;
            float dt = 0.1f, cruise = 10.f;
            for (int k = i + 1; k < argc; k++) {
                if (!std::strcmp(argv[k], "cars") && k + 1 < argc) nCars = atoi(argv[++k]);
                else if (!std::strcmp(argv[k], "steps") && k + 1 < argc) steps = atoi(argv[++k]);
                else if (!std::strcmp(argv[k], "dt") && k + 1 < argc) dt = (float)atof(argv[++k]);
                else if (!std::strcmp(argv[k], "speed") && k + 1 < argc) cruise = (float)atof(argv[++k]);
            }
            return trafficDemo(full.c_str(), nCars, steps, dt, cruise);
        }
        if (!std::strcmp(argv[i], "--roads")) {
            if (i + 1 >= argc) { std::printf("--roads <file.trc>\n"); return 1; }
            return roadsDemo(vm, argv[i + 1]);
        }
        if (!std::strcmp(argv[i], "--texpng")) {
            if (i + 2 >= argc) { std::printf("--texpng <file> <out.png>\n"); return 1; }
            TextureFile tf;
            std::string e2;
            if (!loadTexture(argv[i + 1], tf, &e2)) { std::printf("%s\n", e2.c_str()); return 1; }
            if (!writePng(argv[i + 2], tf.levels[0].image)) { std::printf("write failed\n"); return 1; }
            std::printf("%s %ux%u -> %s\n", tf.format.c_str(), tf.width, tf.height, argv[i + 2]);
            return 0;
        }
        if (!std::strcmp(argv[i], "--tex"))
            return texDemo(vm, argv[1], i + 1 < argc && argv[i+1][0] != '-' ? argv[i+1] : nullptr);
        if (!std::strcmp(argv[i], "--mapobj")) {
            if (i + 2 >= argc) {
                std::printf("--mapobj <pack.rpk> <out.obj> [objects]\n");
                return 1;
            }
            const bool withObjects = i + 3 < argc && !std::strcmp(argv[i + 3], "objects");
            return mapObjDemo(vm, argv[1], argv[i + 1], argv[i + 2], withObjects);
        }
        if (!std::strcmp(argv[i], "--dyno"))
            return dynoDemo(vm, (i + 1 < argc && argv[i+1][0] != '-') ? argv[i+1] : "MC_block");
        if (!std::strcmp(argv[i], "--compounds"))
            return compoundsDemo(vm, (i + 1 < argc && argv[i+1][0] != '-')
                                        ? argv[i+1] : "tyres");
    }

    if (argc >= 4) {
        Class* c = vm.find(argv[2]);
        if (!c) { std::printf("no such class: %s\n", argv[2]); return 1; }
        vm.runStaticInit(c);
        Obj* o = vm.alloc(c);
        vm.runFieldInit(c, o);
        Method* m = vm.resolveByName(c, argv[3], (size_t)(argc - 4));
        if (!m) { std::printf("no such method: %s\n", argv[3]); return 1; }
        std::vector<Value> args;
        for (int i = 4; i < argc; i++) args.push_back(Value::ofFlt((float)std::atof(argv[i])));
        // Count nodes for THIS CALL, not since startup. The cumulative counter
        // includes class loading and every static and field initialiser, which
        // is misleading in exactly the case you reach for it: an empty method
        // on a big class reported 1160 nodes and looked like it had a body,
        // when its tree has none.
        //
        // This must be read BEFORE the invoke. Taking it after made the delta
        // identically zero, which happened to look correct on the empty method
        // being investigated and would have reported 0 for every method.
        const long long before = vm.nodesExecuted;
        Value r = vm.invoke(m, Value::ofObj(o), args);
        std::printf("%s.%s%s -> ", argv[2], m->name.c_str(), m->desc.c_str());
        if (r.t == VT::Flt) std::printf("%.6f\n", r.f);
        else if (r.t == VT::Str && r.s) std::printf("\"%s\"\n", r.s->c_str());
        else std::printf("%d\n", r.asI());
        std::printf("nodes executed: %lld in this call (%lld total, "
                    "including class load and initialisers)\n",
                    vm.nodesExecuted - before, vm.nodesExecuted);
    }
    return 0;
}
