#include "drive.h"
#include "rpk.h"
#include "scx.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace slrr {
namespace {
const float kPi = 3.14159265358979f;
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
} // namespace

// Where a physics body's mass actually sits: the mean of its mesh's
// vertices, in car space, offset by the body's placement. Falls back to the
// placement alone when the mesh is not on disk.
static void bodyCentre(const CarCfg::Body& bd, const std::string& root,
                       double out[3]) {
    for (int k = 0; k < 3; k++) out[k] = bd.pos[k];
    if (root.empty() || bd.shape.empty() || bd.shape == "sphere") return;
    std::string rel = bd.shape;
    for (char& ch : rel) if (ch == '\\') ch = '/';
    const std::string path = resolveCaseInsensitive(root, rel);
    if (path.empty()) return;
    ScxFile f;
    std::string err;
    if (!loadScx(path, f, &err)) return;
    double sx = 0, sy = 0, sz = 0;
    size_t n = 0;
    for (const ScxMesh& m : f.meshes)
        for (const ScxVertex& v : m.verts) {
            sx += v.pos[0]; sy += v.pos[1]; sz += v.pos[2]; n++;
        }
    if (!n) return;
    out[0] = bd.pos[0] + sx / (double)n;
    out[1] = bd.pos[1] + sy / (double)n;
    out[2] = bd.pos[2] + sz / (double)n;
}

