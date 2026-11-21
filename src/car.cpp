#include "car.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <set>

namespace slrr {

namespace {

std::vector<std::string> fields(const std::string& line) {
    std::vector<std::string> t;
    // The newline has to count as a separator. Without it a line holding a
    // SINGLE token keeps it: "wheelbones\n" never equals "wheelbones", so
    // every bare keyword in the format - wheelbones, noclick, nocollision,
    // buoy, compound, endcompound, eof - silently matched nothing, while
    // anything with an argument parsed fine and hid the problem.
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t' ||
                                   line[i] == '\r' || line[i] == '\n')) i++;
        if (i >= line.size()) break;
        // A comment ends the data part of the line. Both `;` and `//` are
        // used, and `#` starts whole-line comments.
        if (line[i] == ';' || line[i] == '#') break;
        if (line[i] == '/' && i + 1 < line.size() && line[i + 1] == '/') break;
        const size_t st = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t' &&
               line[i] != '\r' && line[i] != '\n') i++;
        t.push_back(line.substr(st, i - st));
    }
    return t;
}

std::string comment(const std::string& line) {
    const size_t s = line.find(';');
    const size_t d = line.find("//");
    size_t at = std::string::npos;
    if (s != std::string::npos) at = s + 1;
    if (d != std::string::npos && (at == std::string::npos || d + 2 < at)) at = d + 2;
    if (at == std::string::npos || at >= line.size()) return std::string();
    std::string c = line.substr(at);
    while (!c.empty() && (c.front() == ' ' || c.front() == '\t')) c.erase(c.begin());
    while (!c.empty() && (c.back() == ' ' || c.back() == '\r' || c.back() == '\n'
                          || c.back() == '/')) c.pop_back();
    return c;
}

float f(const std::vector<std::string>& t, size_t i) {
    return i < t.size() ? (float)std::atof(t[i].c_str()) : 0.f;
}
uint32_t hx(const std::vector<std::string>& t, size_t i) {
    return i < t.size() ? (uint32_t)std::strtoul(t[i].c_str(), nullptr, 0) : 0u;
}

void mul3(const float a[9], const float b[9], float out[9]) {
    for (int r = 0; r < 3; r++)
        for (int col = 0; col < 3; col++) {
            float s = 0;
            for (int k = 0; k < 3; k++) s += a[r * 3 + k] * b[k * 3 + col];
            out[r * 3 + col] = s;
        }
}
void apply3(const float m[9], const float v[3], float out[3]) {
    for (int r = 0; r < 3; r++)
        out[r] = m[r * 3 + 0] * v[0] + m[r * 3 + 1] * v[1] + m[r * 3 + 2] * v[2];
}

// The rotation (with stretch) that carries `rest` onto `live`, as a 3x3.
// Both are directions in car space: the bone's rest offset and where its far
// end actually has to reach. The axis is their cross product and the angle
// their dot, with a uniform scale for the length difference - in the garage
// that scale is 1 to within rounding, because `bonepos` was authored to land
// on the second slot, and it is the suspension travel once the car moves.
bool boneFit(const float rest[3], const float live[3], float out[9]) {
    float lr = std::sqrt(rest[0]*rest[0] + rest[1]*rest[1] + rest[2]*rest[2]);
    float ll = std::sqrt(live[0]*live[0] + live[1]*live[1] + live[2]*live[2]);
    if (lr < 1e-6f || ll < 1e-6f) return false;
    const float a[3] = {rest[0]/lr, rest[1]/lr, rest[2]/lr};
    const float b[3] = {live[0]/ll, live[1]/ll, live[2]/ll};
    const float v[3] = {a[1]*b[2] - a[2]*b[1],
                        a[2]*b[0] - a[0]*b[2],
                        a[0]*b[1] - a[1]*b[0]};
    const float c = a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
    const float sn = std::sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    float R[9] = {1,0,0, 0,1,0, 0,0,1};
    if (sn > 1e-6f) {
        // Rodrigues about the normalised axis.
        const float k[3] = {v[0]/sn, v[1]/sn, v[2]/sn};
        const float th = std::atan2(sn, c);
        const float s2 = std::sin(th), c2 = std::cos(th), t2 = 1.f - c2;
        R[0] = t2*k[0]*k[0] + c2;        R[1] = t2*k[0]*k[1] - s2*k[2]; R[2] = t2*k[0]*k[2] + s2*k[1];
        R[3] = t2*k[0]*k[1] + s2*k[2];   R[4] = t2*k[1]*k[1] + c2;      R[5] = t2*k[1]*k[2] - s2*k[0];
        R[6] = t2*k[0]*k[2] - s2*k[1];   R[7] = t2*k[1]*k[2] + s2*k[0]; R[8] = t2*k[2]*k[2] + c2;
    } else if (c < 0) {
        for (int i = 0; i < 9; i++) R[i] = (i % 4 == 0) ? -1.f : 0.f;
    }
    const float k2 = ll / lr;
    for (int i = 0; i < 9; i++) out[i] = R[i] * k2;
    return true;
}

}  // namespace

// A slot's position in CAR space, adding its wheel's position when the slot
// was declared inside a `wheelbones` scope.
static void slotWorld(const CarCfg& cfg, const CarSlot& s, float out[3]) {
    for (int k = 0; k < 3; k++) out[k] = s.pos[k];
    if (s.wheelIndex >= 0 && (size_t)s.wheelIndex < cfg.wheels.size())
        for (int k = 0; k < 3; k++) out[k] += cfg.wheels[(size_t)s.wheelIndex].pos[k];
    // slottype 11: slot 999 carries (0,0,0) and takes the column's place and
    // rake from the chassis `steering` line, the same way a hub slot takes
    // its corner's `wheel` line. Without it every car's steering wheel sat
    // at the origin, inside the gearbox.
    else if (s.steerRelative && cfg.hasSteering)
        for (int k = 0; k < 3; k++) out[k] += cfg.steeringPos[k];
}

float CarCfg::totalMass() const {
    float m = 0;
    for (const Body& b : bodies) m += b.mass;
    return m;
}

// A car slot by id, or null.
static const CarSlot* slotById(const std::map<int, const CarSlot*>& m, int id) {
    auto it = m.find(id);
    return it == m.end() ? nullptr : it->second;
}

