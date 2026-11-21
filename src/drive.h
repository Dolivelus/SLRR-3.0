// A car that can be driven, so there is something for the AI to control.
//
// The shipped engine drives its cars with a full rigid-body solver and the
// car's physics bodies; nothing of that is decoded. What IS decoded is every
// number this model needs, and it all comes out of the car's own `.cfg`:
//
//   body  <pos> <rot> <mass> <shape>    mass and where it sits -> CG, inertia
//   type  <mass> sphere <R>             the next wheel's mass and radius
//   wheel <pos> <rot> <s> <d> <b> <h>   where it is, and FOUR FLAGS
//   maxsteer 0.65 2.736                 max steer in rad, and the WHEELBASE
//   brakepower 1000.0 2000.0            front and rear brake torque, Nm
//   ratios / rearendratio               the gearbox
//
// The four wheel flags are (steered, driven, braked, handbrake): a Baiern's
// fronts read `1 0 1 0` and its rears `0 1 1 1`, which is a rear-wheel-drive
// car with a handbrake on the back axle, and `maxsteer`'s second field is
// 2.736 on a car whose wheel z values are -1.480 and +1.256 - exactly the
// wheelbase. That is the whole drivetrain layout, read rather than assumed.
//
// The one input that is NOT decoded is engine torque. `enginepower` is six
// numbers and in all 23 shipped car cfgs the first four are identical
// (100, 4, 0.00006, 0.003); only the last two move, over 500..1100 and
// 28..75. The real engine in this game is built from parts and measured on
// the dyno, so the cfg line is a fallback, and this model takes a torque
// curve as an explicit parameter rather than pretending to read one.
//
// The tyres are the project's own Pacejka '94 implementation with a
// compound loaded from tyres/*.tyre, so the grip is real even though the
// chassis is a two-axle model rather than four independent suspensions.
#pragma once
#include "car.h"
#include "pacejka.h"
#include <string>
#include <vector>

namespace slrr {

struct VehicleSpec {
    std::string name;
    float mass = 1200.f;          // kg, body + wheels
    float yawInertia = 1800.f;    // kg m^2 about y through the CG
    float a = 1.2f, b = 1.4f;     // CG to front / rear axle, m
    float cgHeight = 0.45f;       // m, for longitudinal load transfer
    // Track width per axle, from the `wheel` lines' x positions. Lateral
    // load transfer is inversely proportional to it, so a guess here is a
    // guess at the whole cornering balance.
    float trackF = 1.45f, trackR = 1.45f;
    // Wheel-rate per corner, N/m. `spring <force> <damping> <travel>` sits
    // above each `wheel` in the chassis cfg and is the floor the installed
    // Spring part tunes away from; Spring.java's own default is 20000 N/m
    // with `damping = force * 0.15` computed in calcStuffs(), which throws
    // away whatever damping the part declared.
    float springF = 20000.f, springR = 20000.f;
    float dampF = 3000.f, dampR = 3000.f;     // N/(m/s) per corner, bound
    // Roll-centre height above ground per axle, m. This is the half of the
    // lateral transfer that goes through the LINKAGE rather than the
    // springs, and it is the number stock SLRR destroys: Suspension.java
    // defaults the instant centres to 10000 and Chassis.updatevariables()
    // resets them to 10000 on every update, so the geometric share is
    // nil and every car rolls entirely on its springs. Negative means
    // "disabled", which reproduces stock.
    float rollCentreF = -1.f, rollCentreR = -1.f;
    float wheelRadius = 0.31f;
    float maxSteer = 0.55f;       // rad
    float brakeFront = 1000.f, brakeRear = 2000.f;   // Nm per axle
    std::vector<float> gears;     // forward ratios, highest first in the cfg
    float finalDrive = 4.41f;
    float reverseRatio = 4.4f;    // magnitude; the cfg writes it negative
    bool  driveFront = false, driveRear = true;
    // Engine. Modelled, not decoded - see the header comment.
    float peakTorque = 300.f;     // Nm
    float peakTorqueRpm = 4500.f;
    // The engine's real curve when there is one (DynoData.calcDyno): Nm at
    // 0, step, 2*step ... rpm. Empty: the hump above.
    std::vector<float> torqueCurve;
    float torqueStep = 0.f;
    void setTorqueCurve(const std::vector<float>& tq, float step);
    float redline = 7000.f;
    float idleRpm = 900.f;
    // Resistance. 0.5*rho*Cd*A and the rolling coefficient.
    float dragK = 0.35f;
    float rollK = 0.015f;
    PacA  pacA;
    PacB  pacB;
    bool  haveTyre = false;
    float mu = 1.15f;             // peak lateral friction, set by loadTyre

