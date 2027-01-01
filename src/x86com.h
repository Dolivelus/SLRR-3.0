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
    uint32_t usage = 0, pool = 1;                              // textures: as created (D3DUSAGE_*, D3DPOOL_*)
    uint32_t bytes = 0, data = 0;                              // buffers; surface memory
    std::map<uint32_t, uint32_t> levelData;                    // texture level (face*32+level) -> memory
    uint32_t parent = 0, sub = 0;                              // a texture's surface: the texture, face*32+level
    uint32_t gen = 0;                                          // bumped when the engine may have written the memory
    uint32_t dirtyLo = 0xffffffffu, dirtyHi = 0;               // buffers: bytes locked since the renderer last took them
    uint32_t lockOr = 0, lockAnd = 0xffffffffu;                // buffers: the lock flags since then, any and all (DISCARD, NOOVERWRITE)
    // Texture levels and vertex/index buffers live in host memory, outside
    // the engine's 4 GB. While the engine has one locked, the locked span is
    // copied into a window in the 4 GB that it writes through; Unlock copies
    // it back and gives the window up.
    std::vector<uint8_t> host;                                 // buffers
    std::map<uint32_t, std::vector<uint8_t>> hostLevels;       // textures: face*32+level -> memory
    struct LockWin { uint32_t win = 0, lo = 0, hi = 0; };
    std::map<uint32_t, LockWin> locks;                         // what is locked now (key: level, or 0)
    int joy = -1;
    int effect = -1;                                           // a controller's force feedback effect (JoyProvider)                                              // an input device that is a game controller: its index
};

uint32_t comCreate(const char* iface);
ComInfo* comInfo(uint32_t obj);
// Memory of one level of a texture (allocated on first use) and its pitch.
uint32_t comLevelMemory(uint32_t tex, uint32_t sub, uint32_t* pitch);   // (surfaces with no texture)
// A 32-bit texture of one level, made larger where it stands (the longer side becomes `side`), its picture
// scaled with it; 0 if it was not (small enough already, compressed, locked, a render target).
bool comGrowTexture(uint32_t tex, uint32_t side, uint32_t& w, uint32_t& h);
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

// Game controllers (wheels, pedals, pads) behind DirectInput: on Windows the real DirectInput8
// (x86dinput.cpp), elsewhere none. The engine's IDirectInputDevice8A calls on a controller go
// through to it: the structures are the engine's, read and written in its memory.
struct JoyInfo { uint8_t guidInstance[16] = {0}, guidProduct[16] = {0}; uint32_t devType = 0; std::string name, product; };
struct JoyObject { uint8_t guidType[16] = {0}; uint32_t ofs = 0, type = 0, flags = 0; std::string name; uint16_t usagePage = 0, usage = 0; };
// A DIEFFECT as the engine filled it (its 32-bit structure, unpacked): the fields, the axis and
// direction arrays, the envelope and the type-specific parameters (all 32-bit fields themselves).
struct JoyEffect {
    uint32_t flags = 0, duration = 0, samplePeriod = 0, gain = 0, triggerButton = 0xffffffffu,
             triggerRepeat = 0, startDelay = 0;
    std::vector<uint32_t> axes;
    std::vector<int32_t> direction;
    bool envelope = false;
    uint32_t env[5] = {0};          // DIENVELOPE: dwSize, attack level, attack time, fade level, fade time
    std::vector<uint8_t> typeSpecific;
};
struct JoyProvider {
    virtual ~JoyProvider() {}
    virtual std::vector<JoyInfo> devices() = 0;
    virtual long open(int i, uint32_t dataSize) = 0;           // SetDataFormat: c_dfDIJoystick (80) or c_dfDIJoystick2 (272)
    virtual long caps(int i, uint32_t* flags, uint32_t* devType, uint32_t* axes, uint32_t* buttons, uint32_t* povs) = 0;
    virtual std::vector<JoyObject> objects(int i, uint32_t flags) = 0;
    virtual long property(int i, bool set, uint32_t prop, uint8_t* data, uint32_t size) = 0;   // a DIPROPHEADER and what follows
    virtual long acquire(int i, bool on) = 0;
    virtual long poll(int i) = 0;
    virtual long state(int i, uint8_t* buf, uint32_t size) = 0;
    // force feedback: an effect made on controller i (its id, or -1 and why in *hr), then changed,
    // started, stopped and asked about by that id
    virtual int createEffect(int i, const uint8_t guid[16], const JoyEffect* e, long* hr) = 0;
    virtual long effectSet(int e, const JoyEffect& p, uint32_t diep) = 0;
    virtual long effectStart(int e, uint32_t iterations, uint32_t flags) = 0;
    virtual long effectStop(int e) = 0;
    // the game is ending: every force to nothing, the devices given back (the host's own exit)
    virtual void shutdown() {}
    virtual long effectStatus(int e, uint32_t* status) = 0;
    virtual long effectLoad(int e, bool load) = 0;
    virtual void effectRelease(int e) = 0;
};
void setJoyProvider(JoyProvider* p);
void joyShutdown();   // the game is ending (JoyProvider::shutdown)
JoyProvider* makeDinputJoyProvider(void* nativeWindow);   // nullptr where there is no DirectInput

bool comThunk(M& m, uint32_t target);           // M::icall: a COM method
bool comImport(M& m, const char* name);         // Direct3DCreate9, DirectInput8Create, CoCreateInstance

} // namespace x86
} // namespace slrr
