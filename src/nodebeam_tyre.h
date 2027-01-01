// SLRR 3.0 - node-beam tyre (docs/nodebeam-tyre.md).
//
// A ring of carcass nodes on the rim, tied to it by the sidewall and to each other by the cords
// (tension from the inflation pressure), with a block of tread rubber under every node. The
// blocks in the contact patch grip the road and shear, and slide where the local pressure times
// the friction cannot hold them. The tyre's force is the sum of the blocks', so the build-up as the
// tyre rolls, the drop past the peak, combined slip and the pneumatic trail all come from the
// nodes. The car's own tyre sets the friction and the linear stiffness (the game's evaluator is
// asked once per tyre), so every car keeps its grip level.
//
// Used for the player's car and the AI racers (brains racing: AI_race, AI_spline, the grid);
// traffic, police and the parked street racers keep the evaluator (src/tyre_model.cpp).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace slrr {
namespace x86 { struct M; }
namespace nodebeam {

// physics.cfg: true for this module's settings
bool isSetting(const std::string& key);
bool enabled();

// whether this car's wheels run the node-beam tyre (the player's car, or a racing AI's)
bool forCar(uint32_t car);

// The step's tyre call, for a node-beam car. In: the wheel (esi), the car, the engine's slip
// velocities in its own slip frame (lat = the axle direction, lon = rolling; the engine's slip
// vector is (sin th, cos th k)), the rolling speed, load, tyre data. Out: the force's parts in the
// same frame and sign as the engine's split (Fy = F sin th / S, Fx = F cos th k / S).
struct In {
    uint32_t wheel = 0, car = 0;
    float vLat = 0, vLon = 0;      // slip velocity, m/s (lateral: the axle; longitudinal: tread - ground)
    float vRoll = 0;               // the ground's speed along the wheel, m/s (>= 0)
    float tread = 0;               // the tread's speed (spin * radius), signed as the engine's
    float fz = 0, radius = 0.3f, dt = 0.001f;
    float muPeak = 1, muSlide = 0.8f, cStiff = 0;   // from the car's own tyre: peak and sliding mu, N per unit slip
    float pressure = 0, kt = 0;    // bar, N/m (0: unknown)
    float width = 0;               // tread width, m (the wheel's own, WheelRef.setWidth; 0: the setting)
    float muScale = 1;             // camber etc.
};
// The car's own tyre at the current load, from the game's evaluator (src/tyre_model.cpp asks it
// when needProbe says so): peak mu, sliding mu (S = 1), slope per unit slip at S = 0.02.
bool needProbe(uint32_t wheel, float fz, float dt);
void calibrate(uint32_t wheel, float muPeak, float muSlide, float cStiff);

struct Out {
    float fLat = 0, fLon = 0, mz = 0, patch = 0;
    float sliding = 0;     // share of the patch's blocks sliding, 0..1
    float slideWork = 0;   // J this step: friction times sliding speed (what makes the tyre squeal)
    float temp = 0;        // tread temperature, deg C (tyre_temperature)
    bool ok = false;
};
Out step(const In& in);

// What the renderer needs to bend the tyre: per wheel, the ring's node displacements in the
// wheel's frame (radial, lateral, circumferential), the angle of node 0 against the rim, and the
// flattening at the contact patch. Empty when the wheel is not a node-beam one.
struct Shape {
    int nodes = 0;
    float phase = 0;               // rad, node 0's angle (the ring turns with the rim)
    float bottom = 0;              // rad, where the road is in the rim's frame
    std::vector<float> radial, lateral, circ;
};
bool shape(uint32_t wheel, Shape& out);

// For the renderer (src/d3d9gl.cpp): a node-beam wheel's hub in the world, set by the physics each
// step, and what a tyre drawn there should look like. bins: the carcass's sideways (x) and
// along-the-tread (y) displacement, m, in 24 bins of the angle from the road (bin 12 = the road,
// bin 0 = the top). Found for a draw whose world translation is within `tol` of a hub.
constexpr int kVisualBins = 24;
struct Visual {
    float r = 0, delta = 0, scale = 1, rim = 0.62f, bulge = 0.8f;   // bulge: the sidewall's sideways barrel for a deflection
    float bins[kVisualBins][2] = {};
    float hub[3] = {0, 0, 0};
    float units = 1;   // render units per physics metre (the renderer draws at 10x)
};
void setHub(uint32_t wheel, const float hub[3]);
bool visualNear(const float pos[3], float tol, Visual& out);
bool visualsOn();
// diagnostics: the nearest live hub to pos (false if none), its distance
bool nearestHub(const float pos[3], float& dist, float hub[3]);

}  // namespace nodebeam
}  // namespace slrr
