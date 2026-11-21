// The input devices, as java.io.Input sees them.
//
// The scripts' whole view of input is four natives:
//
//     Input.getDeviceName(i)        the device list, null past the end
//     Input.activeAxis(device)      the axis or button being moved now, or -1
//     Input.getAxis(device, axis)   its value, -1 .. 1
//     Input.axisName(device, axis)  what to call it on the bindings screen
//
// and a binding is (control, device, axis, from_min, from_max, to_min,
// to_max). Device 0 is the keyboard (axis = DirectInput scan code, the
// RCDIK_* constants), device 1 the mouse, and everything after that is a
// game controller. The original reads them with DirectInput; so does this,
// on Windows. Elsewhere the list is the keyboard and the mouse.
//
// Controller axis numbering is the order of DirectInput's own joystick
// state: X, Y, Z, Rx, Ry, Rz, slider 0, slider 1 = 0..7, then the 32 buttons
// = 8..39, then the first hat as four buttons (up, right, down, left) =
// 40..43. The mouse's numbering in the shipped control set (0, 1, 2 = the
// axes, 3, 4 = buttons) is the same idea, which is the evidence for it; no
// engine-written controller binding was available to check it against.
#include "hostinput.h"
#include "window.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#endif

namespace slrr {

namespace {

constexpr int kPadAxes = 8, kPadButtons = 32, kPadHat = 4;
constexpr int kPadTotal = kPadAxes + kPadButtons + kPadHat;

struct Pad {
    std::string name;
    float now[kPadTotal] = {0};
    float rest[kPadTotal] = {0};      // where each axis sits untouched
    bool  haveRest = false;
#if defined(_WIN32)
    IDirectInputDevice8A* dev = nullptr;
#endif
};

struct State {
    Window* win = nullptr;
    std::vector<Pad> pads;
    bool tried = false;
#if defined(_WIN32)
    IDirectInput8A* di = nullptr;
#endif
};
State& st() { static State s; return s; }

#if defined(_WIN32)
BOOL CALLBACK onDevice(const DIDEVICEINSTANCEA* inst, void*) {
    State& s = st();
    IDirectInputDevice8A* dev = nullptr;
    if (FAILED(s.di->CreateDevice(inst->guidInstance, &dev, nullptr)) || !dev)
        return DIENUM_CONTINUE;
    if (FAILED(dev->SetDataFormat(&c_dfDIJoystick))) { dev->Release(); return DIENUM_CONTINUE; }
    // Background, so a wheel keeps reporting while the window is being
    // clicked on; non-exclusive, so nothing else loses it.
    dev->SetCooperativeLevel((HWND)(uintptr_t)(s.win ? s.win->nativeWindow() : 0),
                             DISCL_BACKGROUND | DISCL_NONEXCLUSIVE);
    // Every axis to -1000 .. 1000.
    DIPROPRANGE range;
    range.diph.dwSize = sizeof(DIPROPRANGE);
    range.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    range.diph.dwHow = DIPH_DEVICE;
    range.diph.dwObj = 0;
    range.lMin = -1000; range.lMax = 1000;
    dev->SetProperty(DIPROP_RANGE, &range.diph);
    dev->Acquire();
    Pad p;
    p.name = inst->tszProductName;
    p.dev = dev;
    s.pads.push_back(p);
    return s.pads.size() < 8 ? DIENUM_CONTINUE : DIENUM_STOP;
}

void openPads() {
    State& s = st();
    if (FAILED(DirectInput8Create(GetModuleHandleA(nullptr), DIRECTINPUT_VERSION,
                                  IID_IDirectInput8A, (void**)&s.di, nullptr)) || !s.di) {
        std::printf("[input] DirectInput is not available; keyboard and mouse only\n");
        return;
    }
    s.di->EnumDevices(DI8DEVCLASS_GAMECTRL, onDevice, nullptr, DIEDFL_ATTACHEDONLY);
    for (size_t i = 0; i < s.pads.size(); i++)
        std::printf("[input] device %zu: %s\n", i + 2, s.pads[i].name.c_str());
    if (s.pads.empty()) std::printf("[input] no game controllers attached\n");
}

void pollPad(Pad& p) {
    if (!p.dev) return;
    DIJOYSTATE js;
    std::memset(&js, 0, sizeof js);
    if (FAILED(p.dev->Poll())) { p.dev->Acquire(); p.dev->Poll(); }
    if (FAILED(p.dev->GetDeviceState(sizeof js, &js))) {
        p.dev->Acquire();
        return;
    }
    const LONG ax[kPadAxes] = {js.lX, js.lY, js.lZ, js.lRx, js.lRy, js.lRz,
                               js.rglSlider[0], js.rglSlider[1]};
    for (int k = 0; k < kPadAxes; k++) p.now[k] = (float)ax[k] / 1000.f;
    for (int k = 0; k < kPadButtons; k++)
        p.now[kPadAxes + k] = (js.rgbButtons[k] & 0x80) ? 1.f : 0.f;
    // The hat: hundredths of a degree clockwise from up, or -1 centred.
    const DWORD pov = js.rgdwPOV[0];
    const bool centred = (LOWORD(pov) == 0xFFFF);
    for (int k = 0; k < kPadHat; k++) {
        bool on = false;
        if (!centred) {
            const float deg = (float)pov / 100.f;
            float d = std::fabs(deg - 90.f * k);
            if (d > 180.f) d = 360.f - d;
            on = d <= 45.f;
        }
        p.now[kPadAxes + kPadButtons + k] = on ? 1.f : 0.f;
    }
    if (!p.haveRest) {
        for (int k = 0; k < kPadTotal; k++) p.rest[k] = p.now[k];
        p.haveRest = true;
    }
}
#endif

const char* dikName(int k) {
    // The keys a control set is likely to name; the rest go by number.
    switch (k) {
        case 1: return "ESC";      case 14: return "BACKSPACE"; case 15: return "TAB";
        case 28: return "ENTER";   case 29: return "L CTRL";    case 42: return "L SHIFT";
        case 54: return "R SHIFT"; case 56: return "L ALT";     case 57: return "SPACE";
        case 157: return "R CTRL"; case 184: return "R ALT";
        case 200: return "UP";     case 208: return "DOWN";     case 203: return "LEFT";
        case 205: return "RIGHT";  case 199: return "HOME";     case 207: return "END";
        case 201: return "PAGE UP"; case 209: return "PAGE DOWN";
        case 210: return "INSERT"; case 211: return "DELETE";
        default: return nullptr;
    }
}

} // namespace

void hostInputAttach(Window* w) {
    State& s = st();
    s.win = w;
    if (!w || s.tried) return;
    s.tried = true;
#if defined(_WIN32)
    openPads();
#endif
}

bool hostInputLive() { return st().win != nullptr; }
bool hostInputCenterCursor() { return st().win && st().win->centerCursor(); }

void hostInputPoll() {
#if defined(_WIN32)
    for (Pad& p : st().pads) pollPad(p);
#endif
}

int hostInputDevices() { return 2 + (int)st().pads.size(); }

std::string hostInputDeviceName(int d) {
    if (d == 0) return "SysKeyboard";
    if (d == 1) return "SysMouse";
    const State& s = st();
    if (d >= 2 && (size_t)(d - 2) < s.pads.size()) return s.pads[(size_t)(d - 2)].name;
    return std::string();
}

float hostInputAxis(int d, int a) {
    const State& s = st();
    if (a < 0) return 0.f;                       // (1, -n) sets mouse sensitivity
    if (d == 0) return (s.win && s.win->heldDik(a)) ? 1.f : 0.f;
    if (d == 1) return 0.f;
    if (d >= 2 && (size_t)(d - 2) < s.pads.size() && a < kPadTotal)
        return s.pads[(size_t)(d - 2)].now[a];
    return 0.f;
}

int hostInputActive(int d) {
    const State& s = st();
    if (d == 0) {
        if (!s.win) return -1;
        for (int k = 1; k < 256; k++) if (s.win->heldDik(k)) return k;
        return -1;
    }
    if (d >= 2 && (size_t)(d - 2) < s.pads.size()) {
        const Pad& p = s.pads[(size_t)(d - 2)];
        if (!p.haveRest) return -1;
        // A button first: pressing one is unambiguous. Then the axis that
        // has moved furthest from where it rests (a pedal rests at an end,
        // not at zero).
        for (int k = kPadAxes; k < kPadTotal; k++) if (p.now[k] > 0.5f) return k;
        int best = -1; float bestD = 0.5f;
        for (int k = 0; k < kPadAxes; k++) {
            const float dlt = std::fabs(p.now[k] - p.rest[k]);
            if (dlt > bestD) { bestD = dlt; best = k; }
        }
        return best;
    }
    return -1;
}

std::string hostInputAxisName(int d, int a) {
    char buf[48];
    if (d == 0) {
        if (const char* n = dikName(a)) return n;
        // Letters, digits and F-keys by their scan codes.
        static const char* row1 = "1234567890";          // 2..11
        static const char* row2 = "QWERTYUIOP";          // 16..25
        static const char* row3 = "ASDFGHJKL";           // 30..38
        static const char* row4 = "ZXCVBNM";             // 44..50
        if (a >= 2 && a <= 11)  { buf[0] = row1[a - 2];  buf[1] = 0; return buf; }
        if (a >= 16 && a <= 25) { buf[0] = row2[a - 16]; buf[1] = 0; return buf; }
        if (a >= 30 && a <= 38) { buf[0] = row3[a - 30]; buf[1] = 0; return buf; }
        if (a >= 44 && a <= 50) { buf[0] = row4[a - 44]; buf[1] = 0; return buf; }
        if (a >= 59 && a <= 68) { std::snprintf(buf, sizeof buf, "F%d", a - 58); return buf; }
        if (a >= 71 && a <= 83) {
            static const char* np[] = {"NUM 7", "NUM 8", "NUM 9", "NUM -", "NUM 4", "NUM 5", "NUM 6",
                                       "NUM +", "NUM 1", "NUM 2", "NUM 3", "NUM 0", "NUM ."};
            return np[a - 71];
        }
        std::snprintf(buf, sizeof buf, "key %d", a);
        return buf;
    }
    if (d == 1) {
        static const char* m[] = {"mouse X", "mouse Y", "mouse wheel", "mouse button 1", "mouse button 2",
                                  "mouse button 3", "mouse button 4"};
        if (a >= 0 && a < 7) return m[a];
        std::snprintf(buf, sizeof buf, "mouse %d", a);
        return buf;
    }
    static const char* ax[kPadAxes] = {"X axis", "Y axis", "Z axis", "X rotation", "Y rotation",
                                       "Z rotation", "slider 1", "slider 2"};
    if (a >= 0 && a < kPadAxes) return ax[a];
    if (a < kPadAxes + kPadButtons) { std::snprintf(buf, sizeof buf, "button %d", a - kPadAxes + 1); return buf; }
    static const char* hat[kPadHat] = {"hat up", "hat right", "hat down", "hat left"};
    if (a < kPadTotal) return hat[a - kPadAxes - kPadButtons];
    std::snprintf(buf, sizeof buf, "axis %d", a);
    return buf;
}

} // namespace slrr
