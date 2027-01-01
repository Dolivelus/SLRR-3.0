// Running the original engine (translated, src/gen/engine_*.cpp) as the game.
//
// The engine runs the whole game - its VM on the shipped scripts, physics,
// bots, traffic, its renderer - and this file is the platform under it: the
// window and its input become the engine's DirectInput devices and cursor,
// its Direct3D 9 device draws through d3d9gl, frames go to the window (or to
// PNGs when there is no display). See docs/engine-physics-lift.md.
#pragma once
#include <string>
#include <vector>

namespace slrr {

struct EngineOptions {
    int width = 800, height = 600;      // the window; the engine picks its own mode from save/game/options
    bool fullscreen = false;            // full screen even if the game's options say windowed
    bool windowed = false;              // a window even if the game's options say full screen
    int frames = 0;                     // stop after this many presented frames (0: until the game exits)
    int fps = 60;                       // cap on presented frames per second (0: none)
    std::string recordDir;              // PNGs of presented frames go here...
    int recordEvery = 0;                // ...every this many frames (0: none)
    bool headless = false;              // do not open a window even if there is a display
    bool stretch = false;               // the frame fills the window, whatever its shape
    bool nodraw = false;                // draw only the frames that are recorded (scripted runs)
    std::string wavPath;                // record the sound here instead of playing it
    // Scripted input, for runs nobody watches: a key (DirectInput scan
    // code) held for a few frames, or a left click at a point given as
    // fractions of the screen. Their frame numbers count only frames in
    // which the engine was not loading, so a script does not depend on how
    // long a load takes.
    struct Key { int frame, dik, len = 6; };   // held for len script frames
    struct Click { int frame; float x, y; float x1 = 0, y1 = 0; int dur = 0; int button = 0; };   // dur < 0: a move only; dur > 0: a drag to (x1, y1) over dur frames, the button held
    std::vector<Key> keys;
    std::vector<Click> clicks;
};

// Boots the engine from `root` (the game folder, holding Slrr_GI.exe) and
// runs it. Returns the process exit code; the engine's own ExitProcess ends
// the process directly.
int runEngine(const std::string& root, const EngineOptions& o);

// Whether this build has the translated engine and a GL to draw it with.
bool engineAvailable();

} // namespace slrr