VehicleSpec VehicleSpec::fromCfg(const CarCfg& cfg, const std::string& nm,
                                 const std::string& root) {
    VehicleSpec s;
    s.name = nm;
    // Mass and CG from the physics bodies. The cfg's own comment line
    // ("# total mass: 838.500 kg") is the sum of these, so they are the
    // mass distribution the game ships, not an estimate.
    std::vector<std::array<double,3>> centres;
    double m = 0, cx = 0, cy = 0, cz = 0;
    for (const CarCfg::Body& bd : cfg.bodies) {
        if (bd.mass <= 0.01f) { centres.push_back({0,0,0}); continue; }
        double c3[3];
        bodyCentre(bd, root, c3);
        centres.push_back({c3[0], c3[1], c3[2]});
        m  += bd.mass;
        cx += (double)bd.mass * c3[0];
        cy += (double)bd.mass * c3[1];
        cz += (double)bd.mass * c3[2];
    }
    float wheelMass = 0.f;
    if (m > 1.0) { cx /= m; cy /= m; cz /= m; }
    else { m = 1200; cx = cy = cz = 0; }
    s.mass = (float)m + wheelMass;

    // Axles. -z is forward in car space: the Baiern's fronts are at
    // z = -1.480 and its rears at +1.256.
    double fz = 0, rz = 0; int nf = 0, nr = 0;
    float radius = 0.f;
    // Track, and the chassis's own suspension rate. `spring 0.290 0.100
    // 0.050` sits directly above each `wheel` line - rate, damping, travel -
    // and it is the floor the installed Spring and ShockAbsorber parts tune
    // away from. The three numbers are small, so they are not N/m and
    // N/(m/s): Spring.java's own defaults are 20000 N/m and 2000 N/(m/s),
    // and 0.290 / 0.100 scaled by 1e5 and 2e4 land on the same order. The
    // scale is a guess; the RATIO between corners is not, and the ratio is
    // what sets the balance.
    double txF = 0, txR = 0;
    double spF = 0, spR = 0, dpF = 0, dpR = 0;
    int nsF = 0, nsR = 0;
    for (const CarCfg::Wheel& w : cfg.wheels) {
        if (w.radius > radius) radius = w.radius;
        const bool front = w.pos[2] < 0;
        if (front) { fz += w.pos[2]; nf++; txF += std::fabs(w.pos[0]); }
        else       { rz += w.pos[2]; nr++; txR += std::fabs(w.pos[0]); }
        if (w.hasSpring) {
            if (front) { spF += w.spring[0]; dpF += w.spring[1]; nsF++; }
            else       { spR += w.spring[0]; dpR += w.spring[1]; nsR++; }
        }
    }
    if (nf) s.trackF = (float)(2.0 * txF / nf);
    if (nr) s.trackR = (float)(2.0 * txR / nr);
    if (nsF) { s.springF = (float)(spF / nsF) * 1.0e5f; s.dampF = (float)(dpF / nsF) * 2.0e4f; }
    if (nsR) { s.springR = (float)(spR / nsR) * 1.0e5f; s.dampR = (float)(dpR / nsR) * 2.0e4f; }
    // Roll centres. Stock SLRR has none: Suspension.java defaults both
    // instant centres to 10000 and Chassis.updatevariables() resets them to
    // 10000 on EVERY update, so a mod that set them would have them undone.
    // That is the defect recorded in slrr-suspension-disabled.md, and this
    // is where turning it on arrives. SLRR_ROLLCENTRE=<front>,<rear> in
    // metres above ground makes it testable without touching a script;
    // unset reproduces stock exactly.
    if (const char* rc = getenv("SLRR_ROLLCENTRE")) {
        float f0 = -1.f, r0 = -1.f;
        if (std::sscanf(rc, "%f,%f", &f0, &r0) == 2) {
            s.rollCentreF = f0;
            s.rollCentreR = r0;
        }
    }
    if (nf) fz /= nf;
    if (nr) rz /= nr;
    s.wheelRadius = radius > 0.05f ? radius : 0.31f;
    // The longitudinal CG is NOT taken from the bodies, and the reason is
    // worth recording. The `body` list is a DAMAGE decomposition, not a
    // mass distribution: a Nonus's nine hulls are "Rf", "cockpit", "frame",
    // "load_bay" and five "engine_bay" crumple boxes, and the 620 kg frame
    // hull spans the whole car while its placement sits at z = +0.513.
    // Reducing that to a point mass puts the car at 73% rear weight, which
    // no front-engined car is - the engine's mass is inside the frame hull,
    // not in the 20 kg boxes called "engine_bay". Reading each hull's mesh
    // for its own centroid does not rescue it either, because these are
    // 16-vertex convex hulls whose vertex mean is not their volume centre.
    // So the total mass is real, the spread feeds the yaw inertia, and the
    // CG is placed at a conventional 48% front / 52% rear of the wheelbase
    // until there is a better source for it.
    const float wb = (float)std::fabs(rz - fz) > 1.f
                   ? (float)std::fabs(rz - fz)
                   : (cfg.maxSteer[1] > 1.f ? cfg.maxSteer[1] : 2.6f);
    s.a = wb * 0.48f;
    s.b = wb * 0.52f;
    s.cgHeight = 0.48f;
    (void)cy;

    // Yaw inertia from the bodies about the CG, which is better than the
    // usual m*(a+b)^2/12 guess because the masses are per part.
    const double cgz = (double)fz + (double)wb * 0.48;
    double I = 0;
    for (size_t i = 0; i < cfg.bodies.size() && i < centres.size(); i++) {
        if (cfg.bodies[i].mass <= 0.01f) continue;
        const double dx = centres[i][0] - cx, dz = centres[i][2] - cgz;
        I += (double)cfg.bodies[i].mass * (dx*dx + dz*dz);
    }
    // Point masses placed at their centroids always undercount: each body
    // has spread of its own that this does not see. m*a*b is the standard
    // two-axle estimate and lands near 1600 kg m^2 for a 1-tonne car, so
    // it is the floor.
    const float floorI = s.mass * s.a * s.b;
    s.yawInertia = std::max((float)I, floorI);

    if (cfg.maxSteer[0] > 0.01f) s.maxSteer = cfg.maxSteer[0];
    if (cfg.brakePower[0] > 0) s.brakeFront = cfg.brakePower[0];
    if (cfg.brakePower[1] > 0) s.brakeRear  = cfg.brakePower[1];

    // Drive and steer flags, per wheel: (steered, driven, braked, handbrake).
    s.driveFront = s.driveRear = false;
    for (const CarCfg::Wheel& w : cfg.wheels) {
        if (w.drive[1] < 0.5f) continue;
        if (w.pos[2] < 0) s.driveFront = true; else s.driveRear = true;
    }
    if (!s.driveFront && !s.driveRear) s.driveRear = true;

    // `ratios <count> <first> ... <top> <reverse>`: the shipped cfgs open
    // with the number of forward gears (`ratios 5 4.2 2.5 1.3 1.0 0.758
    // -4.4`), and the reverse ratio is the one written negative. Taking
    // every positive number as a gear made the count itself first gear - a
    // 5.0 first on a five-speed, and on a four-speed a 4.0 first with a
    // TALLER 4.2 second behind it - and threw reverse away.
    {
        size_t at = 0;
        const std::vector<float>& r = cfg.ratios;
        if (!r.empty()) {
            const float n = r[0];
            size_t pos = 0;
            for (size_t i = 1; i < r.size(); i++) if (r[i] > 0.05f) pos++;
            if (n >= 1.f && n <= 8.f && std::fabs(n - std::round(n)) < 1e-3f && (size_t)std::lround(n) <= pos)
                at = 1;
        }
        for (size_t i = at; i < r.size(); i++) {
            if (r[i] > 0.05f) s.gears.push_back(r[i]);
            else if (r[i] < -0.05f) s.reverseRatio = -r[i];
        }
    }
    if (s.gears.empty()) s.gears = {3.5f, 2.2f, 1.5f, 1.1f, 0.85f};
    if (cfg.rearEndRatio > 0.1f) s.finalDrive = cfg.rearEndRatio;
    return s;
}

bool VehicleSpec::loadTyre(const std::string& file, std::string* err) {
    std::ifstream in(file);
    if (!in) { if (err) *err = "cannot open " + file; return false; }
    std::string line, section;
    int got = 0;
    while (std::getline(in, line)) {
        const size_t h = line.find('#');
        if (h != std::string::npos) line.resize(h);
        size_t p = line.find_first_not_of(" \t\r\n");
        if (p == std::string::npos) continue;
        line = line.substr(p);
        while (!line.empty() && (line.back()=='\r' || line.back()==' ')) line.pop_back();
        if (line.empty()) continue;
        if (line[0] == '[') { section = line.substr(1, line.find(']') - 1); continue; }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        while (!k.empty() && (k.back()==' '||k.back()=='\t')) k.pop_back();
        const float val = (float)std::atof(v.c_str());
        if (k.size() < 2 || (k[0] != 'a' && k[0] != 'b')) continue;
        const int idx = std::atoi(k.c_str() + 1);
        if (section == "lateral" && k[0] == 'a' && idx >= 0 && idx < 18) {
            pacA.a[idx] = val; got++;
        } else if (section == "longitudinal" && k[0] == 'b' && idx >= 0 && idx < 14) {
            pacB.b[idx] = val; got++;
        }
    }
    haveTyre = got > 6;
    if (!haveTyre && err) *err = "no coefficients in " + file;
    mu = peakMu();
    return haveTyre;
}

