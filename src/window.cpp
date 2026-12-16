#include "window.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <cstdlib>
#include <cstring>

#if defined(SLRR_HAVE_X11)
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>


#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__ANDROID__)
#include <android/native_window.h>
#endif

namespace slrr {

#if defined(SLRR_HAVE_X11)

// X11 keysym -> DirectInput scan code, for the keys a control set binds.
// The numbers are java.io.Input's own RCDIK_* statics.
static int dikIndex(KeySym k) {
    switch (k) {
        case XK_Escape: return 1;
        case XK_1: return 2;   case XK_2: return 3;   case XK_3: return 4;
        case XK_4: return 5;   case XK_5: return 6;   case XK_6: return 7;
        case XK_7: return 8;   case XK_8: return 9;   case XK_9: return 10;
        case XK_0: return 11;
        case XK_BackSpace: return 14;  case XK_Tab: return 15;
        case XK_q: case XK_Q: return 16;   case XK_w: case XK_W: return 17;
        case XK_e: case XK_E: return 18;   case XK_r: case XK_R: return 19;
        case XK_t: case XK_T: return 20;   case XK_y: case XK_Y: return 21;
        case XK_u: case XK_U: return 22;   case XK_i: case XK_I: return 23;
        case XK_o: case XK_O: return 24;   case XK_p: case XK_P: return 25;
        case XK_Return: return 28;
        case XK_Control_L: return 29;
        case XK_a: case XK_A: return 30;   case XK_s: case XK_S: return 31;
        case XK_d: case XK_D: return 32;   case XK_f: case XK_F: return 33;
        case XK_g: case XK_G: return 34;   case XK_h: case XK_H: return 35;
        case XK_j: case XK_J: return 36;   case XK_k: case XK_K: return 37;
        case XK_l: case XK_L: return 38;
        case XK_Shift_L: return 42;
        case XK_z: case XK_Z: return 44;   case XK_x: case XK_X: return 45;
        case XK_c: case XK_C: return 46;   case XK_v: case XK_V: return 47;
        case XK_b: case XK_B: return 48;   case XK_n: case XK_N: return 49;
        case XK_m: case XK_M: return 50;
        case XK_comma: return 51;          case XK_period: return 52;
        case XK_space: return 57;
        case XK_F1: return 59;  case XK_F2: return 60;  case XK_F3: return 61;
        case XK_F4: return 62;  case XK_F5: return 63;  case XK_F6: return 64;
        case XK_F7: return 65;  case XK_F8: return 66;  case XK_F9: return 67;
        case XK_F10: return 68; case XK_F11: return 87; case XK_F12: return 88;
        case XK_Up: return 200;     case XK_Page_Up: return 201;
        case XK_Left: return 203;   case XK_Right: return 205;
        case XK_Down: return 208;   case XK_Page_Down: return 209;
        default: return -1;
    }
}

static int keyIndex(KeySym k) {
    switch (k) {
        case XK_Up: case XK_w: case XK_W:          return KEY_UP;
        case XK_Down: case XK_s: case XK_S:        return KEY_DOWN;
        case XK_Left: case XK_a: case XK_A:        return KEY_LEFT;
        case XK_Right: case XK_d: case XK_D:       return KEY_RIGHT;
        case XK_space:                             return KEY_SPACE;
        case XK_Shift_L: case XK_e: case XK_E:     return KEY_SHIFT_UP;
        case XK_Control_L: case XK_q: case XK_Q:   return KEY_SHIFT_DOWN;
        case XK_c: case XK_C:                      return KEY_CAM;
        case XK_r: case XK_R:                      return KEY_RESET;
        case XK_Tab: case XK_m: case XK_M:         return KEY_MENU;
        case XK_Escape:                            return KEY_QUIT;
        default:                                   return -1;
    }
}

bool Window::open(int w, int h, const std::string& title, bool fullscreen) {
    (void)fullscreen;
    close();
    // No DISPLAY is the ordinary headless case, not an error.
    if (!getenv("DISPLAY")) return false;
    Display* dpy = XOpenDisplay(nullptr);
    if (!dpy) return false;
    const int scr = DefaultScreen(dpy);
    Visual* vis = DefaultVisual(dpy, scr);
    const int depth = DefaultDepth(dpy, scr);
    // The blit path below writes 32-bit pixels; anything else would need a
    // conversion this does not have, so decline rather than draw garbage.
    if (depth < 24) { XCloseDisplay(dpy); return false; }

    ::Window win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0,
                                       (unsigned)w, (unsigned)h, 0,
                                       BlackPixel(dpy, scr),
                                       BlackPixel(dpy, scr));
    XStoreName(dpy, win, title.c_str());
    XSelectInput(dpy, win, ExposureMask | KeyPressMask | KeyReleaseMask
                           | ButtonPressMask | ButtonReleaseMask
                           | PointerMotionMask
                           | FocusChangeMask
                           | StructureNotifyMask);
    Atom del = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &del, 1);
    XMapWindow(dpy, win);

    uint32_t* pix = (uint32_t*)std::malloc((size_t)w * (size_t)h * 4);
    if (!pix) { XDestroyWindow(dpy, win); XCloseDisplay(dpy); return false; }
    XImage* img = XCreateImage(dpy, vis, (unsigned)depth, ZPixmap, 0,
                               (char*)pix, (unsigned)w, (unsigned)h, 32, 0);
    if (!img) { std::free(pix); XDestroyWindow(dpy, win); XCloseDisplay(dpy); return false; }

    dpy_ = dpy; win_ = win; img_ = img; pix_ = pix;
    gc_ = XCreateGC(dpy, win, 0, nullptr);
    wmDelete_ = del;
    w_ = w; h_ = h; open_ = true;
    return true;
}

