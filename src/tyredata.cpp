// Tyre compounds as data.
//
// SLRR expresses compounds as a branch chain inside Tyre.java: adding one means
// editing and recompiling a script, and the parameters are entangled with price
// and prestige. These are tyre properties, so they belong in tyre files.
//
// Files are in the published Pacejka '94 convention (Fz in kN, slip angle in
// degrees, slip ratio in percent, camber in degrees) so a published coefficient
// set can be pasted in unchanged. Conversion to engine units happens at the
// evaluation boundary, never silently here.
#include "vm.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

namespace slrr {

struct TyreDef {
    std::string name, file;
    PacA a;
    PacB b;
    PacC c;
    float maxLoad = 8000.f, rollRes = 0.012f, loadSmooth = 2.5f, bearing = 20.f;
    bool  haveA = false, haveB = false, haveC = false;
};

static std::map<std::string, TyreDef>& tyreCache() {
    static std::map<std::string, TyreDef> m;
    return m;
}

static std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) a++;
    while (b > a && std::isspace((unsigned char)s[b-1])) b--;
    return s.substr(a, b - a);
}

bool loadTyreFile(const std::string& path, TyreDef& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.file = path;
    char line[512];
    std::string section;
    while (std::fgets(line, sizeof line, f)) {
        std::string s = trim(line);
        if (s.empty() || s[0] == '#' || s[0] == ';') continue;
        if (s[0] == '[') {
            size_t e = s.find(']');
            section = (e != std::string::npos) ? s.substr(1, e - 1) : "";
            continue;
        }
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(s.substr(0, eq));
        std::string v = trim(s.substr(eq + 1));
        if (k.empty()) continue;

        if (section == "tyre") {
            if (k == "name") out.name = v;
            continue;
        }
        if (section == "limits") {
            float fv = (float)std::atof(v.c_str());
            if      (k == "maxLoad")    out.maxLoad = fv;
            else if (k == "rollRes")    out.rollRes = fv;
            else if (k == "loadSmooth") out.loadSmooth = fv;
            else if (k == "bearing")    out.bearing = fv;
            continue;
        }
        // coefficient lines: a<N>, b<N>, c<N>
        char tag = k[0];
        int idx = std::atoi(k.c_str() + 1);
        float fv = (float)std::atof(v.c_str());
        if (section == "lateral" && tag == 'a' && idx >= 0 && idx < 18) {
            out.a.a[idx] = fv; out.haveA = true;
        } else if (section == "longitudinal" && tag == 'b' && idx >= 0 && idx < 14) {
            out.b.b[idx] = fv; out.haveB = true;
        } else if (section == "aligning" && tag == 'c' && idx >= 0 && idx < 21) {
            out.c.c[idx] = fv; out.haveC = true;
        }
    }
    std::fclose(f);
    return out.haveA || out.haveB;
}

const TyreDef* getTyre(const std::string& dir, const std::string& key) {
    auto& cache = tyreCache();
    auto it = cache.find(key);
    if (it != cache.end()) return &it->second;
    TyreDef d;
    if (!loadTyreFile(dir + "/" + key + ".tyre", d)) return nullptr;
    cache[key] = d;
    return &cache[key];
}

// Apply a compound to a wheel. The '94 sets go in as published-table units and
// are evaluated through the SI wrappers, so nothing is converted here.
bool applyTyre(WheelState* w, const TyreDef* d) {
    if (!w || !d) return false;
    if (d->haveA) { w->pacA = d->a; w->useA = true; }
    if (d->haveB) { w->pacB = d->b; }
    if (d->haveC) { w->pacC = d->c; }
    w->pac[11] = d->maxLoad;
    w->rollres = d->rollRes;
    w->pac[14] = d->loadSmooth;
    w->bearing = d->bearing;
    // The load-sensitivity hack is not needed: a1/b1 carry it properly.
    w->pac[15] = 0.f;
    w->pac[16] = 0.f;
    return true;
}

static std::string gTyreDir = "tyres";
void setTyreDir(const std::string& d) { gTyreDir = d; }

