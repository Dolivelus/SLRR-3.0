// SLRR 3.0 - game controllers for the engine's DirectInput: the real DirectInput 8 on Windows.
//
// The engine looks for controllers with IDirectInput8A::EnumDevices and reads each with an
// IDirectInputDevice8A in the joystick data format (DIJOYSTATE or DIJOYSTATE2). x86com answers
// those calls for the engine; this file is where its answers come from: a JoyProvider over the
// system's DirectInput, the controllers as the system lists them.
//
// The structures passed across are the 32-bit ones the engine knows. The joystick formats and
// the property structures used here (DIPROPDWORD, DIPROPRANGE: all 32-bit fields) are the same
// in a 64-bit process, so they are handed to DirectInput as they are.

#include "x86com.h"

#if defined(_WIN32)
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <mutex>

namespace slrr {
namespace x86 {
namespace {

struct Dev {
    GUID instance{}, product{};
    DWORD type = 0;
    std::string name, product_;
    IDirectInputDevice8A* dev = nullptr;
    uint32_t dataSize = 0;
};

struct DinputJoy : JoyProvider {
    IDirectInput8A* di = nullptr;
    HWND hwnd = nullptr;
    std::mutex mu;
    std::vector<Dev> devs;

    static BOOL CALLBACK onDevice(LPCDIDEVICEINSTANCEA d, LPVOID ref) {
        auto* self = static_cast<DinputJoy*>(ref);
        Dev v;
        v.instance = d->guidInstance; v.product = d->guidProduct; v.type = d->dwDevType;
        v.name = d->tszInstanceName; v.product_ = d->tszProductName;
        self->devs.push_back(v);
        return DIENUM_CONTINUE;
    }

    explicit DinputJoy(HWND w) : hwnd(w) {
        if (FAILED(DirectInput8Create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8A,
                                      (void**)&di, nullptr)) || !di) { di = nullptr; return; }
        di->EnumDevices(DI8DEVCLASS_GAMECTRL, onDevice, this, DIEDFL_ATTACHEDONLY);
        for (const Dev& d : devs) std::fprintf(stderr, "[input] controller: %s\n", d.name.c_str());
    }
    ~DinputJoy() override {
        for (Dev& d : devs) if (d.dev) { d.dev->Unacquire(); d.dev->Release(); }
        if (di) di->Release();
    }

