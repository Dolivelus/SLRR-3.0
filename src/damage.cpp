#include "damage.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace slrr {

namespace {
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// The corner a piece sits at, when the slot did not say. FL is x<0, z<0: the
// Nonus's FL wheel is at (-0.705, -0.596, -1.351), so negative z is the front
// and negative x the left.
int cornerFromPos(const float p[3]) {
    const int front = p[2] < 0.f ? 0 : 2;
    const int right = p[0] > 0.f ? 1 : 0;
    return front + right;
}
}  // namespace

const char* dmgKindName(int kind) {
    switch (kind) {
        case kDmgEngineInner:  return "engine-internal";
        case kDmgWheelMount:   return "wheel";
        case kDmgTyreMount:    return "tyre";
        case kDmgBrake:        return "brake";
        case kDmgSuspension:   return "suspension";
        case kDmgBodyMount:    return "body-mount";
        case kDmgClutch:       return "clutch";
        case kDmgTransmission: return "transmission";
        case kDmgHeadMount:    return "head-mount";
        default:               return "none";
    }
}

DmgChannel dmgChannelFor(int kind) {
    switch (kind) {
        case kDmgWheelMount:
        case kDmgTyreMount:    return kChanTyre;
        case kDmgBrake:        return kChanBrake;
        case kDmgSuspension:   return kChanDamper;
        case kDmgEngineInner:
        case kDmgClutch:
        case kDmgTransmission:
        case kDmgHeadMount:    return kChanEngine;
        default:               return kChanNone;
    }
}

DamageConfig DamageConfig::fromEnv() {
    DamageConfig c;
    if (const char* s = std::getenv("SLRR_DAMAGE_SCALE")) {
        const float v = (float)std::atof(s);
        if (v > 1.f) c.energyPerStrength = v;
    }
    if (const char* s = std::getenv("SLRR_DAMAGE_MULT")) {
        const float v = (float)std::atof(s);
        if (v >= 0.f) c.multiplier = v;
    }
    return c;
}

void CarDamage::init(const Car& c) {
    part.assign(c.pieces.size(), PartDamage());
    detached.clear();
    refresh(c);
}

bool CarDamage::pristine() const {
    for (const PartDamage& p : part) if (!p.pristine()) return false;
    return true;
}

void CarDamage::refresh(const Car& c) {
    float tyreSum[4] = {0,0,0,0}, brakeSum[4] = {0,0,0,0}, suspSum[4] = {0,0,0,0};
    int   tyreN[4] = {0,0,0,0}, brakeN[4] = {0,0,0,0}, suspN[4] = {0,0,0,0};
    float engSum = 0.f, clSum = 0.f, gbSum = 0.f, bodySum = 0.f;
    int   engN = 0, clN = 0, gbN = 0, bodyN = 0;

    for (size_t i = 0; i < c.pieces.size() && i < part.size(); i++) {
        const CarPiece& pc = c.pieces[i];
        const float cond = part[i].condition();
        int corner = pc.dmgCorner;
        if (corner < 0 && (pc.dmgKind == kDmgWheelMount || pc.dmgKind == kDmgTyreMount
                        || pc.dmgKind == kDmgBrake || pc.dmgKind == kDmgSuspension))
            corner = cornerFromPos(pc.pos);
        switch (pc.dmgKind) {
            case kDmgWheelMount:
            case kDmgTyreMount:
                if (corner >= 0 && corner < 4) { if (!tyreN[corner] || cond < tyreSum[corner]) tyreSum[corner] = cond; tyreN[corner]++; }
                break;
            case kDmgBrake:
                if (corner >= 0 && corner < 4) { if (!brakeN[corner] || cond < brakeSum[corner]) brakeSum[corner] = cond; brakeN[corner]++; }
                break;
            case kDmgSuspension:
                if (corner >= 0 && corner < 4) { if (!suspN[corner] || cond < suspSum[corner]) suspSum[corner] = cond; suspN[corner]++; }
                break;
            case kDmgEngineInner:
            case kDmgHeadMount:   engSum += cond; engN++; break;
            case kDmgClutch:      clSum  += cond; clN++;  break;
            case kDmgTransmission: gbSum += cond; gbN++;  break;
            default: break;
        }
        if (pc.category == 2) { bodySum += cond; bodyN++; }
    }
    for (int i = 0; i < 4; i++) {
        // The WORST part at the corner, not the average of them. A corner
        // with a bent control arm is a bent corner however healthy the shock
        // bolted next to it is, and averaging eight suspension pieces turned
        // a destroyed arm into a 12% loss.
        tyreCond[i]  = tyreN[i]  ? tyreSum[i]  : 1.f;
        brakeCond[i] = brakeN[i] ? brakeSum[i] : 1.f;
        suspCond[i]  = suspN[i]  ? suspSum[i]  : 1.f;
        // A bent corner is an alignment error, and that is what the driver
        // feels. 8 degrees of camber and 2 of toe at total failure, with the
        // sign mirrored left to right so a one-sided hit pulls the car
        // instead of just slowing it.
        const float bend = 1.f - suspCond[i];
        const float side = (i == 0 || i == 2) ? 1.f : -1.f;
        camberDeg[i] = -8.f * bend * side;
        toeDeg[i]    =  2.f * bend * side;
    }
    engineCond  = engN ? engSum / (float)engN : 1.f;
    clutchCond  = clN  ? clSum  / (float)clN  : 1.f;
    gearboxCond = gbN  ? gbSum  / (float)gbN  : 1.f;
    bodyCond    = bodyN ? bodySum / (float)bodyN : 1.f;
}