void Window::close() {
    if (!dpy_) { open_ = false; return; }
    Display* dpy = (Display*)dpy_;
    if (img_) {
        XImage* im = (XImage*)img_;
        im->data = nullptr;              // we own pix_, not Xlib
        XDestroyImage(im);
        img_ = nullptr;
    }
    std::free(pix_); pix_ = nullptr;
    if (gc_) { XFreeGC(dpy, (GC)gc_); gc_ = nullptr; }
    if (win_) { XDestroyWindow(dpy, (::Window)win_); win_ = 0; }
    XCloseDisplay(dpy);
    dpy_ = nullptr;
    open_ = false;
}

bool Window::pump() {
    if (!open_) return false;
    Display* dpy = (Display*)dpy_;
    while (XPending(dpy)) {
        XEvent e;
        XNextEvent(dpy, &e);
        if (e.type == ClientMessage
            && (Atom)e.xclient.data.l[0] == (Atom)wmDelete_) {
            close();
            return false;
        }
        if (e.type == FocusOut) { releaseAllKeys(); continue; }
        // A left release inside the window is a tap. The release rather than
        // the press, so a drag that started elsewhere and ended here does
        // not count, which is the same rule the toolkit's own LCLICK uses.
        if (e.type == ButtonPress || e.type == ButtonRelease) {
            const bool down = e.type == ButtonPress;
            if (e.xbutton.button == Button1) notifyButton(0, down);
            else if (e.xbutton.button == Button3) notifyButton(1, down);
            else if (e.xbutton.button == Button2) notifyButton(2, down);
            else if (down && e.xbutton.button == Button4) notifyWheel(1.f);
            else if (down && e.xbutton.button == Button5) notifyWheel(-1.f);
        }
        if (e.type == ButtonRelease && e.xbutton.button == Button1
            && w_ > 0 && h_ > 0) {
            notifyTap((float)e.xbutton.x / (float)w_,
                      (float)e.xbutton.y / (float)h_);
            continue;
        }
        if (e.type == MotionNotify && w_ > 0 && h_ > 0) {
            notifyPointer((float)e.xmotion.x / (float)w_, (float)e.xmotion.y / (float)h_);
            continue;
        }
        if (e.type == KeyPress) {
            char buf[8]; KeySym tks = 0;
            const int n = XLookupString(&e.xkey, buf, sizeof buf, &tks, nullptr);
            if (tks == XK_Return || tks == XK_KP_Enter) notifyChar(13);
            else if (tks == XK_BackSpace) notifyChar(8);
            else if (tks == XK_Escape) notifyChar(27);
            else if (n == 1 && (unsigned char)buf[0] >= 32 && (unsigned char)buf[0] < 127) notifyChar(buf[0]);
        }
        if (e.type == KeyPress || e.type == KeyRelease) {
            const KeySym ks = XLookupKeysym(&e.xkey, 0);
            const bool down = (e.type == KeyPress);
            const int k = keyIndex(ks);
            if (k >= 0) {
                if (down && !held_[k]) edge_[k] = true;
                held_[k] = down;
            }
            const int d = dikIndex(ks);
            if (d >= 0 && d < 256) dik_[d] = down;
        }
    }
    if (escQuits_ && held_[KEY_QUIT]) { close(); return false; }
    return true;
}

