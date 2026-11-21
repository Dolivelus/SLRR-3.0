// The engine's own dyno: DynoData.calcDyno as StreetLegal_Redline.exe runs it.
//
// The model is a crank-angle simulation of one cylinder - valve timing, spark
// advance, burn time, the gas, a turbo - run at each rpm of the table until
// its output settles. It lives in the exe as a small class (0x004B6600 ..
// 0x004B7AD9) behind the native at 0x0046AA20. Those instructions are
// translated mechanically (tools/lift_dyno.py -> src/gen/dyno_lift.inc) and
// run on an emulated register file, x87 stack and memory arena, so the curve
// is the exe's to float precision rather than a model of it.
#pragma once
#include <vector>

namespace slrr {

// The DynoData fields the native reads (Java names). `have*` mark the two
// fields it reads only when the class declares them.
struct DynoFields {
    float cylinders = 4, bore = 0.08f, stroke = 0.08f, Vmin = 0.00005f;
    float in_min = 0.005f, in_max = 0.8f, out_min = 0.005f, out_max = 0.8f;
    float time_in_open = 0.001f, time_in_close = 0.25f, time_out_open = 0.75f, time_out_close = 0.99f;
    float time_burn = 0.003f, RPM_limit = 7000;
    float time_spark_min = 0.48f, time_spark_inc = -0.05f, time_spark_RPM0 = 2000, time_spark_RPM1 = 5000;
    float rpm_turbo_mul = 20, rpm_turbo_opt = 85000, rpm_turbo_range = 30000, P_turbo_max = 0;
    float P_turbo_waste = 0; bool haveTurboWaste = false;
    float mixture_H = 1e6f, mixture_ratio = 14, max_air_consumption = 100, max_fuel_consumption = 100;
    float intercooling = 1; bool haveIntercooling = false;
    float maxRPM = 0;                       // <= 0: the model's own, written back
    float nitro_H = 1, nitro_cooling = 1;   // > 1: a second (nitrous) table
};

struct DynoResult {
    float step = 0;                         // rpm between table entries
    float maxRPM = 0;
    bool  maxRpmFromModel = false;          // maxRPM was not set: write it back
    std::vector<float> torque, hp;          // Nm and W, entry i at rpm i*step
    std::vector<float> torque2;             // with nitrous, when asked for
    float displacement = 0, compression = 0;
    float maxTorque = 0, rpmMaxTorque = 0, maxHP = 0, rpmMaxHP = 0;
};

// steps: calcDyno's argument (the table length it asks for).
bool dynoModelRun(const DynoFields& f, float steps, DynoResult& out);

} // namespace slrr
