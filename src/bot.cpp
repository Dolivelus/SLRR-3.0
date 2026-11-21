#include "bot.h"
#include "vm.h"
#include "node.h"
#include <map>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace slrr {

static int gAiRaceCommands = 0;
static long gCmdSeq = 0, gLastRaceSeq = 0, gLastGridSeq = 0;
int botRaceCommandsSeen() { return gAiRaceCommands; }
bool botRaceIsGreen() { return gLastRaceSeq > gLastGridSeq; }
namespace {
const float kPi = 3.14159265358979f;
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// "12.5,0.0,-3.2" - what java.lang.Vector3.toString() produces, which is
// how every positional AI command carries its point.
bool parseVec3(const std::string& s, float out[3]) {
    std::string t = s;
    for (char& c : t) if (c == ',') c = ' ';
    std::istringstream is(t);
    return (bool)(is >> out[0] >> out[1] >> out[2]);
}

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream is(s);
    std::string w;
    while (is >> w) out.push_back(w);
    return out;
}
} // namespace

// java.game.GameLogic ships INITIAL_OPPONENT_AI_MIN = 0.51 and
// INITIAL_OPPONENT_AI_MAX = 1, and interpolates the opponent's level
// between them, so the band the game actually uses is the top half of
// 0..1. The driver's commitment is mapped across THAT band rather than
// across 0..1, or half the scale would do nothing and the other half would
// be a cliff. Below 0.51 it keeps going down, for testing.
static float commitment(float aiLevel) {
    const float t = (aiLevel - 0.51f) / 0.49f;
    return t < 0.f ? std::max(0.f, 0.5f + t * 0.5f) : (t > 1.f ? 1.f : t);
}

const char* botModeName(BotMode m) {
    switch (m) {
        case BotMode::Suspend:      return "suspend";
        case BotMode::Stop:         return "stop";
        case BotMode::GoToTarget:   return "goto";
        case BotMode::Follow:       return "follow";
        case BotMode::Race:         return "race";
        case BotMode::FollowSpline: return "spline";
        case BotMode::Traffic:      return "traffic";
    }
    return "?";
}

void BotBrain::reset() {
    mode = BotMode::Suspend;
    rivalCarId = -1;
    haveSpline = false;
    haveArc = false;
    onRoute = false;
    arrived = false;
    merged = false;
    trafficId = 0;
    recovering = false;
    lostFor = 0.f;
    plan.clear();
    arc = 0.f; lap = 0;
    countdown = 0.f;
    history.clear();
}