std::string CarDamage::slotString(int piece) const {
    if (piece < 0 || (size_t)piece >= part.size()) return std::string();
    const PartDamage& p = part[(size_t)piece];
    // An untouched slot is NULL, because Part.save() writes a slot only when
    // `dmg!=null || otherSlotID`, and a fresh car has to serialise to nothing.
    if (p.pristine()) return std::string();
    char buf[96];
    std::snprintf(buf, sizeof buf, "%.5f %.5f %.6g", p.tear, p.wear, p.absorbed);
    return std::string(buf);
}

bool CarDamage::setSlotString(int piece, const std::string& s) {
    if (piece < 0 || (size_t)piece >= part.size()) return false;
    PartDamage& p = part[(size_t)piece];
    if (s.empty()) { p = PartDamage(); return true; }
    float t = 1.f, w = 1.f, a = 0.f;
    if (std::sscanf(s.c_str(), "%f %f %f", &t, &w, &a) < 2) return false;
    p.tear = clampf(t, 0.f, 1.f);
    p.wear = clampf(w, 0.f, 1.f);
    p.absorbed = a < 0.f ? 0.f : a;
    return true;
}

int damageImpact(CarDamage& d, const Car& c, const DamageConfig& cfg,
                 const float point[3], float impulse, float mass) {
    if (impulse <= 0.f || cfg.multiplier <= 0.f) return 0;
    if (mass < 1.f) mass = 1000.f;
    if (d.part.size() != c.pieces.size()) d.init(c);

    // The energy the impulse carried, which is what deforms metal.
    const float energy = impulse * impulse / (2.f * mass);
    const float hit = energy * cfg.external * cfg.multiplier;
    const float twoSigSq = 2.f * cfg.spread * cfg.spread;
    int touched = 0;

    for (size_t i = 0; i < c.pieces.size(); i++) {
        const CarPiece& pc = c.pieces[i];
        if (pc.renderOnly) continue;   // a second render of a part, not a part
        // The chassis is not a point. It spans the car, so it takes a fixed
        // share of every hit rather than a share that falls off with the
        // distance to its origin.
        float w;
        if (pc.isChassis) {
            w = 0.5f;
        } else {
            const float dx = pc.pos[0] - point[0];
            // Height counts for half. A car is a structure, not a cloud of
            // points: a bumper-height hit reaches the hub below it along the
            // chassis rails, and weighting the 0.7 m of vertical separation
            // like 0.7 m of length left a front-corner impact barely
            // touching the suspension at that corner.
            const float dy = (pc.pos[1] - point[1]) * 0.5f;
            const float dz = pc.pos[2] - point[2];
            const float d2 = dx*dx + dy*dy + dz*dz;
            if (d2 > 4.f) continue;                 // 2 m away: nothing
            w = std::exp(-d2 / twoSigSq);
            if (w < 0.01f) continue;                // ~1.0 m at sigma 0.33
        }
        const float strength = pc.strength > 0.f ? pc.strength : 3.f;
        const float loss = hit * w / (strength * cfg.energyPerStrength);
        if (loss <= 0.f) continue;
        PartDamage& pd = d.part[i];
        const float before = pd.tear;
        pd.tear = clampf(pd.tear - loss, 0.f, 1.f);
        if (pd.tear < before) touched++;
        // A body mount whose tear reaches zero has let go.
        if (pd.tear <= 0.f && pc.dmgKind == kDmgBodyMount) {
            bool known = false;
            for (int k : d.detached) if (k == (int)i) { known = true; break; }
            if (!known) d.detached.push_back((int)i);
        }
    }
    d.refresh(c);
    return touched;
}

