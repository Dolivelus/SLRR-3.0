// User32, GDI, registry, time and multimedia calls made by translated engine
// code. The engine believes it has a window; the host owns the real one and
// feeds input through setHostInput. Time is real.
#include "x86host.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>

namespace slrr {
void engineExitDump();   // enginehost.cpp
namespace x86 {

namespace {
const auto kStart = std::chrono::steady_clock::now();
uint32_t gWinW = 800, gWinH = 600;
int gCursorX = 400, gCursorY = 300;
int gShowCursor = 0;   // the engine's ShowCursor count (below 0: it hides the pointer, while driving)
bool gAsync[256] = {false};
// ---- the keyboard, US layout: DirectInput scan code -> virtual key -> text
const uint8_t kDikToVk[256] = {
    /*00*/ 0, 0x1B, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0xBD, 0xBB, 0x08, 0x09,
    /*10*/ 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 0xDB, 0xDD, 0x0D, 0x11, 'A', 'S',
    /*20*/ 'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xBA, 0xDE, 0xC0, 0x10, 0xDC, 'Z', 'X', 'C', 'V',
    /*30*/ 'B', 'N', 'M', 0xBC, 0xBE, 0xBF, 0x10, 0x6A, 0x12, 0x20, 0x14, 0x70, 0x71, 0x72, 0x73, 0x74,
    /*40*/ 0x75, 0x76, 0x77, 0x78, 0x79, 0x90, 0x91, 0x67, 0x68, 0x69, 0x6D, 0x64, 0x65, 0x66, 0x6B, 0x61,
    /*50*/ 0x62, 0x63, 0x60, 0x6E, 0, 0, 0xE2, 0x7A, 0x7B, 0, 0, 0, 0, 0, 0, 0,
    /*60*/ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /*70*/ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /*80*/ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /*90*/ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x0D, 0x11, 0, 0,
    /*A0*/ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /*B0*/ 0, 0, 0, 0, 0, 0x6F, 0, 0x2C, 0x12, 0, 0, 0, 0, 0, 0, 0,
    /*C0*/ 0, 0, 0, 0, 0, 0x13, 0, 0x24, 0x26, 0x21, 0, 0x25, 0, 0x27, 0, 0x23,
    /*D0*/ 0x28, 0x22, 0x2D, 0x2E, 0, 0, 0, 0, 0, 0, 0, 0x5B, 0x5C, 0x5D, 0, 0,
};
// the character a virtual key types, without and with shift
int vkChar(uint32_t vk, bool shift) {
    if (vk >= 'A' && vk <= 'Z') return shift ? (int)vk : (int)vk + 32;
    if (vk >= '0' && vk <= '9') return shift ? ")!@#$%^&*("[vk - '0'] : (int)vk;
    if (vk >= 0x60 && vk <= 0x69) return '0' + (int)(vk - 0x60);
    switch (vk) {
    case 0x20: return ' '; case 0x0D: return 13; case 0x08: return 8; case 0x09: return 9; case 0x1B: return 27;
    case 0xBD: return shift ? '_' : '-'; case 0xBB: return shift ? '+' : '='; case 0xDB: return shift ? '{' : '[';
    case 0xDD: return shift ? '}' : ']'; case 0xBA: return shift ? ':' : ';'; case 0xDE: return shift ? '"' : '\'';
    case 0xC0: return shift ? '~' : '`'; case 0xDC: return shift ? '|' : '\\'; case 0xBC: return shift ? '<' : ',';
    case 0xBE: return shift ? '>' : '.'; case 0xBF: return shift ? '?' : '/'; case 0x6A: return '*'; case 0x6B: return '+';
    case 0x6D: return '-'; case 0x6E: return '.'; case 0x6F: return '/';
    default: return 0;
    }
}
bool gDikHeld[256] = {false};

// the engine's window procedure and the messages waiting for it
uint32_t gWndProc = 0;
struct Msg { uint32_t msg, wp, lp; };
std::mutex gMsgMu;
std::deque<Msg> gMsgs;
// SLRR_FRAME_MS=N: the engine's clock is the frame count times N milliseconds (plus 20 us each time
// it is read, so a wait for time to pass still ends), not the real clock. A scripted run then plays
// the same on a slow machine and a fast one: the menus open, the physics steps and the clicks land
// at the same frames (tools/*_script.args were timed on the cloud machine's ~8 frames a second).
// Each thread counts its own reads: the main thread's time does not depend on how often the loader
// thread happened to look at the clock meanwhile.
std::atomic<uint64_t> gFrameNo{0};
thread_local uint64_t tVirtUs = 0;
double frameMs() { static const double v = std::getenv("SLRR_FRAME_MS") ? std::atof(std::getenv("SLRR_FRAME_MS")) : 0.0; return v; }
uint64_t usNow() {
    if (frameMs() <= 0) return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - kStart).count();
    const uint64_t base = (uint64_t)((double)gFrameNo.load() * frameMs() * 1000.0);
    static const uint64_t step = std::getenv("SLRR_CLOCK_READ_US") ? (uint64_t)std::atoi(std::getenv("SLRR_CLOCK_READ_US")) : 20;   // (a city full of cars reads it thousands of times a frame)
    return tVirtUs = std::max(tVirtUs + step, base);
}
}

void setEngineFrame(uint64_t f) { gFrameNo = f; }

void setEngineWindowSize(uint32_t w, uint32_t h) {
    if (w == gWinW && h == gWinH) return;
    gWinW = w; gWinH = h;
    postEngineMessage(0x05, 0, (h << 16) | (w & 0xffff));             // WM_SIZE
}
void setEngineCursor(int x, int y) { gCursorX = x; gCursorY = y; }
bool engineWantsPointer() { return gShowCursor >= 0; }
void setEngineAsyncKey(int vk, bool down) { if (vk >= 0 && vk < 256) gAsync[vk] = down; }
void setEngineKey(int dik, bool down) {
    if (dik <= 0 || dik >= 256) return;
    gDikHeld[dik] = down;
    if (kDikToVk[dik]) gAsync[kDikToVk[dik]] = down;
    // the left/right variants Windows also reports
    if (dik == 0x2a) gAsync[0xA0] = down; if (dik == 0x36) gAsync[0xA1] = down;
    if (dik == 0x1d) gAsync[0xA2] = down; if (dik == 0x9d) gAsync[0xA3] = down;
}
void postEngineMessage(uint32_t msg, uint32_t wp, uint32_t lp) {
    std::lock_guard<std::mutex> lk(gMsgMu);
    // a newer pointer position replaces one not yet read, as Windows coalesces WM_MOUSEMOVE
    if (msg == 0x200 && !gMsgs.empty() && gMsgs.back().msg == 0x200) { gMsgs.back() = {msg, wp, lp}; return; }
    if (gMsgs.size() < 512) gMsgs.push_back({msg, wp, lp});
}

bool winImport(M& m, const char* name) {
    auto arg = [&](int i) { return m.r32(m.esp + 4 + 4 * i); };
    auto done = [&](uint32_t ret, int nargs) { m.eax = ret; m.esp += 4 + 4 * nargs; return true; };
    // ---- time ----
    if (!std::strcmp(name, "timeGetTime") || !std::strcmp(name, "GetTickCount")) return done((uint32_t)(usNow() / 1000), 0);
    if (!std::strcmp(name, "QueryPerformanceCounter")) { const uint64_t t = usNow(); m.w32(arg(0), (uint32_t)t); m.w32(arg(0) + 4, (uint32_t)(t >> 32)); return done(1, 1); }
    if (!std::strcmp(name, "QueryPerformanceFrequency")) { m.w32(arg(0), 1000000); m.w32(arg(0) + 4, 0); return done(1, 1); }
    // ---- window ----
    if (!std::strcmp(name, "RegisterClassA")) { gWndProc = m.r32(arg(0) + 4); return done(0xc001, 1); }
    if (!std::strcmp(name, "CreateWindowExA")) {
        // what Windows sends a new window as it is shown and activated
        postEngineMessage(0x18, 1, 0);                              // WM_SHOWWINDOW
        postEngineMessage(0x1c, 1, 0);                              // WM_ACTIVATEAPP
        postEngineMessage(0x03, 0, 0);                              // WM_MOVE
        postEngineMessage(0x05, 0, (gWinH << 16) | (gWinW & 0xffff));   // WM_SIZE
        return done(0x10010, 12);
    }
    if (!std::strcmp(name, "DestroyWindow") || !std::strcmp(name, "ShowWindow") || !std::strcmp(name, "UpdateWindow")) return done(1, name[0] == 'S' ? 2 : 1);
    if (!std::strcmp(name, "MoveWindow")) return done(1, 6);
    if (!std::strcmp(name, "SetFocus")) return done(0x10010, 1);
    if (!std::strcmp(name, "FindWindowA")) return done(0, 2);
    if (!std::strcmp(name, "GetClientRect")) { const uint32_t r = arg(1); m.w32(r, 0); m.w32(r + 4, 0); m.w32(r + 8, gWinW); m.w32(r + 12, gWinH); return done(1, 2); }
    if (!std::strcmp(name, "GetCursorPos")) { m.w32(arg(0), (uint32_t)gCursorX); m.w32(arg(0) + 4, (uint32_t)gCursorY); return done(1, 1); }
    if (!std::strcmp(name, "SetCursorPos")) {
        gCursorX = (int)arg(0); gCursorY = (int)arg(1);
        static int n = 0; if (std::getenv("X86_CURSOR_TRACE") && n++ < 50) std::fprintf(stderr, "[engine] SetCursorPos %d %d\n", gCursorX, gCursorY);
        return done(1, 2);
    }
    if (!std::strcmp(name, "ShowCursor")) {   // (the engine's own count: whether it wants a pointer)
        gShowCursor += arg(0) ? 1 : -1;
        return done((uint32_t)gShowCursor, 1);
    }
    if (!std::strcmp(name, "GetAsyncKeyState")) return done(arg(0) < 256 && gAsync[arg(0)] ? 0x8000u : 0u, 1);
    if (!std::strcmp(name, "GetKeyState")) return done(arg(0) < 256 && gAsync[arg(0)] ? 0xff80u : 0u, 1);
    if (!std::strcmp(name, "SetCursor")) return done(0, 1);
    if (!std::strcmp(name, "ClipCursor")) return done(1, 1);
    if (!std::strcmp(name, "LoadCursorA") || !std::strcmp(name, "LoadIconA")) return done(1, 2);
    if (!std::strcmp(name, "GetStockObject")) return done(1, 1);
    if (!std::strcmp(name, "DeleteObject")) return done(1, 1);
    if (!std::strcmp(name, "PeekMessageA")) {
        // (lpMsg, hWnd, min, max, remove): the host's queue (postEngineMessage)
        Msg e;
        {
            std::lock_guard<std::mutex> lk(gMsgMu);
            if (gMsgs.empty()) return done(0, 5);
            e = gMsgs.front();
            if (arg(4) & 1) gMsgs.pop_front();
        }
        const uint32_t p = arg(0);
        m.w32(p, 0x10010); m.w32(p + 4, e.msg); m.w32(p + 8, e.wp); m.w32(p + 12, e.lp);
        m.w32(p + 16, (uint32_t)(usNow() / 1000)); m.w32(p + 20, (uint32_t)gCursorX); m.w32(p + 24, (uint32_t)gCursorY);
        return done(1, 5);
    }
    if (!std::strcmp(name, "TranslateMessage")) return done(0, 1);
    if (!std::strcmp(name, "DispatchMessageA")) {
        // into the engine's own window procedure
        const uint32_t p = arg(0);
        const uint32_t hwnd = m.r32(p), msg = m.r32(p + 4), wp = m.r32(p + 8), lp = m.r32(p + 12);
        m.esp += 8;   // the return address and the argument: DispatchMessageA is done
        uint32_t r = 0;
        static const bool trace = std::getenv("X86_MSG_TRACE") != nullptr;
        if (trace) std::fprintf(stderr, "[engine] message %04x %08x %08x -> wndproc %08x\n", msg, wp, lp, gWndProc);
        if (gWndProc) r = call(m, gWndProc, 0, {hwnd, msg, wp, lp});
        m.eax = r;
        return true;
    }
    if (!std::strcmp(name, "DefWindowProcA")) return done(0, 4);
    if (!std::strcmp(name, "SendMessageA")) return done(0, 4);
    if (!std::strcmp(name, "PostQuitMessage")) return done(0, 1);
    if (!std::strcmp(name, "PostThreadMessageA")) return done(1, 4);
    if (!std::strcmp(name, "RegisterWindowMessageA")) return done(0xc100, 1);
    if (!std::strcmp(name, "GetQueueStatus")) return done(0, 1);
    if (!std::strcmp(name, "GetKeyboardLayout")) return done(0x04090409, 1);
    if (!std::strcmp(name, "GetKeyboardState")) {
        for (int k = 0; k < 256; ++k) m.w8(arg(0) + (uint32_t)k, gAsync[k] ? 0x80 : 0);
        return done(1, 1);
    }
    if (!std::strcmp(name, "MapVirtualKeyExA")) {
        // (code, type, layout): 0 VK->scan, 1 scan->VK, 2 VK->char, 3 scan->VK (left/right)
        const uint32_t code = arg(0), type = arg(1);
        if (type == 1 || type == 3) return done(code < 256 ? kDikToVk[code] : 0, 3);
        if (type == 0) { for (int k = 1; k < 256; ++k) if (kDikToVk[k] == code) return done((uint32_t)k, 3); return done(0, 3); }
        if (type == 2) return done((uint32_t)vkChar(code, false) & 0xff, 3);
        return done(0, 3);
    }
    if (!std::strcmp(name, "ToAsciiEx")) {
        // (vk, scan, keystate, out WORD*, flags, layout)
        const bool shift = arg(2) && ((m.r8(arg(2) + 0x10) & 0x80) || (m.r8(arg(2) + 0xA0) & 0x80) || (m.r8(arg(2) + 0xA1) & 0x80));
        const bool caps = arg(2) && (m.r8(arg(2) + 0x14) & 1);
        const uint32_t vk = arg(0);
        int c = vkChar(vk, shift != (caps && vk >= 'A' && vk <= 'Z'));
        if (arg(2) && (m.r8(arg(2) + 0x11) & 0x80)) c = 0;   // ctrl: no text
        if (c <= 0) return done(0, 6);
        if (arg(3)) m.w16(arg(3), (uint32_t)c);
        return done(1, 6);
    }
    if (!std::strcmp(name, "MessageBoxA")) {
        std::string t;
        for (uint32_t a = arg(1); a && m.r8(a); ++a) t += (char)m.r8(a);
        std::fprintf(stderr, "[engine] MessageBox: %s\n", t.c_str());
        return done(1, 4);
    }
    // ---- registry: nothing stored ----
    if (!std::strcmp(name, "RegOpenKeyA")) return done(2, 3);
    if (!std::strcmp(name, "RegOpenKeyExA")) return done(2, 5);
    if (!std::strcmp(name, "RegQueryValueExA")) return done(2, 6);
    if (!std::strcmp(name, "RegSetValueExA")) return done(0, 6);
    if (!std::strcmp(name, "RegCloseKey") || !std::strcmp(name, "RegFlushKey")) return done(0, 1);
    // ---- multimedia files (sound is the host's) ----
    // The engine's music player reads a ".wav" song with mmio (open, descend to "fmt " and "data",
    // then buffered reads with mmioGetInfo / mmioAdvance / mmioSetInfo from a 50 ms timer). These
    // were not there (mmioOpenA said no), so no music ever played. Read-only, on the host's files
    // (hostReadPath: an OGG or MP3 song arrives as 16-bit WAV).
    if (!std::strncmp(name, "mmio", 4)) {
        struct Mmio { FILE* f = nullptr; uint32_t buf = 0; };
        static std::mutex mu;
        static std::map<uint32_t, Mmio> files;
        static uint32_t next = 0x6d000000u;
        constexpr uint32_t kBuf = 16384;
        std::lock_guard<std::mutex> lk(mu);
        auto fileOf = [&](uint32_t h) -> Mmio* { auto it = files.find(h); return it == files.end() ? nullptr : &it->second; };
        auto fill = [&](Mmio& io, uint32_t info, long pos) {
            std::fseek(io.f, pos, SEEK_SET);
            const size_t n = std::fread(m.p(io.buf), 1, kBuf, io.f);
            m.w32(info + 20, kBuf); m.w32(info + 24, io.buf); m.w32(info + 28, io.buf);
            m.w32(info + 32, io.buf + (uint32_t)n); m.w32(info + 36, io.buf);
            m.w32(info + 40, (uint32_t)pos); m.w32(info + 44, (uint32_t)(pos + (long)n));
        };
        if (!std::strcmp(name, "mmioOpenA")) {
            std::string win;
            for (uint32_t a = arg(0); a && m.r8(a); ++a) win += (char)m.r8(a);
            std::string path;
            if (win.empty() || (arg(2) & 3) || !hostReadPath(win, path)) {
                if (std::getenv("X86_FILE_TRACE")) std::fprintf(stderr, "[x86] mmioOpen %s: no\n", win.c_str());
                return done(0, 3);
            }
            FILE* f = std::fopen(path.c_str(), "rb");
            if (!f) return done(0, 3);
            const uint32_t h = next += 4;
            files[h] = Mmio{f, space().heapAlloc(kBuf)};
            return done(h, 3);
        }
        Mmio* io = fileOf(arg(0));
        if (!std::strcmp(name, "mmioClose")) {
            if (io) { std::fclose(io->f); space().heapFree(io->buf); files.erase(arg(0)); }
            return done(0, 2);
        }
        if (!io) return done(!std::strcmp(name, "mmioRead") || !std::strcmp(name, "mmioSeek") ? 0xffffffffu : 258u,
                              !std::strcmp(name, "mmioDescend") ? 4 : 3);   // MMIOERR_CANNOTREAD-ish
        if (!std::strcmp(name, "mmioRead")) {
            const uint32_t n = arg(2);
            const size_t got = n ? std::fread(m.p(arg(1)), 1, n, io->f) : 0;
            return done((uint32_t)got, 3);
        }
        if (!std::strcmp(name, "mmioSeek")) {
            const int org = (int)arg(2);
            if (std::fseek(io->f, (long)(int32_t)arg(1), org == 1 ? SEEK_CUR : org == 2 ? SEEK_END : SEEK_SET)) return done(0xffffffffu, 3);
            return done((uint32_t)std::ftell(io->f), 3);
        }
        if (!std::strcmp(name, "mmioDescend")) {
            // MMCKINFO: ckid, cksize, fccType, dwDataOffset, dwFlags
            const uint32_t ck = arg(1), parent = arg(2), fl = arg(3);
            const long end = parent ? (long)(m.r32(parent + 12) + m.r32(parent + 4)) : 0x7fffffffL;
            const uint32_t want = m.r32(ck), wantType = m.r32(ck + 8);
            for (;;) {
                const long at = std::ftell(io->f);
                uint32_t hd[2];
                if (at + 8 > end || std::fread(hd, 1, 8, io->f) != 8) return done(265, 4);   // MMIOERR_CHUNKNOTFOUND
                const bool group = hd[0] == 0x46464952u || hd[0] == 0x5453494cu;   // RIFF, LIST
                uint32_t type = 0;
                if (group && std::fread(&type, 1, 4, io->f) != 4) return done(265, 4);
                const bool hit = (fl & 0x20) ? hd[0] == 0x46464952u && type == wantType
                               : (fl & 0x40) ? hd[0] == 0x5453494cu && type == wantType
                               : (fl & 0x10) ? hd[0] == want
                               : true;
                if (hit) {
                    m.w32(ck, hd[0]); m.w32(ck + 4, hd[1]); m.w32(ck + 8, type);
                    m.w32(ck + 12, (uint32_t)(at + 8)); m.w32(ck + 16, 0);
                    return done(0, 4);
                }
                std::fseek(io->f, at + 8 + (long)hd[1] + (long)(hd[1] & 1), SEEK_SET);
            }
        }
        if (!std::strcmp(name, "mmioAscend")) {
            const uint32_t ck = arg(1);
            const uint32_t size = m.r32(ck + 4);
            std::fseek(io->f, (long)m.r32(ck + 12) + (long)size + (long)(size & 1), SEEK_SET);
            return done(0, 3);
        }
        // buffered reading: the caller reads its buffer between pchNext and pchEndRead
        if (!std::strcmp(name, "mmioGetInfo")) {
            const uint32_t info = arg(1);
            std::memset(m.p(info), 0, 72);
            m.w32(info + 68, arg(0));
            fill(*io, info, std::ftell(io->f));
            return done(0, 3);
        }
        if (!std::strcmp(name, "mmioAdvance")) {
            const uint32_t info = arg(1);
            if (!info) return done(258, 3);
            fill(*io, info, (long)m.r32(info + 40) + (long)(m.r32(info + 28) - m.r32(info + 24)));
            return done(0, 3);
        }
        if (!std::strcmp(name, "mmioSetInfo")) {
            const uint32_t info = arg(1);
            if (info) std::fseek(io->f, (long)m.r32(info + 40) + (long)(m.r32(info + 28) - m.r32(info + 24)), SEEK_SET);
            return done(0, 3);
        }
    }
    if (!std::strcmp(name, "mciSendCommandA")) {
        std::fprintf(stderr, "[engine] mciSendCommand dev %u msg %04x flags %08x param %08x\n", arg(0), arg(1), arg(2), arg(3));
        return done(1, 4);
    }
    // ---- process ----
    if (!std::strcmp(name, "GetCommandLineA")) {
        static uint32_t cl = 0;
        if (!cl) { cl = space().alloc(16); std::memcpy(m.p(cl), "Slrr_GI.exe", 12); }
        return done(cl, 0);
    }
    if (!std::strcmp(name, "ExitProcess") || !std::strcmp(name, "TerminateProcess")) {
        std::fprintf(stderr, "[engine] exit\n");
        std::fflush(stdout);
        engineExitDump();
        std::_Exit(0);
    }
    if (!std::strcmp(name, "GetEnvironmentVariableA")) return done(0, 3);
    if (!std::strcmp(name, "SetEnvironmentVariableA")) return done(1, 2);
    if (!std::strcmp(name, "GetUserDefaultLCID")) return done(0x409, 0);
    if (!std::strcmp(name, "GetLocalTime") || !std::strcmp(name, "GetSystemTime")) {
        // the real clock: the game takes the time of day for a race from it (a scripted run on the
        // frame clock: noon on 1 June 2026 plus the frame clock, the same on every run)
        const std::time_t now = frameMs() > 0 ? (std::time_t)1780315200 + (std::time_t)(usNow() / 1000000) : std::time(nullptr);
        std::tm t = {};
#if defined(_WIN32)
        if (name[3] == 'L') localtime_s(&t, &now); else gmtime_s(&t, &now);
#else
        if (name[3] == 'L') localtime_r(&now, &t); else gmtime_r(&now, &t);
#endif
        const uint32_t p = arg(0);
        m.w16(p, (uint32_t)(t.tm_year + 1900)); m.w16(p + 2, (uint32_t)(t.tm_mon + 1)); m.w16(p + 4, (uint32_t)t.tm_wday);
        m.w16(p + 6, (uint32_t)t.tm_mday); m.w16(p + 8, (uint32_t)t.tm_hour); m.w16(p + 10, (uint32_t)t.tm_min);
        m.w16(p + 12, (uint32_t)t.tm_sec); m.w16(p + 14, (uint32_t)((usNow() / 1000) % 1000));
        return done(0, 1);
    }
    if (!std::strcmp(name, "MulDiv")) { const int64_t r = (int64_t)(int32_t)arg(0) * (int32_t)arg(1) / ((int32_t)arg(2) ? (int32_t)arg(2) : 1); return done((uint32_t)r, 3); }
    if (!std::strcmp(name, "lstrlenA")) { uint32_t n = 0; for (uint32_t a = arg(0); a && m.r8(a + n); ++n) {} return done(n, 1); }
    if (!std::strcmp(name, "VirtualAlloc")) { const uint32_t a = arg(0) ? arg(0) : space().alloc(arg(1), 4096); return done(a, 4); }
    if (!std::strcmp(name, "GlobalAlloc")) return done(space().alloc(arg(1)), 2);
    if (!std::strcmp(name, "LoadLibraryA")) {
        std::string n; for (uint32_t a = arg(0); a && m.r8(a) && n.size() < 260; ++a) n += (char)m.r8(a);
        static std::set<std::string> said;
        if (said.insert(n).second) std::fprintf(stderr, "[engine] LoadLibrary %s: not available\n", n.c_str());
        return done(0, 1);
    }
    if (!std::strcmp(name, "GetModuleHandleA")) {
        // the exe itself; D3DX asks whether d3d9.dll is loaded (to mute its
        // debug output) every time it is used - it is not
        std::string n; for (uint32_t a = arg(0); a && m.r8(a) && n.size() < 260; ++a) n += (char)tolower(m.r8(a));
        return done(n.compare(0, 4, "d3d9") == 0 ? 0 : 0x400000u, 1);
    }
    if (!std::strcmp(name, "GetProcAddress")) return done(0, 2);
    if (!std::strcmp(name, "SetUnhandledExceptionFilter")) return done(0, 1);
    if (!std::strcmp(name, "SysAllocString")) return done(0, 1);
    if (!std::strcmp(name, "SysFreeString") || !std::strcmp(name, "VariantClear")) return done(0, 1);
    if (!std::strcmp(name, "CoTaskMemAlloc")) return done(space().alloc(arg(0)), 1);
    if (!std::strcmp(name, "CoTaskMemFree") || !std::strcmp(name, "CoFreeUnusedLibraries")) return done(0, name[2] == 'T' ? 1 : 0);
    return false;
}

} // namespace x86
} // namespace slrr
