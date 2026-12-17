// SLRR 3.0 - H-pattern shifter support. See hshifter.h and docs/h-shifter.md.
//
// The car (Slrr_GI.exe): current gear car+0x1DF8 (0 neutral, 1..n forward, 7 reverse; n =
// type+0x1C), the gear-change routine 0x44D040 (type, car, up): shift timers car+0x1E0C/+0x1E10
// (the automatic box waits for them) and the shift sound. The game's own up/down shifts set
// +0x1DF8 and call it the same way (0x44D5E3, 0x44D6DC).
//
// shifter.cfg (game folder), all optional:
//   h_shifter auto|1|0            auto: a controller whose name has "shift", "TH8" or "H-pattern"
//   h_shifter_device <text>       a part of the shifter's name (overrides the guess)
//   h_shifter_buttons 1 2 3 4 5 6 7 8   the buttons (from 1) of gears 1..7 and reverse; 0 = none
//   h_shifter_xy auto|1|0         a shifter that reports its gate as an X/Y position
//   h_shifter_columns 3|4         X/Y gate columns (4: the fourth is 7th up, reverse down)
//   h_shifter_neutral 1|0         lever in neutral = neutral (1), or keep the gear (0)
// The log names every button and position the first time it is used, to map them.
#include "hshifter.h"
#include "x86rt.h"
#include "x86host.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <vector>

