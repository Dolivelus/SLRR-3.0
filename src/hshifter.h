// SLRR 3.0 - H-pattern shifter support (docs/h-shifter.md). The game only shifts sequentially
// (AXIS_GEAR_UPDOWN); this reads a gated shifter and puts the player's car in the gear the
// lever is in, through the game's own gear-change routine.
#pragma once
#include <cstdint>
#include <string>

namespace slrr {
namespace x86 { struct M; }
namespace hshift {

// Every controller reading the game makes (x86dinput.cpp), DIJOYSTATE or DIJOYSTATE2.
void deviceState(const std::string& name, const uint8_t* buf, uint32_t size);

// The player's car, once a step, from the car's input block (steering.cpp's patch at 0x44E75B).
void step(x86::M& m, uint32_t car, uint32_t type);

}  // namespace hshift
}  // namespace slrr