void Window::present(const uint8_t* rgba, int w, int h) {
    if (!open_ || !pix_ || w != w_ || h != h_) return;
    // The rasteriser hands over RGBA bytes; X wants 0xRRGGBB in a 32-bit
    // word on a little-endian TrueColor visual.
    const size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++)
        pix_[i] = ((uint32_t)rgba[i*4+0] << 16)
                | ((uint32_t)rgba[i*4+1] << 8)
                |  (uint32_t)rgba[i*4+2];
    Display* dpy = (Display*)dpy_;
    XPutImage(dpy, (::Window)win_, (GC)gc_, (XImage*)img_, 0, 0, 0, 0,
              (unsigned)w, (unsigned)h);
    XFlush(dpy);
}

bool Window::resize(int w, int h) {
    if (!open_ || !dpy_) return false;
    if (w == w_ && h == h_) return true;
    Display* dpy = (Display*)dpy_;
    const int scr = DefaultScreen(dpy);
    uint32_t* pix = (uint32_t*)std::malloc((size_t)w * (size_t)h * 4);
    if (!pix) return false;
    XImage* img = XCreateImage(dpy, DefaultVisual(dpy, scr), (unsigned)DefaultDepth(dpy, scr), ZPixmap, 0,
                               (char*)pix, (unsigned)w, (unsigned)h, 32, 0);
    if (!img) { std::free(pix); return false; }
    if (img_) { XImage* old = (XImage*)img_; old->data = nullptr; XDestroyImage(old); }
    std::free(pix_);
    img_ = img; pix_ = pix;
    XResizeWindow(dpy, (::Window)win_, (unsigned)w, (unsigned)h);
    XFlush(dpy);
    w_ = w; h_ = h;
    return true;
}
bool Window::setFullscreen(bool) { return false; }
void Window::refreshPointer() {}
bool Window::clientSize(int& w, int& h) const { w = w_; h = h_; return open_; }

#elif defined(_WIN32)

// Win32. This one is the easy case: SLRR's whole control model is keyed by
// DirectInput scan codes, and Windows puts the hardware scan code straight
// into bits 16-23 of a key message's lParam. So there is no table to get
// wrong - unlike X11, where a keysym has to be mapped back to the scan code
// the game's bindings are written in.
static int keyIndexDik(int dik) {
    switch (dik) {
        case 200: case 17: return KEY_UP;          // Up / W
        case 208: case 31: return KEY_DOWN;        // Down / S
        case 203: case 30: return KEY_LEFT;        // Left / A
        case 205: case 32: return KEY_RIGHT;       // Right / D
        case 57:           return KEY_SPACE;
        case 42: case 18:  return KEY_SHIFT_UP;    // LShift / E
        case 29: case 16:  return KEY_SHIFT_DOWN;  // LCtrl / Q
        case 46:           return KEY_CAM;         // C
        case 19:           return KEY_RESET;       // R
        case 15: case 50:  return KEY_MENU;        // Tab / M
        case 1:            return KEY_QUIT;        // Escape
        default:           return -1;
    }
}

