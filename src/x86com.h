// COM objects (Direct3D 9, DirectInput 8, DirectSound) for translated engine
// code. See x86com.cpp.
#pragma once
#include "x86rt.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace slrr {
namespace x86 {

struct ComInfo {
    std::string iface;
    uint32_t refs = 0;
    uint32_t width = 0, height = 0, levels = 0, format = 0;   // textures, surfaces, back buffer
    uint32_t bytes = 0, data = 0;                              // buffers; surface memory
    std::map<uint32_t, uint32_t> levelData;                    // texture level (face*32+level) -> memory
    uint32_t parent = 0, sub = 0;                              // a texture's surface: the texture, face*32+level
    uint32_t gen = 0;                                          // bumped when the engine may have written the memory
    uint32_t dirtyLo = 0xffffffffu, dirtyHi = 0;               // buffers: bytes locked since the renderer last took them
    // Texture levels and vertex/index buffers live in host memory, outside
    // the engine's 4 GB. While the engine has one locked, the locked span is
    // copied into a window in the 4 GB that it writes through; Unlock copies
    // it back and gives the window up.
    std::vector<uint8_t> host;                                 // buffers
    std::map<uint32_t, std::vector<uint8_t>> hostLevels;       // textures: face*32+level -> memory
    struct LockWin { uint32_t win = 0, lo = 0, hi = 0; };
    std::map<uint32_t, LockWin> locks;                         // what is locked now (key: level, or 0)
};

uint32_t comCreate(const char* iface);
ComInfo* comInfo(uint32_t obj);
// Memory of one level of a texture (allocated on first use) and its pitch.
uint32_t comLevelMemory(uint32_t tex, uint32_t sub, uint32_t* pitch);   // (surfaces with no texture)
// A texture level's memory in the host (allocated on first use) and its pitch.
const uint8_t* comLevelHost(uint32_t tex, uint32_t sub, uint32_t* pitch);
uint32_t comLevelBytes(const ComInfo& ci, uint32_t level, uint32_t* pitch);

// Called for every method of a Direct3D device-side interface after its
// default handling, with the method's arguments: how a renderer sees the
// engine's frame (DrawIndexedPrimitive, SetTexture, Present, ...).
using ComObserver = void (*)(M& m, uint32_t self, ComInfo& ci, const char* method, const uint32_t* args);
void setComObserver(ComObserver f);

// Input for the engine's DirectInput devices. A device's kind comes from its
// data format (SetDataFormat): 0 keyboard (256 bytes), 1 mouse (DIMOUSESTATE
// or DIMOUSESTATE2), 2 anything else. state() fills GetDeviceState's buffer
// (already zeroed); events() writes up to max buffered DIDEVICEOBJECTDATA
// records of objSize bytes for GetDeviceData and returns how many.
struct InputProvider {
    virtual ~InputProvider() {}
    virtual void state(int kind, uint8_t* buf, uint32_t size) = 0;
    virtual uint32_t events(int kind, uint8_t* out, uint32_t max, uint32_t objSize) = 0;
};
void setInputProvider(InputProvider* p);

bool comThunk(M& m, uint32_t target);           // M::icall: a COM method
bool comImport(M& m, const char* name);         // Direct3DCreate9, DirectInput8Create, CoCreateInstance

} // namespace x86
} // namespace slrr
