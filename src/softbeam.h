// SLRR 3.0 - a soft-beam body (src/softbeam.cpp, docs/softbeam.md).
#pragma once
#include <cstdint>
#include <string>

namespace slrr {
namespace softbeam {

constexpr int kNX = 5, kNY = 3, kNZ = 9, kNodes = kNX * kNY * kNZ;   // across, up, along the car

struct Config {
    bool on = false, log = false;
    float crushForce = 250000.f;  // N the body's structure gives way at: crush = absorbed energy / this
    float absorbed = 0.6f;        // share of the energy a hit takes out of the car that goes into bending it
    float beamStiff = 0.5f;       // 0..1, how hard a beam holds its length in one pass
    float yield = 0.015f;         // strain a beam takes before it bends for good
    float coreHold = 0.35f;       // 0..1, how hard the cabin's nodes hold their place (the crumple zones: 0.03)
    float maxCrush = 0.55f;       // m, furthest a node can be bent in
    int iterations = 4;
    bool primary = true;          // the game's own crumple (its lattice on the body mesh, 0x48DBB0) is left out
};
const Config& cfg();
bool isSetting(const std::string& key);

// what the renderer needs: the lattice's box in the car's frame and each node's displacement (m)
struct Field {
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    float d[kNodes][3] = {};
    float most = 0.f;            // the largest displacement
};

// The car's box (car frame) from its wheels; the lattice is laid in it the first time.
void setBox(uint32_t car, const float lo[3], const float hi[3]);
bool haveBody(uint32_t car);
// A contact on a car this step: where (car frame), the normal into the body, the step's impulse
// (N s) and how fast the car was closing on it along that normal (m/s).
void contact(uint32_t car, const float p[3], const float nIn[3], float J, float closing);
// one world step for a car (only bodies that were hit do any work)
void step(uint32_t car);
bool field(uint32_t car, Field& out);
// how far the body is bent in near p (car frame), m
float crushNear(uint32_t car, const float p[3], float radius);
void reset(uint32_t car);

// the offline check (slrr_vm --softbeam-test): a car into a wall at a few speeds
int selfTest();

}  // namespace softbeam
}  // namespace slrr
