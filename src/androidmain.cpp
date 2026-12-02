// The Android entry point.
//
// Nothing of the game lives here. This file does three things and then gets
// out of the way: it waits for the system to hand over a window, it turns
// touches into the scan codes the rest of the host already understands, and
// it calls the ordinary command line in `main.cpp` with arguments it finds on
// disk. Everything below that point - the interpreter, the assembler, the
// renderer - is the same code the desktop build runs.
//
// It is a NativeActivity, so there is no Java beyond the manifest. That is
// not minimalism for its own sake: the game loop owns the thread, and the
// usual GLSurfaceView arrangement would have it running on a thread Android
// controls, which is a bad fit for a host that already has a scheduler of
// its own.
#if defined(__ANDROID__)

#include <android/log.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>

#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "audio.h"
#include "progress.h"
#include "window.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "slrr", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "slrr", __VA_ARGS__)

namespace slrr { int slrrMain(int argc, char** argv); extern void (*g_surfaceLost)(); extern bool (*g_surfaceGained)(void*); }

namespace {

android_app* g_app = nullptr;
bool g_windowReady = false;
int  g_vw = 0, g_vh = 0;

// The touch layout, in fractions of the screen. Landscape, thumbs at the
// edges, nothing in the middle where the car is.
//
//   +---------------------------------------------------+
//   | reset |                                 |   cam   |
//   |-------+                                 +---------|
//   | LEFT  | RIGHT |                 | brake |  throttle|
//   |       |       |    handbrake    |       |          |
//   +---------------------------------------------------+
//
// Every zone resolves to the DirectInput scan code a keyboard would have
// sent, so the control set, the axis table and the bot see no difference.
struct Zone { float x0, y0, x1, y1; int dik; };
const Zone kZones[] = {
    { 0.00f, 0.00f, 0.14f, 0.22f,  19 },   // R      - reset
    { 0.86f, 0.00f, 1.00f, 0.22f,  46 },   // C      - camera
    { 0.00f, 0.22f, 0.17f, 1.00f, 203 },   // Left
    { 0.17f, 0.22f, 0.34f, 1.00f, 205 },   // Right
    { 0.40f, 0.70f, 0.60f, 1.00f,  57 },   // Space  - handbrake
    { 0.66f, 0.22f, 0.83f, 1.00f, 208 },   // Down   - brake
    { 0.83f, 0.22f, 1.00f, 1.00f, 200 },   // Up     - throttle
    { 0.66f, 0.00f, 0.83f, 0.22f,  29 },   // LCtrl  - shift down
    { 0.83f, 0.00f, 1.00f, 0.22f,  42 },   // LShift - shift up
};
const size_t kZoneCount = sizeof kZones / sizeof kZones[0];

slrr::Window* g_win = nullptr;
bool g_zoneHeld[kZoneCount] = {false};

void applyZones(const bool now[kZoneCount]) {
    if (!g_win) return;
    for (size_t i = 0; i < kZoneCount; i++) {
        if (now[i] == g_zoneHeld[i]) continue;
        g_zoneHeld[i] = now[i];
        g_win->notifyKey(kZones[i].dik, now[i]);
    }
}

// ---- the full game (--engine): the screen is the mouse ----------------------------------------
//
// The translated engine runs the original game, whose menus, garage and map are all driven with
// the mouse. So there the screen IS the mouse: a finger puts the pointer where it lands and holds
// the left button, moving it drags, lifting it lets go. A second finger is the right button.
// Pinching is the wheel (the garage camera's zoom). Three fingers at once switch to the driving
// zones above and back; four bring up the on-screen keyboard (the profile name). Back is Escape.
bool g_engineMode = false;
bool g_zonesOn = false;           // the driving zones instead of the mouse (three-finger tap)
bool g_keyboardShown = false;
int32_t g_primaryId = -1, g_secondId = -1;
float g_pinch0 = 0.f;             // the two fingers' distance at the last wheel notch
bool g_pinching = false;

float pointerDistance(const AInputEvent* ev) {
    const size_t n = AMotionEvent_getPointerCount(ev);
    if (n < 2) return 0.f;
    const float dx = AMotionEvent_getX(ev, 0) - AMotionEvent_getX(ev, 1);
    const float dy = AMotionEvent_getY(ev, 0) - AMotionEvent_getY(ev, 1);
    return std::sqrt(dx * dx + dy * dy);
}
int indexOf(const AInputEvent* ev, int32_t id) {
    const size_t n = AMotionEvent_getPointerCount(ev);
    for (size_t i = 0; i < n; i++) if (AMotionEvent_getPointerId(ev, i) == id) return (int)i;
    return -1;
}
void mouseRelease() {
    if (!g_win) return;
    g_win->notifyButton(0, false); g_win->notifyButton(1, false);
    g_primaryId = g_secondId = -1; g_pinching = false;
}
void mouseAt(const AInputEvent* ev, int i) {
    if (!g_win || i < 0) return;
    const float fx = AMotionEvent_getX(ev, i) / (float)g_vw, fy = AMotionEvent_getY(ev, i) / (float)g_vh;
    g_win->notifyPointer(fx < 0 ? 0 : fx > 1 ? 1 : fx, fy < 0 ? 0 : fy > 1 ? 1 : fy);
}

// The motion events of the full game. Returns true when it took the event (false: the driving
// zones have it).
bool engineTouch(AInputEvent* ev) {
    const int32_t action = AMotionEvent_getAction(ev);
    const int32_t masked = action & AMOTION_EVENT_ACTION_MASK;
    const size_t idx = (size_t)((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    const size_t n = AMotionEvent_getPointerCount(ev);
    if (masked == AMOTION_EVENT_ACTION_POINTER_DOWN && n == 3) {
        // three fingers: the mouse or the driving zones
        mouseRelease();
        for (size_t i = 0; i < kZoneCount; i++) if (g_zoneHeld[i]) { g_zoneHeld[i] = false; g_win->notifyKey(kZones[i].dik, false); }
        g_zonesOn = !g_zonesOn;
        LOGI("touch: %s", g_zonesOn ? "driving zones" : "mouse");
        return true;
    }
    if (masked == AMOTION_EVENT_ACTION_POINTER_DOWN && n == 4) {
        mouseRelease();
        g_keyboardShown = !g_keyboardShown;
        if (g_keyboardShown) ANativeActivity_showSoftInput(g_app->activity, ANATIVEACTIVITY_SHOW_SOFT_INPUT_FORCED);
        else ANativeActivity_hideSoftInput(g_app->activity, 0);
        return true;
    }
    if (g_zonesOn) return false;
    if (!g_win) return true;
    switch (masked) {
        case AMOTION_EVENT_ACTION_DOWN:
            g_primaryId = AMotionEvent_getPointerId(ev, 0);
            mouseAt(ev, 0);
            g_win->notifyButton(0, true); g_win->notifyPress(0);
            break;
        case AMOTION_EVENT_ACTION_POINTER_DOWN:
            if (n == 2 && g_secondId < 0) {
                g_secondId = AMotionEvent_getPointerId(ev, idx);
                g_win->notifyButton(1, true); g_win->notifyPress(1);
                g_pinch0 = pointerDistance(ev); g_pinching = false;
            }
            break;
        case AMOTION_EVENT_ACTION_MOVE: {
            mouseAt(ev, indexOf(ev, g_primaryId));
            if (n >= 2 && g_secondId >= 0) {
                // pinching: a wheel notch for every tenth of the screen's height the fingers spread or close
                const float d = pointerDistance(ev), step = 0.1f * (float)g_vh;
                if (!g_pinching && std::fabs(d - g_pinch0) > step * 0.5f) { g_pinching = true; g_win->notifyButton(1, false); }
                while (g_pinching && d - g_pinch0 > step) { g_win->notifyWheel(1.f); g_pinch0 += step; }
                while (g_pinching && g_pinch0 - d > step) { g_win->notifyWheel(-1.f); g_pinch0 -= step; }
            }
            break;
        }
        case AMOTION_EVENT_ACTION_POINTER_UP: {
            const int32_t id = AMotionEvent_getPointerId(ev, idx);
            if (id == g_secondId) { g_win->notifyButton(1, false); g_secondId = -1; g_pinching = false; }
            else if (id == g_primaryId) { mouseAt(ev, (int)idx); g_win->notifyButton(0, false); g_primaryId = -1; }
            break;
        }
        case AMOTION_EVENT_ACTION_UP:
            if (AMotionEvent_getPointerId(ev, 0) == g_primaryId) mouseAt(ev, 0);
            mouseRelease();
            break;
        case AMOTION_EVENT_ACTION_CANCEL:
            mouseRelease();
            break;
        default: break;
    }
    return true;
}

// A physical or on-screen keyboard, for the full game: the scan code (the control set, the menus)
// and the character (the name box).
int engineKey(int32_t kc, int32_t meta, bool down) {
    static const unsigned char kLetters[26] = {0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
                                               0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C};
    int dik = -1, ch = 0;
    if (kc >= AKEYCODE_A && kc <= AKEYCODE_Z) {
        dik = kLetters[kc - AKEYCODE_A];
        ch = ((meta & AMETA_SHIFT_ON) ? 'A' : 'a') + (kc - AKEYCODE_A);
    } else if (kc >= AKEYCODE_1 && kc <= AKEYCODE_9) { dik = 0x02 + (kc - AKEYCODE_1); ch = '1' + (kc - AKEYCODE_1); }
    else switch (kc) {
        case AKEYCODE_0:            dik = 0x0B; ch = '0'; break;
        case AKEYCODE_SPACE:        dik = 0x39; ch = ' '; break;
        case AKEYCODE_ENTER:        dik = 0x1C; ch = 13; break;
        case AKEYCODE_DEL:          dik = 0x0E; ch = 8; break;
        case AKEYCODE_ESCAPE:
        case AKEYCODE_BACK:         dik = 0x01; ch = 27; break;
        case AKEYCODE_TAB:          dik = 0x0F; break;
        case AKEYCODE_MINUS:        dik = 0x0C; ch = '-'; break;
        case AKEYCODE_PERIOD:       dik = 0x34; ch = '.'; break;
        case AKEYCODE_SHIFT_LEFT:   dik = 0x2A; break;
        case AKEYCODE_SHIFT_RIGHT:  dik = 0x36; break;
        case AKEYCODE_CTRL_LEFT:    dik = 0x1D; break;
        case AKEYCODE_ALT_LEFT:     dik = 0x38; break;
        case AKEYCODE_DPAD_UP:      dik = 200; break;
        case AKEYCODE_DPAD_DOWN:    dik = 208; break;
        case AKEYCODE_DPAD_LEFT:    dik = 203; break;
        case AKEYCODE_DPAD_RIGHT:   dik = 205; break;
        case AKEYCODE_BUTTON_A:     dik = 0x1C; break;   // a pad: A is Enter, B Escape, the shoulders the gears
        case AKEYCODE_BUTTON_B:     dik = 0x01; break;
        case AKEYCODE_BUTTON_R1:    dik = 42;  break;
        case AKEYCODE_BUTTON_L1:    dik = 29;  break;
        case AKEYCODE_BUTTON_X:     dik = 57;  break;   // handbrake
        default: break;
    }
    if (dik >= 0 && g_win) {
        g_win->notifyKey(dik, down);
        if (down && ch) g_win->notifyChar(ch);
    }
    return dik >= 0 ? 1 : 0;
}

int32_t onInput(android_app*, AInputEvent* ev) {
    if (g_engineMode && AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_KEY) {
        const int32_t kc = AKeyEvent_getKeyCode(ev), act = AKeyEvent_getAction(ev);
        if (act == AKEY_EVENT_ACTION_MULTIPLE) return 0;
        return engineKey(kc, AKeyEvent_getMetaState(ev), act == AKEY_EVENT_ACTION_DOWN);
    }
    if (g_engineMode && AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_MOTION && g_vw > 0 && g_vh > 0 && engineTouch(ev))
        return 1;
    if (AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_KEY) {
        // A physical keyboard or a gamepad, if one is attached. Android's key
        // codes are its own; only the few that matter are translated.
        const int32_t kc = AKeyEvent_getKeyCode(ev);
        const bool down = AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_DOWN;
        int dik = -1;
        switch (kc) {
            case AKEYCODE_DPAD_UP:    dik = 200; break;
            case AKEYCODE_DPAD_DOWN:  dik = 208; break;
            case AKEYCODE_DPAD_LEFT:  dik = 203; break;
            case AKEYCODE_DPAD_RIGHT: dik = 205; break;
            case AKEYCODE_SPACE:      dik = 57;  break;
            case AKEYCODE_BUTTON_R1:  dik = 42;  break;
            case AKEYCODE_BUTTON_L1:  dik = 29;  break;
            case AKEYCODE_BACK:       slrr::slrrRequestQuit(); return 1;
            default: break;
        }
        if (dik >= 0 && g_win) { g_win->notifyKey(dik, down); return 1; }
        return 0;
    }
    if (AInputEvent_getType(ev) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if (g_vw <= 0 || g_vh <= 0) return 0;

    // Rebuild the whole held set from the pointers that are still down. This
    // is simpler than tracking each pointer's zone and, more to the point,
    // correct when a thumb slides from one zone into another - which on a
    // touchscreen steering control happens constantly.
    const int32_t action = AMotionEvent_getAction(ev);
    const int32_t masked = action & AMOTION_EVENT_ACTION_MASK;
    const size_t  lifted =
        (size_t)((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK)
                 >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    const bool allUp = (masked == AMOTION_EVENT_ACTION_UP
                     || masked == AMOTION_EVENT_ACTION_CANCEL);

    // A lift that was never inside a driving zone is a UI TAP. The middle of
    // the screen is deliberately empty of controls - "nothing in the middle
    // where the car is" - so it is free for the menu, and a thumb that was
    // steering never produces one.
    if ((allUp || masked == AMOTION_EVENT_ACTION_POINTER_UP) && g_win) {
        const size_t p = (masked == AMOTION_EVENT_ACTION_POINTER_UP) ? lifted : 0;
        if (p < AMotionEvent_getPointerCount(ev)) {
            const float fx = AMotionEvent_getX(ev, p) / (float)g_vw;
            const float fy = AMotionEvent_getY(ev, p) / (float)g_vh;
            bool inZone = false;
            for (size_t z = 0; z < kZoneCount && !inZone; z++) {
                const Zone& q = kZones[z];
                if (fx >= q.x0 && fx < q.x1 && fy >= q.y0 && fy < q.y1) inZone = true;
            }
            if (!inZone && !g_engineMode) g_win->notifyTap(fx, fy);
        }
    }

    bool now[kZoneCount] = {false};
    if (!allUp) {
        const size_t n = AMotionEvent_getPointerCount(ev);
        for (size_t p = 0; p < n; p++) {
            if (masked == AMOTION_EVENT_ACTION_POINTER_UP && p == lifted)
                continue;
            const float fx = AMotionEvent_getX(ev, p) / (float)g_vw;
            const float fy = AMotionEvent_getY(ev, p) / (float)g_vh;
            for (size_t z = 0; z < kZoneCount; z++) {
                const Zone& q = kZones[z];
                if (fx >= q.x0 && fx < q.x1 && fy >= q.y0 && fy < q.y1)
                    now[z] = true;
            }
        }
    }
    applyZones(now);
    return 1;
}

void onCmd(android_app* app, int32_t cmd) {
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            if (app->window) {
                g_vw = ANativeWindow_getWidth(app->window);
                g_vh = ANativeWindow_getHeight(app->window);
                if (g_windowReady || !slrr::g_surfaceGained || slrr::g_surfaceGained(app->window))
                    slrr::slrrSetNativeWindow(app->window);
                else LOGE("could not draw into the new window");
                g_windowReady = true;
                LOGI("window %dx%d", g_vw, g_vh);
            }
            break;
        case APP_CMD_RESUME:
            slrr::audioSetPaused(false);
            break;
        case APP_CMD_LOST_FOCUS:
        case APP_CMD_PAUSE:
            if (cmd == APP_CMD_PAUSE) slrr::audioSetPaused(true);
            // Same reason as the desktop backends, plus a touch that is still
            // down when the app goes to the background never reports its lift.
            for (size_t i = 0; i < kZoneCount; i++) g_zoneHeld[i] = false;
            if (g_win) g_win->releaseAllKeys();
            mouseRelease();
            break;
        case APP_CMD_TERM_WINDOW:
            if (slrr::g_surfaceLost) slrr::g_surfaceLost();   // the drawing lets go of the window first
            slrr::slrrSetNativeWindow(nullptr);
            g_windowReady = false;
            break;
        case APP_CMD_DESTROY:
            slrr::slrrRequestQuit();
            break;
        default: break;
    }
}

// Everything the host writes with printf goes to logcat AND to a file the
// launcher reads back. Without this it goes nowhere at all - and a failed
// load that only explains itself in logcat is no use to someone holding the
// phone.
std::string g_logPath;

// Progress lines carry elapsed time and resident memory. Those two numbers
// are what tell a run that is merely slow apart from one that is about to be
// killed: on a phone the load is minutes of silence, and if the log simply
// stops, the last RSS says whether memory was the reason.
double g_t0 = 0;

double nowSeconds() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

long rssMb() {
    FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f) return -1;
    long total = 0, rss = 0;
    if (std::fscanf(f, "%ld %ld", &total, &rss) != 2) rss = -1;
    std::fclose(f);
    if (rss < 0) return -1;
    return (long)((double)rss * (double)getpagesize() / 1048576.0);
}

void progressSink(const char* line) {
    std::printf("   [%6.1fs  %4ld MB]  %s\n", nowSeconds() - g_t0, rssMb(), line);
}

void redirectStdio() {
    static int pfd[2];
    if (pipe(pfd) != 0) return;
    dup2(pfd[1], 1);
    dup2(pfd[1], 2);
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::thread([] {
        FILE* lf = g_logPath.empty() ? nullptr : std::fopen(g_logPath.c_str(), "w");
        char line[512];
        size_t at = 0;
        char c;
        while (read(pfd[0], &c, 1) == 1) {
            if (c == '\n' || at + 1 >= sizeof line) {
                line[at] = 0;
                __android_log_write(ANDROID_LOG_INFO, "slrr", line);
                if (lf) { std::fputs(line, lf); std::fputc('\n', lf); std::fflush(lf); }
                at = 0;
            } else if (c != '\r') {
                line[at++] = c;
            }
        }
        if (lf) std::fclose(lf);
    }).detach();
}

// launch.cfg, as the launcher writes it:
//     root=/storage/emulated/0/SLRR
//     args=--play drive hw size 640 360
// Anything else is ignored, and a missing file just means the defaults.
bool readLaunchCfg(const std::string& path, std::string& root, std::string& args) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return false;
    char line[1024];
    bool any = false;
    while (std::fgets(line, sizeof line, f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty() || s[0] == '#') continue;
        const size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = s.substr(0, eq), v = s.substr(eq + 1);
        if (k == "root") { root = v; any = true; }
        else if (k == "args") { args = v; any = true; }
    }
    std::fclose(f);
    return any;
}

// Split on spaces. The launcher writes the arguments itself, so there is no
// quoting to honour - and a path with a space in it arrives through `root`,
// which is never split.
std::vector<std::string> splitArgs(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

} // namespace

namespace slrr {

void (*g_surfaceLost)() = nullptr;
bool (*g_surfaceGained)(void*) = nullptr;
void slrrSetSurfaceHooks(void (*lost)(), bool (*gained)(void*)) { g_surfaceLost = lost; g_surfaceGained = gained; }
bool slrrSurfaceHooked() { return g_surfaceGained != nullptr; }
// One wait for the activity's events (the window coming back), as long as it takes.
void slrrWaitAndroidEvents() {
    int events;
    android_poll_source* src;
    if (ALooper_pollOnce(-1, nullptr, &events, (void**)&src) >= 0 && src) src->process(g_app, src);
    if (g_app && g_app->destroyRequested) slrrRequestQuit();
}

// Called from Window::open and close on Android.
void slrrSetInputWindow(Window* w) { g_win = w; }

// Called from Window::pump on Android.
void slrrPumpAndroidEvents() {
    int events;
    android_poll_source* src;
    while (ALooper_pollOnce(0, nullptr, &events, (void**)&src) >= 0) {
        if (src) src->process(g_app, src);
        if (g_app && g_app->destroyRequested) { slrrRequestQuit(); return; }
    }
}

} // namespace slrr

// The glue's thread, with room for the game (CMakeLists.txt renames the glue's pthread_create to this).
extern "C" int slrrPthreadCreateBig(pthread_t* t, const pthread_attr_t* attr, void* (*fn)(void*), void* arg) {
    pthread_attr_t a;
    if (attr) a = *attr; else pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 64u << 20);
    return pthread_create(t, &a, fn, arg);
}

void android_main(android_app* app) {
    g_app = app;
    app->onAppCmd = onCmd;
    app->onInputEvent = onInput;
    {
        const char* ed = app->activity->externalDataPath;
        g_logPath = std::string(ed ? ed : "/sdcard") + "/last-run.log";
    }
    redirectStdio();
    g_t0 = nowSeconds();
    slrr::setProgressSink(progressSink);

    // Wait for a window before doing anything: the renderer needs one, and
    // loading 686 MB of game before the activity is ready would be a very
    // good way to be killed for taking too long to start.
    while (!g_windowReady && !app->destroyRequested) {
        int events;
        android_poll_source* src;
        if (ALooper_pollOnce(-1, nullptr, &events, (void**)&src) >= 0 && src)
            src->process(app, src);
    }
    if (app->destroyRequested) return;

    // Where the game lives, and what to run. Both come off the device's own
    // storage so a rebuild is not needed to change either:
    //     <externalDataPath>/slrr/        the install, pushed with adb
    //     <externalDataPath>/args.txt     optional, one argument per line
    const std::string ext = app->activity->externalDataPath
                          ? app->activity->externalDataPath : "/sdcard";

    // Where the game is and what to do with it both come from launch.cfg,
    // which the launcher writes. Nothing is baked into the APK: the install
    // is 686 MB and it is the user's own copy.
    std::string root = ext + "/slrr";
    std::string argline;
    const bool haveCfg = readLaunchCfg(ext + "/launch.cfg", root, argline);

    if (argline.empty() && access((root + "/Slrr_GI.exe").c_str(), R_OK) == 0) {
        // the full game, at about 960 wide in the panel's shape (the compositor scales it up)
        int rw = 960, rh = g_vw > 0 ? 960 * g_vh / g_vw : 540;
        rh &= ~1;
        argline = "--engine size " + std::to_string(rw) + " " + std::to_string(rh);
    }
    if (argline.empty()) {
        // No launcher, or it wrote nothing: drive, at about 720x405, letting
        // the compositor scale up. The panel on the test bench is 1600x720
        // and the GPU is a one-core Mali; filling it natively would cost four
        // times the fragments for a difference nobody can see at arm's length.
        int rw = g_vw, rh = g_vh;
        while (rw > 960) { rw /= 2; rh /= 2; }
        argline = "--play drive hw size " + std::to_string(rw)
                + " " + std::to_string(rh);
    }

    g_engineMode = argline.find("--engine") != std::string::npos;
    std::vector<std::string> args{"slrr_vm", root};
    for (const std::string& a : splitArgs(argline)) args.push_back(a);
    LOGI("launch.cfg %s", haveCfg ? "read" : "absent, using defaults");

    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    LOGI("root %s", root.c_str());

    const int rc = slrr::slrrMain((int)argv.size(), argv.data());
    LOGI("exited with %d", rc);
    ANativeActivity_finish(app->activity);

    // The process still has to end - Android keeps a NativeActivity's process
    // alive after the activity does, and a second launch would re-enter a
    // host whose statics (the texture cache, the loaded corpus, the
    // scheduler) are all still holding the last run. But it is NOT ended
    // here: calling _exit from this thread kills the process while it still
    // owns a full-screen window, and the system UI is left with its bars
    // hidden and nothing to restore them. GameActivity.onDestroy does it,
    // after Android has taken the window back.
    std::fflush(nullptr);
    usleep(150 * 1000);          // let the log pump drain to logcat and disk
}

#endif // __ANDROID__
