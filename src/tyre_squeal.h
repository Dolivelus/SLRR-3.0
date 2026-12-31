// SLRR 3.0 - tyre squeal made from the node-beam tyre (docs/nodebeam-tyre.md).
//
// A squeal is the tread blocks at the back of the patch sticking and slipping: a tone (with its
// overtones) that is strongest while only part of the patch slides, turning into a broadband
// scrub when the whole patch slides. Its loudness follows the power the sliding blocks turn into
// heat (friction force times sliding speed). Made per wheel of the player's car and mixed into the
// sound output (src/x86dsound.cpp); the game's own skid loop can be muted so it is not heard twice.
#pragma once
#include <cstdint>

namespace slrr {
namespace squeal {

// physics side, each node-beam step of the player's car's wheels
// power: W turned to heat by the sliding blocks; sliding: share of the patch sliding (0..1);
// slipV / vRoll: sliding and rolling speed, m/s; side: +1 left, -1 right, 0 unknown
void feed(uint32_t wheel, float power, float sliding, float slipV, float vRoll, float fz, float side);

// sound side: add the squeal to an interleaved stereo block
void mix(float* out, int frames, int rate);

// whether the mixer should leave out the game's own skid loop (a buffer whose first samples are
// one of the game's skid sounds, sound/wav/surface)
bool isEngineSkid(const unsigned char* pcm, unsigned bytes);
bool replaceEngineSkid();

}  // namespace squeal
}  // namespace slrr
