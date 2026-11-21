// Assembling a car.
//
// A car is not one mesh. It is a CHASSIS plus a tree of slots, and parts that
// declare which slot they mount in. Three files are involved:
//
//   cars\racers\Nonus.rpk  entry 0x0006  "Emer_Nonus_Street_GT"
//       script     cars\racers\Nonus_data\scripts\Emer_Nonus_Street_GT.class
//       native car cars\racers\Nonus_data\scripts\_main_Nonus_Street_GT.cfg
//
// The car .cfg holds the chassis mesh and skin, the physics bodies, the
// cameras, the engine and gearbox numbers, and the slot tree:
//
//       mesh      0x0000003A           the chassis
//       texture   0x00020025           its skin
//       slot      0 0.207 -0.775  0 0 0  601   ; hood
//       attach    0x00070041 1                 ; what MAY go in a slot
//       stockpart 0x00000092                   ; what this car SHIPS with
//
// and each part has a .cfg of its own naming its mesh and, crucially, its own
// mounting slot:
//
//   hood.cfg:
//       mesh   0x00000043
//       slot   0 0.123 0.634  0 0 0  601   ; hood
//       attach 0x00000006 601              ; chassis->hood
//
// So the part says "my slot 601 is here, and it mates with resource 6's slot
// 601". Mounting puts the part's own slot point onto the car's slot point.
#pragma once
#include "rpk.h"
#include "scx.h"
#include "objlib.h"
#include "vm.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace slrr {

struct CarSlot {
    int      id = 0;                 // the slot's own number on THIS part
    // `attach <hostRes> <hostSlot>` and `compatible <hostRes> <hostSlot>` say
    // what this slot mates with. The SECOND field is the slot id on the host,
    // which is not always the same as this slot's own id:
    //     hood.cfg      slot ... 601   attach 0x06 601     same
    //     FL_seat.cfg   slot ... 1     attach 0x06 901     different
    // Reading the part's own id as the host's put three parts of every car
    // nowhere.
    std::vector<int> hostSlot;
    float    pos[3] = {0, 0, 0};
    float    rot[3] = {0, 0, 0};     // yaw, pitch, roll
    int      type = 0;               // `slottype`
    std::string note;                // the trailing ; comment
    std::vector<uint32_t> attach;    // what may go here
    // Which WHEEL's space this slot is authored in; -1 is car space. The
    // Einvagen's slot 121 (FL hub) sits at (0.010, 0, 0), which is an offset
    // from the front-left hub, not a point near the car's centre.
    //
    // The CORNER comes from `slottype`, not from where the slot sits in the
    // file. slottype runs 1xx wheel, 2xx hub/brake, 3xx arm/shock, and the
    // last digit is the corner: 1 FL, 2 FR, 3 RL, 4 RR. Across all 24 car
    // cfgs every one of the 1,568 typed slots in that range names a corner in
    // 1..4, and the slot id's own last digit agrees with it everywhere except
    // where it must not:
    //
    //   SuperDuty slots 581 and 582 carry slottype 103 and 104. They are the
    //   DUALLY's inner rims - a second pair of wheels at the rear corners,
    //   offset -0.270 and +0.270 - and they are declared outside any
    //   `wheelbones` scope. Read positionally they land at the body origin.
    //
    //   Enula slot 132 carries slottype 201. 132 reads as "FR hub up" and
    //   201 as corner 1; the cfg is simply mis-authored, and the engine's
    //   own field wins.
    //
    // slottype 11 is the steering wheel (slot 999), authored in the frame of
    // the chassis `steering` line rather than a wheel's. slottype 0 and the
    // single stray 501 are body-absolute.
    int wheelIndex = -1;
    bool steerRelative = false;      // slottype 11

