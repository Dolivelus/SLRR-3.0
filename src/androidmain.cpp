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
#include <jni.h>
#include <sys/stat.h>
#include <android/native_window.h>
#include <android_native_app_glue.h>

#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <algorithm>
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
ARect g_rect = {0, 0, 0, 0};   // the window's content area (APP_CMD_CONTENT_RECT_CHANGED), logged with the touches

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

// ---- two threads --------------------------------------------------------------------------------
//
// The activity's events (touches, keys, the window coming and going) are answered on this thread,
// android_main's, at once, always: Android calls an app "not responding" when an event waits five
// seconds, and a loading frame of the game can take longer than that. The game runs on a thread of
// its own and takes the events from a queue when it pumps (Window::pump), copied out of Android's
// (an AInputEvent does not outlive its handler).
struct Ev {
    enum Type { KEY = 1, MOTION, CMD };
    Type type = KEY;
    int32_t action = 0, keycode = 0, meta = 0;
    size_t n = 0;
    float x[10] = {0}, y[10] = {0};
    int32_t id[10] = {0};
    int32_t cmd = -1;
    ANativeWindow* win = nullptr;
};
inline float evX(const Ev* e, size_t i) { return i < e->n ? e->x[i] : 0.f; }
inline float evY(const Ev* e, size_t i) { return i < e->n ? e->y[i] : 0.f; }
inline int32_t evId(const Ev* e, size_t i) { return i < e->n ? e->id[i] : -1; }