    // --- damage, per corner FL FR RL RR -----------------------------------
    // Neutral values mean an undamaged car, so nothing below changes the
    // model until damageApply() has been called. See damage.h.
    float gripScale[4]   = {1, 1, 1, 1};   // tyre/rim condition
    float brakeScale[4]  = {1, 1, 1, 1};   // brake condition
    float springScale[4] = {1, 1, 1, 1};   // spring/damper condition
    float camberDeg[4]   = {0, 0, 0, 0};   // alignment error from a bent corner
    float toeDeg[4]      = {0, 0, 0, 0};
    float rollDrag[4]    = {0, 0, 0, 0};   // extra rolling resistance, N
    float powerScale     = 1.f;            // engine * clutch * gearbox

    // Everything structural from the cfg. Engine and tyre are left at their
    // defaults; fill them separately.
    // `root` lets it read each physics body's own mesh for that body's
    // centroid, which is what makes the CG and the yaw inertia real: a
    // `body` line places a MESH, so its `pos` is where the mesh origin
    // goes, not where its mass is. The 620 kg frame of a Nonus is placed at
    // z = +0.513 but spans the whole car, and weighting by the placement
    // alone drags the CG 30 cm rearward of where it belongs.
    static VehicleSpec fromCfg(const CarCfg& cfg, const std::string& name,
                               const std::string& root = std::string());
    // Load a tyres/*.tyre compound into pacA/pacB.
    bool loadTyre(const std::string& file, std::string* err);
    float engineTorque(float rpm) const;
    // Peak lateral friction coefficient at the car's own static axle load,
    // found by sweeping the slip angle through the loaded Pacejka set. The
    // driver plans its corner speeds from this rather than from a constant,
    // so a car on semi-slicks slows for a corner a car on slicks takes
    // flat, instead of both believing the same number and one of them
    // sliding off.
    float peakMu() const;
};

// A car's footprint on the ground, which is all a planar model needs to
// collide with. `halfF` is half the length along the car's forward axis and
// `halfL` half the width.
struct CarShape {
    float halfF = 2.1f;
    float halfL = 0.85f;
};

// One wall of the world, as the map's own physics meshes give it: a segment
// on the ground plane with the height band it spans.
struct WallSeg {
    float x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    float yLo = 0, yHi = 0;
    int   src = -1;               // which render batch it came from (tracing)
};

struct DriverControls {
    float steer = 0.f;        // -1..1, fraction of maxSteer, +ve left
    float throttle = 0.f;     // 0..1
    float brake = 0.f;        // 0..1
    float handbrake = 0.f;    // 0..1
    int   gear = 1;           // 1-based forward gear; 0 neutral, -1 reverse
};

struct VehicleState {
    float pos[3] = {0, 0, 0};
    float yaw = 0.f;          // radians, 0 = +z
    float vx = 0.f;           // body forward velocity, m/s
    float vy = 0.f;           // body lateral velocity, +ve left
    float r  = 0.f;           // yaw rate, rad/s
    int   gear = 1;
    float rpm = 900.f;
    // Diagnostics the AI and the harness read back.
    float latAccel = 0.f, longAccel = 0.f;
    // The four corner loads in newtons, FL FR RL RR. Diagnostics, and what
    // the tyre model is actually evaluated at.
    float fz[4] = {0, 0, 0, 0};
    float rollDeg = 0.f;      // body roll angle, degrees
    float slipFront = 0.f, slipRear = 0.f;
    float sideslip = 0.f;     // radians between where it points and where it goes
    bool  spun = false;
    // Dissipated power, watts, per corner where it has one. These are what
    // the wear side of the damage model consumes, and they are computed on
    // the way to a force rather than guessed afterwards: slip power is
    // Fy * v * sin(alpha), brake power is the brake force times the road
    // speed, and damper power comes from the corner load's own rate of
    // change divided by the wheel rate, which is the suspension velocity a
    // planar model can still see.
    float tyreW[4] = {0, 0, 0, 0};
    float brakeW[4] = {0, 0, 0, 0};
    float damperW[4] = {0, 0, 0, 0};
    float engineW = 0.f;
    float prevFz[4] = {0, 0, 0, 0};   // for the damper velocity