void BotBrain::command(const std::string& text) {
    history.push_back(text);
    const std::vector<std::string> t = split(text);
    if (t.empty()) return;
    const std::string& op = t[0];

    // Ownership, not driving. These are what makes the brain the
    // controller: the car it drives, the figure in the seat, and in the
    // demo race the camera, OSD and viewport it takes over.
    if (op == "controllable")   { if (t.size() > 1) controllable   = std::atoi(t[1].c_str()); return; }
    if (op == "renderinstance") { if (t.size() > 1) renderInstance = std::atoi(t[1].c_str()); return; }
    if (op == "camera")         { if (t.size() > 1) cameraId       = std::atoi(t[1].c_str()); return; }
    if (op == "osd")            { if (t.size() > 1) osdId          = std::atoi(t[1].c_str()); return; }
    if (op == "viewport")       { if (t.size() > 1) viewportId     = std::atoi(t[1].c_str()); return; }

    if (op == "AI_level")   { if (t.size() > 1) aiLevel = (float)std::atof(t[1].c_str()); return; }
    if (op == "AI_params")  {
        if (t.size() > 1) param1 = (float)std::atof(t[1].c_str());
        if (t.size() > 2) param2 = (float)std::atof(t[2].c_str());
        return;
    }
    if (op == "AI_suspend")      { mode = BotMode::Suspend; return; }
    if (op == "AI_stop")         { mode = BotMode::Stop;    return; }
    if (op == "AI_GoToTraffic")  {
        mode = BotMode::Traffic;
        onRoute = false; arrived = false; plan.clear();
        return;
    }
    if (op == "AI_NightRace")    { nightRace = true;        return; }
    if (op == "AI_BeginRace")    {
        // The pre-stage hold. Nothing in the engine's command set says "go",
        // so what releases it has to come from the ORDER the city sends
        // these in (City.handleEvent's countdown timers, then startRace2):
        //
        //   T-4  grid   brain.command("AI_BeginRace 0.5")
        //   T-1  "1"    brain.command("AI_BeginRace 1.0")
        //   T-0  "GO!"  car.command("start"); AI_race <finish> <rival>
        //
        // so AI_race IS the green light, and the two AI_BeginRace values are
        // a launch-readiness ramp rather than a countdown in seconds - 0.5
        // arrives four seconds out and 1.0 one second out, which no reading
        // as "seconds remaining" fits. The hold is cleared by AI_race (and by
        // the other commands that set the car moving), because a hold nothing
        // clears is a car that never leaves the line: both demo bots sat on
        // the grid for 228 s and covered 117 m of a 647 m race.
        countdown = t.size() > 1 ? (float)std::atof(t[1].c_str()) : 0.f;
        return;
    }
    if (op == "AI_GoToTarget") {
        if (t.size() > 1 && parseVec3(t[1], target)) {
            mode = BotMode::GoToTarget;
            onRoute = false; arrived = false; plan.clear();
        }
        return;
    }
    if (op == "AI_follow") {
        if (t.size() > 2 && parseVec3(t[1], followOffset)) {
            rivalCarId = std::atoi(t[2].c_str());
            mode = BotMode::Follow;
        }
        return;
    }
    if (op == "AI_race") {
        if (t.size() > 2 && parseVec3(t[1], target)) {
            rivalCarId = std::atoi(t[2].c_str());
            mode = BotMode::Race;
            onRoute = false; arrived = false; plan.clear();
            countdown = 0.f;            // green: see below
        }
        return;
    }
    if (op == "AI_spline") {
        // followSplineTrack(float a, String name, int car) builds
        // "AI_spline " + car + " " + name + " " + a, so the CAR comes
        // first and the aggression last.
        if (t.size() > 2) {
            rivalCarId = std::atoi(t[1].c_str());
            splineName = t[2];
            if (t.size() > 3) param2 = (float)std::atof(t[3].c_str());
            mode = BotMode::FollowSpline;
        }
        return;
    }
    // Anything else is recorded in `history` and ignored.
}

bool BotBrain::planRoute(const RoadRouter& router, const float from[3]) {
    onRoute = false;
    arrived = false;
    plan.clear();
    if (!router.bound()) return false;
    GVec a; a.x = from[0]; a.y = from[1]; a.z = from[2];
    GVec b; b.x = target[0]; b.y = target[1]; b.z = target[2];
    const RoadRoute r = router.route(a, b);
    if (!r.ok || r.length < 5.f) return false;
    std::vector<std::array<float,3>> poly;
    poly.reserve(r.pts.size());
    for (const GVec& g : r.pts) poly.push_back({g.x, g.y, g.z});
    // A .trc path IS a lane, so the corridor is a lane's width rather than
    // a race line's wander: the traffic simulation drives these same
    // polylines down their middle.
    if (!spline.build(poly, 3.0f)) return false;
    haveSpline = true;
    haveArc = false;
    onRoute = true;
    routeLength = spline.length;
    return true;
}

int BotBrain::joinTraffic(const RoadRouter& router, TrafficSim& sim,
                          const VehicleState& me, uint32_t carPack,
                          uint32_t carId) {
    if (merged) return trafficId;
    if (!router.bound() || !router.net) return 0;
    // Where the nearest lane is. The bot drives to it under its own
    // control and only becomes traffic once it is actually on the road -
    // handing over from the middle of a car park would teleport it.
    GVec here; here.x = me.pos[0]; here.y = me.pos[1]; here.z = me.pos[2];
    const Projection pr = router.net->project(here);
    if (!pr.ok) return 0;
    if (pr.dist > 6.f) {
        if (!onRoute) {
            target[0] = pr.point.x; target[1] = pr.point.y; target[2] = pr.point.z;
            planRoute(router, me.pos);
        }
        return 0;
    }
    const int id = sim.spawnAt(pr.point, carPack, carId,
                               std::max(6.f, me.speed()));
    if (!id) return 0;
    merged = true;
    trafficId = id;
    mode = BotMode::Suspend;      // the simulation has it now
    onRoute = false;
    return id;
}