// A torque curve, not a decode: a smooth hump that peaks at peakTorqueRpm
// and falls away either side, reaching zero past the redline. Shaped so a
// car's power peak lands above its torque peak, as a real engine's does.
void VehicleSpec::setTorqueCurve(const std::vector<float>& tq, float step) {
    torqueCurve = tq; torqueStep = step;
    float best = 0.f;
    for (size_t i = 0; i < tq.size(); i++)
        if (tq[i] > best) { best = tq[i]; peakTorqueRpm = step * (float)i; }
    if (best > 0.f) peakTorque = best;
}

float VehicleSpec::engineTorque(float rpm) const {
    if (rpm < idleRpm * 0.4f) return 0.f;
    if (torqueCurve.size() >= 2 && torqueStep > 0.f) {
        // getTorque's own interpolation; past the table the engine is out of
        // breath (and the limiter cuts at the redline anyway).
        if (rpm > redline * 1.08f) return 0.f;
        const float x = rpm / torqueStep;
        const size_t i = (size_t)x;
        if (i + 1 >= torqueCurve.size()) return torqueCurve.back();
        const float t = x - (float)i;
        // Below the first real entry (table 0 is 0 rpm, 0 Nm) hold entry 1,
        // so the car can pull away from idle as it does in the game.
        if (i == 0) return torqueCurve[1];
        return torqueCurve[i] + (torqueCurve[i + 1] - torqueCurve[i]) * t;
    }
    if (rpm > redline * 1.08f) return 0.f;
    const float x = rpm / peakTorqueRpm;
    const float t = peakTorque * (1.f - 0.42f * (x - 1.f) * (x - 1.f));
    return t < 0.f ? 0.f : t;
}

float VehicleSpec::peakMu() const {
    if (!haveTyre) return 1.15f;
    const float Fz = mass * 9.81f * 0.5f;      // one axle, static
    float best = 0.f;
    for (float a = 0.005f; a < 0.45f; a += 0.005f) {
        const float fy = std::fabs(pac94LateralSI(pacA, Fz, a, 0.f));
        if (fy > best) best = fy;
    }
    const float mu = best / Fz;
    return mu > 0.3f && mu < 2.5f ? mu : 1.15f;
}

float VehicleState::speed() const { return std::sqrt(vx*vx + vy*vy); }

void VehicleState::placeOn(const float p[3], const float tangent[3], float v) {
    pos[0] = p[0]; pos[1] = p[1]; pos[2] = p[2];
    yaw = std::atan2(tangent[0], tangent[2]);
    vx = v; vy = 0.f; r = 0.f; spun = false;
}