namespace {
Window* g_active = nullptr;     // only ever one play window

// The pointer showed nowhere in the game for a player (menus too, windowed too, while clicks
// still landed). A pointer is hidden while this thread's display count is below 0, or while
// Windows suppresses it (CURSOR_SUPPRESSED: the last input was touch or a pen). Say which, and
// bring the count back to 0.
void showPointer(const char* when) {
    int n = ShowCursor(TRUE), k = 0;
    while (n < 0 && k++ < 64) n = ShowCursor(TRUE);
    if (n > 0) n = ShowCursor(FALSE);   // (back to 0: shown, without stacking)
    CURSORINFO ci = {}; ci.cbSize = sizeof ci;
    const BOOL got = GetCursorInfo(&ci);
    static int told = 0;
    if (told++ < 6)
        std::fprintf(stderr, "[window] pointer (%s): display count %d%s, %s%s, cursor %p\n", when, n,
                     k ? " (it was below 0: raised)" : "",
                     got ? ((ci.flags & CURSOR_SHOWING) ? "showing" : "not showing") : "unknown",
                     got && (ci.flags & 2 /* CURSOR_SUPPRESSED */) ? ", suppressed by Windows (touch or pen input)" : "",
                     got ? (void*)ci.hCursor : nullptr);
}

LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_CLOSE:
        case WM_DESTROY:
            if (g_active) g_active->notifyClosed();
            return 0;
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
        case WM_KEYUP:   case WM_SYSKEYUP: {
            // Alt+F4 closes the game (the keys are the game's otherwise, so Windows never saw it)
            if (m == WM_SYSKEYDOWN && w == VK_F4 && (l & (1 << 29))) { PostMessageA(h, WM_CLOSE, 0, 0); return 0; }
            // Bits 16-23 are the scan code; bit 24 marks the extended set,
            // which is what makes the arrow keys 0xC8/0xD0/0xCB/0xCD rather
            // than the numeric keypad's codes.
            int dik = (int)((l >> 16) & 0xFF);
            if (l & (1 << 24)) dik |= 0x80;
            const bool down = (m == WM_KEYDOWN || m == WM_SYSKEYDOWN);
            if (g_active) g_active->notifyKey(dik, down);
            return 0;
        }
        case WM_MOUSEMOVE: {
            RECT rc;
            if (g_active && GetClientRect(h, &rc)
                && rc.right > rc.left && rc.bottom > rc.top)
                g_active->notifyPointer((float)(short)LOWORD(l) / (float)(rc.right - rc.left),
                                        (float)(short)HIWORD(l) / (float)(rc.bottom - rc.top));
            return 0;
        }
        case WM_CHAR: {
            const int ch = (int)w;
            if (g_active && (ch == 8 || ch == 13 || ch == 27 || (ch >= 32 && ch < 127)))
                g_active->notifyChar(ch);
            return 0;
        }
        case WM_LBUTTONDOWN: if (g_active) g_active->notifyButton(0, true); SetCapture(h); return 0;
        case WM_RBUTTONDOWN: if (g_active) g_active->notifyButton(1, true); SetCapture(h); return 0;
        case WM_RBUTTONUP:   if (g_active) g_active->notifyButton(1, false); ReleaseCapture(); return 0;
        case WM_MBUTTONDOWN: if (g_active) g_active->notifyButton(2, true); return 0;
        case WM_MBUTTONUP:   if (g_active) g_active->notifyButton(2, false); return 0;
        case WM_MOUSEWHEEL:
            if (g_active) g_active->notifyWheel((float)(short)HIWORD(w) / 120.f);
            return 0;
        case WM_LBUTTONUP: {
            if (g_active) g_active->notifyButton(0, false);
            ReleaseCapture();
            // A tap, in window fractions. The release rather than the press,
            // so a drag that began elsewhere does not count - the same rule
            // the toolkit's own LCLICK uses.
            RECT rc;
            if (g_active && GetClientRect(h, &rc)
                && rc.right > rc.left && rc.bottom > rc.top) {
                const int px = (int)(short)LOWORD(l);
                const int py = (int)(short)HIWORD(l);
                g_active->notifyTap((float)px / (float)(rc.right - rc.left),
                                    (float)py / (float)(rc.bottom - rc.top));
            }
            return 0;
        }
        case WM_KILLFOCUS:
            // The matching WM_KEYUP will be delivered to whoever took focus,
            // not to us, so anything still down here would stay down forever.
            if (g_active) g_active->releaseAllKeys();
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(w) == WA_INACTIVE && g_active) g_active->releaseAllKeys();
            else showPointer("activated");
            return 0;
        case WM_SETCURSOR:
            // The engine leaves the pointer to Windows (its SysCursor option, which the game's
            // Config always has on: the engine then draws no cursor of its own). So over the
            // picture it is always the arrow, set here rather than left to the class.
            if (LOWORD(l) == HTCLIENT) {
                SetCursor(!g_active || g_active->pointerShown() ? LoadCursorA(nullptr, (LPCSTR)IDC_ARROW) : nullptr);
                return TRUE;
            }
            break;
        case WM_ERASEBKGND: return 1;    // we paint every pixel ourselves
    }
    return DefWindowProcA(h, m, w, l);
}
} // namespace