    IDirectInputDevice8A* dev(int i) {
        if (i < 0 || i >= (int)devs.size()) return nullptr;
        Dev& d = devs[i];
        if (!d.dev && di) {
            if (FAILED(di->CreateDevice(d.instance, &d.dev, nullptr))) d.dev = nullptr;
            else {
                d.dev->SetDataFormat(&c_dfDIJoystick);
                d.dataSize = sizeof(DIJOYSTATE);
                d.dev->SetCooperativeLevel(hwnd, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
            }
        }
        return d.dev;
    }

    std::vector<JoyInfo> devices() override {
        std::lock_guard<std::mutex> lk(mu);
        std::vector<JoyInfo> r;
        for (const Dev& d : devs) {
            JoyInfo j;
            std::memcpy(j.guidInstance, &d.instance, 16); std::memcpy(j.guidProduct, &d.product, 16);
            j.devType = d.type; j.name = d.name; j.product = d.product_;
            r.push_back(j);
        }
        return r;
    }
    long open(int i, uint32_t dataSize) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputDevice8A* p = dev(i);
        if (!p) return DIERR_NOTINITIALIZED;
        if (dataSize != sizeof(DIJOYSTATE) && dataSize != sizeof(DIJOYSTATE2)) return DIERR_INVALIDPARAM;
        p->Unacquire();
        const HRESULT r = p->SetDataFormat(dataSize == sizeof(DIJOYSTATE2) ? &c_dfDIJoystick2 : &c_dfDIJoystick);
        if (SUCCEEDED(r)) devs[i].dataSize = dataSize;
        return r;
    }
    long caps(int i, uint32_t* flags, uint32_t* devType, uint32_t* axes, uint32_t* buttons, uint32_t* povs) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputDevice8A* p = dev(i);
        if (!p) return DIERR_NOTINITIALIZED;
        DIDEVCAPS c; std::memset(&c, 0, sizeof c); c.dwSize = sizeof c;
        const HRESULT r = p->GetCapabilities(&c);
        if (SUCCEEDED(r)) { *flags = c.dwFlags; *devType = c.dwDevType; *axes = c.dwAxes; *buttons = c.dwButtons; *povs = c.dwPOVs; }
        return r;
    }
    struct EnumCtx { std::vector<JoyObject>* out; };
    static BOOL CALLBACK onObject(LPCDIDEVICEOBJECTINSTANCEA o, LPVOID ref) {
        JoyObject j;
        std::memcpy(j.guidType, &o->guidType, 16);
        j.ofs = o->dwOfs; j.type = o->dwType; j.flags = o->dwFlags; j.name = o->tszName;
        j.usagePage = o->wUsagePage; j.usage = o->wUsage;
        static_cast<std::vector<JoyObject>*>(ref)->push_back(j);
        return DIENUM_CONTINUE;
    }
    std::vector<JoyObject> objects(int i, uint32_t flags) override {
        std::lock_guard<std::mutex> lk(mu);
        std::vector<JoyObject> r;
        if (IDirectInputDevice8A* p = dev(i)) p->EnumObjects(onObject, &r, flags);
        return r;
    }
    long property(int i, bool set, uint32_t prop, uint8_t* data, uint32_t size) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputDevice8A* p = dev(i);
        if (!p) return DIERR_NOTINITIALIZED;
        // Only the predefined properties (MAKEDIPROP(n): a small number in place of a GUID's address)
        // whose structures are all 32-bit fields; DIPROP_APPDATA and the pointer-sized ones are not.
        if (prop == 0 || prop >= 0x10000 || prop == 22 /*DIPROP_APPDATA*/) return DIERR_UNSUPPORTED;
        auto* hdr = reinterpret_cast<DIPROPHEADER*>(data);
        if (hdr->dwHeaderSize != sizeof(DIPROPHEADER) || hdr->dwSize != size) return DIERR_INVALIDPARAM;
        const GUID& g = *reinterpret_cast<const GUID*>((uintptr_t)prop);
        if (set) {
            // a property such as the range is set before acquiring
            p->Unacquire();
            return p->SetProperty(g, hdr);
        }
        return p->GetProperty(g, hdr);
    }
    long acquire(int i, bool on) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputDevice8A* p = dev(i);
        if (!p) return DIERR_NOTINITIALIZED;
        return on ? p->Acquire() : p->Unacquire();
    }
    long poll(int i) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputDevice8A* p = dev(i);
        if (!p) return DIERR_NOTINITIALIZED;
        HRESULT r = p->Poll();
        if (r == DIERR_INPUTLOST || r == DIERR_NOTACQUIRED) { p->Acquire(); r = p->Poll(); }
        return r == DI_NOEFFECT ? DI_OK : r;   // (a controller without polling: its state is current)
    }
    long state(int i, uint8_t* buf, uint32_t size) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputDevice8A* p = dev(i);
        if (!p) return DIERR_NOTINITIALIZED;
        if (size != devs[i].dataSize) return DIERR_INVALIDPARAM;
        HRESULT r = p->GetDeviceState(size, buf);
        if (r == DIERR_INPUTLOST || r == DIERR_NOTACQUIRED) {
            p->Acquire();
            r = p->GetDeviceState(size, buf);
        }
        return r;
    }
};

}  // namespace

JoyProvider* makeDinputJoyProvider(void* nativeWindow) {
    if (std::getenv("SLRR_NO_JOYSTICK")) return nullptr;
    auto* p = new DinputJoy((HWND)nativeWindow);
    if (!p->di) { delete p; return nullptr; }
    return p;
}

}  // namespace x86
}  // namespace slrr

#else

namespace slrr { namespace x86 {
JoyProvider* makeDinputJoyProvider(void*) { return nullptr; }
} }

#endif
