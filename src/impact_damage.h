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
struct Visual {
    Pose pose;
    int nDents = 0, nScratches = 0;
    Dent dents[kMaxDents];
    Scratch scratches[kMaxScratches];
};

bool isSetting(const std::string& key);
bool on();
bool visualOn();
// the wheel step: keep a damaged car's pose current
void notePose(x86::M& m, uint32_t car);
// the alignment a hit left on a wheel (deg): toe (+ out), camber (- = top in)
void wheelOffsets(uint32_t car, int idx, float& toeDeg, float& camberDeg);
// the radiator's damage, 0..1
float radiator(uint32_t car);
// for the renderer: a damaged car whose body is within tol (physics metres) of pos
bool nearCar(const float pos[3], float tol, Visual& out);

}  // namespace impact
}  // namespace slrr