bool BotBrain::loadSpline(const std::string& root, const std::string& name,
                          std::string* err) {
    std::string file = name;
    if (file.size() < 4 || file.compare(file.size() - 4, 4, ".spl") != 0)
        file += ".spl";
    // java.game.Roc names a spline by the car ("roc_GT3.spl"), and ROCTrack
    // by the track, so look in both places the shipped files live.
    const std::string tries[] = {
        file,
        root + "/" + file,
        root + "/cars/racers/ROC_cars/" + file,
        root + "/maps/ROC_track/" + file,
        root + "/maps/test_track/" + file,
    };
    for (const std::string& p : tries) {
        std::string e;
        if (spline.load(p, &e)) {
            haveSpline = true;
            splineName = name;
            return true;
        }
    }
    if (err) *err = "no spline named " + name;
    haveSpline = false;
    haveArc = false;
    recovering = false;
    lostFor = 0.f;
    plan.clear();
    return false;
}

void BotBrain::buildPlan(const VehicleSpec& spec) {
    plan.clear();
    if (!haveSpline || spline.pts.empty()) return;
    const size_t n = spline.pts.size();
    const float skill = commitment(aiLevel);
    // A street route is a lane between kerbs, not a circuit with run-off:
    // there is no room to use the whole road through a corner, and the car
    // brakes less hard than the friction circle promises (load transfer,
    // and the driver easing off as the turn starts). Planned at circuit
    // numbers the bots arrived at city junctions 5 m/s too fast.
    const float streetK = onRoute ? 0.86f : 1.f;
    const float latLimit = spec.mu * 9.81f * (0.62f + 0.28f * skill) * (onRoute ? 0.92f : 1.f);
    const float brakeDecel = (spec.brakeFront + spec.brakeRear)
                           / spec.wheelRadius / spec.mass;
    const float decelMax = (0.55f + 0.40f * skill) * streetK
                         * std::min(brakeDecel, spec.mu * 9.81f * 0.9f);
    (void)decelMax;
    // What the engine can still add at speed is dominated by drag, so a
    // flat number would let the plan promise acceleration the car has not
    // got. Peak drive force over mass is the optimistic end of it.
    const float accelMax = 0.45f * 9.81f;
    const float vTop = 125.f;

    plan.assign(n, vTop);
    for (size_t i = 0; i < n; i++) {
        // Both sources, and the lower wins. The file's speed columns are a
        // lap somebody drove and are better evidence about the LINE than
        // any curvature this host reconstructs; the curvature limit is
        // what THIS car can hold. A bot is not entitled to the recorded
        // car's grip, so where the file says 120 km/h through a corner
        // this car can only take at 110, it takes it at 110.
        const float k = std::fabs(spline.pts[i].curvature);
        const float corner = k > 1e-5f ? std::sqrt(latLimit / k) : vTop;
        const float fileCap = spline.pts[i].speed;
        float cap = fileCap < 0.f ? corner : std::min(fileCap, corner);
        plan[i] = std::min(cap, vTop);
    }
    // And how hard the driver is willing to press on overall. A level-0.51
    // opponent is not just cautious in the corners, it is slower
    // everywhere; without this the straights dominate the lap and the
    // whole 0.51..1 band is worth two per cent.
    const float press = 0.84f + 0.16f * skill;
    for (size_t i = 0; i < n; i++) plan[i] *= press;
    // Two sweeps each way: the line is a loop, so one pass cannot carry a
    // braking zone back across the start.
    // An open route must not sweep across its ends, or the speed it needs
    // at the finish is carried back into the start.
    const size_t sweeps = spline.closed ? n : (n - 1);
    for (int pass = 0; pass < 2; pass++) {
        for (size_t k = 0; k < sweeps; k++) {          // forward: accelerate
            const size_t i = k, j = (k + 1) % n;
            const float ds = std::max(0.05f,
                (j == 0 ? spline.length : spline.pts[j].arc) - spline.pts[i].arc);
            plan[j] = std::min(plan[j],
                std::sqrt(plan[i]*plan[i] + 2.f * accelMax * ds));
        }
        for (size_t k = 0; k < sweeps; k++) {          // backward: brake
            const size_t i = sweeps - 1 - k, j = (i + 1) % n;
            const float ds = std::max(0.05f,
                (j == 0 ? spline.length : spline.pts[j].arc) - spline.pts[i].arc);
            plan[i] = std::min(plan[i],
                std::sqrt(plan[j]*plan[j] + 2.f * decelMax * ds));
        }
    }
}

