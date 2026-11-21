// java.game.parts.DynoData - the engine dyno.
//
// Decoded from getHP (0x0046B210) and getTorque (0x0046B0F0): neither
// simulates anything. The native object carries two curves and they INTERPOLATE
// them:
//
//     +0x1D0  RPM step        +0x1D4  point count
//     +0x1DC  torque curve    +0x1E4  HP curve
//
//     if (rpm < 0) return 0
//     walk acc = step, 2*step, ... until acc > rpm, counting i
//     if the walk runs off the end            -> return 0
//     return (rpm - (i-1)*step) * (c[i] - c[i-1]) / step + c[i-1]
//
// That part is reproduced exactly here, including returning 0 past the end of
// the curve rather than clamping to the last value.
//
// calcDyno (0x0046AA20) is the part that actually simulates - it runs the
// combustion model over bore, stroke, valve and spark timing and fills those
// arrays. It runs here as the exe runs it: dyno_model.cpp, the class's own
// instructions translated and checked against the original under emulation.
#include "vm.h"
#include "dyno_model.h"
#include "node.h"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace slrr {

struct DynoState : NativePayload {
    std::vector<float> torque;      // the +0x1DC curve
    std::vector<float> hp;          // the +0x1E4 curve
    float step = 0.f;               // +0x1D0
    bool  modelled = false;         // true when the curve came from the model
};

static DynoState* dyno(Value self) {
    if (self.t != VT::Obj || !self.o) return nullptr;
    DynoState* p = self.o->get<DynoState>();
    if (!p) { auto np = std::make_shared<DynoState>(); p = np.get(); self.o->attach(np); }
    return p;
}

static float fieldF(Obj* o, const char* n, float dflt = 0.f) {
    if (!o || !o->cls) return dflt;
    auto it = o->cls->fieldSlot.find(n);
    if (it == o->cls->fieldSlot.end()) return dflt;
    if ((size_t)it->second >= o->fields.size()) return dflt;
    return o->fields[it->second].asF();
}
static void setFieldF(Obj* o, const char* n, float v) {
    if (!o || !o->cls) return;
    auto it = o->cls->fieldSlot.find(n);
    if (it != o->cls->fieldSlot.end() && (size_t)it->second < o->fields.size())
        o->fields[it->second] = Value::ofFlt(v);
}

// The engine's interpolation, transcribed from the disassembly.
static float sampleCurve(const std::vector<float>& c, float step, float rpm) {
    if (rpm < 0.f || step <= 0.f || c.size() < 2) return 0.f;
    const int count = (int)c.size();
    int i = 1;
    float acc = step;
    while (i < count && acc <= rpm) { acc += step; i++; }
    if (i >= count) return 0.f;                 // off the end -> 0, not clamped
    const float base = (i - 1) * step;
    return (rpm - base) * (c[i] - c[i-1]) / step + c[i-1];
}

float dynoSample(Value self, float rpm, bool wantHP) {
    DynoState* d = dyno(self);
    if (!d) return 0.f;
    return sampleCurve(wantHP ? d->hp : d->torque, d->step, rpm);
}

// Load a measured curve, so a real dyno sweep taken from the running engine can
// replace the model below without touching code.
void dynoSetCurve(Value self, float step, const std::vector<float>& torque) {
    DynoState* d = dyno(self);
    if (!d) return;
    d->step = step;
    d->torque = torque;
    d->hp.resize(torque.size());
    for (size_t i = 0; i < torque.size(); i++) {
        const float rpm = step * (float)i;
        // exact: P = T * omega, omega = 2*pi*RPM/60, in WATTS - getHP
        // answers in W (CarInfo: `dyno.getHP(RPM,0)*0.001f*1.341f`, "kW*1.341")
        const float w = 2.f * 3.14159265358979f * rpm / 60.f;
        d->hp[i] = torque[i] * w;
    }
    d->modelled = false;
}