    // `bonepos` under a shock or spring slot: where the part's FAR end sits,
    // in this slot's own frame. It is the rest pose of the bone that the
    // linker drives, and it agrees with the `linked` pair exactly - the
    // Baiern's slot 301 is at (0.024, 0.150, 0) off the FL wheel, giving
    // world (-0.685, -0.440, -1.480), and `bonepos 0.156 0.400 0` lands on
    // (-0.529, -0.040, -1.480), which is slot 501 at (-0.530, -0.040,
    // -1.480). So `linked` names the two slots and `bonepos` is the rest
    // length and direction between them; at runtime the far end tracks the
    // body slot and the shock lengthens and shortens with the travel.
    bool  hasBonePos = false;
    float bonePos[3] = {0, 0, 0};

    // `slotdmgmode 0xIIIIMMMM` under a slot. The high half-word is the WHEEL
    // index this slot's damage belongs to - 0 FL, 1 FR, 2 RL, 3 RR, 0xFFFF
    // none - and the low half-word says what kind of mechanical connection
    // the slot is, which is what decides how damage travels through it.
    //
    // The corpus is unambiguous about the kinds. Every one of the 680
    // slotdmgmode lines in the install falls in a group whose slots all do
    // the same job:
    //
    //   2    engine internals: crankshaft, its bearings and bridge, the
    //        alternator, the intake manifold, the oil pan. Index always 0.
    //   4    the chassis's own wheel slot (slottype 1xx), index = corner.
    //   5    rim -> tyre. 153 of these, every one on a rim, and the comment
    //        says so outright: "this is which the rim connects to the tyre
    //        through". The rim does not know its corner, so index is 0xFFFF.
    //   6    brake (slottype 2xx), index = corner.
    //   7    suspension: shock absorber, spring, control arm, hub.
    //   8    a deformable body mount (slottype 401, the bumper), and the only
    //        kind that carries `slotdeform`.
    //   9    flywheel -> clutch.
    //   0xA  engine -> transmission.
    //   0xE  bolted to the head: cylinder head, supercharger, head pipe.
    //
    // The index and the kind are independent: 4, 6 and 7 appear with all four
    // corners in equal numbers (24/24/26/26, 25x4, 50x4), the engine kinds
    // only ever with 0.
    bool     hasDmgMode = false;
    uint32_t dmgMode = 0;
    int      dmgCorner = -1;         // 0..3, or -1 for 0xFFFF / absent
    int      dmgKind = 0;            // the low half-word

    // `slotdeform <f>` - 0.8 or 1.0, and only ever on a kind-8 slot or an
    // exhaust mount. How far the part on this slot is dragged along when the
    // body deforms behind it.
    bool  hasDeform = false;
    float deform = 0.f;
};