bool readCarCfg(const std::string& path, CarCfg& out, std::string* err) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) { if (err) *err = "cannot open " + path; return false; }
    out = CarCfg();
    out.path = path;
    char buf[1024];
    CarSlot* cur = nullptr;
    float pendingRadius = 0.f;
    float pendingSpring[3] = {0, 0, 0};
    bool  hasPendingSpring = false;
    int wheelScope = -1;
    bool inWheel = false;        // a `render` right after a `wheel` is its mesh
    while (std::fgets(buf, sizeof buf, fp)) {
        const std::string line(buf);
        const std::vector<std::string> t = fields(line);
        if (t.empty()) continue;
        std::string k = t[0];
        for (char& c : k) c = (char)std::tolower((unsigned char)c);
        if (k != "render" && k != "lod" && k != "wheel") inWheel = false;

        if (k == "mesh")        out.meshId = hx(t, 1);
        else if (k == "render") {
            // A render directly after a `wheel` belongs to that wheel.
            if (inWheel && !out.wheels.empty()) {
                CarCfg::Wheel& w = out.wheels.back();
                w.renderId = hx(t, 1);
                w.hasRender = true;
                if (t.size() >= 8) {
                    for (int i = 0; i < 3; i++) w.renderPos[i] = f(t, 2 + i);
                    for (int i = 0; i < 3; i++) w.renderRot[i] = f(t, 5 + i);
                }
                continue;
            }
            // Every render line is recorded, because the ones after the
            // first are what the part puts up at night - the lit lens and
            // the light resource on a headlight.
            {
                CarCfg::Render r;
                r.id = hx(t, 1);
                if (t.size() >= 8) {
                    r.hasXform = true;
                    for (int i = 0; i < 3; i++) r.pos[i] = f(t, 2 + i);
                    for (int i = 0; i < 3; i++) r.rot[i] = f(t, 5 + i);
                }
                out.renders.push_back(r);
            }
            // Only the FIRST render line is the part itself. A second one,
            // always carrying `flags 256`, is an effect hung off it - the
            // exhaust tip's flame. Letting it overwrite the first handed every
            // muffler and tailpipe the NOS_Flames mesh as its own body, which
            // then drew a metre of flame sheet out behind the car.
            if (out.renderId) continue;
            out.renderId = hx(t, 1);
            if (t.size() >= 8) {
                out.renderHasXform = true;
                for (int i = 0; i < 3; i++) out.renderPos[i] = f(t, 2 + i);
                for (int i = 0; i < 3; i++) out.renderRot[i] = f(t, 5 + i);
            }
        }
        // `linked` qualifies the render line in front of it, like `flags`.
        else if (k == "linked") {
            if (!out.renders.empty())
                for (size_t i = 1; i < t.size() && i <= 2; i++)
                    out.renders.back().linked.push_back(
                        (int)std::strtol(t[i].c_str(), nullptr, 0));
        }
        // `slotdmgmode` and `slotdeform` qualify the slot above them too.
        else if (k == "slotdmgmode" && cur && t.size() >= 2) {
            cur->hasDmgMode = true;
            cur->dmgMode = (uint32_t)std::strtoul(t[1].c_str(), nullptr, 0);
            const uint32_t idx = cur->dmgMode >> 16;
            cur->dmgKind = (int)(cur->dmgMode & 0xFFFFu);
            cur->dmgCorner = idx < 4 ? (int)idx : -1;
        }
        else if (k == "slotdeform" && cur && t.size() >= 2) {
            cur->hasDeform = true;
            cur->deform = f(t, 1);
        }
        // `bonepos` qualifies the slot above it, like `slottype`.
        else if (k == "bonepos" && cur && t.size() >= 4) {
            cur->hasBonePos = true;
            for (int i = 0; i < 3; i++) cur->bonePos[i] = f(t, 1 + i);
        }
        else if (k == "flags") {
            // `flags` qualifies the render line in front of it.
            if (!out.renders.empty()) {
                out.renders.back().flags =
                    (uint32_t)std::strtoul(t.size() > 1 ? t[1].c_str() : "0",
                                           nullptr, 0);
                out.renders.back().hasFlags = true;
            }
        }
        else if (k == "texture") out.textureIds.push_back(hx(t, 1));
        else if (k == "slot" && t.size() >= 8) {
            CarSlot s;
            for (int i = 0; i < 3; i++) s.pos[i] = f(t, 1 + i);
            for (int i = 0; i < 3; i++) s.rot[i] = f(t, 4 + i);
            s.id = (int)std::strtol(t[7].c_str(), nullptr, 0);
            s.note = comment(line);
            // Body space until a `slottype` says otherwise. The positional
            // `wheelbones` scope used to decide this and it is wrong: the
            // scope has no closing token, so every body slot after the last
            // hub inherited the rear wheel's frame. The Baiern's slot 543 -
            // "feltengely vege a kasznin", the axle end ON THE BODY - came
            // out a whole wheel position away, which stretched the trailing
            // arm across the car.
            s.wheelIndex = -1;
            (void)wheelScope;
            out.slots.push_back(s);
            cur = &out.slots.back();
        }
        // `attach` and `slottype` belong to the slot above them.
        else if ((k == "attach" || k == "compatible") && cur) {
            cur->attach.push_back(hx(t, 1));
            cur->hostSlot.push_back(t.size() > 2
                ? (int)std::strtol(t[2].c_str(), nullptr, 0) : cur->id);
        }
        else if (k == "slottype" && cur) {
            cur->type = (int)std::strtol(t.size() > 1 ? t[1].c_str() : "0",
                                         nullptr, 0);
            // The corner is the slottype's last digit, not the wheel block
            // the slot happens to sit in. See CarSlot::wheelIndex for why
            // the SuperDuty's dually needs it this way round.
            const int corner = cur->type % 10;
            if (cur->type >= 100 && cur->type < 400 && corner >= 1 && corner <= 4)
                cur->wheelIndex = corner - 1;
            else if (cur->type == 11) { cur->wheelIndex = -1; cur->steerRelative = true; }
            else cur->wheelIndex = -1;
        }
        else if (k == "stockpart") out.stockParts.push_back(hx(t, 1));
        else if (k == "damage" && t.size() >= 2) {
            out.damage = f(t, 1); out.hasDamage = true;
        }
        else if (k == "intdamage" && t.size() >= 2) {
            out.intDamage = f(t, 1); out.hasIntDamage = true;
        }
        else if (k == "damagedef" && t.size() >= 2)
            out.damageDef = (int)std::strtol(t[1].c_str(), nullptr, 0);
        else if (k == "deformable" && t.size() >= 2) {
            out.deformableId = hx(t, 1); out.hasDeformable = true;
            if (t.size() >= 5)
                for (int i = 0; i < 3; i++) out.deformablePos[i] = f(t, 2 + i);
        }
        else if (k == "body" && t.size() >= 8) {
            CarCfg::Body b;
            for (int i = 0; i < 3; i++) b.pos[i] = f(t, 1 + i);
            for (int i = 0; i < 3; i++) b.rot[i] = f(t, 4 + i);
            b.mass = f(t, 7);
            if (t.size() > 8) b.shape = t[8];
            out.bodies.push_back(b);
        }
        else if (k == "camera" && t.size() >= 8) {
            CarCfg::Camera c{};
            for (int i = 0; i < 3; i++) c.pos[i] = f(t, 1 + i);
            for (int i = 0; i < 3; i++) c.rot[i] = f(t, 4 + i);
            c.fov = f(t, 7);
            out.cameras.push_back(c);
        }
        else if (k == "steering" && t.size() >= 7) {
            out.hasSteering = true;
            for (int i = 0; i < 3; i++) out.steeringPos[i] = f(t, 1 + i);
            for (int i = 0; i < 3; i++) out.steeringRot[i] = f(t, 4 + i);
        }
        // `spring 0.290 0.100 0.050` sits directly above the `wheel` it
        // describes, like `type ... sphere`, so it has to be held too.
        else if (k == "spring" && t.size() >= 4) {
            for (int i = 0; i < 3; i++) pendingSpring[i] = f(t, 1 + i);
            hasPendingSpring = true;
        }
        else if (k == "wheel" && t.size() >= 7) {
            inWheel = true;
            CarCfg::Wheel w{};
            for (int i = 0; i < 3; i++) w.pos[i] = f(t, 1 + i);
            for (int i = 0; i < 3; i++) w.rot[i] = f(t, 4 + i);
            for (int i = 0; i < 4 && 7 + i < t.size(); i++) w.drive[i] = f(t, 7 + i);
            w.radius = pendingRadius;
            pendingRadius = 0.f;
            if (hasPendingSpring) {
                w.hasSpring = true;
                for (int i = 0; i < 3; i++) w.spring[i] = pendingSpring[i];
                hasPendingSpring = false;
            }
            wheelScope = -1;
            out.wheels.push_back(w);
        }
        // `type <mass> sphere <radius>` comes BEFORE the wheel it describes,
        // so it has to be held and applied to the next one - treating it as a
        // wheel in its own right gave every car one more wheel than it has.
        else if (k == "type" && t.size() >= 4 && t[2] == "sphere") {
            pendingRadius = f(t, 3);
            wheelScope = -1;
        }
        // `wheelbones` opens the scope; the next wheel block or a structural
        // keyword closes it.
        else if (k == "wheelbones") wheelScope = (int)out.wheels.size() - 1;
        else if (k == "compound" || k == "endcompound" || k == "mesh"
                 || k == "stockpart" || k == "flap") wheelScope = -1;
        else if (k == "enginepower") for (int i = 0; i < 6; i++) out.enginePower[i] = f(t, 1 + i);
        else if (k == "ratios") for (size_t i = 1; i < t.size(); i++) out.ratios.push_back(f(t, i));
        else if (k == "rearendratio") out.rearEndRatio = f(t, 1);
        else if (k == "colors" && t.size() >= 3) {
            const int n = (int)f(t, 1);
            if (n > 1 && out.colours.empty()) {
                for (size_t i = 2; i < t.size() && (int)i - 1 <= n; i++)
                    out.colours.push_back(
                        (uint32_t)std::strtoul(t[i].c_str(), nullptr, 0));
            }
        }
        else if (k == "maxsteer") { out.maxSteer[0] = f(t, 1); out.maxSteer[1] = f(t, 2); }
        else if (k == "brakepower") { out.brakePower[0] = f(t, 1); out.brakePower[1] = f(t, 2); }
        else if (k == "category") out.category = (int)std::strtol(t[1].c_str(), nullptr, 0);
        else if (k == "eof") break;
    }
    // A slot is wheel-local only if it declares a `slottype` in the wheel
    // range, which the slottype handler above has already settled. The
    // `wheelbones` scope is no longer what decides it: the format has no
    // closing token for the scope - it ends at the next `wheel`, and the LAST
    // wheel has none - so reading it positionally put every body slot after
    // the rear hub into the rear wheel's frame. The hood was the visible
    // casualty, coming out at the right rear wheel lying flat beside the car.
    //
    // A corner the cfg names but never declares a `wheel` for is dropped
    // rather than indexed past the end.
    for (CarSlot& s2 : out.slots)
        if (s2.wheelIndex >= (int)out.wheels.size()) s2.wheelIndex = -1;
    std::fclose(fp);
    return true;
}

