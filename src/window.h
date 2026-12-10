// A window to play in, and the keys held down in it.
//
// The host already rasterises its own frames (raster.h); this is the last
// step - putting one on a screen and reading the keyboard back. It is
// deliberately thin: one native window, a 32-bit image blitted per frame, and
// a held-key bitmap. No toolkit, no GL, nothing to install beyond libX11 on
// Linux and nothing at all on Windows, which is what the rasteriser's whole
// point was.
//
// Two backends, chosen at build time: X11, and Win32 via SetDIBitsToDevice.
// The Win32 one is the better fit for this project - SLRR's control sets are
// keyed by DirectInput scan codes, and a Windows key message carries the
// hardware scan code in its lParam, so no keysym table has to be maintained.
//
// When there is no display - a headless container, a scheduled run - open()
// fails and the caller records frames instead of showing them, so the same
// play loop serves both.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slrr {

// The keys the game cares about, as a bitmap the play loop can test.
enum PlayKey {
    KEY_UP = 0, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
    KEY_SPACE,          // handbrake
    KEY_SHIFT_UP,       // gear up
    KEY_SHIFT_DOWN,     // gear down
    KEY_CAM,            // cycle the camera
    KEY_RESET,          // put the car back on the road
    KEY_MENU,           // raise and lower the in-game menu
    KEY_QUIT,
    KEY_COUNT
};

class Window {
public:
    ~Window();
    // Returns false when there is no display to open. Never throws.
    // fullscreen: a borderless window at the top left of the desktop.
    bool open(int w, int h, const std::string& title, bool fullscreen = false);
    bool isOpen() const { return open_; }
    void close();

    // Drain the event queue into the held-key state. Returns false once the
    // window has been closed or Escape pressed.
    bool pump();
    bool held(PlayKey k) const { return k < KEY_COUNT && held_[k]; }
    // Held, by the DirectInput scan code the game's own control set uses -
    // java.io.Input's RCDIK_* constants. That is what java.io.Controller's
    // bindings are keyed by, so this is how a configured key reaches an axis.
    bool heldDik(int dik) const;
    // True exactly once per press, so a toggle does not fire every frame.
    bool pressed(PlayKey k);

    // Forget every key. Called when the window loses focus: a key that goes
    // down inside the window and up outside it never delivers its release,
    // so without this the throttle stays where it was and the car drives off
    // on its own. Alt-tabbing mid-corner was enough to trigger it.
    void releaseAllKeys();
    // Put the pointer in the middle of the window (RawEdit.CentCur).
    bool centerCursor();

    // rgba is w*h pixels, 8 bits a channel, row 0 at the top.
    void present(const uint8_t* rgba, int w, int h);
    // Change the client size (the frame present() blits), keeping the window.
    bool resize(int w, int h);
    // Borderless over the whole monitor the window is on, or back to a
    // framed window of the size it had. False where that is not possible.
    bool setFullscreen(bool on);
    bool fullscreen() const { return fs_; }
    // Whether Windows' own arrow shows over the picture: not while the game hides its pointer
    // (driving), and not in full screen, where the host draws it (d3d9gl::drawPointer).
    // refreshPointer applies it at once rather than at the next mouse move. Win32 only.
    void setPointerShown(bool on) { pointerShown_ = on; }
    bool pointerShown() const { return pointerShown_ && !fs_; }
    void refreshPointer();
    // The client area's size as it is now.
    bool clientSize(int& w, int& h) const;

    // The native handles, for a GL context that wants to draw straight into
    // this window instead of into an offscreen buffer and a blit.
    void*         nativeDisplay() const { return dpy_; }
    unsigned long nativeWindow() const { return win_; }

    // Called from the Win32 window procedure, which is a free function and
    // cannot reach the private state any other way. No-ops elsewhere.
    void notifyKey(int dik, bool down);
    void notifyClosed();