std::mutex g_qMu;
std::condition_variable g_qCv;
std::deque<Ev> g_queue;
bool g_gameStarted = false;
std::atomic<bool> g_gameDone{false};
bool g_termAck = false;               // the game let go of the window (APP_CMD_TERM_WINDOW)
void post(const Ev& e) {
    std::lock_guard<std::mutex> lk(g_qMu);
    // a game that has stopped taking events (a long load) does not grow this without end:
    // moves are dropped first, presses and window changes kept
    if (g_queue.size() > 2048) {
        for (auto it = g_queue.begin(); it != g_queue.end(); ++it)
            if (it->type == Ev::MOTION && (it->action & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_MOVE) { g_queue.erase(it); break; }
    }
    g_queue.push_back(e);
    g_qCv.notify_all();
}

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
// the mouse. So there the screen IS the mouse: a finger puts the pointer where it lands; a tap
// clicks, moving the finger turns the camera (a right drag), holding it still a moment and then
// moving drags with the left button. A second finger is the right button.
// Pinching is the wheel (the garage camera's zoom). Three fingers at once switch to the driving
// zones above and back; four bring up the on-screen keyboard (the profile name). Back is Escape.
bool g_engineMode = false;
bool g_zonesOn = false;           // the driving zones instead of the mouse (three-finger tap)
bool g_keyboardShown = false;
int32_t g_primaryId = -1, g_secondId = -1;
float g_pinch0 = 0.f;             // the two fingers' distance at the last wheel notch
bool g_pinching = false;
// One finger: undecided while it stays where it landed; lifted then, a left click. Moved, it turns
// the camera: the right button held while it moves (the game's camera swings round with a right
// drag, and a left drag did nothing there). Held still a moment first, it is a left drag instead
// (the sliders, dragging in the menus).
enum { ONE_NONE, ONE_UNDECIDED, ONE_TURNING, ONE_DRAGGING };
int g_one = ONE_NONE;
float g_downX = 0, g_downY = 0;
std::chrono::steady_clock::time_point g_downAt;
const auto kHoldToDrag = std::chrono::milliseconds(350);

float pointerDistance(const Ev* ev) {
    const size_t n = ev->n;
    if (n < 2) return 0.f;
    const float dx = evX(ev, 0) - evX(ev, 1);
    const float dy = evY(ev, 0) - evY(ev, 1);
    return std::sqrt(dx * dx + dy * dy);
}
int indexOf(const Ev* ev, int32_t id) {
    const size_t n = ev->n;
    for (size_t i = 0; i < n; i++) if (evId(ev, i) == id) return (int)i;
    return -1;
}
void mouseRelease() {
    if (!g_win) return;
    g_win->notifyButton(0, false); g_win->notifyButton(1, false);
    g_primaryId = g_secondId = -1; g_pinching = false; g_one = ONE_NONE;
}
// the one finger lifted: what it was
void oneFingerUp() {
    if (!g_win) return;
    if (g_one == ONE_UNDECIDED) { g_win->notifyButton(0, true); g_win->notifyPress(0); g_win->notifyButton(0, false); }   // a click
    else if (g_one == ONE_TURNING) g_win->notifyButton(1, false);
    else if (g_one == ONE_DRAGGING) g_win->notifyButton(0, false);
    g_one = ONE_NONE;
}
// (each pump) a finger held still long enough: a left drag from here
void touchTick() {
    if (!g_win || g_one != ONE_UNDECIDED) return;
    if (std::chrono::steady_clock::now() - g_downAt < kHoldToDrag) return;
    g_one = ONE_DRAGGING;
    g_win->notifyButton(0, true); g_win->notifyPress(0);
}
void mouseAt(const Ev* ev, int i) {
    if (!g_win || i < 0) return;
    const float fx = evX(ev, i) / (float)g_vw, fy = evY(ev, i) / (float)g_vh;
    g_win->notifyPointer(fx < 0 ? 0 : fx > 1 ? 1 : fx, fy < 0 ? 0 : fy > 1 ? 1 : fy);
}

// The on-screen keyboard, through GameActivity.setKeyboard: NativeActivity's own view gives the
// keyboard nothing to type into, and ANativeActivity_showSoftInput showed nothing on current
// Android. (That call is still the fallback.)
void showKeyboard(bool show) {
    if (!g_app || !g_app->activity) return;
    JavaVM* vm = g_app->activity->vm;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv((void**)&env, JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    }
    bool done = false;
    jobject act = g_app->activity->clazz;
    if (jclass c = env->GetObjectClass(act)) {
        if (jmethodID m = env->GetMethodID(c, "setKeyboard", "(Z)V")) { env->CallVoidMethod(act, m, (jboolean)show); done = true; }
        env->DeleteLocalRef(c);
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); done = false; }
    if (attached) vm->DetachCurrentThread();
    if (!done) {
        if (show) ANativeActivity_showSoftInput(g_app->activity, ANATIVEACTIVITY_SHOW_SOFT_INPUT_FORCED);
        else ANativeActivity_hideSoftInput(g_app->activity, 0);
    }
    std::fprintf(stderr, "[input] on-screen keyboard %s%s\n", show ? "shown" : "hidden", done ? "" : " (through NativeActivity: GameActivity.setKeyboard was not found)");
}