void VehicleState::step(const VehicleSpec& s, const DriverControls& c, float dt) {
    const float wb = s.a + s.b;
    const float delta = clampf(c.steer, -1.f, 1.f) * s.maxSteer;

    // --- gearbox and engine ------------------------------------------------
    // Gear 1..n forward, 0 neutral, -1 reverse (the cfg's negative ratio).
    const bool neutral = c.gear == 0 || s.gears.empty();
    const bool reverse = c.gear < 0;
    const int gi = (int)clampf((float)c.gear - 1.f, 0.f,
                               (float)std::max<size_t>(1, s.gears.size()) - 1.f);
    const float ratio = neutral ? 0.f
                      : (reverse ? s.reverseRatio : s.gears[(size_t)gi]) * s.finalDrive;
    const float wheelOmega = vx / s.wheelRadius;
    if (neutral) {
        // Free revving: the throttle alone sets where the engine sits.
        rpm = s.idleRpm + (s.redline * 0.9f - s.idleRpm) * clampf(c.throttle, 0.f, 1.f);
    } else {
        rpm = std::fabs(wheelOmega) * ratio * 60.f / (2.f * kPi);
        if (rpm < s.idleRpm) rpm = s.idleRpm;
    }
    const float limiter = rpm > s.redline ? 0.f : 1.f;
    const float driveTorque = (reverse ? -1.f : 1.f)
                            * s.engineTorque(rpm) * clampf(c.throttle, 0.f, 1.f)
                            * limiter * ratio * 0.92f    // driveline loss
                            * clampf(s.powerScale, 0.f, 1.f);

    // --- vertical loads, four corners --------------------------------------
    // Longitudinal transfer is a rigid-body result and needs nothing but the
    // CG height. LATERAL transfer is not: how much of it each axle takes
    // depends on that axle's share of the car's ROLL STIFFNESS, and part of
    // it bypasses the springs entirely through the roll centre. That split
    // is the whole of a car's cornering balance - stiffen the front and the
    // front gives up first - and it is why the suspension parts have to
    // reach the tyre model rather than only the garage.
    const float W = s.mass * 9.81f;
    float FzF = W * s.b / wb;
    float FzR = W * s.a / wb;
    const float transfer = s.mass * longAccel * s.cgHeight / wb;
    FzF -= transfer; FzR += transfer;
    FzF = clampf(FzF, 200.f, W * 1.6f);
    FzR = clampf(FzR, 200.f, W * 1.6f);

    {
        const float tF = s.trackF > 0.5f ? s.trackF : 1.45f;
        const float tR = s.trackR > 0.5f ? s.trackR : 1.45f;
        // Roll stiffness per axle, N m per radian, from the wheel rate at
        // each corner: K = k * track^2 / 2.
        // A dead damper or a bent arm takes rate out of its own corner, so
        // the axle's roll stiffness is the mean of its two corners.
        const float sF = 0.5f * (s.springScale[0] + s.springScale[1]);
        const float sR = 0.5f * (s.springScale[2] + s.springScale[3]);
        const float kF = s.springF * sF * tF * tF * 0.5f;
        const float kR = s.springR * sR * tR * tR * 0.5f;
        const float kSum = kF + kR > 1.f ? kF + kR : 1.f;
        // The geometric share rides straight through the linkage and is not
        // distributed by stiffness. A negative roll-centre height means the
        // instant centre is at infinity - stock SLRR - so none of it is.
        const float rcF = s.rollCentreF >= 0.f ? s.rollCentreF : 0.f;
        const float rcR = s.rollCentreR >= 0.f ? s.rollCentreR : 0.f;
        const float mF = s.mass * s.b / wb, mR = s.mass * s.a / wb;
        const float geoF = mF * latAccel * rcF / tF;
        const float geoR = mR * latAccel * rcR / tR;
        // What is left rolls the body on the springs, shared by stiffness.
        const float rcAvg = (rcF * s.b + rcR * s.a) / wb;
        const float hRoll = s.cgHeight - rcAvg > 0.02f ? s.cgHeight - rcAvg : 0.02f;
        const float sprung = s.mass * latAccel * hRoll;
        const float elaF = sprung * (kF / kSum) / tF;
        const float elaR = sprung * (kR / kSum) / tR;
        const float dF = geoF + elaF, dR = geoR + elaR;
        // +latAccel is a left turn, so the load goes to the right-hand pair.
        fz[0] = clampf(FzF * 0.5f - dF, 0.f, W * 1.4f);   // FL
        fz[1] = clampf(FzF * 0.5f + dF, 0.f, W * 1.4f);   // FR
        fz[2] = clampf(FzR * 0.5f - dR, 0.f, W * 1.4f);   // RL
        fz[3] = clampf(FzR * 0.5f + dR, 0.f, W * 1.4f);   // RR
        // Body roll, for anyone watching the car rather than the numbers.
        const float kRollSum = kF + kR;
        rollDeg = kRollSum > 1.f
                ? (s.mass * latAccel * hRoll / kRollSum) * 57.2957795f : 0.f;
    }

    // --- slip angles -------------------------------------------------------
    const float vxs = std::fabs(vx) < 0.6f ? (vx < 0 ? -0.6f : 0.6f) : vx;
    const float af = std::atan2(vy + s.a * r, vxs) - delta;
    const float ar = std::atan2(vy - s.b * r, vxs);
    slipFront = af; slipRear = ar;

    // --- lateral forces ----------------------------------------------------
    float FyF, FyR;
    if (s.haveTyre) {
        // pac94LateralSI takes Fz in N and the angle in radians. The sign
        // convention there is force opposing slip, so negate the angle.
        //
        // Evaluated PER CORNER and summed, not once per axle at the axle
        // load. The tyre's peak coefficient falls as load rises, so an axle
        // whose inside wheel has been unloaded makes less grip than the same
        // total load spread evenly - that is load sensitivity, and it is the
        // mechanism by which roll stiffness changes the balance at all.
        // Evaluating at the axle load averages it away and leaves spring
        // rates with nothing to do.
        // Toe is a slip angle the corner carries all the time and camber
        // goes straight into the Magic Formula's own gamma, which is why a
        // bent corner has to be evaluated per corner and not per axle.
        const float d2r = 0.0174532925f;
        FyF = pac94LateralSI(s.pacA, fz[0], -(af + s.toeDeg[0]*d2r), s.camberDeg[0]*d2r) * s.gripScale[0]
            + pac94LateralSI(s.pacA, fz[1], -(af + s.toeDeg[1]*d2r), s.camberDeg[1]*d2r) * s.gripScale[1];
        FyR = pac94LateralSI(s.pacA, fz[2], -(ar + s.toeDeg[2]*d2r), s.camberDeg[2]*d2r) * s.gripScale[2]
            + pac94LateralSI(s.pacA, fz[3], -(ar + s.toeDeg[3]*d2r), s.camberDeg[3]*d2r) * s.gripScale[3];
    } else {
        const float Cf = 14.f * FzF, Cr = 14.f * FzR;
        const float muF = 1.2f * FzF, muR = 1.2f * FzR;
        FyF = clampf(-Cf * af, -muF, muF);
        FyR = clampf(-Cr * ar, -muR, muR);
    }

    // --- longitudinal forces ----------------------------------------------
    const float drivenAxles = (s.driveFront ? 1.f : 0.f) + (s.driveRear ? 1.f : 0.f);
    float FxF = 0.f, FxR = 0.f;
    if (drivenAxles > 0.f) {
        const float per = driveTorque / s.wheelRadius / drivenAxles;
        if (s.driveFront) FxF += per;
        if (s.driveRear)  FxR += per;
    }
    const float brakeCmd = clampf(c.brake, 0.f, 1.f);
    const float dirSign = vx >= 0 ? 1.f : -1.f;
    // Brakes, PROPORTIONED BY LOAD rather than applied as two literal
    // per-axle torques. `brakepower 1000.0 2000.0` is identical in all 23
    // shipped car cfgs, exactly like `ratios` and `enginepower`'s first
    // four fields, which marks it as the importer's default rather than a
    // tuned per-car number; and taken literally it is a 2:1 REAR bias,
    // which locks the inside rear under any trail braking and spins the
    // car - it did, three times a lap, every lap. So the pair is read as
    // the car's total capacity and split across the axles by the load each
    // is carrying, which is what a proportioning valve does.
    const float brakeTotal = (s.brakeFront + s.brakeRear) / s.wheelRadius;
    const float fzSum = FzF + FzR;
    const float shareF = fzSum > 1.f ? FzF / fzSum : 0.5f;
    // Split each axle's share across its two corners so a failed brake on
    // one side pulls the car. The pair's mean is what the axle still makes;
    // the difference is a yaw moment through the half-track.
    const float bF = dirSign * brakeCmd * brakeTotal * shareF * 0.5f;
    const float bR = dirSign * brakeCmd * brakeTotal * (1.f - shareF) * 0.5f;
    const float bFL = bF * s.brakeScale[0], bFR = bF * s.brakeScale[1];
    const float bRL = bR * s.brakeScale[2], bRR = bR * s.brakeScale[3];
    FxF -= bFL + bFR;
    FxR -= bRL + bRR;
    const float halfF = (s.trackF > 0.5f ? s.trackF : 1.45f) * 0.5f;
    const float halfR = (s.trackR > 0.5f ? s.trackR : 1.45f) * 0.5f;
    // A braking force on the left pushes the nose left: +x is right, and a
    // force at -x gives +Mz by the model's own (d.z, -d.x) perpendicular.
    const float MzBrake = halfF * (bFR - bFL) + halfR * (bRR - bRL);
    FxR -= dirSign * clampf(c.handbrake, 0.f, 1.f) * s.brakeRear / s.wheelRadius;

    // Friction circle, per axle. Both components are scaled together when
    // the resultant exceeds what the axle can hold: clipping only the
    // longitudinal part leaves full cornering force available under
    // maximum braking, which is not a tyre, and it made the car snap
    // sideways every time the driver braked hard in a corner. Scaling both
    // gives the real behaviour - braking hard costs you the front end.
    auto circle = [&s](float& fx, float& fy, float Fz) {
        const float cap = s.mu * Fz;
        const float res = std::sqrt(fx*fx + fy*fy);
        if (res > cap && res > 1e-3f) { const float k = cap / res; fx *= k; fy *= k; }
    };
    circle(FxF, FyF, FzF);
    circle(FxR, FyR, FzR);

    // --- resistance --------------------------------------------------------
    const float v = vx;
    const float drag = s.dragK * v * std::fabs(v);
    float roll = s.rollK * W * (v > 0 ? 1.f : (v < 0 ? -1.f : 0.f));
    // A flat tyre ploughs. Each corner's extra resistance acts where the
    // wheel is, so an uneven pair also yaws the car.
    const float dragSign = v > 0 ? 1.f : (v < 0 ? -1.f : 0.f);
    float MzRoll = 0.f;
    {
        const float hF = (s.trackF > 0.5f ? s.trackF : 1.45f) * 0.5f;
        const float hR = (s.trackR > 0.5f ? s.trackR : 1.45f) * 0.5f;
        roll += dragSign * (s.rollDrag[0] + s.rollDrag[1] + s.rollDrag[2] + s.rollDrag[3]);
        MzRoll = dragSign * (hF * (s.rollDrag[1] - s.rollDrag[0])
                           + hR * (s.rollDrag[3] - s.rollDrag[2]));
    }

    // --- rigid body, planar -----------------------------------------------
    // --- dissipation, for the wear model ----------------------------------
    {
        const float d2r = 0.0174532925f;
        const float aC[4] = { af + s.toeDeg[0]*d2r, af + s.toeDeg[1]*d2r,
                              ar + s.toeDeg[2]*d2r, ar + s.toeDeg[3]*d2r };
        const float FyC[4] = { FyF * 0.5f, FyF * 0.5f, FyR * 0.5f, FyR * 0.5f };
        const float bC[4] = { bFL, bFR, bRL, bRR };
        const float kC[4] = { s.springF, s.springF, s.springR, s.springR };
        for (int i = 0; i < 4; i++) {
            tyreW[i]  = std::fabs(FyC[i] * vxs * std::sin(aC[i]));
            brakeW[i] = std::fabs(bC[i] * vx);
            const float k = kC[i] > 1.f ? kC[i] : 20000.f;
            const float vs = dt > 1e-6f ? (fz[i] - prevFz[i]) / (k * dt) : 0.f;
            const float cDamp = (i < 2 ? s.dampF : s.dampR)
                              * (s.springScale[i] > 0.01f ? s.springScale[i] : 0.01f);
            damperW[i] = cDamp * vs * vs;
            prevFz[i] = fz[i];
        }
        // The engine's own output, not what is left after the brakes:
        // driveTorque is already at the wheel, so dividing by the radius
        // gives the tractive force and multiplying by road speed the power.
        engineW = std::fabs(driveTorque / s.wheelRadius * vx);
    }

    const float cosd = std::cos(delta), sind = std::sin(delta);
    const float Fx = FxF * cosd - FyF * sind + FxR - drag - roll;
    const float Fy = FxF * sind + FyF * cosd + FyR;
    const float Mz = s.a * (FxF * sind + FyF * cosd) - s.b * FyR + MzBrake + MzRoll;

    static const bool fxTrace = getenv("SLRR_FX_TRACE") != nullptr;
    if (fxTrace && vx < -6.f && c.gear > 0) {
        static int n = 0;
        if ((n++ % 30) == 0)
            std::printf("[fx] dt %.4f m %.0f vx %.2f vy %.2f r %.3f FxF %.0f FxR %.0f FyF %.0f drag %.0f roll %.0f drive %.0f thr %.2f fz %.0f %.0f\n",
                        dt, s.mass, vx, vy, r, FxF, FxR, FyF, drag, roll, driveTorque, c.throttle, FzF, FzR);
    }
    const float ax = Fx / s.mass + vy * r;
    const float ay = Fy / s.mass - vx * r;
    longAccel = Fx / s.mass;
    latAccel  = Fy / s.mass;

    vx += ax * dt;
    vy += ay * dt;
    r  += (Mz / s.yawInertia) * dt;
    if (vx < 0.f && c.throttle <= 0.f) { vx = 0.f; }

    yaw += r * dt;
    pos[0] += (vx * std::sin(yaw) + vy * std::cos(yaw)) * dt;
    pos[2] += (vx * std::cos(yaw) - vy * std::sin(yaw)) * dt;

    // Spun: travelling at a real speed and pointing somewhere else
    // entirely. 45 degrees of sideslip at 10 m/s is past any amount of
    // steering that still has the car going where it is aimed.
    const float sp = speed();
    sideslip = std::fabs(std::atan2(vy, std::fabs(vx)));
    spun = sp > 10.f && sideslip > 0.79f;
}

