// The physics rate (docs/physics-rate.md).
//
// The engine's world (Physics_InitWorld 0x4A5580) stores its longest step, 0.02 s, at world+8
// (and the last step's dt at +0xC). The game loop (0x428450) cuts each frame's time into steps no
// longer than world+8, carrying the remainder, and calls the world step (0x4A5190) for each: so
// world+8 alone sets the physics rate. Stock: 50 Hz.
//
// physics.cfg in the game folder, `physics_hz N` (25..2000, default 50), or SLRR_PHYSICS_HZ,
// sets it. 50 writes the engine's own 0.02 exactly, so a run without the file is unchanged.
//
// The world step is timed: every 5 s the log has a [physics] line with the rate, steps per second
// of real time, the cost of a step and the share of real time the physics took. Above ~100 %
// the game cannot keep up: the loop caps a frame's time, so the simulation then runs slower than
// real time rather than spiralling.
#include "x86rt.h"
#include "x86host.h"
#include "x86verify.h"
#include "tyre_model.h"
#include "nodebeam_tyre.h"
namespace slrr { namespace engine { bool isSetting(const std::string& key); } namespace drivetrain { bool isSetting(const std::string& key); } namespace aero { bool isSetting(const std::string& key); } namespace softbeam { bool isSetting(const std::string& key); } namespace fx { bool isSetting(const std::string& key); } namespace impact { bool isSetting(const std::string& key); void afterStep(x86::M& m, float dt); void beforeStep(x86::M& m); } }
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace slrr {

void h_gh_4a5580(x86::M& m);   // Physics_InitWorld (decompiled)

namespace {
using Clock = std::chrono::steady_clock;

float loadHz() {
    float hz = 50.f;
    int read = 0;
    std::ifstream f(x86::gameRoot() + "/physics.cfg");
    std::string line;
    while (std::getline(f, line)) {
        line = line.substr(0, line.find('#'));
        std::istringstream ss(line);
        std::string k, v;
        if (!(ss >> k >> v)) continue;
        if (k == "physics_hz") { hz = (float)std::atof(v.c_str()); ++read; }
        else if (!tyre::isSetting(k) && !engine::isSetting(k) && !nodebeam::isSetting(k) && !drivetrain::isSetting(k) && !aero::isSetting(k) && !impact::isSetting(k) && !softbeam::isSetting(k) && !fx::isSetting(k)) std::fprintf(stderr, "[physics] physics.cfg: unknown setting \"%s\"\n", k.c_str());
    }
    if (const char* e = std::getenv("SLRR_PHYSICS_HZ")) { hz = (float)std::atof(e); read = 2; }
    hz = std::min(2000.f, std::max(25.f, hz));
    std::fprintf(stderr, "[physics] %.0f Hz (step %.4f s)%s\n", hz, 1.f / hz,
                 read == 2 ? ", from SLRR_PHYSICS_HZ" : read ? ", from physics.cfg" : ", the engine's own");
    return hz;
}

float hz() {
    static const float h = loadHz();
    return h;
}

struct Stats {
    Clock::time_point since = Clock::now();
    uint64_t steps = 0;
    double busy = 0.0, sim = 0.0;
} gStats;

void worldStep(x86::M& m) {
    const float dt = m.rf(m.esp + 4);
    const auto t0 = Clock::now();
    impact::beforeStep(m);
    x86::translated(0x4a5190)(m);
    impact::afterStep(m, dt);   // hinged parts a hit sprung open (src/impact_damage.cpp), between the steps
    const auto t1 = Clock::now();
    Stats& s = gStats;
    if (m.eax) { ++s.steps; s.sim += dt; }   // 0: below the engine's 0.0001 s, nothing was stepped
    s.busy += std::chrono::duration<double>(t1 - t0).count();
    const double real = std::chrono::duration<double>(t1 - s.since).count();
    if (real >= 5.0) {
        if (s.steps)
            std::fprintf(stderr, "[physics] %.0f Hz: %.0f steps/s, %.3f ms a step, %.0f%% of real time, simulated %.2f s per real s\n",
                         hz(), s.steps / real, 1000.0 * s.busy / s.steps, 100.0 * s.busy / real, s.sim / real);
        s = Stats();
        s.since = t1;
    }
}
}  // namespace

// Physics_InitWorld(world): the engine's own, then the longest step from physics.cfg.
void h_physWorldInit(x86::M& m) {
    const uint32_t world = m.ecx;
    h_gh_4a5580(m);
    const float step = hz() == 50.f ? m.rf(world + 8) : 1.f / hz();   // 50: keep the engine's 0.02 bit for bit
    m.wf(world + 8, step);
    m.wf(world + 0xc, step);
}

// Physics_WorldStep(dt), timed.
void h_physWorldStep(x86::M& m) { x86::nativeEntry(m, 0x4a5190, worldStep, "physWorldStep"); }

}  // namespace slrr