namespace {

// "native car <path>" / "native part <path>" -> the path.
std::string nativeCfg(const RpkEntry& e, const char* which) {
    const std::string& b = e.body;
    const std::string key = std::string("native ") + which;
    size_t at = 0;
    while ((at = b.find(key, at)) != std::string::npos) {
        if (at != 0 && b[at - 1] != '\n' && b[at - 1] != '\r') { at += key.size(); continue; }
        size_t p = at + key.size();
        while (p < b.size() && (b[p] == ' ' || b[p] == '\t')) p++;
        size_t end = p;
        while (end < b.size() && b[end] != '\r' && b[end] != '\n') end++;
        return b.substr(p, end - p);
    }
    return std::string();
}

std::string meshFileFor(const ResourceDB& db, const RpkPack& from, uint32_t meshId,
                        const std::string& root) {
    const RpkPack* in = nullptr;
    const RpkEntry* e = db.resolve(from, meshId, &in);
    if (!e) return std::string();
    // A kind-14 render object names its mesh; a kind-5 IS the mesh.
    if (e->kind() == 14) {
        const std::string mr = e->value("mesh");
        if (!mr.empty() && in)
            if (const RpkEntry* m = db.resolve(*in,
                    (uint32_t)std::strtoul(mr.c_str(), nullptr, 0)))
                return resolveCaseInsensitive(root, m->sourceFile());
        return std::string();
    }
    return resolveCaseInsensitive(root, e->sourceFile());
}

std::string texFileFor(const ResourceDB& db, const RpkPack& from, uint32_t texId,
                       const std::string& root) {
    const RpkEntry* e = db.resolve(from, texId);
    if (!e) return std::string();
    return resolveCaseInsensitive(root, e->sourceFile());
}

// Find the kind-14 render object that instantiates a given mesh.
//
// A PART's cfg names its render object directly (`render 0x41`, `mesh 0x43`),
// but a CAR's `render` line belongs to its steering wheel, not its chassis -
// so for the chassis the render object has to be found the other way round,
// by looking for the kind-14 entry whose `mesh` is the one the car named.
// Without that the chassis got no texture list at all and every panel fell
// back to the same image.
const RpkEntry* renderObjForMesh(const RpkPack& pk, uint32_t meshId) {
    for (const RpkEntry& e : pk.entries) {
        if (e.kind() != 14) continue;
        const std::string mr = e.value("mesh");
        if (mr.empty()) continue;
        if ((uint32_t)std::strtoul(mr.c_str(), nullptr, 0) == meshId) return &e;
    }
    return nullptr;
}

// The texture list of a kind-14 render object, in its own order, with
// the provenance of each entry (1 = it came from another pack).
void texListFor(const ResourceDB& db, const RpkPack& from, uint32_t renderId,
                const std::string& root, std::vector<std::string>& out,
                std::vector<uint8_t>* shared);

// Resolve one part's extra render slots into lamps.
//
// A render slot holds any render resource, and a light (kind 13) is one, so
// a headlight arrives through the same `render` line as the lens it sits
// behind - with `flags 4`, because a light has no daytime counterpart. The
// Focer's right headlight is the plain case:
//     render 0x00000120 ... flags  4   ; the lit lens, this pack
//     render 0x00030008 ... flags  4   ; racers.rpk 0x08, spot, range 250
//     render 0x000000F2 ... flags 32   ; the IDX lens
//     render 0x00030026 ... flags 32   ; racers.rpk 0x26, fakespot, amber
// A taillight's is a fakespot of range 5, which by definition lights nothing
// and exists only for its glow.
static void lampsFor(const ResourceDB& db, const RpkPack& from,
                     const std::vector<CarCfg::Render>& rends,
                     const std::string& root, std::vector<CarLamp>& out) {
    for (size_t i = 0; i < rends.size(); i++) {
        const CarCfg::Render& r = rends[i];
        // The first render line is the part's own body unless it is flagged;
        // everything else is a slot the part puts up under a condition.
        if (i == 0 && !r.hasFlags) continue;
        if (!r.id) continue;
        const RpkPack* in = nullptr;
        const RpkEntry* e = db.resolve(from, r.id, &in);
        if (!e) continue;
        CarLamp cl;
        for (int k = 0; k < 3; k++) { cl.pos[k] = r.pos[k]; cl.rot[k] = r.rot[k]; }
        cl.flags = r.flags;
        if (e->kind() == 13) {
            cl.isLight = true;
            cl.type = e->value("type");
            cl.fake = cl.type.compare(0, 4, "fake") == 0;
            float d[4] = {0, 1, 1, 1};
            if (std::sscanf(e->value("diffuse").c_str(), "%f %f %f %f",
                            &d[0], &d[1], &d[2], &d[3]) == 4)
                for (int k = 0; k < 3; k++) cl.colour[k] = d[k + 1];
            std::sscanf(e->value("attenuation").c_str(), "%f %f %f",
                        &cl.atten[0], &cl.atten[1], &cl.atten[2]);
            const std::string rg = e->value("range");
            if (!rg.empty()) cl.range = (float)std::atof(rg.c_str());
            std::sscanf(e->value("direction").c_str(), "%f %f %f",
                        &cl.dir[0], &cl.dir[1], &cl.dir[2]);
            const float L = std::sqrt(cl.dir[0]*cl.dir[0] + cl.dir[1]*cl.dir[1]
                                    + cl.dir[2]*cl.dir[2]);
            if (L > 1e-6f) for (int k = 0; k < 3; k++) cl.dir[k] /= L;
            else { cl.dir[0] = 0; cl.dir[1] = 0; cl.dir[2] = -1; }
            const std::string th = e->value("theta"), ph = e->value("phi");
            if (!th.empty()) cl.theta = (float)std::atof(th.c_str());
            if (!ph.empty()) cl.phi   = (float)std::atof(ph.c_str());
            float gc[4] = {1, 1, 1, 1};
            if (std::sscanf(e->value("lf_glow_color").c_str(), "%f %f %f %f",
                            &gc[0], &gc[1], &gc[2], &gc[3]) == 4)
                for (int k = 0; k < 3; k++) cl.glowColour[k] = gc[k + 1];
            const std::string mn = e->value("lf_glow_minsize");
            const std::string mx = e->value("lf_glow_maxsize");
            const std::string sz = e->value("lf_glow_size");
            if (!mn.empty()) cl.glowMin = (float)std::atof(mn.c_str());
            if (!mx.empty()) cl.glowMax = (float)std::atof(mx.c_str());
            if (!sz.empty()) { cl.glowMax = (float)std::atof(sz.c_str());
                               cl.glowMin = cl.glowMax * 0.1f; }
        } else {
            cl.meshPath = meshFileFor(db, from, r.id, root);
            if (cl.meshPath.empty()) continue;
            std::vector<uint8_t> shared;
            texListFor(db, from, r.id, root, cl.texPaths, &shared);
        }
        out.push_back(std::move(cl));
    }
}

void texListFor(const ResourceDB& db, const RpkPack& from, uint32_t renderId,
                const std::string& root, std::vector<std::string>& out,
                std::vector<uint8_t>* shared) {
    const RpkPack* in = nullptr;
    const RpkEntry* e = db.resolve(from, renderId, &in);
    if (!e || !in || e->kind() != 14) return;
    const std::string& b = e->body;
    size_t at = 0;
    while ((at = b.find("texture", at)) != std::string::npos) {
        if (at != 0 && b[at - 1] != '\n' && b[at - 1] != '\r') { at += 7; continue; }
        size_t p = at + 7;
        while (p < b.size() && (b[p] == ' ' || b[p] == '\t')) p++;
        const uint32_t tid = (uint32_t)std::strtoul(b.c_str() + p, nullptr, 0);
        out.push_back(texFileFor(db, *in, tid, root));
        // High half zero is this pack's own entry; anything else is a
        // dependency slot, so the texture belongs to another file.
        if (shared) shared->push_back((tid >> 16) != 0 ? 1 : 0);
        at = p;
    }
}

}  // namespace

namespace {
void texListForMesh(const ResourceDB& db, const RpkPack& pk, uint32_t meshId,
                    const std::string& root, std::vector<std::string>& out,
                    std::vector<uint8_t>* shared = nullptr) {
    const RpkEntry* ro = renderObjForMesh(pk, meshId);
    if (!ro) return;
    const std::string& b = ro->body;
    size_t at = 0;
    while ((at = b.find("texture", at)) != std::string::npos) {
        if (at != 0 && b[at - 1] != '\n' && b[at - 1] != '\r') { at += 7; continue; }
        size_t p = at + 7;
        while (p < b.size() && (b[p] == ' ' || b[p] == '\t')) p++;
        const uint32_t tid = (uint32_t)std::strtoul(b.c_str() + p, nullptr, 0);
        out.push_back(texFileFor(db, pk, tid, root));
        if (shared) shared->push_back((tid >> 16) != 0 ? 1 : 0);
        at = p;
    }
}
}  // namespace

bool carStockPartsFromScript(VM& vm, const std::string& scriptClass,
                             std::map<std::string, std::vector<ScriptRef>>& out,
                             Obj* carObj) {
    Class* k = vm.find(scriptClass);
    if (!k) return false;
    vm.runStaticInit(k);
    Obj* o = vm.alloc(k);
    vm.runFieldInit(k, o);

    // Engine parts branch on the chassis:
    //     if (the_car.make == the_car.MAKE_EINVAGEN)
    //         if (the_car.model == Einvagen_models.MODEL_110_GT) ...
    // so without a car to look at, a block lists nothing at all.
    if (carObj) {
        auto tc = k->fieldSlot.find("the_car");
        if (tc != k->fieldSlot.end() && (size_t)tc->second < o->fields.size())
            o->fields[tc->second] = Value::ofObj(carObj);
        setPartCarRef(vm, Value::ofObj(o), carObj);
        setDefaultCarRef(carObj);
    }

    Method* m = nullptr;
    for (Class* s = k; s && !m; s = s->super)
        for (Method& mm : s->methods)
            if (mm.name == "addStockParts") { m = &mm; break; }
    if (!m) return false;

    // A real Descriptor rather than null: the branches read its fields, and
    // a stock build is the one where none of the upgrade thresholds are met.
    Value desc = Value::nil();
    if (Class* dk = vm.find("java.game.parts.Descriptor")) {
        vm.runStaticInit(dk);
        Obj* d = vm.alloc(dk);
        vm.runFieldInit(dk, d);
        desc = Value::ofObj(d);
    }

    // Only the car fills arrays. Everything below it - the block, the head,
    // the exhaust - announces its sub-parts by calling addPart() instead, so
    // the host catches those calls rather than letting them build real game
    // objects. Capture and skip: the caller walks each sub-part itself.
    std::vector<ScriptRef>& called = out["addPart"];
    auto prev = vm.callHook;
    vm.callHook = [&called](Method* mm, Value, std::vector<Value>& aa,
                            Value& r) -> bool {
        if (!mm || mm->name != "addPart" || aa.empty()) return false;
        // Arguments land in REVERSE order, so addPart(id, name, descriptor)
        // arrives as aa[2]=id, aa[1]=name, aa[0]=descriptor. Take each from
        // whichever slot actually holds it rather than assuming a position.
        ScriptRef r2;
        bool haveId = false;
        for (const Value& v : aa) {
            if (!haveId && v.t == VT::Rid) {
                r2.id = v.ridId; haveId = true;
                if (v.s) r2.pack = *v.s;
            } else if (!haveId && v.t == VT::Int && v.i) {
                r2.id = (uint32_t)v.i; haveId = true;
            }
            if (r2.label.empty() && v.t == VT::Str && v.s) r2.label = *v.s;
        }
        called.push_back(r2);
        r = Value::nil();
        return true;
    };
    std::vector<Value> a{desc};
    vm.invoke(m, Value::ofObj(o), a);
    vm.callHook = prev;
    if (called.empty()) out.erase("addPart");

    bool any = out.count("addPart") && !out["addPart"].empty();
    for (const auto& fs : k->fieldSlot) {
        const std::string& fn = fs.first;
        if (fn.compare(0, 17, "stock_parts_list_") != 0) continue;
        if ((size_t)fs.second >= o->fields.size()) continue;
        const Value& v = o->fields[fs.second];
        if (v.t != VT::Arr || !v.a) continue;
        std::vector<ScriptRef>& ids = out[fn.substr(17)];
        for (const Value& e : v.a->v) {
            ScriptRef r;
            if (e.t == VT::Rid) {
                r.id = e.ridId;
                if (e.s) r.pack = *e.s;
            } else if (e.t == VT::Int && e.i) {
                r.id = (uint32_t)e.i;
            } else continue;
            ids.push_back(r);
        }
        if (!ids.empty()) any = true;
    }
    return any;
}