float BotBrain::planAt(float s) const {
    if (plan.empty()) return -1.f;
    return plan[(size_t)spline.indexAt(s)];
}

DriverControls BotBrain::drive(const VehicleState& me, const VehicleSpec& spec,
                               const VehicleState* rival, float dt) {
    DriverControls c;
    c.gear = me.gear;
    bool lost = false;

    if (mode == BotMode::Suspend || mode == BotMode::Stop) {
        c.throttle = 0.f;
        c.brake = me.speed() > 0.2f ? 1.f : 0.f;
        c.handbrake = mode == BotMode::Stop ? 1.f : 0.f;
        targetSpeed = 0.f;
        return c;
    }

    // Skill. aiLevel runs 0..1 in the scripts; it buys grip confidence and
    // braking commitment, which is what separates a quick driver from a
    // slow one far more than reaction time does.
    const float skill = commitment(aiLevel);
    const float latLimit  = spec.mu * 9.81f * (0.62f + 0.28f * skill);
    // What the car can actually shed, not what the driver would like. The
    // brakes are decoded - `brakepower 1000 2000` is per-axle torque in Nm -
    // so the limit is the lesser of what they can apply and what the tyre
    // can hold, and the skill decides how close to it the driver commits.
    // Assuming more braking than the car has is what made it arrive at the
    // slow corners ten per cent too fast however early it started.
    const float brakeDecel = (spec.brakeFront + spec.brakeRear)
                           / spec.wheelRadius / spec.mass;
    const float decelMax = (0.55f + 0.40f * skill)
                         * std::min(brakeDecel, spec.mu * 9.81f * 0.9f);
    (void)decelMax;

    // --- where am I going --------------------------------------------------
    float aim[3] = {0, 0, 0};
    float limit = 1e9f;
    const float v = std::max(me.speed(), 0.5f);
    // Lookahead: a car at 60 m/s needs to be looking a long way down the
    // road, a car in a hairpin does not. param1 is the per-track number
    // java.game.Roc hands out (4.0 .. 8.1 on the ROC rounds), used here as
    // the seconds-of-lookahead scale it reads like.
    const float lookT = clampf(param1 * 0.12f, 0.35f, 1.2f);
    const float look = clampf(v * lookT, 6.f, 60.f);

    const bool following = haveSpline
        && (mode == BotMode::FollowSpline
            || ((mode == BotMode::Race || mode == BotMode::GoToTarget
                 || mode == BotMode::Traffic) && onRoute));
    if (following) {
        float lat = 0.f;
        arc = spline.project(me.pos, &lat,
                             (haveArc && spline.closed) ? arc : -1.f);
        haveArc = true;
        lateral = lat;
        corridor = spline.corridorAt(arc);
        float tan[3];
        spline.sample(arc + look, aim, tan);

        // Speed: the lowest of the line's own cap, what the corner radius
        // allows, and what can still be shed in time for everything coming
        // up. The last one is the whole of braking - walk forward over the
        // line and require v^2 <= vLimit^2 + 2*a*d at every point.
        if (plan.empty()) buildPlan(spec);
        // Read the plan a little ahead of the car, so the pedal moves
        // before the corner rather than in it.
        limit = planAt(arc + clampf(v * 0.35f, 4.f, 25.f));
        if (limit < 0.f) limit = 1e9f;
        // A route ends. Brake for the finish rather than driving past it
        // and then turning round.
        if (onRoute) {
            const float left = spline.length - arc;
            if (left < 2.0f) arrived = true;
            const float decel = (0.50f + 0.45f * skill)
                * std::min((spec.brakeFront + spec.brakeRear)
                           / spec.wheelRadius / spec.mass,
                           spec.mu * 9.81f * 0.9f);
            limit = std::min(limit, std::sqrt(std::max(0.f, 2.f * decel * left)));
            if (arrived) limit = 0.f;
        }
    } else if (mode == BotMode::Follow && rival) {
        // The offset is in the rival's frame: Bot.stopCar sends 0,0,-2,
        // which puts the bot two metres in FRONT of the car it is stopping.
        const float cy = std::cos(rival->yaw), sy = std::sin(rival->yaw);
        aim[0] = rival->pos[0] + followOffset[0]*cy + followOffset[2]*sy;
        aim[2] = rival->pos[2] - followOffset[0]*sy + followOffset[2]*cy;
        const float dx = aim[0]-me.pos[0], dz = aim[2]-me.pos[2];
        const float d = std::sqrt(dx*dx + dz*dz);
        limit = followOffset[2] < -1.f ? std::min(rival->speed(), d * 0.8f)
                                       : clampf(d * 0.6f, 0.f, rival->speed() + 4.f);
        lateral = 0.f;
    } else {
        // GoToTarget, Race and Traffic all reduce to "head for a point".
        // Racing on the street network wants the road graph rather than a
        // straight line; that is the traffic simulation's GroundNet and is
        // not wired in here yet, so this drives the direct line and the
        // speed limit is whatever the corner radius to the target allows.
        aim[0] = target[0]; aim[1] = target[1]; aim[2] = target[2];
        const float dx = aim[0]-me.pos[0], dz = aim[2]-me.pos[2];
        limit = std::sqrt(std::max(0.f, 2.f * decelMax * std::sqrt(dx*dx+dz*dz)));
        lateral = 0.f;
    }

    if (countdown > 0.f) limit = 0.f;    // held on the line

    // --- steering ----------------------------------------------------------
    // Not pure pursuit. These lines are coarse - race.spl has 51 nodes over
    // 4.1 km and segments up to 350 m - so a pursuit point a few car
    // lengths ahead sits on a chord that can differ from the line's own
    // stored tangent by 15 degrees, and the controller chases that error
    // into the scenery. A Stanley controller uses BOTH halves of what the
    // file actually states: the heading it says the line has at this point,
    // and how far off it the car is. Heading first, position second.
    const float wb = spec.a + spec.b;
    float delta = 0.f;
    if (following) {
        // Reference the FRONT AXLE, which is what makes Stanley stable.
        const float fp[3] = { me.pos[0] + spec.a * std::sin(me.yaw),
                              me.pos[1],
                              me.pos[2] + spec.a * std::cos(me.yaw) };
        float eF = 0.f;
        const float sF = spline.project(fp, &eF,
                                        spline.closed ? arc : -1.f);
        float ap[3], at[3];
        spline.sample(sF, ap, at);
        const float pathYaw = std::atan2(at[0], at[2]);
        float headErr = pathYaw - me.yaw;
        while (headErr >  kPi) headErr -= 2.f * kPi;
        while (headErr < -kPi) headErr += 2.f * kPi;
        // Cross-track: eF is positive to the LEFT of the line, so being
        // left of it asks for right lock.
        // Racecraft. Both brains follow the same lane, so without this two
        // cars side by side steer into each other. Whoever is close takes
        // the side away from the other car and holds it until clear.
        if (rival && rival != &me) {
            const float fx = std::sin(me.yaw), fz = std::cos(me.yaw);
            const float dx = rival->pos[0] - me.pos[0], dz = rival->pos[2] - me.pos[2];
            const float along = dx*fx + dz*fz;
            const float across = dx*fz - dz*fx;            // + : the rival is to my left
            float want = 0.f;
            if (along > -5.f && along < 14.f && std::fabs(across) < 2.8f)
                want = (across >= 0.f ? -1.f : 1.f) * std::min(1.7f, corridor * 0.6f);
            const float rate = 1.6f * dt;
            passOffset += clampf(want - passOffset, -rate, rate);
            // And do not drive into the back of it.
            if (along > 0.f && along < 16.f && std::fabs(across) < 2.0f
                && me.speed() > rival->speed())
                limit = std::min(limit, rival->speed() + std::max(0.f, along - 5.f) * 0.7f);
        } else passOffset *= std::max(0.f, 1.f - dt);
        if (!recovering) eF -= passOffset;
        const float k = 1.6f + 1.2f * skill;
        delta = headErr + std::atan2(-k * eF, v + 3.f);
        // Pointing somewhere else entirely. Hysteresis both ways, so the
        // driver commits to recovering rather than flickering in and out
        // of it at the threshold.
        if (!recovering && std::fabs(headErr) > 1.0f) recovering = true;
        else if (recovering && std::fabs(headErr) < 0.45f
                 && std::fabs(eF) < corridor * 2.f + 4.f) recovering = false;
        lost = recovering;
        lostFor = recovering ? lostFor + dt : 0.f;
        if (recovering) {
            // Aim well down the road and drive there. The racing line's
            // own tangent is meaningless to a car facing the wrong way;
            // what it needs is a direction to go.
            float rp[3], rt[3];
            spline.sample(sF + 30.f, rp, rt);
            const float rx = rp[0] - me.pos[0], rz = rp[2] - me.pos[2];
            float want = std::atan2(rx, rz) - me.yaw;
            while (want >  kPi) want -= 2.f * kPi;
            while (want < -kPi) want += 2.f * kPi;
            delta = want;
        }
        // Feed the corner forward: a steady-state corner of curvature kappa
        // needs wheelbase * kappa of lock whatever the error is.
        delta += wb * spline.curvatureAt(sF + std::min(look * 0.5f, 15.f));
    } else {
        // No line: aim straight at the point.
        const float dx = aim[0] - me.pos[0], dz = aim[2] - me.pos[2];
        const float want = std::atan2(dx, dz);
        float headErr = want - me.yaw;
        while (headErr >  kPi) headErr -= 2.f * kPi;
        while (headErr < -kPi) headErr += 2.f * kPi;
        delta = headErr;
    }
    // Damp against the car's own rotation, or the controller and the
    // chassis saw at each other.
    delta -= clampf(me.r * 0.10f, -0.18f, 0.18f);

    // Do not ask the front tyre for more slip angle than it can carry.
    // `maxsteer` is 0.65 rad - 37 degrees - and a tyre peaks at 8 to 11,
    // so a controller that saturates the lock is not turning harder, it is
    // past the peak and the front has given up: the car ran 60 m wide at
    // full lock while the model reported only 1.3 g, which is exactly what
    // terminal understeer looks like. Clamping the command to the slip the
    // tyre is still working at is what a driver does with their hands.
    // Not while recovering below walking pace: there is no lap time to
    // protect and the car needs every degree of lock it has to point
    // itself back down the road.
    if (!(recovering && me.speed() < 12.f)) {
        // The clamp exists so the driver does not ask for more slip than
        // the tyre can still carry. At low speed there is nothing to
        // carry - a corner of radius R needs v^2/R of lateral force, which
        // at 5 m/s is a tenth of what it is at 16 - so the clamp is
        // relaxed as the speed falls, or the car cannot use its own lock
        // and a 10 m junction turn becomes a 14 m one. That was the last
        // place a street route still ran wide.
        const float slow = clampf(1.f - me.speed() / 14.f, 0.f, 1.f);
        const float alphaPeak = (0.11f + 0.07f * skill) * (1.f + 4.f * slow);
        const float betaF = std::atan2(me.vy + spec.a * me.r,
                                       std::max(std::fabs(me.vx), 1.f));
        delta = clampf(delta, betaF - alphaPeak, betaF + alphaPeak);
    }
    c.steer = clampf(delta / std::max(spec.maxSteer, 0.05f), -1.f, 1.f);
    // Rate limit. Hands on a wheel cannot go from a tenth of lock to full
    // lock in a tenth of a second, and a controller that can will chase
    // its own slide: the one spin left on the lap was the command flicking
    // from -0.1 to +1.0 across half a second while the car was already
    // rotating.
    {
        const float maxRate = 2.2f;                 // fraction of lock per second
        const float dmax = maxRate * std::max(dt, 1e-4f);
        c.steer = clampf(c.steer, lastSteer - dmax, lastSteer + dmax);
        lastSteer = c.steer;
    }

    // --- speed -------------------------------------------------------------
    // Recovering: slow enough to turn the car round, but never stopped -
    // a bot parked across the circuit is worse than a slow one.
    if (lost) limit = std::min(limit, lostFor > 1.5f ? 11.f : 8.f);
    // Running wide is the driver's own evidence that the speed he chose was
    // wrong for this corner, so he lifts. Scaled by how far outside the
    // corridor the car already is.
    if (std::fabs(lateral) > corridor && corridor > 0.5f) {
        const float over = (std::fabs(lateral) - corridor) / corridor;
        limit *= clampf(1.f - 0.20f * over, 0.70f, 1.f);
    }
    targetSpeed = limit;
    const float err = limit - me.speed();
    if (err > 0.5f)       { c.throttle = clampf(err * 0.35f, 0.f, 1.f); c.brake = 0.f; }
    else if (err < -0.5f) { c.throttle = 0.f; c.brake = clampf(-err * 0.22f, 0.f, 1.f); }
    else                  { c.throttle = 0.25f; c.brake = 0.f; }
    // Do not ask for power while the car is sideways; it is what turns a
    // slide into a spin.
    // (Not at walking pace: a slip angle at a standstill is noise, and it
    // cut a stuck car's throttle to a third so it never tried to leave.)
    if (std::fabs(me.slipRear) > 0.22f && me.speed() > 3.f) c.throttle *= 0.3f;
    if (recovering) c.brake = me.speed() > limit + 2.f ? c.brake : 0.f;
    // Trail braking, not panic braking. Grip spent on the corner is grip
    // the brakes cannot have, so the harder the car is already turning the
    // less of the pedal is left - the same budget the friction circle
    // imposes on the tyre, applied by the driver before the tyre has to.
    const float latUse = clampf(std::fabs(me.latAccel) / latLimit, 0.f, 1.f);
    c.brake *= clampf(1.f - 0.55f * latUse * latUse, 0.30f, 1.f);
    // And come off them entirely once the back is coming round. Braking
    // into a rotating car is what turns a moment into a spin.
    if (std::fabs(me.slipRear) > 0.16f)
        c.brake *= clampf(1.f - (std::fabs(me.slipRear) - 0.16f) * 6.f, 0.f, 1.f);

    // --- stuck -------------------------------------------------------------
    if (backingFor > 0.f) {
        backingFor -= dt;
        c.gear = -1;
        c.throttle = 0.65f;
        c.brake = 0.f;
        c.handbrake = 0.f;
        c.steer = backSteer;
        lastSteer = backSteer;
        if (backingFor <= 0.f) { backingFor = 0.f; stuckFor = 0.f; }
        return c;
    }
    if (c.throttle > 0.2f && me.speed() < 0.7f) stuckFor += dt;
    else stuckFor = std::max(0.f, stuckFor - 2.f * dt);
    if (stuckFor > 1.2f) {
        // Back away on the lock that swings the nose toward where the road
        // goes: reversing, right lock turns the nose LEFT. Long enough to
        // get a car length of room.
        float want = c.steer;
        if (spline.length > 1.f) {
            float rp[3], rt[3];
            spline.sample(arc + 25.f, rp, rt);
            want = std::atan2(rp[0] - me.pos[0], rp[2] - me.pos[2]) - me.yaw;
            while (want >  kPi) want -= 2.f * kPi;
            while (want < -kPi) want += 2.f * kPi;
        }
        backingFor = 2.4f;
        backSteer = want >= 0.f ? -1.f : 1.f;
        stuckFor = 0.f;
    }

    // --- gear --------------------------------------------------------------
    if (me.gear < 1) { c.gear = 1; return c; }      // out of reverse, forward again
    const float ratio = spec.gears.empty() ? 4.f
        : spec.gears[(size_t)clampf((float)me.gear - 1.f, 0.f,
                                    (float)spec.gears.size() - 1.f)]
          * spec.finalDrive;
    const float rpmNow = std::fabs(me.vx) / spec.wheelRadius * ratio * 60.f / (2.f*kPi);
    c.gear = me.gear;
    if (rpmNow > spec.redline * 0.95f && me.gear < (int)spec.gears.size()) c.gear++;
    else if (me.gear > 1) {
        const float lower = spec.gears[(size_t)me.gear - 2] * spec.finalDrive;
        const float rpmLower = std::fabs(me.vx) / spec.wheelRadius * lower * 60.f / (2.f*kPi);
        if (rpmLower < spec.redline * 0.80f) c.gear--;
    }
    return c;
}

