// The racing AI: `native bot`.
//
// This is engine-side in the shipped game and the scripts say exactly where
// the boundary is. `sl.rpk` holds two entries, and the second is
//
//     id 0x006e  kind 9  "botbrain"   ->   native bot
//
// which java.game.Bot.enterCar instantiates and then talks to in TEXT:
//
//     brain = new GameRef(world, <sl.rpk:0x6e>, "", "BOTBRAIN");
//     controller = brain;
//     brain.queueEvent(null, EVENT_COMMAND, "AI_level " + aiLevel);
//     car.command("corpse 0 0");
//     render = new RenderRef(world, driverID, "botfigura");
//     brain.queueEvent(null, EVENT_COMMAND, "renderinstance " + render.id());
//     brain.queueEvent(null, EVENT_COMMAND, "controllable " + car.id());
//     brain.queueEvent(null, EVENT_COMMAND, "AI_suspend");
//
// So a brain owns a car ("controllable"), a driver figure
// ("renderinstance"), and in the demo race a camera, an OSD and a viewport
// as well - City.startRace2 sends `brain.command("camera " + cam.id())`.
// Everything it is asked to DO arrives as one of eleven commands, and this
// is the complete set, taken from every AI_ string constant in the corpus:
//
//   AI_level <f>              skill, from Bot.aiLevel
//   AI_params <p1> <p2>       per-track tuning. java.game.Roc hands out
//                             " 8.1 0.36" and friends per round; the test
//                             and Top Gear tracks both send "50.0 50.35".
//   AI_suspend                sit still (Bot.beStupid, and on entering a car)
//   AI_stop                   stop driving
//   AI_GoToTraffic            rejoin the traffic flow
//   AI_GoToTarget <x,y,z>     drive to a point
//   AI_follow <x,y,z> <car>   follow that car at an offset; Bot.stopCar
//                             sends an offset of 0,0,-2, so a negative z
//                             offset means "get in front and stop it"
//   AI_race <x,y,z> <car>     race that car to a point (the street races)
//   AI_spline <car> <file> <f> race that car along a recorded line
//                             (ROCTrack: followSplineTrack(0.5,
//                             roc.getCurrentSplineName(), player.car.id()))
//   AI_BeginRace <t>          the countdown release; sent at "3" with 0.5
//                             and at "1" with 1.0
//   AI_NightRace              the night-race variant
//
// What is NOT decoded is how the engine's own driver behaves - this is a
// written controller, not a reproduction. It is a pure-pursuit steerer onto
// the line with a braking-distance speed solve, which is the standard way,
// and the spline's own speed columns do the rest.
#pragma once
#include "drive.h"
#include "ground.h"
#include "traffic.h"
#include "spline.h"
#include <string>
#include <vector>

namespace slrr {

class VM;
struct Obj;

enum class BotMode {
    Suspend,        // AI_suspend - sit there
    Stop,           // AI_stop
    GoToTarget,     // AI_GoToTarget
    Follow,         // AI_follow
    Race,           // AI_race
    FollowSpline,   // AI_spline
    Traffic,        // AI_GoToTraffic
};

const char* botModeName(BotMode m);

struct BotBrain {
    // Set by the script, exactly as the commands carry them.
    BotMode mode = BotMode::Suspend;
    float   aiLevel = 0.5f;
    float   param1 = 8.f, param2 = 0.4f;
    float   target[3] = {0, 0, 0};
    float   followOffset[3] = {0, 0, 0};
    int     rivalCarId = -1;
    int     controllable = -1;      // the Vehicle id it drives
    int     renderInstance = -1;    // the driver figure
    int     cameraId = -1, osdId = -1, viewportId = -1;
    std::string splineName;
    float   countdown = 0.f;        // AI_BeginRace, seconds until green
    bool    nightRace = false;