// The class a kind-8 record's `script` line names. The record spells it as a
// path - cars\racers\Einvagen_data\scripts\Einvagen_110_GTK.class - so the
// match is on the simple name against everything the VM loaded.
static std::string scriptClassFor(VM& vm, const RpkEntry& e) {
    const std::string& b = e.body;
    size_t at = 0;
    std::string spec;
    while ((at = b.find("script", at)) != std::string::npos) {
        if (at != 0 && b[at - 1] != '\n' && b[at - 1] != '\r') { at += 6; continue; }
        size_t p = at + 6;
        while (p < b.size() && (b[p] == ' ' || b[p] == '\t')) p++;
        size_t end = p;
        while (end < b.size() && b[end] != '\r' && b[end] != '\n') end++;
        spec = b.substr(p, end - p);
        break;
    }
    if (spec.empty()) return std::string();
    // Already a class name?
    if (spec.find('\\') == std::string::npos && spec.find('/') == std::string::npos
        && spec.find('.') != std::string::npos && spec.rfind(".class") == std::string::npos)
        return vm.find(spec) ? spec : std::string();
    size_t sl = spec.find_last_of("\\/");
    std::string simple = sl == std::string::npos ? spec : spec.substr(sl + 1);
    const size_t dot = simple.rfind(".class");
    if (dot != std::string::npos) simple = simple.substr(0, dot);
    const std::string tail = "." + simple;
    for (const std::string& cn : vm.classNames())
        if (cn.size() > tail.size() &&
            cn.compare(cn.size() - tail.size(), tail.size(), tail) == 0)
            return cn;
    return std::string();
}

// Resolving a resource id that came from SCRIPT rather than from a pack body.
//
// A script-side Const::Rid is TWO u32s and the first is an index into the
// module's own CONS table; what it points at is the .rpk path the id belongs
// to. So the reference names its pack outright:
//
//     Rid a=0x93 b=0x102    cons[0x93] = "cars\racers\Baiern.rpk"  entry 0x102
//     Rid a=0x91 b=0x0d6    cons[0x91] = "parts.rpk"                entry 0x0d6
//     Rid a=0xc5 b=0x01f    cons[0xc5] = "parts\mufflers.rpk"       entry 0x01f
//
// It reads as a bare opaque tag only because the referenced path strings
// happen to cluster near the end of CONS.
//
// Guessing the pack instead - search the car's pack, then its dependencies,
// for the low half - is wrong often enough to matter: a=0xc5 b=0x1f found a
// `Piston` at id 0x1f in parts.rpk when the script meant `muffler_12` in
// parts\mufflers.rpk, and that one mistake accounted for 35 unplaced parts
// across the corpus. The guess survives only as the fallback for a reference
// that came through as a plain integer.

// All the packs a pack can reach: itself, then its dependencies.
static std::vector<const RpkPack*> reachable(const ResourceDB& db,
                                             const RpkPack& from) {
    std::vector<const RpkPack*> order{&from};
    for (const auto& d : from.deps) {
        std::string want = d.second;
        for (char& ch : want) if (ch == '\\') ch = '/';
        for (const RpkPack& p : db.packs())
            if (p.path.size() >= want.size()
                && p.path.compare(p.path.size() - want.size(), want.size(), want) == 0) {
                order.push_back(&p);
                break;
            }
    }
    return order;
}

const RpkEntry* resolveScriptPart(const ResourceDB& db, const RpkPack& from,
                                  uint32_t rid, const RpkPack** inPack) {
    if (const RpkEntry* e = db.resolve(from, rid, inPack))
        if (e->kind() == 8 && !nativeCfg(*e, "part").empty()) return e;
    const uint32_t lo = rid & 0xFFFFu;
    for (const RpkPack* p : reachable(db, from))
        for (const RpkEntry& e : p->entries)
            if (e.id == lo && e.kind() == 8 && !nativeCfg(e, "part").empty()) {
                if (inPack) *inPack = p;
                return &e;
            }
    return nullptr;
}

void resolveScriptGroup(const ResourceDB& db, const RpkPack& from,
                        const std::vector<ScriptRef>& ids,
                        std::vector<const RpkEntry*>& out,
                        std::vector<const RpkPack*>& outPack) {
    out.assign(ids.size(), nullptr);
    outPack.assign(ids.size(), nullptr);
    if (ids.empty()) return;

    // A reference that names its pack needs no searching at all.
    size_t named = 0;
    for (size_t i = 0; i < ids.size(); i++) {
        if (ids[i].pack.empty()) continue;
        std::string want = ids[i].pack;
        for (char& ch : want) if (ch == '\\') ch = '/';
        for (const RpkPack& p : db.packs()) {
            if (p.path.size() < want.size()) continue;
            if (p.path.compare(p.path.size() - want.size(), want.size(), want) != 0)
                continue;
            // The tail has to start at a separator, or "parts.rpk" would also
            // match "CMS_parts.rpk".
            if (p.path.size() > want.size()
                && p.path[p.path.size() - want.size() - 1] != '/') continue;
            for (const RpkEntry& e : p.entries)
                if (e.id == ids[i].id && e.kind() == 8
                    && !nativeCfg(e, "part").empty()) {
                    out[i] = &e; outPack[i] = &p; break;
                }
            break;
        }
        if (out[i]) named++;
    }
    if (named == ids.size()) return;

    // Anything left came through as a plain integer. Fall back to the old
    // search: the pack that covers the whole remaining group, then per id.
    for (const RpkPack* p : reachable(db, from)) {
        bool all = true;
        std::vector<const RpkEntry*> hit(ids.size(), nullptr);
        for (size_t i = 0; i < ids.size() && all; i++) {
            if (out[i]) { hit[i] = out[i]; continue; }
            const RpkEntry* found = nullptr;
            for (const RpkEntry& e : p->entries)
                if (e.id == ids[i].id && e.kind() == 8
                    && !nativeCfg(e, "part").empty()) { found = &e; break; }
            if (!found) all = false; else hit[i] = found;
        }
        if (all) {
            for (size_t i = 0; i < ids.size(); i++) {
                if (out[i]) continue;
                out[i] = hit[i]; outPack[i] = p;
            }
            return;
        }
    }
    for (size_t i = 0; i < ids.size(); i++) {
        if (out[i]) continue;
        out[i] = resolveScriptPart(db, from, ids[i].id, &outPack[i]);
    }
}

std::vector<CarEntry> findCars(const ResourceDB& db) {
    std::vector<CarEntry> out;
    for (const RpkPack& p : db.packs())
        for (const RpkEntry& e : p.entries) {
            if (e.kind() != 8) continue;
            if (nativeCfg(e, "car").empty()) continue;
            out.push_back(CarEntry{&p, e.id, e.name});
        }
    return out;
}



// The dominant axis of a mesh, as a vector of its own length: the bone.
// shock_absorber.scx runs +0.361 m up Y from its origin, spring.scx the
// same, FL_lower_arm.scx +0.303 m out X. Cached, because a car asks for the
// same half-dozen part meshes at every corner.
static bool meshAxis(const std::string& path, float out[3]) {
    static std::map<std::string, std::array<float, 3>> cache;
    auto it = cache.find(path);
    if (it == cache.end()) {
        std::array<float, 3> v{0, 0, 0};
        ScxFile sf;
        std::string e;
        if (loadScx(path, sf, &e)) {
            float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
            for (const ScxMesh& m : sf.meshes) {
                if (m.physics) continue;
                for (const ScxVertex& vt : m.verts)
                    for (int k = 0; k < 3; k++) {
                        if (vt.pos[k] < lo[k]) lo[k] = vt.pos[k];
                        if (vt.pos[k] > hi[k]) hi[k] = vt.pos[k];
                    }
            }
            int best = 1;
            float bestLen = -1;
            for (int k = 0; k < 3; k++) {
                const float len = hi[k] - lo[k];
                if (len > bestLen) { bestLen = len; best = k; }
            }
            // The far end is whichever side of the origin reaches further,
            // so a part modelled out -X (the right-hand arm) points -X.
            if (bestLen > 1e-4f)
                v[(size_t)best] = std::fabs(hi[best]) >= std::fabs(lo[best])
                                ? hi[best] : lo[best];
        }
        it = cache.emplace(path, v).first;
    }
    for (int k = 0; k < 3; k++) out[k] = it->second[k];
    return out[0] != 0.f || out[1] != 0.f || out[2] != 0.f;
}