void damageWear(CarDamage& d, const Car& c, const DamageConfig& cfg,
                const DamageLoad& load, float dt) {
    if (dt <= 0.f) return;
    if (d.part.size() != c.pieces.size()) d.init(c);
    bool any = false;
    for (size_t i = 0; i < c.pieces.size(); i++) {
        const CarPiece& pc = c.pieces[i];
        if (pc.wearBudget <= 0.f) continue;         // no intdamage: no wear
        int corner = pc.dmgCorner;
        if (corner < 0) corner = cornerFromPos(pc.pos);
        corner = corner < 0 ? 0 : (corner > 3 ? 3 : corner);
        float watts = 0.f;
        DmgChannel ch = dmgChannelFor(pc.dmgKind);
        // A part with an `intdamage` but no `slotdmgmode` - a swaybar, a
        // strut brace - is running gear by its own `category 3`, so it wears
        // on the suspension's channel. Without this its budget is declared
        // and never consumed.
        if (ch == kChanNone && pc.category == 3) ch = kChanDamper;
        switch (ch) {
            case kChanTyre:   watts = load.tyreW[corner];   break;
            case kChanBrake:  watts = load.brakeW[corner];  break;
            case kChanDamper: watts = load.damperW[corner]; break;
            case kChanEngine: watts = load.engineW;         break;
            default: continue;
        }
        if (watts <= 0.f) continue;
        PartDamage& pd = d.part[i];
        pd.absorbed += watts * dt * cfg.internal;
        const float frac = pd.absorbed / pc.wearBudget;
        const float w = clampf(1.f - frac, 0.f, 1.f);
        if (w < pd.wear) { pd.wear = w; any = true; }
    }
    if (any) d.refresh(c);
}

void damageApply(const CarDamage& d, VehicleSpec& spec) {
    for (int i = 0; i < 4; i++) {
        // A worn tyre loses half its grip at total failure, not all of it:
        // the rim is still round and still on the ground.
        spec.gripScale[i]  = 0.5f + 0.5f * clampf(d.tyreCond[i], 0.f, 1.f);
        spec.brakeScale[i] = clampf(d.brakeCond[i], 0.f, 1.f);
        spec.camberDeg[i]  = d.camberDeg[i];
        spec.toeDeg[i]     = d.toeDeg[i];
        // A dead damper and a bent arm both take rate out of the corner.
        spec.springScale[i] = 0.4f + 0.6f * clampf(d.suspCond[i], 0.f, 1.f);
        // A flat tyre drags. 1200 N at total failure is roughly a wheel
        // ploughing rather than rolling.
        spec.rollDrag[i] = 1200.f * (1.f - clampf(d.tyreCond[i], 0.f, 1.f));
    }
    // The engine, the clutch and the gearbox all gate the torque that
    // reaches the road, and they multiply because they are in series.
    spec.powerScale = clampf(d.engineCond, 0.f, 1.f)
                    * clampf(d.clutchCond, 0.f, 1.f)
                    * clampf(d.gearboxCond, 0.f, 1.f);
}

void damageRepair(CarDamage& d, const Car& c, float minWear, float maxWear) {
    for (size_t i = 0; i < d.part.size(); i++) {
        PartDamage& p = d.part[i];
        // Part.java: repair_min_wear = 0.1, "below this % it can't be
        // repaired"; repair_max_wear = 0.95, "for what % can it be repaired".
        if (p.condition() < minWear) continue;
        if (p.tear < maxWear) p.tear = maxWear;
        if (p.wear < maxWear) p.wear = maxWear;
    }
    d.refresh(c);
}

} // namespace slrr