// One `.cfg`, car or part. The two share nearly every keyword.
struct CarCfg {
    std::string path;
    uint32_t    meshId = 0, renderId = 0;
    // A `render` line may carry its own transform, and a part with no `mesh`
    // line takes its geometry from it:
    //     render 0x0000001B  0 0 0  3.142 0 0
    bool  renderHasXform = false;
    float renderPos[3] = {0, 0, 0}, renderRot[3] = {0, 0, 0};
    std::vector<uint32_t> textureIds;
    // EVERY render line on the part, in order, with the `flags` that follows
    // it. Only the first is the part's own body; the rest are what the part
    // puts up under some condition, and `flags` is the condition:
    //     flags 68   the daylight slot
    //     flags  4   the night slot, at the same position
    //     (none)     always
    // A headlight part carries four of them - the lit lens and the light
    // itself under `flags 4`, two more under `flags 32` - and every one was
    // being thrown away, which is why no car had lights.
    struct Render {
        uint32_t id = 0;
        float    pos[3] = {0, 0, 0};
        float    rot[3] = {0, 0, 0};
        bool     hasXform = false;
        uint32_t flags = 0;
        bool     hasFlags = false;
        // `linked a [b]` under a render line. The ids are the HOST's slots,
        // not this part's, and they are written for corner 1: the RL and RR
        // trailing arms both say `linked 531 541` while a car declares
        // 533/543 for RL and 534/544 for RR, so the ids are shifted by the
        // corner of the slot the part is actually mounted on.
        //
        // One id   the render sits at that slot.
        // Two ids  the render spans from the first to the second - a shock
        //          (`linked 301 501`, hub to body), a spring, a control arm
        //          or a CV axle (`linked 531 541`).
        std::vector<int> linked;
    };
    std::vector<Render> renders;
    std::vector<CarSlot>  slots;
    std::vector<uint32_t> stockParts;
    // Physics bodies, kept because they are the only mass data a car has.
    struct Body {
        float pos[3] = {0, 0, 0}, rot[3] = {0, 0, 0};
        float mass = 0;
        std::string shape;           // "sphere", or a mesh path
    };
    std::vector<Body> bodies;
    struct Camera { float pos[3]; float rot[3]; float fov; };
    std::vector<Camera> cameras;
    // A `render` line immediately after a `wheel` is THAT WHEEL'S own mesh,
    // with its own offset and rotation:
    //     type   25.000 sphere 0.45
    //     wheel  -0.777 -1.200 -3.903  0 0 0  1 0 1 0
    //     render 0x0000000A  0 0 0  0 0 0
    //     lod    1 2
    // A coach's front wheels are 0x0A and its rears 0x0B, and the right-hand
    // side carries the same 3.142 mirror the racers' wheels use. Traffic cars
    // get their wheels this way and no other: they have no `category 3`
    // stockpart and no script.
    // `steering x y z  yaw pitch roll  mass sphere r` - the column's position
    // and rake. Slot 999 is authored in this frame.
    bool  hasSteering = false;
    float steeringPos[3] = {0, 0, 0}, steeringRot[3] = {0, 0, 0};
    struct Wheel {
        float pos[3]; float rot[3]; float drive[4]; float radius;
        // `spring <force> <damping> <travel>` sits just above each `wheel`.
        // This is the chassis's own suspension rate, the floor the Spring and
        // ShockAbsorber parts tune away from.
        bool  hasSpring = false;
        float spring[3] = {0, 0, 0};
        uint32_t renderId = 0;
        bool  hasRender = false;
        float renderPos[3] = {0, 0, 0};
        float renderRot[3] = {0, 0, 0};
    };
    std::vector<Wheel> wheels;
    float enginePower[6] = {0, 0, 0, 0, 0, 0};
    std::vector<float> ratios;
    float rearEndRatio = 0;
    float maxSteer[2] = {0, 0};
    float brakePower[2] = {0, 0};
    int   category = 0;
    // The body paint palette. `colors N c0 c1 ...` appears all over a
    // traffic car's cfg, but almost every one of them is a single lamp
    // colour (`colors 1 0x00FF0000  ; red`). A list with MORE THAN ONE
    // entry is the car's choice of body colours, and only two cars in the
    // install carry one - the Erbilac and the Wagon, the two unliveried
    // traffic cars. 0x00RRGGBB.
    std::vector<uint32_t> colours;

    // --- the damage data -------------------------------------------------
    // `damage <f>` is the part's EXTERNAL strength: how much impact it takes.
    // It spans two orders of magnitude and tracks how fragile the part looks
    // - 0.10 and 0.20 on mirrors and lights, 3.0 on most body panels, 9.0
    // and 10.0 on structural and mechanical parts. 461 parts carry one.
    //
    // `intdamage <f>` is the INTERNAL wear budget, and the units are plainly
    // not the same: 1e7, 1.2e7, 1e9, 1e11. It appears only on mechanical
    // parts, always directly under `damage`. Config.java names the two
    // halves of the model in the same order - `external_damage = 0.25 //
    // damage parts when hit` and `internal_damage = 1.0 // damage parts
    // wear` - so this is the denominator of the wear side.
    float damage = 0.f;
    bool  hasDamage = false;
    float intDamage = 0.f;
    bool  hasIntDamage = false;
    // `damagedef <n>` on the chassis. Exactly 40 lines in the install, one
    // per car, and every one of them is 0.
    int   damageDef = -1;
    // `deformable <meshid> [x y z]` on the chassis: the mesh that gets
    // deformed, as against `render`, which is what is drawn. One cfg says it
    // in words - "nagy lod, torzul ('deformable' ~= 'render')", the big lod,
    // it distorts - and the hi-res comment is on eight more.
    uint32_t deformableId = 0;
    bool     hasDeformable = false;
    float    deformablePos[3] = {0, 0, 0};

