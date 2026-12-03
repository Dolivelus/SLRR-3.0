// A game controller on Android, for the engine: the pad as a DirectInput joystick (x86com's
// JoyProvider), as a wheel or pad is on Windows. Included by androidmain.cpp.
//
// The engine binds its controls from the joystick's state (Input_activeAxis: an axis counts as
// moved at +0.25 or more of (0x8000 - raw) / 32768, a button when pressed). Before this the pad's
// buttons were sent as keyboard keys (the shoulders as Ctrl and Shift, A Enter, B Escape) and its
// sticks, triggers and hat were not sent at all, so they could not be bound.
//
// What the engine sees (DIJOYSTATE / DIJOYSTATE2 offsets, DirectInput's own conventions):
//   X, Y    the left stick (left and up are the low end of the range, as DirectInput's)
//   Z, Rz   the right stick
//   Rx, Ry  the left and right triggers, resting at the top of the range and going down as they
//           are pressed - where the engine expects a pedal to rest
//   POV 0   the D-pad (from its keys or the hat axes)
//   buttons 0 A, 1 B, 2 X, 3 Y, 4 L1, 5 R1, 6 L2, 7 R2, 8 Select, 9 Start, 10 left stick,
//           11 right stick, 12-15 the D-pad up, down, left, right
// (L2 and R2 as buttons only on a pad without trigger axes, so a trigger binds as an axis.)
#include "x86com.h"
#include <jni.h>
#include <android/input.h>