// A `render` followed by `linked a [b]` is not drawn at the part's mounting
// slot. It is drawn AT slot a, or spanning from a to b: a shock from the hub
// to the body (`linked 301 501`), a spring, a control arm, a CV axle
// (`linked 531 541`). These are extra meshes on the same part, so each
// becomes a piece of its own.
//
// The ids are the HOST's slots and they are written for corner 1. Both the RL
// and the RR trailing arm say `linked 531 541`, while a car declares 533/543
// for RL and 534/544 for RR, so the ids are shifted by the corner of the slot
// the part actually mounted on. `hostMat`/`hostPos` place the host itself;
// resolved against the CHASSIS and in car space, however many parts deep the
// mounting chain goes: the branded strut mounts on the generic strut, which
// mounts on the hub, but its `linked 351` still means the chassis's lower-arm
// slot. `corner` is carried down that chain from the first chassis slot that
// named one.
static void emitLinkedPieces(const ResourceDB& db, const RpkPack& pin,
                             const std::string& root, const CarCfg& chassis,
                             int corner, const CarCfg& pc,
                             const std::string& partName, Car& out) {
    if (corner < 0) return;          // nothing says which end of the car
    const int shift = corner;
    const CarCfg& hostCfg = chassis;
    auto findSlot = [&](int id) -> const CarSlot* {
        for (const CarSlot& s : hostCfg.slots) if (s.id == id) return &s;
        return nullptr;
    };
    for (const CarCfg::Render& r : pc.renders) {
        if (r.linked.empty()) continue;
        const CarSlot* sa = findSlot(r.linked[0] + shift);
        if (!sa) {
            out.notes.push_back(partName + ": linked slot "
                + std::to_string(r.linked[0] + shift)
                + " is not on the chassis");
            continue;
        }
        CarPiece lp;
        lp.name = partName + " (linked)";
        lp.renderOnly = true;
        lp.resId = r.id;
        lp.category = pc.category;
        lp.meshPath = meshFileFor(db, pin, r.id, root);
        if (lp.meshPath.empty()) continue;
        texListFor(db, pin, r.id, root, lp.texPaths, &lp.texShared);
        if (lp.texPaths.empty())
            texListForMesh(db, pin, r.id, root, lp.texPaths, &lp.texShared);

        float ra[9];
        yprMatrix(sa->rot, ra);
        if (r.hasXform) {
            float pre2[9], t9[9];
            yprMatrix(r.rot, pre2);
            mul3(ra, pre2, t9);
            for (int k = 0; k < 9; k++) ra[k] = t9[k];
        }
        float aw[3];
        slotWorld(hostCfg, *sa, aw);
        if (r.hasXform) {
            float o[3];
            apply3(ra, r.pos, o);
            for (int k = 0; k < 3; k++) aw[k] += o[k];
        }

        // ---- fit the bone -------------------------------------------
        // The part is modelled along ONE axis and stretched between two
        // points. shock_absorber.scx runs +0.361 m up Y from the origin,
        // spring.scx the same, and a lower arm runs +0.303 m out X - so the
        // mesh's own dominant axis IS the bone, and where it has to reach is
        // `bonepos`, which sits in the same frame as the slot's `pos` (the
        // wheel's) and NOT in the slot's rotated frame. On the Baiern's front
        // the unrotated reading puts the far end 0.3 mm from slot 501 and
        // 0.12 degrees off its direction; rotating it first throws the
        // direction out by 11.6.
        //
        // Two slots and a rest pose: fit the bone. `bonepos` on the first
        // slot is where this part's FAR end sits in that slot's frame, and it
        // agrees with the second slot to the millimetre - the Baiern's slot
        // 301 is (0.024, 0.150, 0) off the FL wheel, so world (-0.685,
        // -0.440, -1.480), and `bonepos 0.156 0.400 0` lands on (-0.529,
        // -0.040, -1.480), which IS slot 501. So the rest pose and the live
        // pose are the same thing in the garage, and differ by exactly the
        // suspension travel once the car is moving.
        // Where the far end has to reach, in car space. `bonepos` is the
        // authored rest pose and wins; the second linked slot is the
        // fallback, and on a front strut the two agree to 0.3 mm. They do
        // NOT agree on a rear multi-link, where bonepos sits 10-26% short of
        // the body mount and 20-37 degrees off the line to it across all 24
        // cars - systematic, so the two are describing different things and
        // the authored one is the one to draw.
        float target[3] = {0, 0, 0};
        bool haveTarget = false;
        if (sa->hasBonePos) {
            for (int k = 0; k < 3; k++) target[k] = sa->bonePos[k];
            haveTarget = true;
        } else if (r.linked.size() >= 2) {
            if (const CarSlot* sb2 = findSlot(r.linked[1] + shift)) {
                float bw2[3];
                slotWorld(hostCfg, *sb2, bw2);
                for (int k = 0; k < 3; k++) target[k] = bw2[k] - aw[k];
                haveTarget = true;
                if (getenv("SLRR_BONES"))
                    std::printf("[span] %-30s %d (%.3f %.3f %.3f) -> %d"
                                " (%.3f %.3f %.3f)\n", partName.c_str(),
                                sa->id, aw[0], aw[1], aw[2], sb2->id,
                                bw2[0], bw2[1], bw2[2]);
            }
        }
        if (haveTarget) {
            float rest[3];
            if (meshAxis(lp.meshPath, rest)) {
                float world[3], fit[9], t9[9];
                apply3(ra, rest, world);
                const float lw = std::sqrt(world[0]*world[0] + world[1]*world[1]
                                         + world[2]*world[2]);
                const float lt = std::sqrt(target[0]*target[0] + target[1]*target[1]
                                         + target[2]*target[2]);
                const float stretch = lw > 1e-5f ? lt / lw : 1.f;
                if (getenv("SLRR_BONES"))
                    std::printf("[bone] %-34s slot %-4d axis %.3f m -> %.3f m"
                                "  stretch %+.0f%%\n", partName.c_str(), sa->id,
                                lw, lt, 100.f * (stretch - 1.f));
                // A fit that would double or halve the part is not a fit: the
                // mesh's dominant axis is not the bone for that part. Orient
                // it and leave the length alone rather than smearing it
                // across the car.
                if (stretch > 1.6f || stretch < 0.625f) {
                    float tgt2[3];
                    for (int k = 0; k < 3; k++) tgt2[k] = target[k] * (lw / (lt > 1e-5f ? lt : 1.f));
                    if (boneFit(world, tgt2, fit)) {
                        mul3(fit, ra, t9);
                        for (int k = 0; k < 9; k++) ra[k] = t9[k];
                    }
                } else if (boneFit(world, target, fit)) {
                    mul3(fit, ra, t9);
                    for (int k = 0; k < 9; k++) ra[k] = t9[k];
                }
            }
        }


        // The chassis IS car space, so no host frame composes on top. That
        // is the point: a shock hangs between two chassis slots however many
        // parts deep its own mounting chain goes.
        for (int k = 0; k < 9; k++) lp.mat[k] = ra[k];
        for (int k = 0; k < 3; k++) lp.pos[k] = aw[k];
        lp.slotId = sa->id;
        out.pieces.push_back(lp);
    }
}

// Which corner an entry from a script array belongs to. Two shapes say so:
// an array named for the corner (FL, FR, RL, RR), and a four-entry per-corner
// array whose index IS the corner - the car's RGear_* arrays are written
// [FL, FR, RL, RR] and the front pair is the same resource twice. Anything
// else has no corner.
static int groupCorner(const std::string& g, size_t i, size_t n) {
    if (g == "FL") return 0;
    if (g == "FR") return 1;
    if (g == "RL") return 2;
    if (g == "RR") return 3;
    if (n == 4 && g.compare(0, 6, "RGear_") == 0) return (int)i;
    return -1;
}

void pieceDamageFrom(CarPiece& p, const CarCfg& pc, const CarSlot* host) {
    if (pc.hasDamage)    p.strength   = pc.damage;
    if (pc.hasIntDamage) p.wearBudget = pc.intDamage;
    if (host) {
        if (host->hasDmgMode) { p.dmgKind = host->dmgKind; p.dmgCorner = host->dmgCorner; }
        if (host->hasDeform)  p.deform = host->deform;
    }
    // A rim's own slot carries the kind (5, rim->tyre) with no corner, and a
    // wheel does not mount through a car slot at all, so when the host said
    // nothing the part's OWN slot can supply it - but only when there is
    // exactly one candidate. An engine block declares a dozen internal slots
    // and taking the first of them gave every block the crankshaft's corner,
    // which is how 32 of a car's 51 damage-bearing pieces ended up at FL.
    if (!p.dmgKind) {
        const CarSlot* only = nullptr; int n = 0;
        for (const CarSlot& s : pc.slots)
            if (s.hasDmgMode) { only = &s; n++; }
        if (n == 1 && only) {
            p.dmgKind = only->dmgKind;
            if (p.dmgCorner < 0) p.dmgCorner = only->dmgCorner;
        }
    }
    // The host slot's own corner is the backstop: slot 301 is the FL shock
    // mount whatever its slotdmgmode says.
    if (p.dmgCorner < 0 && host && host->wheelIndex >= 0)
        p.dmgCorner = host->wheelIndex;
    // Slots 101..104 are the four wheel mounts by convention, and a traffic
    // car states nothing else: no part tree, no slotdmgmode, just a chassis
    // and four wheels. Without this their wheels are not recognised as
    // wheels, and sixty cars drive through the city on frozen tyres.
    if (!p.dmgKind && host && host->id >= 101 && host->id <= 104) {
        p.dmgKind = 0x04;
        if (p.dmgCorner < 0) p.dmgCorner = host->id - 101;
    }
}