    float totalMass() const;
};

// One mesh placed in the car's own space.
// One resolved render slot of a part: a light, a lit mesh, or both.
struct CarLamp {
    float    pos[3] = {0, 0, 0};      // offset within the part
    float    rot[3] = {0, 0, 0};
    uint32_t flags = 0;               // 4 = night (CITY), 32 = IDX
    // When the slot holds a light record (kind 13).
    bool        isLight = false;
    std::string type;                 // spot | fakespot | point | fakepoint
    bool        fake = false;         // never handed to the hardware
    float       colour[3] = {1, 1, 1};
    float       range = 0.f;
    float       atten[3] = {1, 0, 0};
    float       dir[3] = {0, 0, -1};
    float       theta = 0.f, phi = 0.f;   // full cone angles, radians
    // Its lens flare, which every light record carries.
    float       glowColour[3] = {1, 1, 1};
    float       glowMin = 0.f, glowMax = 0.f;
    // When the slot holds a render object (kind 14): the lit lens mesh.
    std::string meshPath;
    std::vector<std::string> texPaths;
};

struct CarPiece {
    std::string  name;
    std::string  meshPath;           // resolved on disk
    // A part's textures are a LIST on its kind-14 render object, and the
    // mesh material's diffuseMap.index picks from it - the same arrangement
    // as a map section. The Einvagen chassis carries four:
    //     texture 0x4C  Einvagen_dash.dds
    //     texture 0x4B  Einvagen_interior.dds
    //     texture 0x00020025   the shared paint, from cars.rpk
    //     texture 0x4A  Einvagen_chassis.dds
    // Taking only the cfg's own `texture` line drew every car in one colour.
    std::vector<std::string> texPaths;
    // Which of those came from ANOTHER pack. The texture ids on a kind-14
    // render object carry their dependency slot in the high half, so a
    // zero high half means the car's own file and anything else is shared
    // - the paint from cars.rpk, the shared frame skin from
    // cars\traffic.rpk. That is how a material with no diffuse index finds
    // the part's own skin rather than whichever entry happens to be last:
    // the Erbilac's chassis lists (nothing, Erbilac_chassis, the shared
    // general_frame_engine_bay) and `back()` painted the whole car in the
    // engine bay's texture. Empty means the provenance was not recorded.
    std::vector<uint8_t> texShared;
    uint32_t     resId = 0;
    // The part's extra render slots, carried through so the night ones can
    // be found: lit lamp lenses and the light resources themselves.
    std::vector<CarCfg::Render> renders;
    // Those slots, resolved. A headlight part's `flags 4` pair is the lit
    // lens (kind 14) and the light record itself (kind 13):
    //     render 0x00000120 ... flags 4   ; the lens
    //     render 0x00030008 ... flags 4   ; racers.rpk 0x08, spot, range 250
    // and a taillight's is a fakespot, which lights nothing and is only a
    // glow. Resolved here because this is where the part's own pack - and so
    // its dependency table - is still in hand.
    std::vector<CarLamp> lamps;
    // A piece carries a full transform, not a ypr, because TWO rotations
    // compose into it: the mount (the car slot's own rotation) and the
    // part's own `render` transform. The stock wheel's render line is
    //     render 0x0000001B  0 0 0  3.142 0 0
    // and ignoring it, while flipping the right-hand wheels by hand, put
    // every rim on backwards - the slot rotations already say which way each
    // wheel faces (101 FL is 0, 102 FR is pi).
    float        mat[9] = {1,0,0, 0,1,0, 0,0,1};
    float        pos[3] = {0, 0, 0};
    int          slotId = -1;
    bool         isChassis = false;
    // The part cfg's own `category`: 1 mechanical, 2 body panel, 3 wheel.
    // Hiding category 2 gives the garage-lift view of the running gear.
    int          category = 0;