// --- collision -----------------------------------------------------------

namespace {

struct Body2 {
    float cx, cz;          // centre on the ground plane
    float fx, fz;          // forward, unit
    float lx, lz;          // left, unit
    float halfF, halfL;
    float vx, vz;          // world velocity of the centre
    float r;               // yaw rate
    float invM, invI;
};

static Body2 bodyOf(const VehicleState& v, const VehicleSpec& s,
                    const CarShape& c) {
    Body2 b;
    const float sn = std::sin(v.yaw), cs = std::cos(v.yaw);
    b.cx = v.pos[0]; b.cz = v.pos[2];
    b.fx = sn;  b.fz = cs;
    b.lx = cs;  b.lz = -sn;
    b.halfF = c.halfF; b.halfL = c.halfL;
    b.vx = v.vx * b.fx + v.vy * b.lx;
    b.vz = v.vx * b.fz + v.vy * b.lz;
    b.r = v.r;
    b.invM = s.mass > 1e-3f ? 1.0f / s.mass : 0.f;
    b.invI = s.yawInertia > 1e-3f ? 1.0f / s.yawInertia : 0.f;
    return b;
}

// Write a world velocity and yaw rate back into the body frame the model
// integrates in.
static void storeBody(VehicleState& v, const Body2& b) {
    v.pos[0] = b.cx; v.pos[2] = b.cz;
    v.vx = b.vx * b.fx + b.vz * b.fz;
    v.vy = b.vx * b.lx + b.vz * b.lz;
    v.r = b.r;
}

// The box's extent along an arbitrary unit axis.
static float extentOn(const Body2& b, float nx, float nz) {
    return b.halfF * std::fabs(nx * b.fx + nz * b.fz)
         + b.halfL * std::fabs(nx * b.lx + nz * b.lz);
}

// An impulse J at offset d from the centre.
static void applyImpulse(Body2& b, float dx, float dz, float jx, float jz) {
    b.vx += jx * b.invM;
    b.vz += jz * b.invM;
    b.r  += (dz * jx - dx * jz) * b.invI;
}

// The world velocity of the point at offset d.
static void pointVel(const Body2& b, float dx, float dz, float& vx, float& vz) {
    vx = b.vx + b.r * dz;
    vz = b.vz - b.r * dx;
}

// The usual impulse pair at one contact, normal then friction.
// A world point as A's own body frame reads it: x to the right, y 0 (the
// model is planar), z forward. The damage model needs to know which END of
// the car a contact was on, and that is not recoverable from the impulse.
static void contactInBody(const VehicleState& A, float px, float pz, float* out) {
    if (!out) return;
    const float dx = px - A.pos[0], dz = pz - A.pos[2];
    const float sn = std::sin(A.yaw), cs = std::cos(A.yaw);
    out[0] = -(dx * cs - dz * sn);     // forward is (sin,cos), left (cos,-sin)
    out[1] = 0.f;
    out[2] = dx * sn + dz * cs;
}

static float resolveContact(Body2& A, Body2& B, float nx, float nz,
                            float px, float pz, float depth,
                            float restitution, float friction,
                            bool bIsStatic) {
    // Separate first, so the next frame does not start inside.
    const float totalInv = A.invM + (bIsStatic ? 0.f : B.invM);
    if (totalInv > 1e-6f && depth > 0.f) {
        const float push = depth / totalInv * 0.8f;
        A.cx -= nx * push * A.invM; A.cz -= nz * push * A.invM;
        if (!bIsStatic) { B.cx += nx * push * B.invM; B.cz += nz * push * B.invM; }
    }
    const float adx = px - A.cx, adz = pz - A.cz;
    const float bdx = px - B.cx, bdz = pz - B.cz;
    float avx, avz, bvx = 0.f, bvz = 0.f;
    pointVel(A, adx, adz, avx, avz);
    if (!bIsStatic) pointVel(B, bdx, bdz, bvx, bvz);
    const float rvx = bvx - avx, rvz = bvz - avz;
    const float vn = rvx * nx + rvz * nz;
    if (vn > 0.f) return 0.f;                 // already separating
    const float anc = adz * nx - adx * nz;
    const float bnc = bdz * nx - bdx * nz;
    float denom = A.invM + anc * anc * A.invI;
    if (!bIsStatic) denom += B.invM + bnc * bnc * B.invI;
    if (denom < 1e-9f) return 0.f;
    const float j = -(1.0f + restitution) * vn / denom;
    applyImpulse(A, adx, adz, -j * nx, -j * nz);
    if (!bIsStatic) applyImpulse(B, bdx, bdz, j * nx, j * nz);

    // Friction along the contact tangent, clamped to Coulomb.
    float tx = -nz, tz = nx;
    pointVel(A, adx, adz, avx, avz);
    if (!bIsStatic) pointVel(B, bdx, bdz, bvx, bvz); else { bvx = bvz = 0.f; }
    const float vt = (bvx - avx) * tx + (bvz - avz) * tz;
    const float atc = adz * tx - adx * tz;
    const float btc = bdz * tx - bdx * tz;
    float tden = A.invM + atc * atc * A.invI;
    if (!bIsStatic) tden += B.invM + btc * btc * B.invI;
    if (tden > 1e-9f) {
        float jt = -vt / tden;
        const float lim = friction * std::fabs(j);
        if (jt >  lim) jt =  lim;
        if (jt < -lim) jt = -lim;
        applyImpulse(A, adx, adz, -jt * tx, -jt * tz);
        if (!bIsStatic) applyImpulse(B, bdx, bdz, jt * tx, jt * tz);
    }
    return std::fabs(j);
}

} // namespace