bool buildCar(const ResourceDB& db, const RpkPack& from, uint32_t carId,
              const std::string& root, Car& out, std::string* err, VM* vm) {
    const RpkPack* inPack = nullptr;
    const RpkEntry* ce = db.resolve(from, carId, &inPack);
    if (!ce || !inPack) { if (err) *err = "car id does not resolve"; return false; }
    const std::string rel = nativeCfg(*ce, "car");
    if (rel.empty()) { if (err) *err = ce->name + " has no `native car` line"; return false; }
    out.name = ce->name;
    out.id = ce->id;
    out.cfgPath = resolveCaseInsensitive(root, rel);
    if (out.cfgPath.empty()) { if (err) *err = "cannot find " + rel; return false; }
    if (!readCarCfg(out.cfgPath, out.cfg, err)) return false;

    // The chassis itself.
    CarPiece ch;
    ch.name = "chassis";
    ch.isChassis = true;
    // The chassis's own strength. Traffic and the fake racers state it
    // (`damage 10.0`); the player's cars leave it to `damagedef`, which is 0
    // on every car in the install, so 10 is the floor either way.
    ch.strength = out.cfg.hasDamage ? out.cfg.damage : 10.f;
    ch.wearBudget = out.cfg.intDamage;
    ch.resId = out.cfg.meshId;
    ch.meshPath = meshFileFor(db, *inPack, out.cfg.meshId, root);
    texListForMesh(db, *inPack, out.cfg.meshId, root, ch.texPaths, &ch.texShared);
    if (ch.texPaths.empty())
        texListFor(db, *inPack, out.cfg.renderId, root, ch.texPaths, &ch.texShared);
        ch.renders = out.cfg.renders;
        lampsFor(db, *inPack, out.cfg.renders, root, ch.lamps);
    if (ch.texPaths.empty())
        for (uint32_t t : out.cfg.textureIds)
            ch.texPaths.push_back(texFileFor(db, *inPack, t, root));
    if (ch.meshPath.empty()) out.notes.push_back("chassis mesh did not resolve");
    else out.pieces.push_back(ch);

    // Where each of the car's own slots sits, by slot id.
    std::map<int, const CarSlot*> carSlots;
    for (const CarSlot& s : out.cfg.slots) carSlots.emplace(s.id, &s);

    // Every part the car ships with. A part's own cfg says which slot it
    // mounts in, and mounting puts the part's slot point onto the car's.
    // When the script lists the fitment it is the complete one - it repeats
    // the body panels and adds the running gear - so the cfg's own
    // `stockpart` lines would draw every panel twice.
    std::map<std::string, std::vector<ScriptRef>> scriptLists;
    // The chassis object every part's `the_car` points at while fitment is
    // being read. Engine parts branch on make and model, so without it they
    // list nothing.
    Obj* carObj = nullptr;
    if (vm) {
        out.scriptClass = scriptClassFor(*vm, *ce);
        if (!out.scriptClass.empty()) {
            if (Class* ck = vm->find(out.scriptClass)) {
                vm->runStaticInit(ck);
                carObj = vm->alloc(ck);
                vm->runFieldInit(ck, carObj);
                std::vector<Value> ia{Value::ofInt(0)};
                if (Method* ctor = vm->resolveByArgs(ck, "<init>", ia))
                    vm->invoke(ctor, Value::ofObj(carObj), ia);
            }
            carStockPartsFromScript(*vm, out.scriptClass, scriptLists, carObj);
        }
    }
    size_t nextWheel = 0;
    std::vector<uint32_t> fromCfg;
    if (scriptLists.empty()) fromCfg = out.cfg.stockParts;
    else {
        // Wheels are never in the script lists; keep those from the cfg.
        for (uint32_t pid : out.cfg.stockParts) {
            const RpkPack* q = nullptr;
            const RpkEntry* qe = db.resolve(*inPack, pid, &q);
            if (!qe || !q) continue;
            const std::string qrel = nativeCfg(*qe, "part");
            if (qrel.empty()) continue;
            CarCfg qc;
            std::string qe2;
            const std::string qp = resolveCaseInsensitive(root, qrel);
            if (!qp.empty() && readCarCfg(qp, qc, &qe2) && qc.category == 3)
                fromCfg.push_back(pid);
        }
    }
    for (uint32_t pid : fromCfg) {
        const RpkPack* pin = nullptr;
        const RpkEntry* pe = db.resolve(*inPack, pid, &pin);
        if (!pe || !pin) { out.notes.push_back("stockpart does not resolve"); continue; }
        const std::string prel = nativeCfg(*pe, "part");
        if (prel.empty()) { out.notes.push_back(pe->name + ": no `native part`"); continue; }
        const std::string ppath = resolveCaseInsensitive(root, prel);
        if (ppath.empty()) { out.notes.push_back("missing " + prel); continue; }
        CarCfg pc;
        std::string pe2;
        if (!readCarCfg(ppath, pc, &pe2)) { out.notes.push_back(pe2); continue; }

        CarPiece p;
        p.name = pe->name;
        p.resId = pid;
        p.renders = pc.renders;          // the night slots travel with it
        lampsFor(db, *pin, pc.renders, root, p.lamps);
        p.meshPath = meshFileFor(db, *pin, pc.meshId, root);
        if (p.meshPath.empty() && pc.renderId)
            p.meshPath = meshFileFor(db, *pin, pc.renderId, root);
        texListFor(db, *pin, pc.renderId, root, p.texPaths, &p.texShared);
        if (p.texPaths.empty())
            texListForMesh(db, *pin, pc.meshId, root, p.texPaths, &p.texShared);
        if (p.texPaths.empty())
            for (uint32_t t : pc.textureIds)
                p.texPaths.push_back(texFileFor(db, *pin, t, root));
        if (p.meshPath.empty()) {
            out.notes.push_back(pe->name + ": mesh did not resolve");
            continue;
        }
        // The part's mounting slot is the one whose attach/compatible line
        // names a host, and that line's SECOND field is the slot id on the
        // host - not the part's own slot number.
        const CarSlot* mount = nullptr;
        int wantHostSlot = -1;
        for (const CarSlot& s : pc.slots) {
            for (size_t a = 0; a < s.attach.size(); a++) {
                const int hs = a < s.hostSlot.size() ? s.hostSlot[a] : s.id;
                if (carSlots.count(hs)) { mount = &s; wantHostSlot = hs; break; }
            }
            if (mount) break;
        }
        if (!mount && !pc.slots.empty()) {
            mount = &pc.slots[0];
            wantHostSlot = mount->id;
        }
        const CarSlot* host = nullptr;
        if (wantHostSlot >= 0) {
            auto it = carSlots.find(wantHostSlot);
            if (it != carSlots.end()) host = it->second;
        }
        // A wheel does not mount through a slot. The car's own `wheel` lines
        // give the four hub positions directly, and the wheel part is
        // `category 3` - running gear - which is how it is told apart from a
        // body panel (`category 2`).
        // The part's own render transform comes first, under whatever the
        // mount does.
        float pre[9] = {1,0,0, 0,1,0, 0,0,1};
        if (pc.renderHasXform) yprMatrix(pc.renderRot, pre);
        if (pc.category == 3 && nextWheel < out.cfg.wheels.size()) {
            const size_t wi = nextWheel++;
            const CarCfg::Wheel& w = out.cfg.wheels[wi];
            // The wheel SLOTS say which way each wheel faces: 101 FL, 102 FR,
            // 103 RL, 104 RR, and the right-hand ones carry a pi rotation.
            float mount9[9] = {1,0,0, 0,1,0, 0,0,1};
            auto ws = carSlots.find(101 + (int)wi);
            if (ws != carSlots.end()) yprMatrix(ws->second->rot, mount9);
            else { const float r0[3] = {w.rot[0], w.rot[1], w.rot[2]}; yprMatrix(r0, mount9); }
            mul3(mount9, pre, p.mat);
            for (int k = 0; k < 3; k++) p.pos[k] = w.pos[k];
            p.slotId = ws != carSlots.end() ? ws->second->id : -2;
            pieceDamageFrom(p, pc, ws != carSlots.end() ? ws->second : nullptr);
            // This pass IS a wheel - the car's own `wheel` line placed
            // it - so it is one whatever its slot said.
            if (!p.dmgKind) p.dmgKind = 0x04;
            if (p.dmgCorner < 0) p.dmgCorner = (int)wi;
            out.pieces.push_back(p);
            continue;
        }
        if (host) {
            float mount9[9];
            yprMatrix(host->rot, mount9);
            mul3(mount9, pre, p.mat);
            // part origin = car slot - R * part's own slot offset
            float v[3], hw[3];
            apply3(mount9, mount->pos, v);
            slotWorld(out.cfg, *host, hw);
            for (int k = 0; k < 3; k++) p.pos[k] = hw[k] - v[k];
            p.slotId = host->id;
        } else {
            for (int k = 0; k < 9; k++) p.mat[k] = pre[k];
            out.notes.push_back(pe->name + ": no matching slot on the car");
        }
        pieceDamageFrom(p, pc, host);
        out.pieces.push_back(p);

        if (host)
            emitLinkedPieces(db, *pin, root, out.cfg, host->wheelIndex,
                             pc, pe->name, out);
    }

    // Wheels that carry their own `render` need no part at all - the cfg
    // names the mesh beside the hub. Traffic cars get their wheels only this
    // way: they have no `category 3` stockpart and no script, so a coach was
    // rolling on nothing until this was read.
    for (size_t wix = 0; wix < out.cfg.wheels.size(); wix++) {
        const CarCfg::Wheel& w = out.cfg.wheels[wix];
        if (!w.hasRender || !w.renderId) continue;
        CarPiece wp;
        wp.name = "wheel";
        wp.resId = w.renderId;
        wp.slotId = -2;
        wp.category = 3;
        // These ARE the wheels, whatever the cfg says elsewhere. A traffic
        // car declares no wheel slots and no slotdmgmode at all, so without
        // this nothing marked them as wheels and sixty cars drove through
        // the city on frozen tyres.
        wp.dmgKind = 0x04;
        wp.dmgCorner = (int)wix;
        wp.meshPath = meshFileFor(db, *inPack, w.renderId, root);
        if (wp.meshPath.empty()) continue;
        texListFor(db, *inPack, w.renderId, root, wp.texPaths, &wp.texShared);
        if (wp.texPaths.empty())
            texListForMesh(db, *inPack, w.renderId, root, wp.texPaths,
                           &wp.texShared);
        // The render line's own rotation is what mirrors the right-hand side
        // (3.142 about x), exactly as the racers' stock wheel does.
        yprMatrix(w.renderRot, wp.mat);
        float off[3];
        apply3(wp.mat, w.renderPos, off);
        for (int k = 0; k < 3; k++) wp.pos[k] = w.pos[k] + off[k];
        out.pieces.push_back(wp);
    }

    // The rest of the car is not in the cfg at all, and it is not one level
    // deep either. A car's script lists its struts, its engine BLOCK and so
    // on; the block's own script then lists the crankshaft, the head, the
    // transmission; the head lists its camshafts. So the fitment is a GRAPH,
    // walked in passes, and a part is listed by one thing while bolting to
    // another - a chassis calls addPart for its exhaust pipe AND for two
    // mufflers, but the mufflers bolt to the pipe.
    if (vm) {
        if (out.scriptClass.empty())
            out.notes.push_back("no script class for " + ce->name);

        struct Host {
            const RpkPack* pack = nullptr;
            const RpkEntry* self = nullptr;   // the resource this host IS
            CarCfg cfg;
            float mat[9] = {1,0,0, 0,1,0, 0,0,1};
            float pos[3] = {0, 0, 0};
            std::set<int> used;
            // Which wheel this branch hangs off, inherited down the mounting
            // chain so a part several levels deep can still resolve a
            // `linked` id written for corner 1. -1 is the chassis itself.
            int corner = -1;
        };
        // Which corner an entry from a script array belongs to. Two shapes
        // say so: an array named for the corner (FL, FR, RL, RR), and a
        // four-entry per-corner array whose index IS the corner - the car's
        // RGear_* arrays are written [FL, FR, RL, RR] and the front pair is
        // the same resource twice. Anything else has no corner.


        struct Pending {
            const RpkEntry* pe = nullptr;
            const RpkPack*  pin = nullptr;
            uint32_t id = 0;
            int depth = 0;
            size_t host = 0;        // the host that listed it; ties go to it
            std::string group;
            // Which corner this entry is FOR, when the array it came out of
            // says so. The car's per-corner arrays are [FL, FR, RL, RR] in
            // that order, so the index IS the corner, and the four entries of
            // RGear_wheels are one rim resource four times. Without this the
            // four rims all seated on whichever front-left part offered a
            // free slot first and three of them ended up stacked inside the
            // left front tyre.
            int corner = -1;
        };

        struct Fitter {
            const ResourceDB& db;
            VM& vm;
            const std::string& root;
            Car& out;
            Obj* carObj = nullptr;
            size_t fitted = 0;
            // How many times an entry has been queued, per depth. NOT a
            // "seen it, skip it" set: one entry legitimately fits several
            // corners - a car's RGear arrays are [FL, FR, RL, RR] and the
            // front pair is the SAME brake, shock and spring resource twice.
            // Deduplicating on the resource threw half the running gear away
            // and left the rear parts taking the front slots.
            std::map<std::pair<const RpkEntry*, int>, int> queued;
            std::vector<Host> hosts;
            std::vector<Pending> pending;

            void queue(const RpkEntry* pe, const RpkPack* pin, uint32_t id,
                       int depth, size_t host, const std::string& group,
                       int corner = -1) {
                // Four corners is the real ceiling; the cap is only there so
                // a part that lists an ancestor cannot loop for ever. The
                // depth limit and the no-progress pass check do the rest.
                if (++queued[{pe, depth}] > 8) return;
                pending.push_back(Pending{pe, pin, id, depth, host, group,
                                          corner});
            }

            // An `attach`/`compatible` line reads
            //     attach <resource> <slot id on the OTHER side>
            // and the resource is a full pack-local reference, so its high
            // half indexes the declaring pack's dependency table. The
            // Einvagen exhaust pipe says
            //     slot ... 1 / attach 0x00000006 996      -> car 0x06, slot 996
            //     slot ... 2 / attach 0x00040047 1        -> dep 4 id 0x47, slot 1
            // and the muffler answers
            //     slot ... 1 / compatible 0x00020047 1    -> dep 2 id 0x47, slot 1
            // Those two 0x47s are the same entry reached through two different
            // dep tables, which is exactly why the reference has to be
            // resolved rather than masked down to its low half.
            const RpkEntry* ref(const RpkPack* from, uint32_t rid) const {
                if (!from || !rid) return nullptr;
                return db.resolve(*from, rid);
            }

            // How good a seat a host offers:
            //   kBoth     the two slots point at each other - either each
            //             names the other's resource, or both name the same
            //             third resource AND agree on both slot ids
            //   kResource one side names the other, or both name the same
            //             resource and agree on one slot id
            //   kType     both name the same resource, slots unconfirmed
            //   kSlotNum  only the bare slot numbers agree - slot numbers
            //             repeat across unrelated cfgs, so this is a guess
            //
            // The mutual form is the common one, because a body panel and the
            // chassis both name the BASE car resource rather than each other:
            // the Einvagen GTK is 0x112 but its hood and its chassis slot 601
            // both say 0x06, the 110 GT. Testing the part's reference against
            // the host's own id therefore misses every panel on every variant.
            enum { kNone = 0, kSlotNum = 1, kType = 2, kResource = 3, kBoth = 4 };

            // `hi` is an INDEX, not a reference: committing appends to
            // `hosts`, and a Host& taken beforehand dangles on realloc.
            int match(size_t hi, const RpkPack* ppack, const CarCfg& pc,
                      const Pending& q,
                      const CarSlot** outHost, const CarSlot** outMount) const {
                const Host& h = hosts[hi];
                *outHost = nullptr; *outMount = nullptr;
                int best = kNone;
                for (const CarSlot& cs : h.cfg.slots) {
                    if (h.used.count(cs.id)) continue;
                    for (const CarSlot& s : pc.slots) {
                        // These three tests are INDEPENDENT. Nesting the
                        // part's attach loop inside the host's meant a host
                        // slot with no attach line of its own never got the
                        // part's reference tested against it - and that is the
                        // common shape: a door's mirror slot is just
                        //     slot 0.069 0.293 -0.498  0 0 -0.262  24 ; L_mirror
                        // while the mirror answers `attach <the door> 24`.
                        // Every mirror on every car fell through to the bare
                        // slot number and lost to a panel that happened to
                        // have a slot 24.
                        bool hostNames = false, partNames = false;
                        bool typeBoth = false, typeOne = false, typeAny = false;
                        bool slotNum = false;
                        for (size_t a = 0; a < cs.attach.size(); a++) {
                            const RpkEntry* ra = ref(h.pack, cs.attach[a]);
                            const int sa = a < cs.hostSlot.size() ? cs.hostSlot[a] : -1;
                            if (ra == q.pe && sa == s.id) hostNames = true;
                            for (size_t b2 = 0; b2 < s.attach.size(); b2++) {
                                const RpkEntry* rb = ref(ppack, s.attach[b2]);
                                if (!ra || !rb || ra != rb) continue;
                                const int sb = b2 < s.hostSlot.size()
                                             ? s.hostSlot[b2] : s.id;
                                typeAny = true;
                                if (sa == s.id && sb == cs.id) typeBoth = true;
                                else if (sa == s.id || sb == cs.id) typeOne = true;
                            }
                        }
                        for (size_t b2 = 0; b2 < s.attach.size(); b2++) {
                            const RpkEntry* rb = ref(ppack, s.attach[b2]);
                            const int sb = b2 < s.hostSlot.size() ? s.hostSlot[b2] : s.id;
                            if (rb && h.self && rb == h.self && sb == cs.id)
                                partNames = true;
                            if (sb == cs.id) slotNum = true;
                        }
                        int sc = kNone;
                        if ((hostNames && partNames) || typeBoth) sc = kBoth;
                        else if (hostNames || partNames || typeOne) sc = kResource;
                        else if (typeAny) sc = kType;
                        else if (slotNum) sc = kSlotNum;
                        if (sc > best) { best = sc; *outHost = &cs; *outMount = &s; }
                    }
                }
                return best;
            }

            bool readPart(const Pending& q, CarCfg& pc) const {
                const std::string prel = nativeCfg(*q.pe, "part");
                if (prel.empty()) return false;
                const std::string ppath = resolveCaseInsensitive(root, prel);
                if (ppath.empty()) return false;
                std::string e2;
                return readCarCfg(ppath, pc, &e2);
            }

            bool place(size_t hi, const Pending& q) {
                CarCfg pc;
                if (!readPart(q, pc)) return false;
                const CarSlot* host = nullptr;
                const CarSlot* mount = nullptr;
                if (match(hi, q.pin, pc, q, &host, &mount) == kNone) return false;
                Host& h = hosts[hi];
                h.used.insert(host->id);

                float pre[9] = {1,0,0, 0,1,0, 0,0,1};
                if (pc.renderHasXform) yprMatrix(pc.renderRot, pre);
                float local[9], mountM[9];
                yprMatrix(host->rot, mountM);
                mul3(mountM, pre, local);

                float hw[3];
                slotWorld(h.cfg, *host, hw);
                float off[3] = {0, 0, 0};
                if (mount) apply3(mountM, mount->pos, off);
                float localPos[3];
                for (int k = 0; k < 3; k++) localPos[k] = hw[k] - off[k];

                float hostMat[9], hostPos[3];
                for (int k = 0; k < 9; k++) hostMat[k] = h.mat[k];
                for (int k = 0; k < 3; k++) hostPos[k] = h.pos[k];

                // Which corner this branch of the tree belongs to. A hub
                // slot names it; everything below inherits it.
                const int corner = host->wheelIndex >= 0 ? host->wheelIndex
                                                         : h.corner;

                CarPiece p;
                p.name = q.pe->name;
                p.resId = q.id;
                p.slotId = host->id;
                p.category = pc.category;
                pieceDamageFrom(p, pc, host);
                // A part deep in a corner's chain - a rim on its tyre, a pad
                // in its caliper - mounts on a slot that says nothing about
                // which corner it is. The branch knows, so inherit it.
                if (p.dmgCorner < 0 && corner >= 0) p.dmgCorner = corner;
                // This is the loop that fits most of a car - the stockpart
                // pass above only handles what the main cfg names directly -
                // so it is the one that has to carry the night slots.
                p.renders = pc.renders;
                lampsFor(db, *q.pin, pc.renders, root, p.lamps);
                mul3(hostMat, local, p.mat);
                float t[3];
                apply3(hostMat, localPos, t);
                for (int k = 0; k < 3; k++) p.pos[k] = hostPos[k] + t[k];

                p.meshPath = meshFileFor(db, *q.pin, pc.meshId, root);
                if (p.meshPath.empty() && pc.renderId)
                    p.meshPath = meshFileFor(db, *q.pin, pc.renderId, root);
                texListFor(db, *q.pin, pc.renderId, root, p.texPaths, &p.texShared);
                if (p.texPaths.empty())
                    texListForMesh(db, *q.pin, pc.meshId, root, p.texPaths,
                                   &p.texShared);
                if (!p.meshPath.empty()) { out.pieces.push_back(p); fitted++; }

                // Anything this part draws between the HOST's slots rather
                // than at its own mount - a shock, a spring, an arm, an axle.
                emitLinkedPieces(db, *q.pin, root, out.cfg, corner,
                                 pc, q.pe->name, out);

                // The piece becomes a host in its own right.
                Host nh;
                nh.pack = q.pin;
                nh.self = q.pe;
                nh.cfg = pc;
                // Which corner this branch of the tree belongs to. A hub slot
                // names it; everything mounted below inherits it, which is how
                // a branded strut three parts deep still knows it is the front
                // left.
                nh.corner = corner;
                for (int k = 0; k < 9; k++) nh.mat[k] = p.mat[k];
                for (int k = 0; k < 3; k++) nh.pos[k] = p.pos[k];
                const size_t myHost = hosts.size();
                hosts.push_back(std::move(nh));

                // Whatever THIS part ships with joins the queue.
                if (q.depth >= 6) return true;
                const std::string sc = scriptClassFor(vm, *q.pe);
                if (sc.empty()) return true;
                std::map<std::string, std::vector<ScriptRef>> sub;
                if (!carStockPartsFromScript(vm, sc, sub, carObj)) return true;
                for (const auto& kv : sub) {
                    std::vector<const RpkEntry*> es;
                    std::vector<const RpkPack*> ps;
                    resolveScriptGroup(db, *q.pin, kv.second, es, ps);
                    for (size_t i = 0; i < es.size(); i++)
                        if (es[i] && ps[i])
                            queue(es[i], ps[i], kv.second[i].id, q.depth + 1,
                                  myHost, kv.first,
                                  groupCorner(kv.first, i, es.size()) >= 0
                                      ? groupCorner(kv.first, i, es.size())
                                      : corner);
                }
                return true;
            }

            void run() {
                // Once a pass places nothing, corner preferences stop being
                // enforced and whatever seat is left is taken. Until then an
                // entry that is FOR a corner waits for that corner's host to
                // exist: the four tyres and the four rims are queued in one
                // batch, so on the first pass only the front-left tyre is a
                // host yet, and a rim that does not wait seats inside it.
                bool lastChance = false;
                for (int guard = 0; guard < 64 && !pending.empty(); guard++) {
                    // Take the batch OUT of `pending` before walking it:
                    // placing a part queues that part's own sub-parts, and a
                    // push_back into the vector being iterated reallocates it
                    // under the loop.
                    std::vector<Pending> batch;
                    batch.swap(pending);
                    std::vector<Pending> again;
                    bool progress = false;
                    for (const Pending& q : batch) {
                        CarCfg pc;
                        if (!readPart(q, pc)) continue;
                        const size_t nh = hosts.size();
                        const CarSlot *hs = nullptr, *ms = nullptr;
                        size_t best = nh; int bestQ = kNone;

                        // The host that LISTED the part gets first refusal, on
                        // any match at all. Engine internals are the reason:
                        // an Einvagen block's slots carry no attach lines, only
                        // the `engine_block_cylinder_head_IN` naming, and the
                        // head answers `attach <some other block> 47`. The only
                        // thing that lines up is the slot number 47 - which is
                        // decisive on the block that listed the head, and pure
                        // coincidence on any other host.
                        if (q.host < nh
                            && match(q.host, q.pin, pc, q, &hs, &ms) != kNone) {
                            best = q.host; bestQ = kResource;
                        } else {
                            // Elsewhere, a bare slot number is not evidence -
                            // slot ids repeat across unrelated cfgs. Only a
                            // match that names a resource counts. This is what
                            // carries a muffler from the chassis that listed it
                            // onto the exhaust pipe it actually bolts to.
                            // Ties go to the host at the corner this
                            // entry is for. Four identical rims otherwise
                            // all land on the first host that will take one.
                            bool bestCorner = false;
                            for (size_t h = 0; h < nh; h++) {
                                // A part does not bolt to another copy of
                                // ITSELF. A rim's slots name the rim-tyre pair
                                // from both sides, so the second rim matched
                                // the FIRST RIM at kBoth and beat the tyre it
                                // belongs on at kResource - which stacked all
                                // four rims inside the front left one.
                                if (hosts[h].self == q.pe) continue;
                                const int sc = match(h, q.pin, pc, q, &hs, &ms);
                                if (sc < kType) continue;
                                const bool cm = q.corner >= 0
                                             && hosts[h].corner == q.corner;
                                if (sc > bestQ || (sc == bestQ && cm && !bestCorner)) {
                                    best = h; bestQ = sc; bestCorner = cm;
                                }
                            }
                        }
                        const bool wrongCorner = !lastChance && q.corner >= 0
                            && best < nh && hosts[best].corner >= 0
                            && hosts[best].corner != q.corner;
                        if (wrongCorner) { again.push_back(q); continue; }
                        if (bestQ != kNone && place(best, q)) progress = true;
                        else again.push_back(q);
                    }
                    const bool queuedMore = !pending.empty();
                    for (Pending& q : again) pending.push_back(q);
                    if (!progress && !queuedMore) {
                        if (lastChance) break;
                        lastChance = true;      // one more pass, unfussy
                        continue;
                    }
                }
                for (const Pending& q : pending) {
                    char idbuf[16];
                    std::snprintf(idbuf, sizeof idbuf, " 0x%04x", q.id);
                    out.notes.push_back(std::string(q.depth ? "  " : "")
                                        + q.pe->name + idbuf + " [" + q.group
                                        + "]: no slot");
                }
            }
        };

        if (!scriptLists.empty()) {
            Fitter f{db, *vm, root, out, carObj};
            Host chassis;
            chassis.pack = inPack;
            chassis.self = ce;
            chassis.cfg = out.cfg;
            f.hosts.push_back(chassis);
            // `addPart` is the catch-all: it is what the host CAPTURED
            // while running addStockParts, so a part announced there can also
            // be named outright by one of the car's own typed
            // stock_parts_list_* arrays. Those two are one install, and
            // queueing both seats the part twice - the Nonus's engine block
            // landed in the bay from `E` and then twice more on an engine
            // internal whose slot numbers happened to agree, which tripled
            // the block, the flywheel, the clutch and every internal under
            // them: 80 of the car's 165 pieces were a second or third copy
            // sitting inside the first.
            //
            // The four-corner case is NOT this: those come from the typed
            // per-corner arrays (RGear_brakes is one resource for both front
            // corners) and are untouched.
            std::set<const RpkEntry*> typedParts;
            for (const auto& kv : scriptLists) {
                if (kv.first == "addPart") continue;
                std::vector<const RpkEntry*> es;
                std::vector<const RpkPack*> ps;
                resolveScriptGroup(db, *inPack, kv.second, es, ps);
                for (const RpkEntry* e2 : es) if (e2) typedParts.insert(e2);
            }
            size_t dropped = 0;
            for (const auto& kv : scriptLists) {
                std::vector<const RpkEntry*> es;
                std::vector<const RpkPack*> ps;
                resolveScriptGroup(db, *inPack, kv.second, es, ps);
                for (size_t i = 0; i < es.size(); i++) {
                    if (!es[i] || !ps[i]) {
                        out.notes.push_back(kv.first + ": id does not resolve");
                        continue;
                    }
                    if (kv.first == "addPart" && typedParts.count(es[i])) {
                        dropped++;
                        continue;
                    }
                    f.queue(es[i], ps[i], kv.second[i].id, 0, 0, kv.first,
                            groupCorner(kv.first, i, es.size()));
                }
            }
            // Not a note: `notes` is what the harnesses count as
            // UNRESOLVED, and a part correctly recognised as a repeat is not
            // an unresolved part.
            (void)dropped;
            f.run();
            if (f.fitted)
                out.notes.push_back("script fitted " + std::to_string(f.fitted)
                                    + " parts from " + out.scriptClass);
        }
    }
    return !out.pieces.empty();
}