    // The damage data, gathered from the two places it lives: the part's own
    // cfg says how strong it is, the slot it mounted into says what kind of
    // connection that is and which corner it belongs to.
    float strength   = 0.f;   // part cfg `damage`, 0 when it carries none
    float wearBudget = 0.f;   // part cfg `intdamage`
    int   dmgKind    = 0;     // host slot's slotdmgmode low half-word
    int   dmgCorner  = -1;    // host slot's high half-word, 0..3
    float deform     = 0.f;   // host slot's `slotdeform`
    // A piece emitted by the LINKER rather than by a mount: the shock body
    // drawn spanning hub to chassis, a control arm, a CV axle. It is another
    // render of a part that is already in this list, so it draws but it must
    // not be damaged, priced or counted twice.
    bool  renderOnly = false;
};

// Fill a piece's damage fields from its own cfg and the slot it mounted into.
void pieceDamageFrom(CarPiece& p, const CarCfg& partCfg, const CarSlot* host);

struct Car {
    std::string           name;
    std::string           scriptClass;
    uint32_t              id = 0;
    std::string           cfgPath;
    CarCfg                cfg;
    std::vector<CarPiece> pieces;
    std::vector<std::string> notes;  // what could not be resolved, and why
};

// Parse a .cfg from disk.
bool readCarCfg(const std::string& path, CarCfg& out, std::string* err);

// The parts a car ships with, straight out of its own script.
//
// A car's class has one method, addStockParts(Descriptor), and all it does is
// fill arrays of resource ids:
//     stock_parts_list_E   the engine
//     stock_parts_list_FL / _FR / _RL / _RR   per corner
//     and more besides
// so rather than guess a fitment from the catalogue, the host RUNS it and
// reads the arrays back. Returns the arrays by their field-name suffix.
// One resource reference as a script states it. A script-side Const::Rid is
// (CONS index of a path string, entry id), so the pack is named outright:
//     Rid a=0x93 b=0x102  ->  cons[0x93] = "cars\racers\Baiern.rpk", id 0x102
// `label` is addPart's second argument, the part's display name, kept for
// diagnostics.
struct ScriptRef {
    uint32_t    id = 0;
    std::string pack;     // ".rpk" path as the script spells it, or empty
    std::string label;
};

bool carStockPartsFromScript(VM& vm, const std::string& scriptClass,
                             std::map<std::string, std::vector<ScriptRef>>& out,
                             Obj* carObj = nullptr);

// Resolve a group of script references. A reference that names its pack is
// resolved outright; one that does not falls back to the id search.
void resolveScriptGroup(const ResourceDB& db, const RpkPack& from,
                        const std::vector<ScriptRef>& ids,
                        std::vector<const RpkEntry*>& out,
                        std::vector<const RpkPack*>& outPack);

// Set on a part object, or as the fallback every part sees, so getCarRef()
// returns the chassis while fitment is being read.
void setPartCarRef(VM& vm, Value part, Obj* car);
void setDefaultCarRef(Obj* car);

// Build a car from a kind-8 entry that carries a `native car` line. With a VM
// the car's script is run for its stock fitment as well.
bool buildCar(const ResourceDB& db, const RpkPack& from, uint32_t carId,
              const std::string& root, Car& out, std::string* err,
              VM* vm = nullptr);

// Every entry in the install that is a car (a kind-8 record with `native car`).
struct CarEntry { const RpkPack* pack; uint32_t id; std::string name; };
std::vector<CarEntry> findCars(const ResourceDB& db);

bool renderObjectPiece(const ResourceDB& db, const RpkPack& pk, uint32_t id,
                       const std::string& root, CarPiece& out);
// A native part's own cfg - its slots and what they attach to.
bool partCfgOf(const ResourceDB& db, const RpkPack& pk, uint32_t id,
               const std::string& root, CarCfg& out);
bool partPiece(const ResourceDB& db, const RpkPack& pk, uint32_t id,
               const std::string& root, CarPiece& out);

} // namespace slrr