void installDynoNatives(VM& vm) {
    const std::string D = "java.game.parts.DynoData.";

    vm.registerNative(D + "newNative()V", [](VM&, Value s, std::vector<Value>&) {
        DynoState* d = dyno(s);
        if (d) { d->torque.clear(); d->hp.clear(); d->step = 0.f; }
        return Value::nil(); });
    vm.registerNative(D + "deleteNative()V", [](VM&, Value s, std::vector<Value>&) {
        DynoState* d = dyno(s);
        if (d) { d->torque.clear(); d->hp.clear(); d->step = 0.f; }
        return Value::nil(); });

    vm.registerNative(D + "getTorque(FF)F",
        [](VM&, Value s, std::vector<Value>& a) {
            return Value::ofFlt(dynoSample(s, a.empty() ? -1.f : a[0].asF(), false));
        });
    vm.registerNative(D + "getHP(FF)F",
        [](VM&, Value s, std::vector<Value>& a) {
            return Value::ofFlt(dynoSample(s, a.empty() ? -1.f : a[0].asF(), true));
        });

    // calcDyno(steps): the exe's own engine simulation (dyno_model.cpp) over
    // the DynoData's fields. What the native writes back, it writes back here:
    // the summary fields, maxRPM when the part left it to the model, the
    // step, and the torque and power tables into the script's own arrays
    // (clamped at zero, as many entries as each array holds). The curves
    // also stay on the object for getTorque/getHP, which read table 0.
    vm.registerNative(D + "calcDyno(F)F",
        [](VM&, Value s, std::vector<Value>& a) {
            DynoState* d = dyno(s);
            if (!d || s.t != VT::Obj || !s.o) return Value::ofFlt(0.f);
            Obj* o = s.o;
            auto has = [&](const char* n) { return o->cls && o->cls->fieldSlot.count(n) != 0; };
            DynoFields f;
            auto rd = [&](const char* n, float& dst) { if (has(n)) dst = fieldF(o, n); };
            rd("cylinders", f.cylinders); rd("bore", f.bore); rd("stroke", f.stroke); rd("Vmin", f.Vmin);
            rd("in_min", f.in_min); rd("in_max", f.in_max); rd("out_min", f.out_min); rd("out_max", f.out_max);
            rd("time_in_open", f.time_in_open); rd("time_in_close", f.time_in_close);
            rd("time_out_open", f.time_out_open); rd("time_out_close", f.time_out_close);
            rd("time_burn", f.time_burn); rd("RPM_limit", f.RPM_limit);
            rd("time_spark_min", f.time_spark_min); rd("time_spark_inc", f.time_spark_inc);
            rd("time_spark_RPM0", f.time_spark_RPM0); rd("time_spark_RPM1", f.time_spark_RPM1);
            rd("rpm_turbo_mul", f.rpm_turbo_mul); rd("rpm_turbo_opt", f.rpm_turbo_opt);
            rd("rpm_turbo_range", f.rpm_turbo_range); rd("P_turbo_max", f.P_turbo_max);
            f.haveTurboWaste = has("P_turbo_waste"); rd("P_turbo_waste", f.P_turbo_waste);
            rd("mixture_H", f.mixture_H); rd("mixture_ratio", f.mixture_ratio);
            rd("max_air_consumption", f.max_air_consumption); rd("max_fuel_consumption", f.max_fuel_consumption);
            f.haveIntercooling = has("intercooling"); rd("intercooling", f.intercooling);
            f.maxRPM = fieldF(o, "maxRPM");
            rd("nitro_H", f.nitro_H); rd("nitro_cooling", f.nitro_cooling);
            const float steps = a.empty() ? 16.f : a[0].asF();
            DynoResult r;
            if (!dynoModelRun(f, steps, r)) {
                std::printf("[dyno] calcDyno: the engine model faulted\n");
                return Value::ofFlt(0.f);
            }
            d->torque = r.torque;
            d->hp = r.hp;
            d->step = (float)(int)r.step;            // the native object keeps an int
            d->modelled = false;
            if (r.maxRpmFromModel) setFieldF(o, "maxRPM", r.maxRPM);
            setFieldF(o, "table_stepsize", r.step);
            setFieldF(o, "torque", 1.f);
            auto fillArr = [&](const char* n, const std::vector<float>& src) {
                if (!o->cls) return;
                auto it = o->cls->fieldSlot.find(n);
                if (it == o->cls->fieldSlot.end() || (size_t)it->second >= o->fields.size()) return;
                const Value& av = o->fields[it->second];
                if (av.t != VT::Arr || !av.a) return;
                for (size_t i = 0; i < av.a->v.size(); i++)
                    av.a->v[i] = Value::ofFlt(i < src.size() ? src[i] : 0.f);
            };
            fillArr("torquetable", r.torque);
            fillArr("HPtable", r.hp);
            setFieldF(o, "Displacement", r.displacement);
            setFieldF(o, "Compression", r.compression);
            setFieldF(o, "maxTorque", r.maxTorque);
            setFieldF(o, "RPM_maxTorque", r.rpmMaxTorque);
            setFieldF(o, "maxHP", r.maxHP);
            setFieldF(o, "RPM_maxHP", r.rpmMaxHP);
            if (!r.torque2.empty()) {
                setFieldF(o, "torque2", 1.f);
                fillArr("torquetable2", r.torque2);
            }
            if (getenv("SLRR_DYNO_TRACE"))
                std::printf("[dyno] %g cyl, bore %g stroke %g: %zu x %g rpm, %.1f Nm @ %.0f, %.1f hp @ %.0f, %.0f cc, CR %.2f\n",
                            f.cylinders, f.bore, f.stroke, r.torque.size(), r.step, r.maxTorque, r.rpmMaxTorque,
                            r.maxHP, r.rpmMaxHP, r.displacement * 1e6, r.compression);
            return Value::ofFlt(0.f);
        });
}

// The torque curve of whatever engine is fitted under `root` (a car's
// chassis): the first DynoData among the parts' fields that calcDyno has
// filled. The play loop drives the career car on it.
bool dynoCurveOfCar(Obj* root, std::vector<float>& torque, float& step) {
    std::vector<Obj*> stack{root};
    std::vector<Obj*> seen;
    while (!stack.empty()) {
        Obj* o = stack.back(); stack.pop_back();
        if (!o || std::find(seen.begin(), seen.end(), o) != seen.end() || seen.size() > 4000) continue;
        seen.push_back(o);
        for (const Value& fv : o->fields) {
            if (fv.t != VT::Obj || !fv.o) continue;
            if (DynoState* d = fv.o->get<DynoState>())
                if (d->torque.size() >= 2 && d->step > 0.f && !d->modelled) {
                    torque = d->torque; step = d->step;
                    return true;
                }
        }
        if (NodeState* n = o->get<NodeState>())
            for (Obj* c : n->children) stack.push_back(c);
    }
    return false;
}

bool dynoCurveIsModelled(Value self) {
    DynoState* d = dyno(self);
    return d && d->modelled;
}
size_t dynoCurvePoints(Value self) {
    DynoState* d = dyno(self);
    return d ? d->torque.size() : 0;
}

} // namespace slrr