namespace slrr {
namespace hshift {
namespace {

struct Cfg {
    int mode = -1;                  // -1 auto, 0 off, 1 on
    std::string device;             // part of the name, lower case
    int buttons[8] = {1, 2, 3, 4, 5, 6, 7, 8};   // gears 1..7, reverse (1-based, 0 none)
    int xy = -1;                    // -1 auto, 0 off, 1 on
    int columns = 3;
    bool neutral = true;
};

std::string lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }

Cfg load() {
    Cfg c;
    std::ifstream f(x86::gameRoot() + "/shifter.cfg");
    std::string line;
    while (std::getline(f, line)) {
        line = line.substr(0, line.find('#'));
        std::istringstream ss(line);
        std::string k;
        if (!(ss >> k)) continue;
        std::string v;
        if (k == "h_shifter_buttons") {
            for (int i = 0; i < 8; ++i) { int b = 0; if (ss >> b) c.buttons[i] = std::max(0, std::min(128, b)); }
            continue;
        }
        if (!(ss >> v)) continue;
        if (k == "h_shifter") c.mode = v == "auto" ? -1 : std::atoi(v.c_str()) ? 1 : 0;
        else if (k == "h_shifter_device") { std::string rest; std::getline(ss, rest); c.device = lower(v + rest); }
        else if (k == "h_shifter_xy") c.xy = v == "auto" ? -1 : std::atoi(v.c_str()) ? 1 : 0;
        else if (k == "h_shifter_columns") c.columns = std::atoi(v.c_str()) == 4 ? 4 : 3;
        else if (k == "h_shifter_neutral") c.neutral = std::atoi(v.c_str()) != 0;
        else std::fprintf(stderr, "[shifter] shifter.cfg: unknown setting %s\n", k.c_str());
    }
    return c;
}

const Cfg& cfg() { static const Cfg c = load(); return c; }

bool isShifter(const std::string& name) {
    const Cfg& c = cfg();
    if (c.mode == 0) return false;
    const std::string n = lower(name);
    if (!c.device.empty()) return n.find(c.device) != std::string::npos;
    return n.find("shift") != std::string::npos || n.find("th8") != std::string::npos ||
           n.find("h-pattern") != std::string::npos || n.find("h pattern") != std::string::npos;
}

std::mutex gMu;
std::string gName;                  // the shifter in use
std::atomic<int> gLever{-1};        // -1 not known, 0 neutral, 1..7, 8 reverse
uint32_t gTold[4] = {};             // buttons already named in the log
int gToldPos = 0;                   // X/Y positions already named (bit per gear)
bool gXyMoved = false;

int fromXy(int32_t x, int32_t y) {
    // DIJOYSTATE axes are 0..65535 here (the engine's data format ranges)
    const float fx = x / 65535.f, fy = y / 65535.f;
    const bool up = fy < 0.25f, down = fy > 0.75f;
    if (!up && !down) return 0;
    const int cols = cfg().columns;
    int col = (int)(fx * cols);
    col = std::max(0, std::min(cols - 1, col));
    if (col == 3) return up ? 7 : 8;
    return col * 2 + (up ? 1 : 2);
}

}  // namespace

void deviceState(const std::string& name, const uint8_t* buf, uint32_t size) {
    if (size < 80 || !isShifter(name)) return;
    const Cfg& c = cfg();
    std::lock_guard<std::mutex> lk(gMu);
    if (gName.empty()) {
        gName = name;
        std::fprintf(stderr, "[shifter] H-pattern shifter: %s (gear buttons %d %d %d %d %d %d %d, reverse %d; shifter.cfg)\n",
                     name.c_str(), c.buttons[0], c.buttons[1], c.buttons[2], c.buttons[3], c.buttons[4], c.buttons[5],
                     c.buttons[6], c.buttons[7]);
    } else if (gName != name) return;     // one shifter
    const int nb = size >= 272 ? 128 : 32;
    const uint8_t* b = buf + 48;          // rgbButtons
    int lever = 0;
    bool any = false;
    for (int i = 0; i < nb; ++i) {
        if (!(b[i] & 0x80)) continue;
        any = true;
        if (!(gTold[i >> 5] & (1u << (i & 31)))) {
            gTold[i >> 5] |= 1u << (i & 31);
            int g = 0;
            for (int k = 0; k < 8; ++k) if (c.buttons[k] == i + 1) g = k + 1;
            std::fprintf(stderr, "[shifter] button %d: %s\n", i + 1,
                         g == 8 ? "reverse" : g ? (std::string("gear ") + char('0' + g)).c_str() : "not a gear (h_shifter_buttons)");
        }
        for (int k = 0; k < 8; ++k) if (c.buttons[k] == i + 1) lever = k + 1;
    }
    // a shifter that reports its gate as an X/Y position (no gear button pressed)
    if (!any && c.xy != 0) {
        int32_t x, y;
        std::memcpy(&x, buf, 4);
        std::memcpy(&y, buf + 4, 4);
        const int g = fromXy(x, y);
        if (g && (c.xy == 1 || gXyMoved || std::abs(y - 32767) > 20000)) {
            gXyMoved = true;
            lever = g;
            if (!(gToldPos & (1 << g))) {
                gToldPos |= 1 << g;
                std::fprintf(stderr, "[shifter] lever at X %d Y %d: %s\n", x, y,
                             g == 8 ? "reverse" : (std::string("gear ") + char('0' + g)).c_str());
            }
        }
    }
    gLever = lever;
}

void step(x86::M& m, uint32_t car, uint32_t type) {
    static int applied = -1;              // the lever position last acted on
    const int lever = gLever.load();
    if (lever < 0 || lever == applied) return;
    const bool first = applied < 0;
    applied = lever;                      // only a move of the lever shifts: the keys still work
    if (first) return;                    // where it rests when driving starts is not a shift
    if (lever == 0 && !cfg().neutral) return;
    const int gears = (int)m.r32(type + 0x1C);
    const int want = lever == 8 ? 7 : lever;
    if (want != 7 && want > gears) return;           // this box has no such gear
    const int cur = (int)m.r32(car + 0x1DF8);
    if (cur == want) return;
    m.w32(car + 0x1DF8, (uint32_t)want);
    // the game's gear-change routine (timers, sound), called as the game calls it:
    // cdecl (type, car, up). The registers and FPU around this point are put back after.
    x86::M save = m;
    m.push(want > cur || want == 0 ? 1u : 0u);
    m.push(car);
    m.push(type);
    m.push(0u);                           // return address (the translation does not use it)
    x86::translated(0x44D040u)(m);
    save.steps = m.steps;
    m = save;
    std::fprintf(stderr, "[shifter] %s\n", want == 7 ? "reverse" : want == 0 ? "neutral" : (std::string("gear ") + char('0' + want)).c_str());
}

}  // namespace hshift
}  // namespace slrr
