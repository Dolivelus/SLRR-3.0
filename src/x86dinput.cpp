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
#include "steering.h"
#include "hshifter.h"

#if defined(_WIN32)
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <atomic>
#include <thread>

namespace slrr {
namespace x86 {
namespace {

struct Dev {
    GUID instance{}, product{};
    DWORD type = 0;
    std::string name, product_;
    IDirectInputDevice8A* dev = nullptr;
    uint32_t dataSize = 0;
    bool exclusive = false;         // force feedback needs the device to itself
    // The engine starts its effects when it opens the wheel, the spring at the full "FFB strength"
    // and centred, and moves them only while a car is driven. In the menus that held a strong wheel
    // in the middle - too stiff to turn far enough to bind it. So the effects start for real at
    // the first change the engine makes to one (a car is being driven); until then a start is kept.
    bool driving = false;
    std::vector<std::pair<int, std::pair<DWORD, DWORD>>> pending;   // effect, (iterations, flags)
    // what the log says about it (once each): the first reading, the axes and buttons that moved
    std::vector<uint8_t> first;
    uint32_t told = 0, failures = 0;
    // Axes turned over (lMin..lMax swapped): see flipAxes
    uint32_t flip = 0, decided = 0;
};
// an effect: its device, the effect, and what it was made with (an update that does not name its
// axes still has to say how many there are: DirectInput checks the condition and direction arrays
// against cAxes)
struct Eff { int dev = -1; IDirectInputEffect* fx = nullptr; const char* name = ""; std::vector<uint32_t> axes; bool noDirection = false;
             JoyEffect made; };   // what the engine made it with (the host's own changes start from it)

// A JoyEffect as DirectInput's own DIEFFECT, with the arrays it points into.
struct HostEff {
    DIEFFECT e;
    std::vector<DWORD> axes;
    std::vector<LONG> dir;
    DIENVELOPE env;
    std::vector<uint8_t> ts;
    explicit HostEff(const JoyEffect& p) {
        std::memset(&e, 0, sizeof e); std::memset(&env, 0, sizeof env);
        e.dwSize = sizeof(DIEFFECT);
        e.dwFlags = p.flags; e.dwDuration = p.duration; e.dwSamplePeriod = p.samplePeriod; e.dwGain = p.gain;
        e.dwTriggerButton = p.triggerButton; e.dwTriggerRepeatInterval = p.triggerRepeat; e.dwStartDelay = p.startDelay;
        axes.assign(p.axes.begin(), p.axes.end());
        dir.assign(p.direction.begin(), p.direction.end());
        e.cAxes = (DWORD)std::max(axes.size(), dir.size());
        if (axes.size() < e.cAxes) axes.resize(e.cAxes);
        e.rgdwAxes = axes.empty() ? nullptr : axes.data();
        e.rglDirection = dir.empty() ? nullptr : dir.data();
        if (p.envelope) {
            std::memcpy(&env, p.env, sizeof p.env);
            env.dwSize = sizeof(DIENVELOPE);
            e.lpEnvelope = &env;
        }
        ts = p.typeSpecific;
        e.cbTypeSpecificParams = (DWORD)ts.size();
        e.lpvTypeSpecificParams = ts.empty() ? nullptr : ts.data();
    }
};
const char* effectName(const uint8_t* g) {
    // the standard effects' GUIDs: 13541c20-8e33-11d0-9ad0-00a0c9a06e35 .. 13541c2b
    static const char* const k[] = {"constant force", "ramp", "square", "sine", "triangle", "sawtooth up",
                                    "sawtooth down", "spring", "damper", "inertia", "friction", "custom"};
    uint32_t d1; std::memcpy(&d1, g, 4);
    return d1 >= 0x13541c20 && d1 <= 0x13541c2b ? k[d1 - 0x13541c20] : "other";
}

struct DinputJoy : JoyProvider {
    IDirectInput8A* di = nullptr;
    HWND hwnd = nullptr;
    std::mutex mu;
    std::vector<Dev> devs;
    std::vector<Eff> effs;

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
    // The game is ending: the force thread stopped, every force to nothing, the devices given back
    // (so a wheel does not keep the last force or stiffness after the game is gone).
    void shutdown() override {
        ffbRun = false;
        if (ffbThread.joinable()) ffbThread.join();
        std::lock_guard<std::mutex> lk(mu);
        if (host.constant) { host.constant->Stop(); host.constant->Unload(); }
        if (host.damper) { host.damper->Stop(); host.damper->Unload(); }
        for (Eff& f : effs) if (f.fx) { f.fx->Stop(); f.fx->Unload(); }
        for (Dev& dv : devs) if (IDirectInputDevice8A* d = dv.dev) {
            d->SendForceFeedbackCommand(DISFFC_RESET);
            d->Unacquire();
        }
    }
    ~DinputJoy() override {
        ffbRun = false;
        if (ffbThread.joinable()) ffbThread.join();
        for (Eff& f : effs) if (f.fx) { f.fx->Stop(); f.fx->Release(); }
        if (host.constant) { host.constant->Stop(); host.constant->Release(); }
        if (host.damper) { host.damper->Stop(); host.damper->Release(); }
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
        if (FAILED(r)) std::fprintf(stderr, "[input] %s: data format refused (%08lx)\n", devs[i].name.c_str(), (unsigned long)r);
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
        // A wheel's force feedback is on its steering axis. The engine counts the axes marked as
        // actuators and, with more than one, makes its effects on all of them but changes them
        // with one direction only (Input_DiDevice_applyForceFeedback: cAxes 1), which DirectInput
        // refuses - the forces never changed, so none were felt. The PXN V10 marks X and Y; on a
        // wheel only the steering axis is offered as one, so the engine takes its wheel path.
        if ((devs[i].type & 0xff) == DI8DEVTYPE_DRIVING) {
            bool steering = false;
            for (JoyObject& o : r) {
                if (!(o.flags & DIDOI_FFACTUATOR)) continue;
                GUID g; std::memcpy(&g, o.guidType, 16);
                if (g == GUID_XAxis && !steering) steering = true;
                else o.flags &= ~(uint32_t)DIDOI_FFACTUATOR;
            }
        }
        if (flags & 3)   // the axes, in the log (once per device): what the game is offered
            for (const JoyObject& o : r) {
                DIPROPRANGE rg; std::memset(&rg, 0, sizeof rg);
                rg.diph.dwSize = sizeof rg; rg.diph.dwHeaderSize = sizeof(DIPROPHEADER);
                rg.diph.dwObj = o.ofs; rg.diph.dwHow = DIPH_BYOFFSET;
                const bool haveRange = devs[i].dev && SUCCEEDED(devs[i].dev->GetProperty(DIPROP_RANGE, &rg.diph));
                GUID g; std::memcpy(&g, o.guidType, 16);
                const char* kind = g == GUID_XAxis ? "X" : g == GUID_YAxis ? "Y" : g == GUID_ZAxis ? "Z" : g == GUID_RxAxis ? "Rx"
                                 : g == GUID_RyAxis ? "Ry" : g == GUID_RzAxis ? "Rz" : g == GUID_Slider ? "slider" : "other";
                std::fprintf(stderr, "[input] %s: axis \"%s\" (%s, native offset %u)%s, range %ld..%ld\n", devs[i].name.c_str(), o.name.c_str(),
                             kind, o.ofs, (o.flags & DIDOI_FFACTUATOR) ? " (force feedback)" : "",
                             haveRange ? rg.lMin : 0L, haveRange ? rg.lMax : -1L);
            }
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
        const HRESULT r = on ? p->Acquire() : p->Unacquire();
        if (on && FAILED(r)) std::fprintf(stderr, "[input] %s: not acquired (%08lx)\n", devs[i].name.c_str(), (unsigned long)r);
        return r;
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
        Dev& v = devs[i];
        HRESULT r = p->GetDeviceState(size, buf);
        if (r == DIERR_INPUTLOST || r == DIERR_NOTACQUIRED) {
            const HRESULT a = p->Acquire();
            r = p->GetDeviceState(size, buf);
            if (FAILED(r) && v.exclusive && a == DIERR_OTHERAPPHASPRIO) {
                // having it to itself (for force feedback) is refused: reading it matters more
                std::fprintf(stderr, "[input] %s: cannot have it to itself (%08lx): read without force feedback\n",
                             v.name.c_str(), (unsigned long)a);
                p->Unacquire();
                p->SetCooperativeLevel(hwnd, DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
                v.exclusive = false;
                p->Acquire();
                r = p->GetDeviceState(size, buf);
            }
        }
        if (FAILED(r)) {
            if (v.failures++ % 600 == 0)
                std::fprintf(stderr, "[input] %s: not read (%08lx, %u times)\n", v.name.c_str(), (unsigned long)r, v.failures);
            return r;
        }
        flipAxes(v, buf);
        tell(v, buf, size);
        slrr::hshift::deviceState(v.name, buf, size);   // an H-pattern shifter (hshifter.cpp)
        // the wheel: the device the game has to itself for force feedback (the PXN V10 calls itself a
        // joystick, not a driving device), or else a driving device
        if (v.exclusive || ((v.type & 0xff) == DI8DEVTYPE_DRIVING && host.dev < 0)) {
            steer::deviceAxis((32768.f - (float)((const LONG*)buf)[0]) / 32768.f);
            if (v.exclusive && steer::hostFfb()) startFfbThread(i);   // (it also calibrates, in the menus)
            if (v.exclusive && v.driving) playHost(i);
        }
        return r;
    }
    // The engine reads an axis as (0x8000 - raw) / 32768 and, when binding a control, takes an axis
    // as moved while it is at +0.25 or more: it expects pedals to rest at the top of the range
    // (raw 65535, -1), as the wheels of its day did. Some report released pedals and the axes they
    // do not use at raw 0 instead (the PXN V10: five axes and a slider at 0), which the engine sees
    // as six controls held down at once - no control could be bound, and a pedal would read as
    // pressed. An axis whose first real reading is at the bottom of its range is turned over, so it
    // rests where the engine expects. "First real": DirectInput answers every axis at exactly 32767
    // until the controller reports, so an axis is judged at its first other value, once: at the
    // bottom (within 1024) it is a pedal at rest and is turned over; anywhere else (a steering axis
    // in the middle, a pedal at the top) it is left alone for good. (It used to wait for an axis to
    // reach either end: a wheel centred at rest was then judged when it was first turned fully
    // left, and turned over - while the player was binding it.) SLRR_JOY_NOFLIP=1 leaves them all.
    void flipAxes(Dev& v, uint8_t* buf) {
        static const bool off = std::getenv("SLRR_JOY_NOFLIP") != nullptr;
        if (off) return;
        LONG* ax = (LONG*)buf;
        for (int k = 0; k < 8; ++k) {
            const uint32_t bit = 1u << k;
            if (!(v.decided & bit) && ax[k] != 32767) {
                v.decided |= bit;
                if (ax[k] <= 1024) {
                    v.flip |= bit;
                    static const char* const kAxis[8] = {"X", "Y", "Z", "Rx", "Ry", "Rz", "slider 0", "slider 1"};
                    std::fprintf(stderr, "[input] %s: axis %s rests at the bottom of its range: turned over\n", v.name.c_str(), kAxis[k]);
                }
            }
            if (v.flip & bit) ax[k] = 65535 - ax[k];
        }
    }
    // The log: the first reading of each controller, then each axis, POV and button the first
    // time it moves (so a log says whether the game sees the wheel turn and the pedals press).
    static void tell(Dev& v, const uint8_t* buf, uint32_t size) {
        if (v.first.empty()) {
            v.first.assign(buf, buf + size);
            const LONG* ax = (const LONG*)buf;
            std::fprintf(stderr, "[input] %s: read; axes %ld %ld %ld %ld %ld %ld %ld %ld\n", v.name.c_str(),
                         ax[0], ax[1], ax[2], ax[3], ax[4], ax[5], ax[6], ax[7]);
            return;
        }
        static const char* const kAxis[8] = {"X", "Y", "Z", "Rx", "Ry", "Rz", "slider 0", "slider 1"};
        const LONG* ax = (const LONG*)buf; const LONG* ax0 = (const LONG*)v.first.data();
        for (int k = 0; k < 8 && k < 32; ++k)
            if (!(v.told & (1u << k)) && std::labs(ax[k] - ax0[k]) > 1000) {
                v.told |= 1u << k;
                std::fprintf(stderr, "[input] %s: axis %s moves (%ld -> %ld)\n", v.name.c_str(), kAxis[k], ax0[k], ax[k]);
            }
        const DWORD* pov = (const DWORD*)(buf + 32);
        if (!(v.told & (1u << 8)) && pov[0] != ((const DWORD*)(v.first.data() + 32))[0]) {
            v.told |= 1u << 8;
            std::fprintf(stderr, "[input] %s: POV moves (%lu)\n", v.name.c_str(), (unsigned long)pov[0]);
        }
        const uint32_t nb = size == sizeof(DIJOYSTATE2) ? 128 : 32;
        for (uint32_t b = 0; b < nb && !(v.told & (1u << 9)); ++b)
            if ((buf[48 + b] & 0x80) && !(v.first[48 + b] & 0x80)) {
                v.told |= 1u << 9;   // (the first button pressed only)
                std::fprintf(stderr, "[input] %s: button %u pressed\n", v.name.c_str(), b);
            }
    }

    // ---- force feedback ----
    IDirectInputEffect* fx(int e) { return e >= 0 && e < (int)effs.size() ? effs[e].fx : nullptr; }
    int createEffect(int i, const uint8_t guid[16], const JoyEffect* p, long* hr) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputDevice8A* d = dev(i);
        if (!d) { *hr = DIERR_NOTINITIALIZED; return -1; }
        if (!std::strcmp(effectName(guid), "custom")) { *hr = DIERR_UNSUPPORTED; return -1; }   // (its data is behind a pointer)
        Dev& v = devs[i];
        if (!v.exclusive) {
            // effects play only for whoever has the device to itself: exclusive, in the background
            // too where the driver allows it, else while the window is in front
            d->Unacquire();
            HRESULT r = d->SetCooperativeLevel(hwnd, DISCL_EXCLUSIVE | DISCL_BACKGROUND);
            if (FAILED(r)) r = d->SetCooperativeLevel(hwnd, DISCL_EXCLUSIVE | DISCL_FOREGROUND);
            v.exclusive = SUCCEEDED(r);
            std::fprintf(stderr, "[input] force feedback on %s: %s\n", v.name.c_str(),
                         v.exclusive ? "the device is the game's" : "could not have the device to itself");
            d->Acquire();
        }
        GUID g; std::memcpy(&g, guid, 16);
        IDirectInputEffect* f = nullptr;
        HRESULT r;
        if (p) { HostEff h(*p); r = d->CreateEffect(g, &h.e, &f, nullptr); }
        else r = d->CreateEffect(g, nullptr, &f, nullptr);
        std::fprintf(stderr, "[input] %s effect: %s (%08lx)\n", effectName(guid), SUCCEEDED(r) && f ? "made" : "refused", (unsigned long)r);
        *hr = r;
        if (FAILED(r) || !f) return -1;
        Eff ne; ne.dev = i; ne.fx = f; ne.name = effectName(guid); if (p) { ne.axes = p->axes; ne.made = *p; }
        if (p && !p->direction.empty())
            std::fprintf(stderr, "[input] %s effect: %zu axes, direction %ld (%s), duration %lu\n", ne.name, p->axes.size(), (long)p->direction[0],
                         (p->flags & DIEFF_CARTESIAN) ? "cartesian" : (p->flags & DIEFF_POLAR) ? "polar" : "spherical", (unsigned long)p->duration);
        effs.push_back(ne);
        return (int)effs.size() - 1;
    }
    long effectSet(int e, const JoyEffect& p, uint32_t diep) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputEffect* f = fx(e);
        if (!f) return DIERR_NOTINITIALIZED;
        JoyEffect q = p;
        if (q.axes.empty() && q.direction.empty() && !effs[e].axes.empty()) q.axes = effs[e].axes;   // (the count it was made with)
        HostEff h(q);
        // Some wheels (the PXN V10) refuse a spring's direction (E_INVALIDARG for every change the
        // engine makes: offset, coefficients and direction together). A condition effect's
        // direction says nothing on one axis, so a refused change goes again without it, and the
        // effect keeps to what its device takes.
        if (effs[e].noDirection) diep &= ~(uint32_t)DIEP_DIRECTION;
        // With the host's force feedback (src/steering.cpp) the engine's spring is left at nothing:
        // the force comes from the constant-force effect instead.
        if (!std::strcmp(effs[e].name, "spring") && h.ts.size() >= 24 && hostPlaying(effs[e].dev)) {
            LONG* c = (LONG*)h.ts.data();
            c[0] = 0; c[1] = 0; c[2] = 0; c[5] = 0;
        }
        HRESULT r = f->SetParameters(&h.e, diep);
        if (r == E_INVALIDARG && (diep & DIEP_DIRECTION)) {
            const HRESULT r2 = f->SetParameters(&h.e, diep & ~(uint32_t)DIEP_DIRECTION);
            if (SUCCEEDED(r2)) {
                effs[e].noDirection = true;
                std::fprintf(stderr, "[input] %s effect: the device takes changes without a direction only; sent so from now on\n", effs[e].name);
                r = r2;
            }
        }
        // what the engine asks of the spring while a car is driven (offset = where the wheel is
        // pulled to, -10000..10000; coefficient = how hard), every 2 s for the first minute: whether
        // the pull moves (it follows the car's direction of travel) or the wheel only centres
        if (SUCCEEDED(r) && !std::strcmp(effs[e].name, "spring") && p.typeSpecific.size() >= 24) {
            static auto last = std::chrono::steady_clock::now();
            static int toldSpring = 0;
            const auto now = std::chrono::steady_clock::now();
            if (toldSpring < 30 && now - last >= std::chrono::seconds(2)) {
                last = now; ++toldSpring;
                const LONG* c = (const LONG*)p.typeSpecific.data();
                const LONG* sent = (const LONG*)h.ts.data();
                std::fprintf(stderr, "[input] spring: the engine asks pulled to %ld, coefficients %ld/%ld, saturation %lu/%lu, dead band %ld; sent coefficients %ld/%ld%s\n",
                             (long)c[0], (long)c[1], (long)c[2], (unsigned long)(DWORD)c[3], (unsigned long)(DWORD)c[4], (long)c[5],
                             (long)sent[1], (long)sent[2], sent[1] == 0 && c[1] != 0 ? " (the host's force plays instead)" : "");
            }
        }
        static int toldSet = 0;
        if (FAILED(r) && toldSet++ < 6)
            std::fprintf(stderr, "[input] force feedback change refused (%08lx): %s effect, what changes %03x, flags %x, %u axes, %zu directions, %zu bytes of parameters%s\n",
                         (unsigned long)r, effs[e].name, diep, p.flags, (unsigned)h.e.cAxes, p.direction.size(), p.typeSpecific.size(), p.envelope ? ", an envelope" : "");
        Dev& v = devs[effs[e].dev];
        if (!v.driving) {
            v.driving = true;
            std::fprintf(stderr, "[input] force feedback on %s starts (a car is driven)\n", v.name.c_str());
            for (const auto& ps : v.pending)
                if (IDirectInputEffect* g = fx(ps.first)) {
                    const HRESULT sr = g->Start(ps.second.first, ps.second.second);
                    if (FAILED(sr)) std::fprintf(stderr, "[input] force feedback effect %d not started (%08lx)\n", ps.first, (unsigned long)sr);
                }
            v.pending.clear();
        }
        return r;
    }
    // ---- the host's force feedback (src/steering.cpp), at every reading of the wheel ----
    // The host makes its own effects on the steering axis alone (X, pushing toward larger raw values
    // for a positive magnitude): the engine makes its effects on every axis marked as an actuator
    // (the PXN V10 marks X and Y) with a direction of (0, ...), which would push along Y.
    struct Host { int dev = -1; IDirectInputEffect* constant = nullptr; IDirectInputEffect* damper = nullptr;
                  LONG sent = 0; bool started = false, failed = false, playing = false; float damping = -1.f;
                  std::chrono::steady_clock::time_point at{};
                  // ffb_invert auto: which way the force pushes, measured with two nudges (probe())
                  int step = 0, tries = 0; float still = 0.f, n0 = 0.f, d1 = 0.f;
                  std::chrono::steady_clock::time_point since{}, waiting{}; };
    Host host;
    int autoInvert = -1;   // measured: 0 a positive magnitude pushes toward larger raw values, 1 the other way (kept across cars)
    IDirectInputEffect* makeHostEffect(IDirectInputDevice8A* d, REFGUID g, const void* ts, DWORD cb, const char* what) {
        DWORD axes[1] = {DIJOFS_X};
        LONG dir[1] = {1};
        DIEFFECT e;
        std::memset(&e, 0, sizeof e);
        e.dwSize = sizeof e;
        e.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
        e.dwDuration = INFINITE;
        e.dwGain = DI_FFNOMINALMAX;
        e.dwTriggerButton = DIEB_NOTRIGGER;
        e.cAxes = 1; e.rgdwAxes = axes; e.rglDirection = dir;
        e.cbTypeSpecificParams = cb; e.lpvTypeSpecificParams = const_cast<void*>(ts);
        IDirectInputEffect* f = nullptr;
        HRESULT r = d->CreateEffect(g, &e, &f, nullptr);
        if (SUCCEEDED(r) && f) r = f->Start(1, 0);
        std::fprintf(stderr, "[steer] the host's %s on the steering axis: %s (%08lx)\n", what, SUCCEEDED(r) && f ? "playing" : "refused", (unsigned long)r);
        if (FAILED(r) && f) { f->Release(); f = nullptr; }
        return f;
    }
    // The force is a stiff spring made in software: updated only when the engine reads the wheel
    // (once a frame, 60 fps) the wheel has moved on before the force follows, and it overshoots back
    // and forth. A thread of its own reads the wheel and updates the force every 2 ms instead.
    std::thread ffbThread;
    std::atomic<bool> ffbRun{false};
    void startFfbThread(int i) {
        if (ffbRun.exchange(true)) return;
        const uint32_t size = devs[i].dataSize;
        ffbThread = std::thread([this, i, size] {
            std::vector<uint8_t> buf(std::max<uint32_t>(size, 80));
            int reads = 0;
            auto since = std::chrono::steady_clock::now();
            while (ffbRun) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                std::lock_guard<std::mutex> lk(mu);
                IDirectInputDevice8A* p = dev(i);
                if (!p || !devs[i].exclusive) continue;
                p->Poll();
                if (FAILED(p->GetDeviceState(size, buf.data()))) continue;
                steer::deviceAxis((32768.f - (float)((const LONG*)buf.data())[0]) / 32768.f);
                playHost(i);
                ++reads;
                const auto now = std::chrono::steady_clock::now();
                if (reads == 2000 || (reads < 2000 && now - since > std::chrono::seconds(10))) {
                    std::fprintf(stderr, "[steer] the force thread: %d readings in %.1f s\n", reads,
                                 std::chrono::duration<float>(now - since).count());
                    reads = 2001;
                }
            }
        });
        std::fprintf(stderr, "[steer] the force follows the wheel every 2 ms (a thread of its own)\n");
    }
    // Whether the host plays the force now (then the engine's spring is sent at nothing).
    bool hostPlaying(int dev) const { return host.dev == dev && host.constant && host.playing; }
    // ffb_invert auto. Which way a constant force turns a wheel is the device's own (DirectInput
    // says a positive magnitude pushes toward larger raw values; not every driver agrees). Measured
    // in the menus, where nothing else pulls on the wheel (Delo: the same conditions every time):
    // the host waits for the wheel to be still for 0.4 s (hands off), nudges it one way (30 %, until
    // it has turned ~7 deg or 0.3 s), lets it settle, nudges it back, and takes the direction when
    // the two moves are opposite and clear. Held or turned meanwhile: again when it is still.
    // Driving before it is measured: DirectInput's convention until back in the menus.
    // Returns the force to play now, in raw-value direction.
    float probe(float n) {
        using namespace std::chrono;
        const auto now = steady_clock::now();
        constexpr float P = 0.3f, MOVE = 0.015f, CLEAR = 0.004f;
        Host& h = host;
        if (h.waiting == steady_clock::time_point{}) { h.waiting = h.since = now; h.still = n; }
        switch (h.step) {
        case 0:   // wait for the wheel to be still for 0.4 s
            if (std::fabs(n - h.still) > 0.003f) { h.still = n; h.since = now; }
            if (now - h.since >= milliseconds(400)) {
                h.n0 = n; h.since = now; h.step = 1;
                std::fprintf(stderr, "[steer] measuring which way the force turns the wheel (hands off for a second)\n");
                return P;
            }
            return 0.f;
        case 1:   // the first nudge, toward larger raw values
            if (std::fabs(n - h.n0) < MOVE && now - h.since < milliseconds(300)) return P;
            h.d1 = n - h.n0; h.since = now; h.step = 2;
            return 0.f;
        case 2:   // settle
            if (now - h.since < milliseconds(200)) return 0.f;
            h.n0 = n; h.since = now; h.step = 3;
            return -P;
        default: {  // the nudge back
            if (std::fabs(n - h.n0) < MOVE && now - h.since < milliseconds(300)) return -P;
            const float d2 = n - h.n0;
            if (std::fabs(h.d1) > CLEAR && std::fabs(d2) > CLEAR && h.d1 * d2 < 0) {
                // a positive magnitude moved n down (raw up): DirectInput's convention
                autoInvert = h.d1 < 0 ? 0 : 1;
                std::fprintf(stderr, "[steer] the force turns the wheel %s (moves %+.3f / %+.3f): %s\n",
                             autoInvert ? "the other way from DirectInput's convention" : "as DirectInput says",
                             h.d1, d2, autoInvert ? "turned over" : "as it is");
            } else {
                if (h.tries++ < 3)
                    std::fprintf(stderr, "[steer] the nudges were not clear (moves %+.3f / %+.3f): again when the wheel is still\n", h.d1, d2);
                h.step = 0; h.still = n; h.since = now;
            }
            return 0.f;
        }
        }
    }
    void playHost(int i) {
        const steer::Output o = steer::output();
        if (!o.on || host.failed) return;
        const bool calibrate = o.invertAuto && autoInvert < 0 && !o.driving;
        if (host.dev != i || !host.constant) {
            IDirectInputDevice8A* d = dev(i);
            if (!d) return;
            if (!o.driving && !calibrate) return;   // made to calibrate in the menus, or once a car is driven
            host = Host();
            host.dev = i;
            const LONG zero = 0;
            host.constant = makeHostEffect(d, GUID_ConstantForce, &zero, sizeof zero, "constant force");
            if (!host.constant) { host.failed = true; std::fprintf(stderr, "[steer] no force feedback from the tyres: the engine's spring stays\n"); return; }
            const LONG cond[6] = {0, 0, 0, 10000, 10000, 0};
            host.damper = makeHostEffect(d, GUID_Damper, cond, sizeof cond, "damper");
            host.started = true;
        }
        host.playing = o.driving;
        float f;
        bool probing = false;
        if (calibrate) { f = probe(o.wheel); probing = true; }
        else {
            if (host.step) { host.step = 0; host.waiting = {}; }   // (a measurement cut off by driving starts over)
            const bool inv = o.invertAuto ? autoInvert == 1 : o.invert;
            // n = (32768 - raw) / 32768: a force toward larger n pushes toward smaller raw values
            f = o.driving ? -o.force * (inv ? -1.f : 1.f) : 0.f;
        }
        const LONG mag = (LONG)std::lround(std::max(-1.f, std::min(1.f, f)) * 10000.f);
        const auto now = std::chrono::steady_clock::now();
        const bool due = mag != host.sent && now - host.at >= std::chrono::milliseconds(3);
        if (due) {
            DICONSTANTFORCE cf = {mag};
            DIEFFECT e;
            std::memset(&e, 0, sizeof e);
            e.dwSize = sizeof e;
            e.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
            e.cbTypeSpecificParams = sizeof cf; e.lpvTypeSpecificParams = &cf;
            HRESULT r = host.constant->SetParameters(&e, DIEP_TYPESPECIFICPARAMS);
            if (r == DIERR_NOTEXCLUSIVEACQUIRED || r == DIERR_INPUTLOST) {   // (re-acquired: start it again)
                host.constant->Start(1, 0);
                r = host.constant->SetParameters(&e, DIEP_TYPESPECIFICPARAMS);
            }
            if (SUCCEEDED(r)) { host.sent = mag; host.at = now; }
            else {
                static int toldFail = 0;
                if (toldFail++ < 4) std::fprintf(stderr, "[steer] constant force refused (%08lx)\n", (unsigned long)r);
            }
        }
        const float damp = o.driving && !probing ? o.damping : 0.f;   // (free to move while it is nudged)
        if (host.damper && std::fabs(damp - host.damping) > 0.01f) {
            const LONG c = (LONG)std::lround(damp * 10000.f);
            DICONDITION cond = {0, c, c, 10000, 10000, 0};
            DIEFFECT e;
            std::memset(&e, 0, sizeof e);
            e.dwSize = sizeof e;
            e.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
            e.cbTypeSpecificParams = sizeof cond; e.lpvTypeSpecificParams = &cond;
            const HRESULT r = host.damper->SetParameters(&e, DIEP_TYPESPECIFICPARAMS);
            host.damping = damp;
            static int toldDamp = 0;
            if (toldDamp++ < 6) std::fprintf(stderr, "[steer] damper %.2f (%08lx)\n", damp, (unsigned long)r);
        }
    }
    long effectStart(int e, uint32_t iterations, uint32_t flags) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputEffect* f = fx(e);
        if (!f) return DIERR_NOTINITIALIZED;
        Dev& v = devs[effs[e].dev];
        if (!v.driving) {   // kept until a car is driven (see Dev::driving)
            for (auto& ps : v.pending) if (ps.first == e) { ps.second = {iterations, flags}; return DI_OK; }
            v.pending.push_back({e, {iterations, flags}});
            return DI_OK;
        }
        return f->Start(iterations, flags);
    }
    long effectStop(int e) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputEffect* f = fx(e);
        return f ? f->Stop() : DIERR_NOTINITIALIZED;
    }
    long effectStatus(int e, uint32_t* st) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputEffect* f = fx(e);
        if (!f) return DIERR_NOTINITIALIZED;
        DWORD s = 0; const HRESULT r = f->GetEffectStatus(&s); *st = s; return r;
    }
    long effectLoad(int e, bool load) override {
        std::lock_guard<std::mutex> lk(mu);
        IDirectInputEffect* f = fx(e);
        if (!f) return DIERR_NOTINITIALIZED;
        return load ? f->Download() : f->Unload();
    }
    void effectRelease(int e) override {
        std::lock_guard<std::mutex> lk(mu);
        if (IDirectInputEffect* f = fx(e)) { f->Stop(); f->Release(); effs[e].fx = nullptr; }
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
#if defined(__ANDROID__)
JoyProvider* makeAndroidJoyProvider();   // androidmain.cpp: the phone's game controller
JoyProvider* makeDinputJoyProvider(void*) { return makeAndroidJoyProvider(); }
#else
JoyProvider* makeDinputJoyProvider(void*) { return nullptr; }
#endif
} }

#endif
