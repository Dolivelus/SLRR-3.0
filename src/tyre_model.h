// SLRR 3.0 - tyre deformation and suspension in the engine (mods/physics/ENGINE-TYRE-PLAN.md,
// docs/tyre-model.md). Native hooks around the engine's own code; each part is switched in
// physics.cfg and passes straight through to the translation when off.
#pragma once
#include <cstdint>
#include <string>

namespace slrr {
namespace tyre {

// physics.cfg: true when `key` is one of this module's settings (it reads the file itself;
// physics_rate.cpp asks so it does not call them unknown)
bool isSetting(const std::string& key);

// Steering-axis torques for the player's car, each in the host FFB's units (1 = a front axle
// at full grip through 5 cm of trail). `trail`: caster trail times the front tyres' lateral
// force, in the tyres' own sign (steering.cpp learns which way that pulls); `jack`: kingpin
// jacking, >= 0, always toward the centre; `scrub`: braking/drive force difference times the
// scrub radius. All 0 when the switch is off or there is no data. `steer`: the road wheels'
// angle, rad.
struct Axis { float trail = 0.f, jack = 0.f, scrub = 0.f; bool on = false; };
Axis ffbAxis(uint32_t car, float steer);

// The car's front wheels' rolling speed, m/s (0 when the tyre model has not seen it).
float frontSpeed(uint32_t car);

}  // namespace tyre
}  // namespace slrr