void Window::notifyClosed() { closing_ = true; }

void Window::notifyKey(int dik, bool down) {
    if (dik >= 0 && dik < 256) dik_[dik] = down;
    const int k = keyIndexDik(dik);
    if (k >= 0) {
        if (down && !held_[k]) edge_[k] = true;
        held_[k] = down;
    }
}

bool Window::open(int w, int h, const std::string& title, bool fullscreen) {
    close();
    WNDCLASSA wc = {};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.hCursor = LoadCursorA(nullptr, (LPCSTR)IDC_ARROW);
    wc.lpszClassName = "SlrrVmWindow";
    static bool registered = false;
    if (!registered) { if (!RegisterClassA(&wc)) return false; registered = true; }

    // Size the frame so the CLIENT area is exactly w by h - otherwise the
    // blit is scaled by however thick this Windows version draws its border.
    RECT r = {0, 0, w, h};
    const DWORD style = fullscreen ? (WS_POPUP | WS_VISIBLE) : WS_OVERLAPPEDWINDOW;
    AdjustWindowRect(&r, style, FALSE);
    HWND hwnd = CreateWindowA("SlrrVmWindow", title.c_str(), style,
                              fullscreen ? 0 : CW_USEDEFAULT, fullscreen ? 0 : CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top,
                              nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return false;
    win_ = (unsigned long long)(uintptr_t)hwnd;
    g_active = this;
    w_ = w; h_ = h;
    // A top-down DIB: negative height, so row 0 is the top, which is how the
    // rasteriser hands its frame over.
    bmi_.assign(sizeof(BITMAPINFOHEADER), 0);
    BITMAPINFOHEADER* bh = (BITMAPINFOHEADER*)bmi_.data();
    bh->biSize = sizeof(BITMAPINFOHEADER);
    bh->biWidth = w;
    bh->biHeight = -h;
    bh->biPlanes = 1;
    bh->biBitCount = 32;
    bh->biCompression = BI_RGB;
    scratch_.assign((size_t)w * h, 0);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    showPointer("window opened");
    open_ = true;
    closing_ = false;
    return true;
}

void Window::close() {
    if (win_) {
        DestroyWindow((HWND)(uintptr_t)win_);
        win_ = 0;
    }
    if (g_active == this) g_active = nullptr;
    scratch_.clear();
    bmi_.clear();
    open_ = false;
}

bool Window::pump() {
    if (!open_) return false;
    static unsigned pumps = 0;
    if (++pumps % 1800 == 0) showPointer("every 1800 frames");   // (kept shown, and said once more if not)
    MSG msg;
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    if (closing_ || (escQuits_ && held_[KEY_QUIT])) { close(); return false; }
    return true;
}

void Window::present(const uint8_t* rgba, int w, int h) {
    if (!open_ || w != w_ || h != h_ || scratch_.empty()) return;
    // The rasteriser hands over RGBA bytes; a 32-bit BI_RGB DIB wants
    // 0x00RRGGBB in a little-endian word, i.e. B, G, R, X in memory.
    const size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++)
        scratch_[i] = ((uint32_t)rgba[i*4+0] << 16)
                    | ((uint32_t)rgba[i*4+1] << 8)
                    |  (uint32_t)rgba[i*4+2];
    HWND hwnd = (HWND)(uintptr_t)win_;
    HDC dc = GetDC(hwnd);
    SetDIBitsToDevice(dc, 0, 0, (DWORD)w, (DWORD)h, 0, 0, 0, (UINT)h,
                      scratch_.data(), (const BITMAPINFO*)bmi_.data(),
                      DIB_RGB_COLORS);
    ReleaseDC(hwnd, dc);
}