// ---------------------------------------------------------------- wiring

namespace {
std::map<Obj*, BotBrain>& brainMap() {
    static std::map<Obj*, BotBrain> m;
    return m;
}
} // namespace

BotBrain* botBrainFor(Obj* o, bool create) {
    if (!o) return nullptr;
    auto& m = brainMap();
    auto it = m.find(o);
    if (it != m.end()) return &it->second;
    if (!create) return nullptr;
    return &m[o];
}

size_t botBrainCount() { return brainMap().size(); }

void installBotNatives(VM& vm) {
    vm.gcAddRoots([](std::vector<Obj*>& objs, std::vector<const Value*>&) {
        for (auto& kv : brainMap()) objs.push_back(kv.first);
    });
    // GameRef.<init>(world, rid, name, class) forwards to create(), and the
    // class name is one of its string arguments. Bot.enterCar passes
    // "BOTBRAIN"; everything else that comes through here - "botfigura",
    // the cameras, the map objects - is left alone.
    auto maybeBrain = [](VM&, Value self, std::vector<Value>& a) {
        bool isBrain = false;
        for (const Value& v : a)
            if (v.t == VT::Str && v.s && *v.s == "BOTBRAIN") isBrain = true;
        if (isBrain && self.t == VT::Obj && self.o) botBrainFor(self.o, true);
        return Value::nil();
    };
    // CHAINED, not replaced: these three are also how the engine turns a pack
    // entry into a live object (GameRef.create reads the entry's `script`
    // record and instantiates that class) and how a Dummy joins the scene
    // graph. Owning them outright made every one of those a no-op - the
    // vehicle-type table came out empty and the UI's groups never reached the
    // world tree - so the brain only watches for its own resource here.
    vm.chainNative("java.util.resource.GameRef.create"
        "(Ljava.util.resource.GameRef;Ljava.util.resource.GameRef;"
        "Ljava.lang.String;Ljava.lang.String;)Ljava.lang.GameType;", maybeBrain);
    vm.chainNative("java.util.resource.GameRef.create_native"
        "(Ljava.util.resource.GameRef;Ljava.util.resource.GameRef;"
        "Ljava.lang.String;Ljava.lang.String;)V", maybeBrain);
    vm.chainNative("java.lang.GameType.createNativeInstance"
        "(Ljava.util.resource.GameRef;ILjava.lang.String;Ljava.lang.String;)V",
        maybeBrain);

    // queueEvent(resource, eventId, text). GameRef.command(s) is a script
    // method that calls it with EVENT_COMMAND, so both arrive here.
    vm.registerNative("java.util.resource.GameRef.queueEvent"
                      "(Ljava.util.resource.ResourceRef;ILjava.lang.String;)V",
        [](VM& vm2, Value self, std::vector<Value>& a) {
            if (self.t != VT::Obj || !self.o) return Value::nil();
            if (a.size() > 2 && a[2].t == VT::Str && a[2].s) {
                nodeRecordCommand(self.o, *a[2].s);
                if (a[2].s->compare(0, 8, "install ") == 0) hostInstallCommand(vm2, self.o, *a[2].s);
                // A brain is created on first command as well as on
                // create(): a script that reuses a GameRef, or one whose
                // construction took a path this host does not see, still
                // gets its AI_ commands honoured rather than dropped.
                const std::string& text = *a[2].s;
                if (text == "sethorn 0") hostClearHorn();
                const bool looksAI = text.compare(0, 3, "AI_") == 0;
                // City.startRace2 - the "GO!" - is where the script hands each
                // bot its finish: until then the cars sit on the grid.
                // "AI_BeginRace" below 1 is the grid (City.startRace), so the
                // light is green when the last AI_race came after it - which
                // still holds for a city the host only reaches after the
                // countdown has run.
                if (text.compare(0, 8, "AI_race ") == 0) { gAiRaceCommands++; gLastRaceSeq = ++gCmdSeq; }
                if (text.compare(0, 13, "AI_BeginRace ") == 0 && std::atof(text.c_str() + 13) < 0.99f)
                    gLastGridSeq = ++gCmdSeq;
                BotBrain* b = botBrainFor(self.o, looksAI);
                if (b) b->command(text);
            }
            return Value::nil();
        });
}

} // namespace slrr