    float speed() const;
    void  step(const VehicleSpec& s, const DriverControls& c, float dt);
    // The model is PLANAR: it integrates x, z and yaw and never touches y.
    // Height comes from the road, so whoever owns the car sets it from the
    // line it is on. Without this the car keeps its starting height for
    // the whole drive, and over a city with bridges and embankments that
    // is fourteen metres of error by the finish.
    void  setHeight(float y) { pos[1] = y; }
    void  placeOn(const float p[3], const float tangent[3], float v);
};

// --- collision -----------------------------------------------------------
//
// The vehicle model is planar: position, heading, body-frame velocities and
// a yaw rate. So is the collision. A car is an oriented box on the ground,
// and the response is an ordinary impulse at the contact point, which the
// planar state carries exactly - a point `d` from the centre moves at
//     v_point = v_centre + r * (d.z, -d.x)
// which falls straight out of the model's own integration
//     pos.x += (vx sin y + vy cos y) dt
//     pos.z += (vx cos y - vy sin y) dt
// so forward is (sin y, cos y), left is (cos y, -sin y), and the perpendicular
// of an offset is (d.z, -d.x).

// Push two cars apart and exchange momentum. Returns the impulse magnitude,
// or 0 when they were not touching.
// `ptBody`, when given, receives the contact point in A's OWN body frame -
// x to the right, y 0 (the model is planar, so the height of a contact is not
// known and the damage model weights it at half anyway), z forward. That is
// what the damage model needs to know WHICH END of the car was hit.
float collideCars(VehicleState& A, const VehicleSpec& sa, const CarShape& ca,
                  VehicleState& B, const VehicleSpec& sb, const CarShape& cb,
                  float restitution = 0.15f, float friction = 0.45f,
                  float* ptBody = nullptr);

// Collide a car against a TRAFFIC car - one that is on rails.
//
// A traffic car follows a path: it has a position, a heading and a speed
// along that path, and no way to be pushed sideways or spun without a
// dynamic model it does not have. So it is collided as a real box with real
// mass, and then only the part of its response that it CAN express is kept:
// the change in speed along its own heading. The rest is absorbed, which is
// what "on rails" means and is far closer to the truth than the alternatives
// - an immovable bollard that launches the player, or nothing at all, which
// is what the game did when you drove through sixty cars without touching
// one of them.
//
// `tx, tz, tyaw` are the traffic car's pose and `tspeed` its speed along its
// own forward axis; `tspeed` is updated in place. Returns the impulse.
float collideTraffic(VehicleState& A, const VehicleSpec& sa, const CarShape& ca,
                     float tx, float ty, float tz, float tyaw, float& tspeed,
                     const CarShape& ct, float tmass = 1400.f,
                     float restitution = 0.2f, float friction = 0.5f,
                     float* ptBody = nullptr);

// Push one car out of the world. Returns the number of walls it hit.
int collideWalls(VehicleState& v, const VehicleSpec& s, const CarShape& cs,
                 const WallSeg* walls, size_t count,
                 float restitution = 0.1f, float friction = 0.6f,
                 float* ptBody = nullptr, float* biggest = nullptr);

} // namespace slrr