    // ---- the pointer ----------------------------------------------------
    // Taps since the last call, as fractions of the window: 0,0 is the top
    // left corner and 1,1 the bottom right. One list rather than a "is the
    // button down" query, because a UI click is an event and polling it
    // either misses a quick tap or delivers it many times.
    struct Tap { float x, y; };
    std::vector<Tap> takeTaps();
    void notifyTap(float x01, float y01);
    // Where the pointer is, in the same fractions; false until it has moved
    // inside the window. The career UI highlights what is under the mouse
    // and the garage picks car parts with it.
    bool pointer(float& x01, float& y01) const { x01 = ptrX_; y01 = ptrY_; return havePtr_; }
    void notifyPointer(float x01, float y01) { ptrX_ = x01; ptrY_ = y01; havePtr_ = true; }
    // The mouse buttons as they are held (0 left, 1 right, 2 middle) and the
    // wheel, in notches since the last call: the garage camera is dragged.
    bool button(int b) const { return b >= 0 && b < 3 && btn_[b]; }
    void notifyButton(int b, bool down) { if (b >= 0 && b < 3) btn_[b] = down; }
    // Presses since the last call (a touch screen: a tap can go down and up between two frames).
    void notifyPress(int b) { if (b >= 0 && b < 3) ++presses_[b]; }
    int takePresses(int b) { if (b < 0 || b >= 3) return 0; const int n = presses_[b]; presses_[b] = 0; return n; }
    float takeWheel() { const float w = wheel_; wheel_ = 0.f; return w; }
    void notifyWheel(float notches) { wheel_ += notches; }
    // Characters typed since the last call (printable ASCII, 8 backspace,
    // 13 Enter, 27 Escape): the name box, the cheat words.
    std::vector<int> takeChars() { std::vector<int> o; o.swap(chars_); return o; }
    void notifyChar(int ch) { if (chars_.size() < 64) chars_.push_back(ch); }
    // The drive loop quits on Escape; the career keeps it for the game.
    void setEscQuits(bool q) { escQuits_ = q; }

private:
    bool  btn_[3] = {false, false, false};
    int   presses_[3] = {0, 0, 0};
    float wheel_ = 0.f;
    bool  open_ = false;
    bool  held_[KEY_COUNT] = {false};
    bool  dik_[256] = {false};
    bool  edge_[KEY_COUNT] = {false};
    std::vector<Tap> taps_;
    std::vector<int> chars_;
    float ptrX_ = 0.5f, ptrY_ = 0.5f;
    bool  havePtr_ = false;
    bool  escQuits_ = true;
    int   w_ = 0, h_ = 0;
    bool  fs_ = false;
    bool  pointerShown_ = true;
    int   savedRect_[4] = {0, 0, 0, 0};
    void* dpy_ = nullptr;         // Display*
    unsigned long win_ = 0;       // Window
    void* gc_ = nullptr;          // GC
    void* img_ = nullptr;         // XImage*
    uint32_t* pix_ = nullptr;     // the XImage's own buffer
    unsigned long wmDelete_ = 0;
    // Win32 only: the top-down DIB header and the 0x00RRGGBB scratch plane
    // SetDIBitsToDevice blits from.
    bool  closing_ = false;
    std::vector<uint8_t>  bmi_;
    std::vector<uint32_t> scratch_;
};

// Android only, defined in androidmain.cpp / window.cpp. The activity owns
// the window and the event loop; these are how the play loop reaches them.
void  slrrSetNativeWindow(void* nativeWindow);
void* slrrNativeWindow();
void  slrrRequestQuit();
void  slrrPumpAndroidEvents();
void  slrrSetInputWindow(class Window* w);   // where the touches and keys go (Window::open / close)
// What draws into the window, told when Android takes it away (lost) and hands one back (gained).
// With these set, Window::pump waits in the background for the window instead of ending the run.
void  slrrSetSurfaceHooks(void (*lost)(), bool (*gained)(void* nativeWindow));
bool  slrrSurfaceHooked();
void  slrrWaitAndroidEvents();

// Start this program again with the arguments it was started with (the
// career restarting itself for a new video mode).
void relaunchSelf(char** argv);

} // namespace slrr
