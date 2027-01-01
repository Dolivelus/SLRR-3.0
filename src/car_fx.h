// SLRR 3.0 - brakes that heat, fade and glow; surfaces; backfire; an engine that can blow
// (src/car_fx.cpp, docs/car-fx.md).
#pragma once
#include <cstdint>
#include <string>

namespace slrr {
namespace x86 { struct M; }
namespace fx {

bool isSetting(const std::string& key);

// the car step's brake torque for a rolling wheel, at 0x455C47 (ST0; esi the wheel, ebx the car,
// [ebp-0x5C] the engine's type, [ebp+0xC] the step)
void brakePatch(x86::M& m);
// every car, every step (the car step's prelude): brakes cool, surfaces drag, engine smoke
void carStep(x86::M& m, uint32_t car, uint32_t carType);
// a wheel's load this step (the tyre hook)
void noteLoad(uint32_t wheel, float fz);
// the engine's torque this step, after everything else: wear, a blown engine, backfire
float engine(uint32_t car, float rpm, float topRpm, float throttle, float tempC, float dt, float T);
// a repaired car's engine is whole again
void repaired(uint32_t car);

// for the renderer: a car's brake discs (car frame, m) and their temperatures, and its engine
struct Heat {
    int n = 0;
    float disc[4][3] = {};     // wheel mounts, car frame
    float discR[4] = {};       // the wheels' radii, m
    float temp[4] = {};        // deg C
    float hottest = 0.f;
    bool smoke = false;        // a blown engine
};
bool heatOf(uint32_t car, Heat& out);
// a car with something hot on it (a disc over 400 deg C, a blown engine) within tol of pos
// (physics m), its pose (world = rot * local + pos)
struct HotCar { uint32_t car = 0; float rot[3][3] = {}; float pos[3] = {}; Heat heat; };
bool hotCarNear(const float pos[3], float tol, HotCar& out);

// the host's own sounds (backfire, an engine blowing), mixed with the game's (src/x86dsound.cpp)
void mix(float* out, int frames, int rate);

}  // namespace fx
}  // namespace slrr