float collideCars(VehicleState& A, const VehicleSpec& sa, const CarShape& ca,
                  VehicleState& B, const VehicleSpec& sb, const CarShape& cb,
                  float restitution, float friction, float* ptBody) {
    Body2 a = bodyOf(A, sa, ca);
    Body2 b = bodyOf(B, sb, cb);

    // Cheap reject before the separating-axis test.
    const float ddx = b.cx - a.cx, ddz = b.cz - a.cz;
    const float rad = std::sqrt(ca.halfF*ca.halfF + ca.halfL*ca.halfL)
                    + std::sqrt(cb.halfF*cb.halfF + cb.halfL*cb.halfL);
    if (ddx*ddx + ddz*ddz > rad * rad) return 0.f;

    // Four axes: each box's forward and left. Two boxes on a plane cannot
    // be separated by any other direction.
    const float axes[4][2] = { {a.fx, a.fz}, {a.lx, a.lz},
                               {b.fx, b.fz}, {b.lx, b.lz} };
    float bestDepth = 1e30f, bnx = 0.f, bnz = 0.f;
    for (int k = 0; k < 4; k++) {
        const float nx = axes[k][0], nz = axes[k][1];
        const float sep = std::fabs(ddx * nx + ddz * nz);
        const float overlap = extentOn(a, nx, nz) + extentOn(b, nx, nz) - sep;
        if (overlap <= 0.f) return 0.f;              // a separating axis
        if (overlap < bestDepth) {
            bestDepth = overlap;
            // Point the normal from A towards B.
            const float sgn = (ddx * nx + ddz * nz) < 0.f ? -1.f : 1.f;
            bnx = nx * sgn; bnz = nz * sgn;
        }
    }
    // One contact point, on A's surface along the collision normal. A single
    // point is coarse for a box pair, but these are two cars nudging each
    // other at a shared speed, not a stack that has to stay standing.
    const float px = a.cx + bnx * (extentOn(a, bnx, bnz) - bestDepth * 0.5f);
    const float pz = a.cz + bnz * (extentOn(a, bnx, bnz) - bestDepth * 0.5f);
    const float j = resolveContact(a, b, bnx, bnz, px, pz, bestDepth,
                                   restitution, friction, false);
    contactInBody(A, px, pz, ptBody);
    storeBody(A, a);
    storeBody(B, b);
    return j;
}