    // The line it is driving, when there is one.
    Spline  spline;
    bool    haveSpline = false;
    // A street race is not a straight line to the finish. `AI_race` and
    // `AI_GoToTarget` carry a POINT, and the way there is the road network
    // the traffic simulation already drives on, so the brain routes over it
    // and then follows that route with the same machinery a race line uses.
    bool    onRoute = false;
    float   routeLength = 0.f;
    bool    arrived = false;
    // AI_GoToTraffic. java.game.Bot's own halves of this are already
    // decoded - joinTraffic calls world.addTrafficCar(car, pos) and gets an
    // id back, leaveTraffic calls remTrafficCar(id) - so the brain's job is
    // only to get the car back onto a road and then let go of it. Once
    // merged the TrafficSim drives it and the brain stops issuing
    // controls.
    bool    merged = false;
    int     trafficId = 0;
    // The speed the driver intends at every point of the line, solved once
    // rather than searched every step. Built from the line's own speed
    // columns where it has them, the curvature where it does not, and then
    // swept forwards for what the car can accelerate to and backwards for
    // what it can still shed - which is the standard way a racing line is
    // turned into a plan, and far steadier than re-deciding the braking
    // point from scratch at 200 Hz.
    std::vector<float> plan;
    void buildPlan(const VehicleSpec& spec);
    float planAt(float s) const;
    float   arc = 0.f;              // where it is on that line
    bool    haveArc = false;
    int     lap = 0;

    // Every command it was handed, in order, so a harness can show that the
    // scripts' half arrived intact.
    std::vector<std::string> history;

    // What the driver is doing, for reporting.
    float   targetSpeed = 0.f;
    float   lateral = 0.f;          // metres off the line, +ve left
    float   corridor = 10.f;
    float   lastSteer = 0.f;       // for the rate limit
    // Recovery. A driver that has lost the line does not keep driving the
    // racing line's plan - it slows, points the car back down the road and
    // sets off again. Without this a low-grip car that ran wide at the
    // hairpin sat there turning circles for the rest of the session.
    bool    recovering = false;
    float   lostFor = 0.f;
    // Metres left of the line this driver is holding to keep off the other
    // car: drifts toward the side away from it while they are close, and
    // back to the line once they are not.
    float   passOffset = 0.f;
    // Stuck: asking for power and going nowhere, nose-in to a wall, a tree
    // or another car. A driver backs out on the opposite lock and tries
    // again; the model had no reverse until now, so a bot that clipped a
    // kerbside tree sat against it for the rest of the race.
    float   stuckFor = 0.f;
    float   backingFor = 0.f;
    float   backSteer = 0.f;

    // One text command, exactly as queueEvent or command() delivers it.
    // Unknown commands are recorded and ignored, never fatal.
    void command(const std::string& text);
    // Load the line named by AI_spline. `root` is the install directory.
    bool loadSpline(const std::string& root, const std::string& name,
                    std::string* err);
    // Plan a drive to `target` over the road network. Returns false when
    // there is no network bound or no way through, and the brain then falls
    // back to heading straight at the point.
    bool planRoute(const RoadRouter& router, const float from[3]);
    // Drive to the nearest lane and hand the car to the traffic simulation.
    // Returns the traffic id once merged, 0 while still on its way.
    int  joinTraffic(const RoadRouter& router, TrafficSim& sim,
                     const VehicleState& me, uint32_t carPack, uint32_t carId);
    // One control step. `rival` may be null.
    DriverControls drive(const VehicleState& me, const VehicleSpec& spec,
                         const VehicleState* rival, float dt);
    void reset();
};

// ---------------------------------------------------------------------
// Wiring the brain to the scripts.
//
// A script never calls into this host directly - it creates a GameRef whose
// class name is "BOTBRAIN" and then sends it text. So the host watches
// GameRef.create for that name, gives the object a brain, and routes
// GameRef.queueEvent / GameRef.command into it. Nothing in the shipped
// scripts has to change, and a brain exists exactly when a script asked
// for one.
BotBrain* botBrainFor(Obj* o, bool create = false);
size_t    botBrainCount();
void      installBotNatives(VM& vm);

// How many times a script has told a bot to race ("AI_race ..."): the
// green light, as City.startRace2 gives it.
int botRaceCommandsSeen();
// The last AI_race came after the last grid AI_BeginRace: the race is on.
bool botRaceIsGreen();

} // namespace slrr
