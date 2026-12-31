// SLRR 3.0 - steering for a real wheel: the car's own steering ratio, a soft lock at the car's
// lock, and force feedback made by the host from the tyres (docs/steering.md).
//
// The engine side (src/steering.cpp) sees the player's car step and the force the car asks for;
// the device side (src/x86dinput.cpp) reports where the wheel is and plays the force.
#pragma once
#include <cstdint>

namespace slrr {
namespace steer {

// The wheel's steering axis as the engine reads it, (0x8000 - raw) / 32768, at each reading.
void deviceAxis(float n);

// What the device should play now. `force`: -1..1, positive toward larger n.
struct Output {
    bool on = false;          // host force feedback (otherwise the engine's spring as it was)
    bool driving = false;     // a car is being driven (the force is fresh)
    float force = 0.f;
    float damping = 0.f;      // 0..1, the damper's coefficient (fraction of full)
    bool invert = false;
    bool invertAuto = false;  // ffb_invert auto: the device side measures which way the force pushes
    float wheel = 0.f;        // the wheel's latest reading, n
};
Output output();

// Host force feedback in place of the engine's spring (steering.cfg `ffb`); read once.
bool hostFfb();

// The player's car (the one the force feedback is asked for), 0 before the first drive.
uint32_t playerCar();

}  // namespace steer
}  // namespace slrr
