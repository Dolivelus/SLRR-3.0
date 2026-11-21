// Damage.
//
// This is the half of SLRR that nothing in the host read. The data was all
// there and all unparsed: 461 `damage` lines, 360 `intdamage`, 680
// `slotdmgmode`, 54 `slotdeform`, and one `damagedef` and one `deformable`
// per car. See CarSlot and CarCfg in car.h for what each field says.
//
// What the SCRIPTS do and do not do matters here, because it bounds how much
// of this is recoverable and how much is ours to decide.
//
// They do not simulate it. The whole model is engine-side and the scripts
// only name it, persist it and price it:
//
//   Part.java        native String getSlotDamage( int slotIndex );
//                    native void   setSlotDamage( int slotIndex, String data );
//   Chassis.java     native String getWheelDamage( int index );
//                    native void   setWheelDamage( int index, String data );
//   Vehicle.java     setDamageMultiplier(f) -> command "damage_multiplier <f>"
//   GameRef.java     EVENT_DAMAGE = 0x00000008
//
// So damage is a per-slot opaque blob plus a per-wheel one, the engine
// computes both, and a script can only ask for them and hand them back. Two
// real constraints come out of that:
//
//   * getSlotDamage returns NULL for an undamaged slot. Part.save() writes a
//     slot only `if( dmg!=null || otherSlotID )`, so an untouched car must
//     serialise to nothing at all.
//   * damage lives on the SLOT, not on the part. Move a part to another slot
//     and its damage stays behind - which is exactly right for a bent mount.
//
// What the scripts DO own is the condition arithmetic, and it is explicit:
//
//   Part.java        getConditionNoAttach() { return getWear()*getTear(); }
//                    calcPrice( tear, wear ) = tear*(0.3+0.7*wear) * value
//                    repair_min_wear = 0.1   below this it cannot be repaired
//                    repair_max_wear = 0.95  the best a repair can reach
//   Vehicle.java     condition 0 -> "the chassis is totally damaged."
//   Config.java      external_damage = 0.25   // damage parts when hit
//                    internal_damage = 1.0    // damage parts wear
//                    player_damage_multiplier = 0.8
//
// So there are two independent channels per part, tear (external, from being
// hit) and wear (internal, from being used), and they multiply. Config names
// them in that order and scales them separately. That is the model this file
// implements.
//
// The units.
//
//   `damage` spans 0.10 to 10.0 and tracks how fragile the part looks -
//   0.10/0.20 on mirrors and lamps, 3.0 on body panels, 9.0/10.0 on
//   structure and mechanicals. It is a strength, and it divides the hit.
//
//   `intdamage` is 1e7 on brakes, dampers and swaybars, 1.2e7 on a second
//   group of dampers, and 1e9 on every rim and tyre. That hundredfold split
//   is the clue: it is not a count of anything a rim does a hundred times
//   more often than a damper. It is a DISSIPATED-ENERGY budget in joules.
//   A damper at 2 kW burns 1e7 J in about 80 minutes of working hard; a tyre
//   at 2 kW of slip power takes 140 hours to burn 1e9. Both are the right
//   order for a service life, and nothing else fits both groups at once.
//   This is an inference from the two numbers and their part lists, not a
//   recovered constant, and it is the one scale in here that is a guess.
#pragma once
#include "car.h"
#include "drive.h"
#include <string>
#include <vector>

