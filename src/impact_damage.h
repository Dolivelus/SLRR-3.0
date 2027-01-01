// SLRR 3.0 - damage from the impact's energy (src/impact_damage.cpp, docs/impact-damage.md).
#pragma once
#include <cstdint>
#include <string>

namespace slrr {
namespace x86 { struct M; }
namespace impact {

constexpr int kMaxDents = 24, kMaxScratches = 16;
struct Dent { float p[3] = {0, 0, 0}, n[3] = {0, 0, 0}, radius = 0, depth = 0; };   // car frame, m; n into the body
struct Scratch { float p[3] = {0, 0, 0}, radius = 0, strength = 0; };
struct Pose { float pos[3] = {0, 0, 0}, rot[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}; };   // world = rot local + pos (m)
struct Fall { float hit[3] = {0, 0, 0}; double t = 0; };   // a part fell off: where the hit was (car frame), when (seconds)
constexpr int kMaxFalls = 4;
struct Visual {
    Pose pose;
    uint32_t car = 0;
    double born = 0;            // when this damage began (a repair ends it)
    float vel[3] = {0, 0, 0};   // the body's velocity (m/s, world)
    int nFalls = 0;
    Fall falls[kMaxFalls];      // the last few, newest first
    int nDents = 0, nScratches = 0;
    Dent dents[kMaxDents];
    Scratch scratches[kMaxScratches];
};

bool isSetting(const std::string& key);
bool on();
bool visualOn();
// the wheel step: keep a damaged car's pose current
void notePose(x86::M& m, uint32_t car, uint32_t carType);   // (the car step's this: it counts the wheels, +0x1F40)
// the alignment a hit left on a wheel (deg): toe (+ out), camber (- = top in)
void wheelOffsets(uint32_t car, int idx, float& toeDeg, float& camberDeg);
// the radiator's damage, 0..1
float radiator(uint32_t car);
// for the renderer: a damaged car whose body is within tol (physics metres) of pos
bool nearCar(const float pos[3], float tol, Visual& out);
// the same for one car, wherever it is
bool carVisual(uint32_t car, Visual& out);
// the energy (J) of the hits on a car within r of p (car frame) since t
float energyNear(uint32_t car, const float p[3], float r, double since);
// the paint shop is at work (its natives ran in the last 3 s)
void notePainting();
bool painting();
// a part repainted: the scratches within its box (car frame) are gone; how many
int clearScratches(uint32_t car, const float lo[3], const float hi[3]);
// the clock the falls are timed on (seconds)
double now();
// parts falling off: on, and the renderer's split of a long part (a bumper) in two
bool detachOn();
bool splitOn();
float splitEnergy();   // J on the half left on the car before it falls too
// between the world's steps (src/physics_rate.cpp): the flaps a hit has sprung open
void afterStep(x86::M& m, float dt);
void beforeStep(x86::M& m);   // (where every car is, so a step that throws one through a wall can be undone)

}  // namespace impact
}  // namespace slrr