float collideTraffic(VehicleState& A, const VehicleSpec& sa, const CarShape& ca,
                     float tx, float ty, float tz, float tyaw, float& tspeed,
                     const CarShape& ct, float tmass,
                     float restitution, float friction, float* ptBody) {
    // Vertically apart - a flyover over a street - is not a contact.
    if (std::fabs(A.pos[1] - ty) > 2.5f) return 0.f;

    Body2 a = bodyOf(A, sa, ca);
    Body2 b{};
    const float sn = std::sin(tyaw), cs = std::cos(tyaw);
    b.cx = tx; b.cz = tz;
    b.fx = sn; b.fz = cs;          // the model's own forward, see the header
    b.lx = cs; b.lz = -sn;
    b.halfF = ct.halfF; b.halfL = ct.halfL;
    b.vx = b.fx * tspeed; b.vz = b.fz * tspeed;
    b.r = 0.f;
    b.invM = tmass > 1.f ? 1.f / tmass : 0.f;
    // No spin: a path follower has no way to express one, so giving it an
    // angular response would be inventing a degree of freedom and then
    // throwing the result away.
    b.invI = 0.f;

    const float ddx = b.cx - a.cx, ddz = b.cz - a.cz;
    const float rad = std::sqrt(ca.halfF*ca.halfF + ca.halfL*ca.halfL)
                    + std::sqrt(ct.halfF*ct.halfF + ct.halfL*ct.halfL);
    if (ddx*ddx + ddz*ddz > rad * rad) return 0.f;

    const float axes[4][2] = { {a.fx, a.fz}, {a.lx, a.lz},
                               {b.fx, b.fz}, {b.lx, b.lz} };
    float bestDepth = 1e30f, bnx = 0.f, bnz = 0.f;
    for (int k = 0; k < 4; k++) {
        const float nx = axes[k][0], nz = axes[k][1];
        const float sep = std::fabs(ddx * nx + ddz * nz);
        const float overlap = extentOn(a, nx, nz) + extentOn(b, nx, nz) - sep;
        if (overlap <= 0.f) return 0.f;
        if (overlap < bestDepth) {
            bestDepth = overlap;
            const float sgn = (ddx * nx + ddz * nz) < 0.f ? -1.f : 1.f;
            bnx = nx * sgn; bnz = nz * sgn;
        }
    }
    const float px = a.cx + bnx * (extentOn(a, bnx, bnz) - bestDepth * 0.5f);
    const float pz = a.cz + bnz * (extentOn(a, bnx, bnz) - bestDepth * 0.5f);
    const float j = resolveContact(a, b, bnx, bnz, px, pz, bestDepth,
                                   restitution, friction, false);
    contactInBody(A, px, pz, ptBody);
    storeBody(A, a);
    // Keep only what a car on rails can do with the impulse: the component
    // along its own heading. Anything sideways is taken by the lane.
    tspeed = b.vx * b.fx + b.vz * b.fz;
    if (tspeed < 0.f) tspeed = 0.f;     // it does not get reversed into
    return j;
}