// The motion events of the full game. Returns true when it took the event (false: the driving
// zones have it).
bool engineTouch(const Ev* ev) {
    const int32_t action = ev->action;
    const int32_t masked = action & AMOTION_EVENT_ACTION_MASK;
    const size_t idx = (size_t)((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    const size_t n = ev->n;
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
        showKeyboard(g_keyboardShown);
        return true;
    }
    if (g_zonesOn) return false;
    if (!g_win) return true;
    switch (masked) {
        case AMOTION_EVENT_ACTION_DOWN:
            g_primaryId = evId(ev, 0);
            mouseAt(ev, 0);
            g_one = ONE_UNDECIDED;
            g_downX = evX(ev, 0); g_downY = evY(ev, 0); g_downAt = std::chrono::steady_clock::now();
            break;
        case AMOTION_EVENT_ACTION_POINTER_DOWN:
            if (n == 2 && g_secondId < 0) {
                // two fingers: no longer the one finger's click, turn or drag
                if (g_one == ONE_TURNING) g_win->notifyButton(1, false);
                else if (g_one == ONE_DRAGGING) g_win->notifyButton(0, false);
                g_one = ONE_NONE;
                g_secondId = evId(ev, idx);
                g_win->notifyButton(1, true); g_win->notifyPress(1);
                g_pinch0 = pointerDistance(ev); g_pinching = false;
            }
            break;
        case AMOTION_EVENT_ACTION_MOVE: {
            const int pi = indexOf(ev, g_primaryId);
            mouseAt(ev, pi);
            if (g_one == ONE_UNDECIDED && pi >= 0) {
                const float dx = evX(ev, pi) - g_downX, dy = evY(ev, pi) - g_downY;
                const float thr = 0.03f * (float)g_vh;   // (a finger that rolls a little while tapping still taps)
                if (dx * dx + dy * dy > thr * thr) { g_one = ONE_TURNING; g_win->notifyButton(1, true); g_win->notifyPress(1); }
            }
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
            const int32_t id = evId(ev, idx);
            if (id == g_secondId) { g_win->notifyButton(1, false); g_secondId = -1; g_pinching = false; }
            else if (id == g_primaryId) { mouseAt(ev, (int)idx); oneFingerUp(); g_win->notifyButton(0, false); g_primaryId = -1; }
            break;
        }
        case AMOTION_EVENT_ACTION_UP:
            if (evId(ev, 0) == g_primaryId) { mouseAt(ev, 0); oneFingerUp(); }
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
// (pure: called on the activity's thread to say whether the key is taken, and on the game's)
bool engineKeyMap(int32_t kc, int32_t meta, int& dik, int& ch) {
    dik = -1; ch = 0;
    static const unsigned char kLetters[26] = {0x1E,0x30,0x2E,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
                                               0x31,0x18,0x19,0x10,0x13,0x1F,0x14,0x16,0x2F,0x11,0x2D,0x15,0x2C};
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
        // (a game controller's buttons are not keys: the pad is a joystick, androidpad.inc)
        default: break;
    }
    return dik >= 0;
}
// the host's own modes (--play): the few keys they use
bool hostKeyMap(int32_t kc, int& dik) {
    dik = -1;
    switch (kc) {
        case AKEYCODE_DPAD_UP:    dik = 200; break;
        case AKEYCODE_DPAD_DOWN:  dik = 208; break;
        case AKEYCODE_DPAD_LEFT:  dik = 203; break;
        case AKEYCODE_DPAD_RIGHT: dik = 205; break;
        case AKEYCODE_SPACE:      dik = 57;  break;
        case AKEYCODE_BUTTON_R1:  dik = 42;  break;
        case AKEYCODE_BUTTON_L1:  dik = 29;  break;
        default: break;
    }
    return dik >= 0;
}


// The driving zones (and the host's UI taps), on the game's thread.
void zonesMotion(const Ev* ev) {
    // Rebuild the whole held set from the pointers that are still down. This
    // is simpler than tracking each pointer's zone and, more to the point,
    // correct when a thumb slides from one zone into another - which on a
    // touchscreen steering control happens constantly.
    const int32_t action = ev->action;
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
        if (p < ev->n) {
            const float fx = evX(ev, p) / (float)g_vw;
            const float fy = evY(ev, p) / (float)g_vh;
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
        const size_t n = ev->n;
        for (size_t p = 0; p < n; p++) {
            if (masked == AMOTION_EVENT_ACTION_POINTER_UP && p == lifted)
                continue;
            const float fx = evX(ev, p) / (float)g_vw;
            const float fy = evY(ev, p) / (float)g_vh;
            for (size_t z = 0; z < kZoneCount; z++) {
                const Zone& q = kZones[z];
                if (fx >= q.x0 && fx < q.x1 && fy >= q.y0 && fy < q.y1)
                    now[z] = true;
            }
        }
    }
    applyZones(now);
}


bool padKey(AInputEvent* ev);      // (androidpad.inc: a game controller, for the engine as a joystick)
bool padMotion(AInputEvent* ev);

// ---- on the activity's thread ----
int32_t onInput(android_app*, AInputEvent* ev) {
    Ev e;
    if (AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_KEY) {
        if (g_engineMode && padKey(ev)) return 1;
        e.type = Ev::KEY;
        e.keycode = AKeyEvent_getKeyCode(ev); e.action = AKeyEvent_getAction(ev); e.meta = AKeyEvent_getMetaState(ev);
        if (e.action == AKEY_EVENT_ACTION_MULTIPLE) return 0;
        int dik, ch;
        if (g_engineMode) { if (e.keycode != AKEYCODE_F12 && !engineKeyMap(e.keycode, e.meta, dik, ch)) return 0; }   // (volume and the like: Android's)
        else if (e.keycode == AKEYCODE_BACK) { slrr::slrrRequestQuit(); return 1; }
        else if (!hostKeyMap(e.keycode, dik)) return 0;
        post(e);
        return 1;
    }
    if (AInputEvent_getType(ev) != AINPUT_EVENT_TYPE_MOTION) return 0;
    if (padMotion(ev)) return 1;   // (a stick is not a finger)
    e.type = Ev::MOTION;
    e.action = AMotionEvent_getAction(ev);
    e.n = std::min<size_t>(AMotionEvent_getPointerCount(ev), 10);
    for (size_t i = 0; i < e.n; i++) {
        e.x[i] = AMotionEvent_getX(ev, i); e.y[i] = AMotionEvent_getY(ev, i); e.id[i] = AMotionEvent_getPointerId(ev, i);
    }
    {
        // (where a finger lands, as Android gives it: in the window and on the screen; the catalog's
        // hit boxes were reported off to the side, #9)
        static int told = 0;
        if ((e.action & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_DOWN && told < 8 && e.n) {
            ++told;
            std::fprintf(stderr, "[touch] down at %.0f %.0f in the window (%.0f %.0f on the screen), window %dx%d, content %d %d %d %d\n", e.x[0], e.y[0],
                         AMotionEvent_getRawX(ev, 0), AMotionEvent_getRawY(ev, 0), g_vw, g_vh, g_rect.left, g_rect.top, g_rect.right, g_rect.bottom);
        }
    }
    post(e);
    return 1;
}

void onCmd(android_app* app, int32_t cmd) {
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            if (app->window) {
                g_vw = ANativeWindow_getWidth(app->window);
                g_vh = ANativeWindow_getHeight(app->window);
                LOGI("window %dx%d", g_vw, g_vh);
                std::fprintf(stderr, "[touch] window %dx%d\n", g_vw, g_vh);
                if (!g_gameStarted) { slrr::slrrSetNativeWindow(app->window); g_windowReady = true; }
                else { Ev e; e.type = Ev::CMD; e.cmd = cmd; e.win = app->window; post(e); }
            }
            break;
        case APP_CMD_CONTENT_RECT_CHANGED:
            g_rect = app->contentRect;
            std::fprintf(stderr, "[touch] content rect %d %d %d %d\n", g_rect.left, g_rect.top, g_rect.right, g_rect.bottom);
            break;
        case APP_CMD_WINDOW_RESIZED:
            if (app->window) std::fprintf(stderr, "[touch] window resized: %dx%d (was %dx%d)\n", ANativeWindow_getWidth(app->window), ANativeWindow_getHeight(app->window), g_vw, g_vh);
            break;
        case APP_CMD_TERM_WINDOW:
            if (!g_gameStarted) { slrr::slrrSetNativeWindow(nullptr); g_windowReady = false; break; }
            {
                // The game has to let go of the window before this returns (Android takes it away
                // then): ask, and wait for it - a while, not forever, or this thread would stop
                // answering too.
                std::unique_lock<std::mutex> lk(g_qMu);
                g_termAck = false;
                Ev e; e.type = Ev::CMD; e.cmd = cmd;
                g_queue.push_back(e); g_qCv.notify_all();
                if (!g_qCv.wait_for(lk, std::chrono::milliseconds(2500), [] { return g_termAck || g_gameDone.load(); }))
                    LOGE("the game did not let go of the window in time");
            }
            break;
        case APP_CMD_RESUME:
            slrr::audioSetPaused(false);
            break;
        case APP_CMD_LOST_FOCUS:
        case APP_CMD_PAUSE: {
            if (cmd == APP_CMD_PAUSE) slrr::audioSetPaused(true);
            Ev e; e.type = Ev::CMD; e.cmd = APP_CMD_LOST_FOCUS; post(e);   // (let go of every key and button)
            break;
        }
        case APP_CMD_DESTROY:
            slrr::slrrRequestQuit();
            break;
        default: break;
    }
}

// ---- on the game's thread ----
// Key changes, in order, at most one per key each pump (each frame): the engine reads the keyboard
// once a frame and takes a key as pressed from the change between two readings. An on-screen
// keyboard presses and releases in the same instant, so the game never saw its keys (an empty
// name box); this way a key is down for at least a frame.
struct KeyChange { int dik; bool down; };
std::deque<KeyChange> g_keyQ;
void keysStep() {
    if (!g_win) { g_keyQ.clear(); return; }
    bool changed[256] = {false};
    while (!g_keyQ.empty()) {
        const KeyChange k = g_keyQ.front();
        if (k.dik >= 0 && k.dik < 256) {
            if (changed[k.dik]) break;   // (its next change, and everything after it, next frame)
            changed[k.dik] = true;
        }
        g_win->notifyKey(k.dik, k.down);
        g_keyQ.pop_front();
    }
}
void process(const Ev& e) {
    if (e.type == Ev::CMD) {
        if (e.cmd == APP_CMD_INIT_WINDOW) {
            if (!slrr::g_surfaceGained || slrr::g_surfaceGained(e.win)) slrr::slrrSetNativeWindow(e.win);
            else LOGE("could not draw into the new window");
        } else if (e.cmd == APP_CMD_TERM_WINDOW) {
            if (slrr::g_surfaceLost) slrr::g_surfaceLost();   // the drawing lets go of the window first
            slrr::slrrSetNativeWindow(nullptr);
            std::lock_guard<std::mutex> lk(g_qMu);
            g_termAck = true; g_qCv.notify_all();
        } else if (e.cmd == APP_CMD_LOST_FOCUS) {
            // Same reason as the desktop backends, plus a touch that is still
            // down when the app goes to the background never reports its lift.
            for (size_t i = 0; i < kZoneCount; i++) g_zoneHeld[i] = false;
            g_keyQ.clear();
            if (g_win) g_win->releaseAllKeys();
            mouseRelease();
        }
        return;
    }
    if (!g_win) return;
    if (e.type == Ev::KEY) {
        const bool down = e.action == AKEY_EVENT_ACTION_DOWN;
        int dik = -1, ch = 0;
        if (g_engineMode && e.keycode == AKEYCODE_F12) { if (down) { g_keyboardShown = !g_keyboardShown; showKeyboard(g_keyboardShown); } return; }   // (a hardware keyboard: the on-screen one, for testing)
        if (g_engineMode) engineKeyMap(e.keycode, e.meta, dik, ch); else hostKeyMap(e.keycode, dik);
        {   // the first keys the game gets, in the log (what an on-screen keyboard sends)
            static int told = 0;
            if (down && told < 24) { ++told; std::fprintf(stderr, "[input] key %d -> scan code %d%s%c%s\n", e.keycode, dik, ch >= 32 && ch < 127 ? " '" : "", ch >= 32 && ch < 127 ? (char)ch : ' ', ch >= 32 && ch < 127 ? "'" : ""); }
        }
        if (dik >= 0) { g_keyQ.push_back({dik, down}); if (down && ch) g_win->notifyChar(ch); }
        return;
    }
    if (g_vw <= 0 || g_vh <= 0) return;
    if (g_engineMode && engineTouch(&e)) return;
    zonesMotion(&e);
}
void drain() {
    std::deque<Ev> q;
    { std::lock_guard<std::mutex> lk(g_qMu); q.swap(g_queue); }
    for (const Ev& e : q) process(e);
    keysStep();
    if (g_engineMode) touchTick();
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
//     env=NAME=VALUE   (any number: environment switches, set before the game starts)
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
        else if (k == "env") {   // env=NAME=VALUE: a switch for the game (the launcher's Advanced field)
            const size_t e2 = v.find('=');
            if (e2 != std::string::npos && e2 > 0) { setenv(v.substr(0, e2).c_str(), v.substr(e2 + 1).c_str(), 1); std::fprintf(stderr, "[launch] %s\n", v.c_str()); }
        }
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

#include "androidpad.inc"

namespace slrr {

void (*g_surfaceLost)() = nullptr;
bool (*g_surfaceGained)(void*) = nullptr;
void slrrSetSurfaceHooks(void (*lost)(), bool (*gained)(void*)) { g_surfaceLost = lost; g_surfaceGained = gained; }
bool slrrSurfaceHooked() { return g_surfaceGained != nullptr; }
// One wait for the activity's events (the window coming back): the queue, a tenth of a second at most.
void slrrWaitAndroidEvents() {
    {
        std::unique_lock<std::mutex> lk(g_qMu);
        g_qCv.wait_for(lk, std::chrono::milliseconds(100), [] { return !g_queue.empty(); });
    }
    drain();
}

// Called from Window::open and close on Android.
void slrrSetInputWindow(Window* w) { g_win = w; }

// Called from Window::pump on Android (the game's thread): what the activity's thread queued.
void slrrPumpAndroidEvents() { drain(); }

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
    // compiled shader programs, kept for the next run (d3d9gl: the phone's compiler is slow)
    if (app->activity->internalDataPath) {
        const std::string sc = std::string(app->activity->internalDataPath) + "/shaders";
        mkdir(sc.c_str(), 0700);
        setenv("SLRR_SHADER_CACHE", sc.c_str(), 0);
        // the host's made files (x86files.cpp: textures from a .ptx where the .png/.dds is missing,
        // bone files given CRLF): there is no /tmp on Android, so without this none were made -
        // the minimap's grey squares and the T-posed driver stayed on the phone
        const std::string tmp = std::string(app->activity->internalDataPath) + "/tmp";
        mkdir(tmp.c_str(), 0700);
        setenv("TMPDIR", tmp.c_str(), 1);
    }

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

    static std::vector<std::string> gameArgs; gameArgs = args;
    LOGI("root %s", root.c_str());

    // the game, on a thread of its own with room on its stack (see Ev above for why)
    { std::lock_guard<std::mutex> lk(g_qMu); g_gameStarted = true; }
    pthread_attr_t ta; pthread_attr_init(&ta);
    pthread_attr_setstacksize(&ta, 64u << 20);
    pthread_t gameThread;
    pthread_create(&gameThread, &ta, [](void* a) -> void* {
        std::vector<char*> argv;
        for (std::string& s : gameArgs) argv.push_back(const_cast<char*>(s.c_str()));
        const int rc = slrr::slrrMain((int)argv.size(), argv.data());
        LOGI("exited with %d", rc);
        g_gameDone = true;
        { std::lock_guard<std::mutex> lk(g_qMu); g_qCv.notify_all(); }
        ALooper_wake(((android_app*)a)->looper);
        return nullptr;
    }, app);
    pthread_attr_destroy(&ta);

    // this thread: the activity's events, answered at once, until the game ends
    while (!g_gameDone.load()) {
        int events;
        android_poll_source* src;
        if (ALooper_pollOnce(-1, nullptr, &events, (void**)&src) >= 0 && src) src->process(app, src);
        if (app->destroyRequested) slrr::slrrRequestQuit();
    }
    pthread_join(gameThread, nullptr);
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
