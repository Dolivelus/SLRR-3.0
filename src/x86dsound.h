// DirectSound for translated engine code. See x86dsound.cpp.
#pragma once
#include "x86rt.h"
#include <cstdint>

namespace slrr {
namespace x86 {

// A buffer CreateSoundBuffer made: its memory, DSBUFFERDESC flags and
// WAVEFORMATEX (null for the primary buffer).
void dsCreate(uint32_t buf, uint32_t data, uint32_t bytes, uint32_t flags, const uint8_t* wfx);
// DuplicateSoundBuffer: the same memory and format, its own play state.
void dsDuplicate(uint32_t dup, uint32_t orig);
// A method of a buffer (its IDirectSound3DBuffer resolves to the buffer) or
// of the listener. True when handled (eax set).
bool dsMethod(M& m, uint32_t buf, bool listener, const char* method, const uint32_t* args);
// Add every playing buffer into `out` (interleaved stereo floats).
void dsMix(float* out, int frames, int outRate);

} // namespace x86
} // namespace slrr