int collideWalls(VehicleState& v, const VehicleSpec& s, const CarShape& cs,
                 const WallSeg* walls, size_t count,
                 float restitution, float friction,
                 float* ptBody, float* biggest) {
    if (!walls || !count) return 0;
    Body2 a = bodyOf(v, s, cs);
    // A static wall: infinite mass, no rotation.
    Body2 w{};
    w.fx = 1.f; w.fz = 0.f; w.lx = 0.f; w.lz = 1.f;
    w.invM = 0.f; w.invI = 0.f;
    int hits = 0;
    for (size_t i = 0; i < count; i++) {
        const WallSeg& ws = walls[i];
        // Only the walls the car is actually alongside, vertically.
        if (v.pos[1] + 1.6f < ws.yLo || v.pos[1] - 0.3f > ws.yHi) continue;
        // Closest point on the segment to the car's centre.
        const float ex = ws.x1 - ws.x0, ez = ws.z1 - ws.z0;
        const float len2 = ex*ex + ez*ez;
        float t = 0.f;
        if (len2 > 1e-9f)
            t = ((a.cx - ws.x0) * ex + (a.cz - ws.z0) * ez) / len2;
        if (t < 0.f) t = 0.f; else if (t > 1.f) t = 1.f;
        const float qx = ws.x0 + ex * t, qz = ws.z0 + ez * t;
        float nx = a.cx - qx, nz = a.cz - qz;
        float d = std::sqrt(nx*nx + nz*nz);
        if (d < 1e-5f) { nx = -ez; nz = ex; d = std::sqrt(nx*nx + nz*nz);
                         if (d < 1e-5f) continue; }
        nx /= d; nz /= d;
        // The box's reach in that direction is how deep the wall is in.
        const float reach = extentOn(a, nx, nz);
        const float depth = reach - d;
        if (depth <= 0.f) continue;
        w.cx = qx; w.cz = qz;
        w.vx = w.vz = w.r = 0.f;
        // The normal must point from the car INTO the wall for the shared
        // solver, which drives A away from B.
        const float j = resolveContact(a, w, -nx, -nz, qx, qz, depth,
                                       restitution, friction, true);
        // Report the HARDEST contact of the batch, not the last: a car
        // sliding along a kerb touches eight walls and only one of them is
        // the one that hurt.
        if (biggest && j > *biggest) {
            *biggest = j;
            contactInBody(v, qx, qz, ptBody);
        }
        hits++;
        if (hits > 8) break;          // a corner is enough contacts
    }
    if (hits) storeBody(v, a);
    return hits;
}


} // namespace slrr