namespace {

struct PadState {
    std::mutex mu;
    float ax[6] = {0, 0, 0, 0, 0, 0};    // lx, ly, rx, ry, lt, rt (sticks -1..1, triggers 0..1)
    float hatX = 0, hatY = 0;
    uint32_t buttons = 0;
    bool seen = false, triggerAxes = false;
    std::string name;
} g_pad;

// the key of a pad button, or -1
int padButton(int32_t kc) {
    switch (kc) {
        case AKEYCODE_BUTTON_A: return 0;
        case AKEYCODE_BUTTON_B: return 1;
        case AKEYCODE_BUTTON_X: return 2;
        case AKEYCODE_BUTTON_Y: return 3;
        case AKEYCODE_BUTTON_L1: return 4;
        case AKEYCODE_BUTTON_R1: return 5;
        case AKEYCODE_BUTTON_L2: return 6;
        case AKEYCODE_BUTTON_R2: return 7;
        case AKEYCODE_BUTTON_SELECT: return 8;
        case AKEYCODE_BUTTON_START: case AKEYCODE_BUTTON_MODE: return 9;
        case AKEYCODE_BUTTON_THUMBL: return 10;
        case AKEYCODE_BUTTON_THUMBR: return 11;
        case AKEYCODE_DPAD_UP: return 12;
        case AKEYCODE_DPAD_DOWN: return 13;
        case AKEYCODE_DPAD_LEFT: return 14;
        case AKEYCODE_DPAD_RIGHT: return 15;
        default: return -1;
    }
}
bool fromPad(AInputEvent* ev) {
    const int32_t src = AInputEvent_getSource(ev);
    return (src & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (src & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK;
}
// (the activity's thread) a pad's key: true if it was the pad's
bool padKey(AInputEvent* ev) {
    if (!fromPad(ev)) return false;
    const int b = padButton(AKeyEvent_getKeyCode(ev));
    if (b < 0) return false;
    const int32_t a = AKeyEvent_getAction(ev);
    if (a == AKEY_EVENT_ACTION_MULTIPLE) return true;
    std::lock_guard<std::mutex> lk(g_pad.mu);
    g_pad.seen = true;
    if (a == AKEY_EVENT_ACTION_DOWN) g_pad.buttons |= 1u << b; else g_pad.buttons &= ~(1u << b);
    return true;
}
// (the activity's thread) a pad's sticks, triggers and hat: true if it was the pad's
bool padMotion(AInputEvent* ev) {
    if ((AInputEvent_getSource(ev) & AINPUT_SOURCE_JOYSTICK) != AINPUT_SOURCE_JOYSTICK) return false;
    auto axis = [&](int32_t a) { return AMotionEvent_getAxisValue(ev, a, 0); };
    std::lock_guard<std::mutex> lk(g_pad.mu);
    g_pad.seen = true;
    g_pad.ax[0] = axis(AMOTION_EVENT_AXIS_X);
    g_pad.ax[1] = axis(AMOTION_EVENT_AXIS_Y);
    g_pad.ax[2] = axis(AMOTION_EVENT_AXIS_Z);
    g_pad.ax[3] = axis(AMOTION_EVENT_AXIS_RZ);
    // (some pads give the triggers as LTRIGGER/RTRIGGER, some as BRAKE/GAS, some as both)
    const float lt = std::max(axis(AMOTION_EVENT_AXIS_LTRIGGER), axis(AMOTION_EVENT_AXIS_BRAKE));
    const float rt = std::max(axis(AMOTION_EVENT_AXIS_RTRIGGER), axis(AMOTION_EVENT_AXIS_GAS));
    if (lt > 0.01f || rt > 0.01f) g_pad.triggerAxes = true;
    g_pad.ax[4] = lt; g_pad.ax[5] = rt;
    g_pad.hatX = axis(AMOTION_EVENT_AXIS_HAT_X);
    g_pad.hatY = axis(AMOTION_EVENT_AXIS_HAT_Y);
    return true;
}

// The pads connected now (InputDevice through JNI), so the game finds one before it is touched
std::vector<std::string> listPads() {
    std::vector<std::string> names;
    if (!g_app || !g_app->activity || !g_app->activity->vm) return names;
    JavaVM* vm = g_app->activity->vm;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return names;
        attached = true;
    }
    if (jclass cls = env->FindClass("android/view/InputDevice")) {
        jmethodID ids = env->GetStaticMethodID(cls, "getDeviceIds", "()[I");
        jmethodID get = env->GetStaticMethodID(cls, "getDevice", "(I)Landroid/view/InputDevice;");
        jmethodID sources = env->GetMethodID(cls, "getSources", "()I");
        jmethodID name = env->GetMethodID(cls, "getName", "()Ljava/lang/String;");
        if (ids && get && sources && name) {
            if (jintArray arr = (jintArray)env->CallStaticObjectMethod(cls, ids)) {
                const jsize n = env->GetArrayLength(arr);
                std::vector<jint> v((size_t)n);
                env->GetIntArrayRegion(arr, 0, n, v.data());
                for (jint id : v) {
                    jobject d = env->CallStaticObjectMethod(cls, get, id);
                    if (!d) continue;
                    const jint s = env->CallIntMethod(d, sources);
                    if ((s & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD || (s & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) {
                        std::string nm = "Gamepad";
                        if (jstring js = (jstring)env->CallObjectMethod(d, name)) {
                            if (const char* c = env->GetStringUTFChars(js, nullptr)) { nm = c; env->ReleaseStringUTFChars(js, c); }
                            env->DeleteLocalRef(js);
                        }
                        names.push_back(nm);
                    }
                    env->DeleteLocalRef(d);
                }
                env->DeleteLocalRef(arr);
            }
        }
        env->DeleteLocalRef(cls);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (attached) vm->DetachCurrentThread();
    return names;
}

const uint8_t kGuidTail[8] = {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00};
void guidOf(uint8_t g[16], uint32_t d1) {   // DirectInput's object GUIDs: A36D02xx-C9F3-11CF-BFC7-444553540000
    std::memcpy(g, &d1, 4);
    const uint16_t d2 = 0xC9F3, d3 = 0x11CF;
    std::memcpy(g + 4, &d2, 2); std::memcpy(g + 6, &d3, 2); std::memcpy(g + 8, kGuidTail, 8);
}

struct AndroidPad : slrr::x86::JoyProvider {
    std::string name;
    uint32_t dataSize = 80;
    int32_t lo[8], hi[8];
    uint32_t dead[8] = {0};
    bool told = false;
    int lastSaid = -1;
    explicit AndroidPad(std::string n) : name(std::move(n)) { for (int k = 0; k < 8; ++k) { lo[k] = 0; hi[k] = 65535; } }

    std::vector<slrr::x86::JoyInfo> devices() override {
        // connected now, or used since the start (asked each time the game looks)
        const std::vector<std::string> pads = listPads();
        bool seen; { std::lock_guard<std::mutex> lk(g_pad.mu); seen = g_pad.seen; }
        if (pads.empty() && !seen) {
            if (lastSaid != 0) { lastSaid = 0; std::fprintf(stderr, "[input] no game controller connected\n"); }
            return {};
        }
        if (!pads.empty()) name = pads[0];
        if (lastSaid != 1) {
            lastSaid = 1;
            std::fprintf(stderr, "[input] controller: %s (as a DirectInput pad: sticks X/Y and Z/Rz, triggers Rx/Ry, D-pad as POV and buttons 12-15)\n", name.c_str());
        }
        slrr::x86::JoyInfo j;
        // a GUID of its own (the engine keeps bindings by device)
        const uint32_t a = 0x534c5252u;   // "SLRR"
        std::memcpy(j.guidInstance, &a, 4); j.guidInstance[4] = 1;
        std::memcpy(j.guidProduct, &a, 4); j.guidProduct[4] = 2;
        j.devType = 0x0215;   // DI8DEVTYPE_GAMEPAD, standard
        j.name = name; j.product = name;
        return {j};
    }
    long open(int, uint32_t size) override {
        if (size != 80 && size != 272) return (long)0x80070057;   // DIERR_INVALIDPARAM
        dataSize = size;
        return 0;
    }
    long caps(int, uint32_t* flags, uint32_t* devType, uint32_t* axes, uint32_t* buttons, uint32_t* povs) override {
        *flags = 1 | 4;   // DIDC_ATTACHED | DIDC_EMULATED (no force feedback)
        *devType = 0x0215; *axes = 6; *buttons = 16; *povs = 1;
        return 0;
    }
    std::vector<slrr::x86::JoyObject> objects(int, uint32_t flags) override {
        std::vector<slrr::x86::JoyObject> r;
        const bool all = flags == 0;
        if (all || (flags & 3)) {
            static const struct { uint32_t guid, ofs; const char* name; } kAx[6] = {
                {0xA36D02E0, 0, "Left stick X"}, {0xA36D02E1, 4, "Left stick Y"}, {0xA36D02E2, 8, "Right stick X"},
                {0xA36D02F4, 12, "Left trigger"}, {0xA36D02F5, 16, "Right trigger"}, {0xA36D02E3, 20, "Right stick Y"}};
            for (int k = 0; k < 6; ++k) {
                slrr::x86::JoyObject o; guidOf(o.guidType, kAx[k].guid);
                o.ofs = kAx[k].ofs; o.type = 2u | ((uint32_t)k << 8); o.flags = 0x100; o.name = kAx[k].name;   // DIDFT_ABSAXIS, DIDOI_ASPECTPOSITION
                o.usagePage = 1; o.usage = (uint16_t)(0x30 + k);
                r.push_back(o);
            }
        }
        if (all || (flags & 0x10)) {
            slrr::x86::JoyObject o; guidOf(o.guidType, 0xA36D02F2);
            o.ofs = 32; o.type = 0x10; o.name = "D-pad"; o.usagePage = 1; o.usage = 0x39;
            r.push_back(o);
        }
        if (all || (flags & 0xC)) {
            static const char* const kB[16] = {"A", "B", "X", "Y", "L1", "R1", "L2", "R2", "Select", "Start", "Left stick", "Right stick",
                                               "D-pad up", "D-pad down", "D-pad left", "D-pad right"};
            for (int b = 0; b < 16; ++b) {
                slrr::x86::JoyObject o; guidOf(o.guidType, 0xA36D02F0);
                o.ofs = 48u + (uint32_t)b; o.type = 0xCu | ((uint32_t)b << 8); o.name = kB[b]; o.usagePage = 9; o.usage = (uint16_t)(b + 1);
                r.push_back(o);
            }
        }
        return r;
    }
    // which axes a property header names: all (DIPH_DEVICE), or one by its offset
    int axesOf(const uint8_t* data, int out[8]) {
        uint32_t obj, how; std::memcpy(&obj, data + 8, 4); std::memcpy(&how, data + 12, 4);
        int n = 0;
        if (how == 0) { for (int k = 0; k < 8; ++k) out[n++] = k; }
        else if (how == 1 && obj < 32 && obj % 4 == 0) out[n++] = (int)(obj / 4);
        else if (how == 2) { const int k = (int)((obj >> 8) & 0xffff); if (k < 8) out[n++] = k; }
        return n;
    }
    long property(int, bool set, uint32_t prop, uint8_t* data, uint32_t size) override {
        int ks[8]; const int n = axesOf(data, ks);
        if (prop == 4 && size >= 24) {   // DIPROP_RANGE
            if (set) { int32_t a, b; std::memcpy(&a, data + 16, 4); std::memcpy(&b, data + 20, 4); for (int i = 0; i < n; ++i) { lo[ks[i]] = a; hi[ks[i]] = b; } return 0; }
            if (!n) return (long)0x80070057;
            std::memcpy(data + 16, &lo[ks[0]], 4); std::memcpy(data + 20, &hi[ks[0]], 4);
            return 0;
        }
        if (prop == 5 && size >= 20) {   // DIPROP_DEADZONE (0-10000)
            if (set) { uint32_t d; std::memcpy(&d, data + 16, 4); for (int i = 0; i < n; ++i) dead[ks[i]] = std::min<uint32_t>(d, 10000); return 0; }
            if (!n) return (long)0x80070057;
            std::memcpy(data + 16, &dead[ks[0]], 4);
            return 0;
        }
        return set ? 0 : (long)0x80004001;   // (others: taken / E_NOTIMPL)
    }
    long acquire(int, bool) override { return 0; }
    long poll(int) override { return 0; }
    long state(int, uint8_t* buf, uint32_t size) override {
        if (size != dataSize) return (long)0x80070057;
        float ax[6], hx, hy; uint32_t btn; bool trig;
        {
            std::lock_guard<std::mutex> lk(g_pad.mu);
            std::memcpy(ax, g_pad.ax, sizeof ax); hx = g_pad.hatX; hy = g_pad.hatY; btn = g_pad.buttons; trig = g_pad.triggerAxes;
        }
        std::memset(buf, 0, size);
        // -1..1 into the axis's range, with its dead zone
        auto put = [&](int k, float v) {
            const float dz = dead[k] / 10000.f;
            if (std::fabs(v) < dz) v = 0; else if (dz > 0) v = (v > 0 ? v - dz : v + dz) / (1 - dz);
            v = std::max(-1.f, std::min(1.f, v));
            const int32_t r = lo[k] + (int32_t)std::lround((v + 1) * 0.5 * ((double)hi[k] - lo[k]));
            std::memcpy(buf + 4 * k, &r, 4);
        };
        put(0, ax[0]); put(1, ax[1]); put(2, ax[2]); put(5, ax[3]);
        put(3, 1 - 2 * ax[4]); put(4, 1 - 2 * ax[5]);   // the triggers: at rest the top of the range
        put(6, 0); put(7, 0);                            // (no sliders: in the middle, not held)
        // the D-pad: its keys or its hat
        const bool up = (btn >> 12 & 1) || hy < -0.5f, down = (btn >> 13 & 1) || hy > 0.5f;
        const bool left = (btn >> 14 & 1) || hx < -0.5f, right = (btn >> 15 & 1) || hx > 0.5f;
        uint32_t pov = 0xffffffffu;
        if (up && right) pov = 4500; else if (right && down) pov = 13500; else if (down && left) pov = 22500; else if (left && up) pov = 31500;
        else if (up) pov = 0; else if (right) pov = 9000; else if (down) pov = 18000; else if (left) pov = 27000;
        for (int p = 0; p < 4; ++p) { const uint32_t v = p == 0 ? pov : 0xffffffffu; std::memcpy(buf + 32 + 4 * p, &v, 4); }
        if (up) btn |= 1u << 12;
        if (down) btn |= 1u << 13;
        if (left) btn |= 1u << 14;
        if (right) btn |= 1u << 15;
        if (trig) btn &= ~((1u << 6) | (1u << 7));   // (a trigger binds as its axis)
        for (int b = 0; b < 16; ++b) buf[48 + b] = (btn >> b & 1) ? 0x80 : 0;
        if (!told) { told = true; std::fprintf(stderr, "[input] %s: read by the game\n", name.c_str()); }
        return 0;
    }
    int createEffect(int, const uint8_t*, const slrr::x86::JoyEffect*, long* hr) override { *hr = (long)0x80004001; return -1; }
    long effectSet(int, const slrr::x86::JoyEffect&, uint32_t) override { return (long)0x80004001; }
    long effectStart(int, uint32_t, uint32_t) override { return (long)0x80004001; }
    long effectStop(int) override { return (long)0x80004001; }
    long effectStatus(int, uint32_t*) override { return (long)0x80004001; }
    long effectLoad(int, bool) override { return (long)0x80004001; }
    void effectRelease(int) override {}
};

} // namespace

namespace slrr { namespace x86 {
// The Android pad for the engine (x86dinput.cpp's makeDinputJoyProvider on Android): offered while
// one is connected (or once one has been used).
JoyProvider* makeAndroidJoyProvider() {
    if (std::getenv("SLRR_NO_JOYSTICK")) return nullptr;
    return new AndroidPad("Gamepad");
}
} }