// A loose part - not fitted to anything - as the piece it draws, at its own
// origin. What an inventory slot shows: InventoryItem_Part creates the part
// under the slot's own root and points a camera at it.
bool partCfgOf(const ResourceDB& db, const RpkPack& pk, uint32_t id,
               const std::string& root, CarCfg& out) {
    const RpkPack* in = nullptr;
    const RpkEntry* e = db.resolve(pk, id, &in);
    if (!e) return false;
    std::string prel = nativeCfg(*e, "part");
    if (prel.empty()) prel = nativeCfg(*e, "car");     // a chassis: its _main cfg
    if (prel.empty()) return false;
    const std::string ppath = resolveCaseInsensitive(root, prel);
    if (ppath.empty()) return false;
    std::string e2;
    return readCarCfg(ppath, out, &e2);
}

bool partPiece(const ResourceDB& db, const RpkPack& pk, uint32_t id,
               const std::string& root, CarPiece& out) {
    const RpkPack* in = nullptr;
    const RpkEntry* e = db.resolve(pk, id, &in);
    if (!e) return false;
    const RpkPack& pin = in ? *in : pk;
    const std::string prel = nativeCfg(*e, "part");
    if (prel.empty()) return false;
    const std::string ppath = resolveCaseInsensitive(root, prel);
    if (ppath.empty()) return false;
    CarCfg pc;
    std::string e2;
    if (!readCarCfg(ppath, pc, &e2)) return false;
    out = CarPiece{};
    out.name = e->name;
    out.resId = id;
    out.category = pc.category;
    float pre[9] = {1,0,0, 0,1,0, 0,0,1};
    if (pc.renderHasXform) yprMatrix(pc.renderRot, pre);
    for (int k = 0; k < 9; k++) out.mat[k] = pre[k];
    out.meshPath = meshFileFor(db, pin, pc.meshId, root);
    if (out.meshPath.empty() && pc.renderId)
        out.meshPath = meshFileFor(db, pin, pc.renderId, root);
    texListFor(db, pin, pc.renderId, root, out.texPaths, &out.texShared);
    if (out.texPaths.empty())
        texListForMesh(db, pin, pc.meshId, root, out.texPaths, &out.texShared);
    return !out.meshPath.empty();
}

// One kind-14 render object (a mesh and its texture list) as a single piece
// at the origin - what a scene's RenderRef of a prop draws. The garage's
// `stuff` (garazs_01_targyak: mesh 0x43 and eight textures) is one.
bool renderObjectPiece(const ResourceDB& db, const RpkPack& pk, uint32_t id,
                       const std::string& root, CarPiece& out) {
    const RpkPack* in = nullptr;
    const RpkEntry* e = db.resolve(pk, id, &in);
    if (!e || e->kind() != 14) return false;
    out = CarPiece{};
    out.name = e->name;
    out.resId = id;
    out.meshPath = meshFileFor(db, pk, id, root);
    if (out.meshPath.empty()) return false;
    texListFor(db, pk, id, root, out.texPaths, &out.texShared);
    if (out.texPaths.empty())
        texListForMesh(db, pk, id, root, out.texPaths, &out.texShared);
    return true;
}

} // namespace slrr