void installTyreNatives(VM& vm) {
    // SLRR 3.0 addition: a script names a compound, the host loads its data.
    // The b-set stays in published-table units, so a wheel fed from a file is
    // evaluated through pac94LateralSI / the kN path, not the legacy path.
    vm.registerNative("java.game.parts.WheelRef.loadTyre(Ljava.lang.String;)I",
        [](VM&, Value self, std::vector<Value>& a) {
            if (self.t != VT::Obj || !self.o || a.empty() || !a[0].s)
                return Value::ofInt(0);
            // Shared accessor: dynamic_cast so a different payload is never
            // reinterpreted, and attach on first use so this is not a silent
            // no-op on a wheel that has not yet been through a setter.
            WheelState* w = wheelStateOf(self);
            const TyreDef* d = getTyre(gTyreDir, *a[0].s);
            if (!d) return Value::ofInt(0);
            return Value::ofInt(applyTyre(w, d) ? 1 : 0);
        });
}

// ------------------------------------------------------- per-axle compounds
//
// Real cars run different tyres front and rear, and the Racer sets extracted
// into tyres/racer/ show it - the D1 drift cars in particular. SLRR's model is
// one compound per car, so this adds the axle split.
//
// Which wheels are front is NOT assumed. Chassis.UpdateCamber settles it:
//
//     if (wheel_i == 0 || wheel_i == 1)
//         sus.camber = WheelRotYF;      // front camber
//     else
//         sus.camber = WheelRotYR;      // rear camber
//
// so indices 0 and 1 are the front axle and 2 and 3 the rear. (Left from right
// is pos.x < 0, which this does not need.)
//
// loadTyreSet("foo") looks for foo_front.tyre and foo_rear.tyre and applies
// each to its axle. If only foo.tyre exists it goes on every wheel, so an
// existing single-compound call keeps working. The extracted Racer files
// already follow the _front/_rear naming, so a split set loads by base name.
//
// Returns the number of wheels that received a compound, so a script can tell
// a partial application from a total failure.
// The wheels are reached through the chassis's own getWheels()/getWheel(i)
// natives rather than by touching ChassisState, whose layout is private to
// natives_core.cpp. It also means this works unchanged if the chassis ever
// stops keeping its wheels in a plain vector.
static int applyAxleSet(VM& v, Value self, const std::string& base) {
    if (self.t != VT::Obj || !self.o) return 0;
    Class* cc = self.o->cls;
    Method* mCount = v.resolveByName(cc, "getWheels", 0);
    Method* mGet   = v.resolveByName(cc, "getWheel", 1);
    if (!mCount || !mGet) return 0;

    std::vector<Value> none;
    const int n = v.invoke(mCount, self, none).asI();
    if (n <= 0) return 0;

    const TyreDef* front = getTyre(gTyreDir, base + "_front");
    const TyreDef* rear  = getTyre(gTyreDir, base + "_rear");
    const TyreDef* both  = (!front || !rear) ? getTyre(gTyreDir, base) : nullptr;
    if (!front && !rear && !both) return 0;

    int applied = 0;
    for (int i = 0; i < n; i++) {
        std::vector<Value> ia{Value::ofInt(i)};
        Value wv = v.invoke(mGet, self, ia);
        if (wv.t != VT::Obj || !wv.o) continue;
        WheelState* w = wheelStateOf(wv);
        if (!w) continue;
        const bool isFront = (i <= 1);
        const TyreDef* d = isFront ? front : rear;
        if (!d) d = both;                      // single-compound file
        if (!d) d = isFront ? rear : front;    // whichever axle exists
        if (d && applyTyre(w, d)) applied++;
    }
    return applied;
}

void installAxleTyreNatives(VM& vm) {
    vm.registerNative(
        "java.game.parts.bodypart.Chassis.loadTyreSet(Ljava.lang.String;)I",
        [](VM& v, Value self, std::vector<Value>& a) {
            if (a.empty() || !a[0].s) return Value::ofInt(0);
            return Value::ofInt(applyAxleSet(v, self, *a[0].s));
        });
}

} // namespace slrr