namespace slrr {

// The low half-word of `slotdmgmode`. Every value in the install is here and
// each one is a group of slots doing one job; see CarSlot::dmgKind.
enum DmgKind {
    kDmgNone         = 0,
    kDmgEngineInner  = 0x02,  // crank, bearings, alternator, manifold, sump
    kDmgWheelMount   = 0x04,  // the chassis's wheel slot
    kDmgTyreMount    = 0x05,  // rim -> tyre
    kDmgBrake        = 0x06,
    kDmgSuspension   = 0x07,  // shock, spring, arm, hub
    kDmgBodyMount    = 0x08,  // deformable panel mount, carries slotdeform
    kDmgClutch       = 0x09,  // flywheel -> clutch
    kDmgTransmission = 0x0A,
    kDmgHeadMount    = 0x0E,  // head, supercharger, head pipe
};

const char* dmgKindName(int kind);

// Which dissipation channel a kind draws its wear from. Several kinds share
// one: a rim and its tyre both wear on the same slip power.
enum DmgChannel { kChanNone, kChanTyre, kChanBrake, kChanDamper, kChanEngine };
DmgChannel dmgChannelFor(int kind);

// One part's condition. 1 is factory, 0 is destroyed.
struct PartDamage {
    float tear = 1.f;     // external, from impacts
    float wear = 1.f;     // internal, from use
    float absorbed = 0.f; // joules dissipated, against the part's intdamage
    float condition() const { return tear * wear; }
    bool  pristine() const { return tear >= 1.f && wear >= 1.f; }
};

// Global scales, straight out of Config.java's own defaults.
struct DamageConfig {
    float external = 0.25f;     // Config.external_damage
    float internal = 1.0f;      // Config.internal_damage
    float multiplier = 0.8f;    // Config.player_damage_multiplier; 0 in the garage
    // How much ENERGY, in joules, destroys a part of strength 1.
    //
    // Energy and not impulse, because deformation is quadratic in speed and
    // that is what makes a gentle touch harmless: a collision solver in
    // contact reports an impulse every frame, so a car leaning on another
    // ground itself to pieces at a scale that was linear in it, while the
    // same scale tuned not to do that made a real crash harmless. E =
    // j^2/2m separates a 30 km/h hit from a 2 km/h nudge by 225x where the
    // impulse separates them by 15x.
    //
    // Calibrated on one case that is easy to reason about: a 995 kg Nonus
    // into a wall at 30 km/h is m*v*(1+e) = 9,100 N s, so 41 kJ, and after
    // the two Config scales (0.25 external, 0.8 player) 8.1 kJ of it reaches
    // the parts. At 3,500 a direct hit there writes off a 3.0 body panel
    // (0.78 of its tear), puts a 0.20 mirror off outright and dents a 10.0
    // chassis by 12% - which is what a 30 km/h wall does - while a 2 km/h
    // touch costs a panel 0.3%. Calibration, not a recovered number:
    // SLRR_DAMAGE_SCALE overrides it.
    float energyPerStrength = 3500.f;
    // How far from the contact a part still takes damage. Gaussian, so this
    // is the sigma, and a part 2 sigma away takes an eighth of the hit.
    float spread = 0.45f;
    static DamageConfig fromEnv();
};

// A car's damage, one entry per piece, indexed exactly as Car::pieces.
struct CarDamage {
    std::vector<PartDamage> part;
    // Per-corner summaries, FL FR RL RR, recomputed by refresh().
    float tyreCond[4]  = {1, 1, 1, 1};
    float brakeCond[4] = {1, 1, 1, 1};
    float suspCond[4]  = {1, 1, 1, 1};
    float engineCond = 1.f, clutchCond = 1.f, gearboxCond = 1.f;
    float bodyCond = 1.f;      // the mean of every category-2 panel
    // Bent suspension shows up as alignment error. The sign alternates by
    // corner so a bent car pulls rather than simply losing grip evenly.
    float camberDeg[4] = {0, 0, 0, 0};
    float toeDeg[4] = {0, 0, 0, 0};
    // Pieces that have fallen off: tear reached 0 on a body mount.
    std::vector<int> detached;

    void  init(const Car& c);
    void  refresh(const Car& c);
    bool  pristine() const;
    // The per-slot string the scripts round-trip, or "" (= null) when the
    // slot is untouched. Format is ours; the NULL behaviour is not.
    std::string slotString(int piece) const;
    bool  setSlotString(int piece, const std::string& s);
};

// An impact. `point` is in the car's own body frame (x right, y up, z
// forward), `impulse` the magnitude in N s, `mass` the car's mass in kg -
// needed because the damage is done by the ENERGY, j^2/2m, not the impulse.
// Returns the number of pieces it damaged. This is what a collision calls.
int damageImpact(CarDamage& d, const Car& c, const DamageConfig& cfg,
                 const float point[3], float impulse, float mass);

// A step of use. Every argument is a dissipated power in watts, which is what
// the vehicle model already computes on its way to a force.
struct DamageLoad {
    float tyreW[4] = {0, 0, 0, 0};    // slip power per corner
    float brakeW[4] = {0, 0, 0, 0};   // brake power per corner
    float damperW[4] = {0, 0, 0, 0};  // damper power per corner
    float engineW = 0.f;              // engine output
};
void damageWear(CarDamage& d, const Car& c, const DamageConfig& cfg,
                const DamageLoad& load, float dt);

// Push the damage into the vehicle model. This is the whole point: a bent
// corner must change how the car drives, not only what the garage charges.
void damageApply(const CarDamage& d, VehicleSpec& spec);

// Repair, with the script's own limits: nothing under repair_min_wear can be
// repaired at all, and a repair reaches repair_max_wear and no further.
void damageRepair(CarDamage& d, const Car& c, float minWear = 0.1f,
                  float maxWear = 0.95f);

} // namespace slrr