bool Window::resize(int w, int h) {
    if (!open_ || !win_) return false;
    if (w == w_ && h == h_) return true;
    HWND hwnd = (HWND)(uintptr_t)win_;
    const DWORD style = (DWORD)GetWindowLongA(hwnd, GWL_STYLE);
    RECT r = {0, 0, w, h};
    AdjustWindowRect(&r, style, FALSE);
    SetWindowPos(hwnd, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    BITMAPINFOHEADER* bh = (BITMAPINFOHEADER*)bmi_.data();
    bh->biWidth = w;
    bh->biHeight = -h;
    scratch_.assign((size_t)w * h, 0);
    w_ = w; h_ = h;
    return true;
}

void Window::refreshPointer() {
    if (!open_ || !win_) return;
    POINT p;
    if (!GetCursorPos(&p) || WindowFromPoint(p) != (HWND)(uintptr_t)win_) return;
    RECT rc;
    if (!ScreenToClient((HWND)(uintptr_t)win_, &p) || !GetClientRect((HWND)(uintptr_t)win_, &rc) || !PtInRect(&rc, p)) return;
    SetCursor(pointerShown() ? LoadCursorA(nullptr, (LPCSTR)IDC_ARROW) : nullptr);
}

bool Window::setFullscreen(bool on) {
    if (!open_ || !win_) return false;
    HWND hwnd = (HWND)(uintptr_t)win_;
    if (!on && !fs_) return true;
    if (on) {
        RECT wr; GetWindowRect(hwnd, &wr);
        MONITORINFO mi = {}; mi.cbSize = sizeof mi;
        if (!GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return false;
        if (fs_) {
            // already: put it back over the monitor if something moved it
            if (wr.left == mi.rcMonitor.left && wr.top == mi.rcMonitor.top && wr.right == mi.rcMonitor.right && wr.bottom == mi.rcMonitor.bottom) return true;
        } else {
            savedRect_[0] = wr.left; savedRect_[1] = wr.top; savedRect_[2] = wr.right - wr.left; savedRect_[3] = wr.bottom - wr.top;
        }
        SetWindowLongA(hwnd, GWL_STYLE, (LONG)(WS_POPUP | WS_VISIBLE));
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        SetWindowLongA(hwnd, GWL_STYLE, (LONG)(WS_OVERLAPPEDWINDOW | WS_VISIBLE));
        SetWindowPos(hwnd, nullptr, savedRect_[0], savedRect_[1], savedRect_[2], savedRect_[3],
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_SHOWWINDOW);
    }
    fs_ = on;
    int cw, ch;
    if (clientSize(cw, ch)) {
        BITMAPINFOHEADER* bh = (BITMAPINFOHEADER*)bmi_.data();
        bh->biWidth = cw; bh->biHeight = -ch;
        scratch_.assign((size_t)cw * ch, 0);
        w_ = cw; h_ = ch;
    }
    return true;
}

bool Window::clientSize(int& w, int& h) const {
    if (!open_ || !win_) return false;
    RECT rc;
    if (!GetClientRect((HWND)(uintptr_t)win_, &rc)) return false;
    w = rc.right - rc.left; h = rc.bottom - rc.top;
    return w > 0 && h > 0;
}

#elif defined(__ANDROID__)

// Android. There is no window to open: the system hands one over, through
// the activity's event loop, and takes it away again when the app goes to the
// background. So `open()` adopts whatever android_main has been given and
// `pump()` runs the event loop that keeps it current.
//
// Nothing is blitted here either. On Android the GL context owns the surface
// (see GlTarget::kAndroid), so `present()` is a no-op and the swap happens in
// GlRenderer. A software-rendered fallback would need a buffer lock here; it
// is not worth writing, because a phone that cannot give us GL ES 3.0 cannot
// run this anyway.

namespace {
ANativeWindow* g_native = nullptr;
std::atomic<bool> g_quit{false};   // (set from the activity's thread)
}

void slrrSetNativeWindow(void* w) { g_native = (ANativeWindow*)w; }
void* slrrNativeWindow() { return g_native; }
void slrrRequestQuit() { g_quit = true; }

void Window::notifyClosed() { g_quit = true; }

void Window::notifyKey(int dik, bool down) {
    if (dik >= 0 && dik < 256) dik_[dik] = down;
    // Touch zones are mapped to the same scan codes a keyboard would send, so
    // everything downstream - the control set, the axis table, the bot - is
    // unchanged. See androidmain.cpp for the layout.
    switch (dik) {
        case 15: case 50:
                  if (down && !held_[KEY_MENU]) edge_[KEY_MENU] = true;
                  held_[KEY_MENU] = down; break;
        case 200: if (down && !held_[KEY_UP]) edge_[KEY_UP] = true;
                  held_[KEY_UP] = down; break;
        case 208: if (down && !held_[KEY_DOWN]) edge_[KEY_DOWN] = true;
                  held_[KEY_DOWN] = down; break;
        case 203: held_[KEY_LEFT] = down; break;
        case 205: held_[KEY_RIGHT] = down; break;
        case 57:  held_[KEY_SPACE] = down; break;
        case 42:  if (down && !held_[KEY_SHIFT_UP]) edge_[KEY_SHIFT_UP] = true;
                  held_[KEY_SHIFT_UP] = down; break;
        case 29:  if (down && !held_[KEY_SHIFT_DOWN]) edge_[KEY_SHIFT_DOWN] = true;
                  held_[KEY_SHIFT_DOWN] = down; break;
        case 46:  if (down && !held_[KEY_CAM]) edge_[KEY_CAM] = true;
                  held_[KEY_CAM] = down; break;
        case 19:  if (down && !held_[KEY_RESET]) edge_[KEY_RESET] = true;
                  held_[KEY_RESET] = down; break;
        case 1:   held_[KEY_QUIT] = down; break;
        default: break;
    }
}

bool Window::open(int w, int h, const std::string&, bool) {
    if (!g_native) return false;
    w_ = w; h_ = h;
    win_ = (unsigned long)(uintptr_t)g_native;
    open_ = true;
    g_quit = false;
    slrrSetInputWindow(this);   // (androidmain.cpp's touches had nowhere to go before this)
    return true;
}

void Window::close() { if (open_) slrrSetInputWindow(nullptr); open_ = false; win_ = 0; }

bool Window::pump() {
    if (!open_) return false;
    slrrPumpAndroidEvents();          // androidmain.cpp drains the queues
    // In the background (another app in front, the screen off) there is no window; with something
    // to re-attach the drawing to a new one (slrrSetSurfaceHooks), wait for it rather than quit.
    while (!g_quit && !g_native && slrrSurfaceHooked()) slrrWaitAndroidEvents();
    if (g_quit || !g_native) { close(); return false; }
    win_ = (unsigned long)(uintptr_t)g_native;
    return true;
}

void Window::present(const uint8_t*, int, int) {
    // GL owns the surface; GlRenderer::present() does the swap.
}
bool Window::resize(int, int) { return false; }
bool Window::setFullscreen(bool) { return false; }
void Window::refreshPointer() {}
bool Window::clientSize(int& w, int& h) const { w = w_; h = h_; return open_; }

#else   // no window backend at build time

bool Window::open(int, int, const std::string&, bool) { return false; }
void Window::close() { open_ = false; }
bool Window::pump() { return false; }
void Window::present(const uint8_t*, int, int) {}
bool Window::resize(int, int) { return false; }
bool Window::setFullscreen(bool) { return false; }
void Window::refreshPointer() {}
bool Window::clientSize(int& w, int& h) const { w = w_; h = h_; return open_; }

#endif

Window::~Window() { close(); }

void Window::releaseAllKeys() {
    for (int i = 0; i < KEY_COUNT; i++) { held_[i] = false; edge_[i] = false; }
    for (int i = 0; i < 256; i++) dik_[i] = false;
}

#if !defined(_WIN32) && !defined(__ANDROID__)
void Window::notifyKey(int, bool) {}
void Window::notifyClosed() {}
#endif

// A tap is an EVENT, not a state. Polling "is the button down" either
// misses a quick tap between two frames or delivers the same one on every
// frame it spans, and a menu cares about exactly one click per press.
void Window::notifyTap(float x01, float y01) {
    if (taps_.size() < 32) taps_.push_back(Tap{x01, y01});
}
std::vector<Window::Tap> Window::takeTaps() {
    std::vector<Tap> out;
    out.swap(taps_);
    return out;
}

bool Window::heldDik(int dik) const {
    return dik >= 0 && dik < 256 && dik_[dik];
}

bool Window::pressed(PlayKey k) {
    if (k >= KEY_COUNT) return false;
    const bool e = edge_[k];
    edge_[k] = false;
    return e;
}

// RawEdit.CentCur, as Slrr_GI.exe does it: GetWindowRect on the game window
// and SetCursorPos to the middle of it (mouse steering and mouse look read a
// delta and put the pointer back).
bool Window::centerCursor() {
    if (!open_) return false;
#if defined(SLRR_HAVE_X11)
    if (!dpy_ || !win_) return false;
    XWarpPointer((Display*)dpy_, None, (::Window)win_, 0, 0, 0, 0, w_ / 2, h_ / 2);
    XFlush((Display*)dpy_);
    return true;

#elif defined(_WIN32)
    RECT r;
    if (!GetWindowRect((HWND)(uintptr_t)win_, &r)) return false;
    return SetCursorPos((r.left + r.right) / 2, (r.top + r.bottom) / 2) != 0;
#else
    return false;
#endif
}

// Start this program again with the arguments it was started with.
void relaunchSelf(char** argv) {
    std::fflush(stdout);
#if defined(_WIN32)
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    std::memset(&si, 0, sizeof si);
    std::memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    // The original command line, quoting and all; handles are inherited, so
    // a log the launcher redirected carries on in the same file.
    std::string cmd = GetCommandLineA();
    std::vector<char> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    if (CreateProcessA(nullptr, buf.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else std::printf("[game] could not restart (error %lu); start the game again by hand\n", GetLastError());
    (void)argv;
#elif !defined(__ANDROID__)
    execv(argv[0], argv);
    std::printf("[game] could not restart; start the game again by hand\n");
#else
    (void)argv;
#endif
}


} // namespace slrr
