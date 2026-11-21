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

#include <time.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "progress.h"
#include "window.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "slrr", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "slrr", __VA_ARGS__)

namespace slrr { int slrrMain(int argc, char** argv); }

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

int32_t onInput(android_app*, AInputEvent* ev) {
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
            if (!inZone) g_win->notifyTap(fx, fy);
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
                slrr::slrrSetNativeWindow(app->window);
                g_windowReady = true;
                LOGI("window %dx%d", g_vw, g_vh);
            }
            break;
        case APP_CMD_LOST_FOCUS:
        case APP_CMD_PAUSE:
            // Same reason as the desktop backends, plus a touch that is still
            // down when the app goes to the background never reports its lift.
            for (size_t i = 0; i < kZoneCount; i++) g_zoneHeld[i] = false;
            if (g_win) g_win->releaseAllKeys();
            break;
        case APP_CMD_TERM_WINDOW:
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
