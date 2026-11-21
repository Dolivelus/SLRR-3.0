#include "vm.h"
#include <cmath>
#include <cstring>
#include "compat_dirent.h"
#include <stdexcept>
#include <sys/stat.h>
#include <cstdio>
#include <cstdlib>

namespace slrr {
// A resource literal plus or minus a number is still a resource id: the
// scripts index runs of entries that way (Racer.RID_FEJ + n is the n-th
// character portrait). The engine's ids are plain ints, so the pack rides
// along for free there; here the pack lives beside the id, and arithmetic
// that fell through to asI()/asF() dropped it - asF() of a Rid was 0, so
// `RID_FEJ + Math.random()*59` came out as a bare 20.67. Rid - Rid of the
// same pack is the plain distance between them.
static bool ridOffset(const Value& a, const Value& b, int sign,
                      std::vector<Value>& out) {
    const bool ra = a.t == VT::Rid, rb = b.t == VT::Rid;
    if (!ra && !rb) return false;
    if (ra && rb) {
        if (sign > 0) return false;
        out.push_back(Value::ofInt((int32_t)a.ridId - (int32_t)b.ridId));
        return true;
    }
    const Value& r = ra ? a : b;
    const Value& n = ra ? b : a;
    if (!n.isNum()) return false;
    if (rb && sign < 0) return false;           // n - rid: not an id
    const int32_t d = (n.t == VT::Flt) ? (int32_t)n.f : n.i;
    Value v = r;
    v.ridId = (uint32_t)((int32_t)r.ridId + sign * d);
    v.i = (int32_t)v.ridId;
    out.push_back(v);
    return true;
}


static int traceOn() {
    static int v = -1;
    if (v < 0) { const char* e = getenv("SLRR_TRACE"); v = e ? atoi(e) : 0; }
    return v;
}

bool Value::truthy() const {
    switch (t) {
    case VT::Nil: return false;
    case VT::Int: return i != 0;
    case VT::Flt: return f != 0.f;
    case VT::Obj: return o != nullptr;
    case VT::Arr: return a != nullptr;
    case VT::Str: return s != nullptr;
    default:      return true;
    }
}

const std::string* VM::intern(const std::string& s) {
    gcAllocated++;
    strpool.push_back(std::make_unique<std::string>(s));
    return strpool.back().get();
}

// ---------------------------------------------------------------- loading

static void walk(const std::string& dir, std::vector<std::string>& out) {
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    while (struct dirent* e = readdir(d)) {
        std::string nm = e->d_name;
        if (nm == "." || nm == "..") continue;
        std::string full = dir + "/" + nm;
        struct stat st;
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) walk(full, out);
        else if (nm.size() > 6 && nm.compare(nm.size() - 6, 6, ".class") == 0)
            out.push_back(full);
    }
    closedir(d);
}

void VM::loadTree(const std::string& root) {
    std::vector<std::string> files;
    walk(root, files);
    for (const auto& fp : files) {
        std::vector<Module> mods;
        try {
            loadFile(fp, mods);
        } catch (const std::exception&) {
            continue;                       // FLZD-packed or malformed: skip
        }
        for (auto& m : mods) {
            auto c = std::make_unique<Class>();
            c->name = m.name;
            c->mod = std::move(m);
            classes[c->name] = std::move(c);
        }
    }
}

Class* VM::find(const std::string& n) {
    auto it = classes.find(n);
    return it == classes.end() ? nullptr : it->second.get();
}

void VM::buildLayout(Class* c) {
    if (!c->fieldOrder.empty() || c->initialised) return;
    if (c->super) {
        buildLayout(c->super);
        c->fieldOrder = c->super->fieldOrder;
        c->fieldSlot  = c->super->fieldSlot;
        c->fieldPrim  = c->super->fieldPrim;
    }
    for (const auto& f : c->mod.fields) {
        if (f.isStatic) continue;
        const std::string* nm = c->mod.str(f.name);
        if (!nm) continue;
        if (c->fieldSlot.count(*nm)) continue;     // shadowing: keep the base slot
        c->fieldSlot[*nm] = static_cast<int>(c->fieldOrder.size());
        c->fieldOrder.push_back(*nm);
        const std::string d = c->mod.cname(f.desc);
        c->fieldPrim.push_back(d == "I" ? 'I' : (d == "F" ? 'F' : 0));
    }
    if (c->fieldPrim.size() < c->fieldOrder.size())
        c->fieldPrim.resize(c->fieldOrder.size(), 0);
}

void VM::link() {
    for (auto& kv : classes) {
        Class* c = kv.second.get();
        if (!c->mod.super.empty()) c->super = find(c->mod.super);
    }
    for (auto& kv : classes) buildLayout(kv.second.get());
    for (auto& kv : classes) {
        Class* c = kv.second.get();
        for (const auto& md : c->mod.methods) {
            const std::string* nm = c->mod.str(md.name);
            const std::string* ds = c->mod.str(md.desc);
            if (!nm || !ds) continue;
            Method m;
            m.mod = &c->mod;
            m.owner = c;
            m.name = *nm;
            m.desc = *ds;
            m.tree = md.tree;
            m.nlocals = md.nlocals;
            m.isStatic = md.isStatic;
            m.isNative = md.isNative();
            c->methods.push_back(m);
        }
    }
}

Method* VM::resolve(Class* c, const std::string& name, const std::string& desc) {
    for (Class* k = c; k; k = k->super)
        for (auto& m : k->methods)
            if (m.name == name && m.desc == desc) return &m;
    return nullptr;
}

static size_t descArgc(const std::string& d) {
    size_t n = 0, i = 0;
    if (i < d.size() && d[i] == '(') i++;
    while (i < d.size() && d[i] != ')') {
        while (i < d.size() && d[i] == '[') i++;
        if (i < d.size() && d[i] == 'L') { while (i < d.size() && d[i] != ';') i++; i++; }
        else i++;
        n++;
    }
    return n;
}

Method* VM::resolveByName(Class* c, const std::string& name, size_t argc) {
    Method* loose = nullptr;
    for (Class* k = c; k; k = k->super)
        for (auto& m : k->methods)
            if (m.name == name) {
                if (descArgc(m.desc) == argc) return &m;
                if (!loose) loose = &m;
            }
    return loose;
}

// Pick among same-arity overloads using the RUNTIME argument types.
//
// A `new` site carries only the type, not the constructor descriptor, so
// arity alone cannot choose between overloads - and 11 classes in the corpus
// have same-arity <init> overloads, including Vector3 and Ypr, which each
// have two single-argument forms taking each other. Resolving by arity picked
// whichever came first and silently built the wrong object.
//
// Scoring, highest wins: an exact class match beats a subclass match, which
// beats a plain "both are objects"; primitives match their own kind, and
// Int/Flt are interchangeable at a small penalty because this dialect passes
// integer literals to float parameters constantly.
static std::vector<std::string> descParams(const std::string& d) {
    std::vector<std::string> out;
    size_t i = d.find('(');
    if (i == std::string::npos) return out;
    size_t end = d.find(')', i);
    if (end == std::string::npos) end = d.size();
    for (++i; i < end; ) {
        size_t st = i;
        while (i < end && d[i] == '[') i++;
        if (i < end && d[i] == 'L') {
            size_t sc = d.find(';', i);
            i = (sc == std::string::npos || sc >= end) ? end : sc + 1;
        } else if (i < end) {
            i++;
        }
        out.push_back(d.substr(st, i - st));
    }
    return out;
}

int VM::scoreArg(const std::string& param, const Value& v) {
    const bool isObjParam = !param.empty() && (param[0] == 'L' || param[0] == '[');
    if (isObjParam) {
        std::string want = param;
        if (want[0] == 'L' && want.back() == ';') want = want.substr(1, want.size() - 2);
        if (v.t == VT::Nil) return 1;                 // null fits any reference
        if (v.t == VT::Str) return want == "java.lang.String" ? 10 : -100;
        if (v.t == VT::Arr) return param[0] == '[' ? 8 : -100;
        if (v.t != VT::Obj || !v.o || !v.o->cls) return -100;
        if (v.o->cls->name == want) return 10;        // exact
        if (isSubclassOf(v.o->cls, want)) return 6;   // derived
        return -100;
    }
    switch (param.empty() ? '?' : param[0]) {
        case 'F': return v.t == VT::Flt ? 10 : (v.t == VT::Int ? 5 : -100);
        case 'I': return v.t == VT::Int ? 10 : (v.t == VT::Flt ? 5 : -100);
        default:  return 0;
    }
}

Method* VM::resolveByArgs(Class* c, const std::string& name,
                          const std::vector<Value>& args) {
    Method* best = nullptr;
    int bestScore = -1000000;
    int candidates = 0;
    // A CONSTRUCTOR belongs to its own class and is never inherited. Walking
    // the chain for one picks whichever ancestor's <init> happens to score
    // best on the argument types, and the descriptors in this corpus are not
    // reliable enough for that to be safe: java.game.Init - the engine's boot
    // class, which creates the controllers and then GameLogic - declares
    //     Init.<init>(I)
    // yet passes that argument straight to
    //     Input.initControllers(GameRef, String)
    // so the real argument is an object. java.lang.GameType descends from
    // java.util.resource.ResourceRef, whose <init>(ResourceRef) takes one
    // object and therefore scored higher - so `new Init(world)` ran
    // ResourceRef's constructor instead, the game never booted, and the
    // player never got a controller.
    // A CONSTRUCTOR is preferred from the class's OWN declarations, and the
    // chain is only walked when the class declares none. Walking the chain
    // unconditionally picks whichever ancestor's <init> scores best on the
    // argument types, and the descriptors in this corpus are not reliable
    // enough for that: java.game.Init - the engine's boot class, which builds
    // the controllers and then GameLogic - declares
    //     Init.<init>(I)
    // yet passes that argument straight to
    //     Input.initControllers(GameRef, String)
    // so the real argument is an object, and java.lang.GameType descends from
    // java.util.resource.ResourceRef, whose <init>(ResourceRef) takes one
    // object and therefore scored higher. `new Init(world)` ran ResourceRef's
    // constructor instead and the game never booted.
    //
    // Refusing the chain outright is wrong too: a class that declares no
    // constructor of its own does inherit one, and several on the
    // RaceSetup path do.
    static const bool kNoCtorOwn = getenv("SLRR_NO_CTOR_OWN") != nullptr;
    bool ctor = (name == "<init>") && !kNoCtorOwn;
    if (ctor) {
        bool declaresOwn = false;
        for (const auto& m : c->methods)
            if (m.name == name && descArgc(m.desc) == args.size()) {
                declaresOwn = true;
                break;
            }
        if (!declaresOwn) ctor = false;        // inherit one
    }
    for (Class* k = c; k; k = k->super) {
        for (auto& m : k->methods) {
            if (m.name != name) continue;
            if (descArgc(m.desc) != args.size()) continue;
            candidates++;
            if (!m.paramsReady) { m.params = descParams(m.desc);
                                  m.paramsReady = true; }
            const std::vector<std::string>& ps = m.params;
            int score = 0;
            for (size_t i = 0; i < args.size() && i < ps.size(); i++)
                score += scoreArg(ps[i], args[i]);
            if (score > bestScore) { bestScore = score; best = &m; }
        }
        if (ctor) break;                   // own class only
    }
    if (candidates == 0 && !ctor) return resolveByName(c, name, args.size());
    return best;
}

bool VM::isSubclassOf(Class* c, const std::string& name) {
    for (Class* k = c; k; k = k->super) {
        if (k->name == name) return true;
        for (const auto& i : k->mod.ifaces) if (i == name) return true;
    }
    return false;
}

static std::string stripDesc(const std::string& d) {
    if (d.size() > 2 && d.front() == 'L' && d.back() == ';')
        return d.substr(1, d.size() - 2);
    return d;
}

Obj* VM::alloc(Class* c) {
    gcAllocated++;
    heap.push_back(std::make_unique<Obj>());
    Obj* o = heap.back().get();
    o->cls = c;
    o->fields.assign(c->fieldOrder.size(), Value::nil());
    // Primitives start at zero (see Class::fieldPrim).
    static const bool kNoPrim = getenv("SLRR_NO_PRIMZERO") != nullptr;
    for (size_t i = 0; !kNoPrim && i < o->fields.size()
                       && i < c->fieldPrim.size(); i++) {
        if (c->fieldPrim[i] == 'I') o->fields[i] = Value::ofInt(0);
        else if (c->fieldPrim[i] == 'F') o->fields[i] = Value::ofFlt(0.f);
    }
    return o;
}

Arr* VM::allocArr(const std::string& elem, size_t n) {
    gcAllocated++;
    auto up = std::make_unique<Arr>();
    up->elem = elem;
    // Default-initialised: nil for reference elements, which is what a script
    // reading an unassigned slot should see. Numeric arrays are zeroed by the
    // same token because Value defaults to Nil and asI()/asF() read 0 from it.
    up->v.assign(n, Value::nil());
    Arr* a = up.get();
    arrheap.push_back(std::move(up));
    return a;
}

// ------------------------------------------------------- initialisers

void VM::runFieldInit(Class* c, Obj* o) {
    if (c->super) runFieldInit(c->super, o);
    for (const auto& f : c->mod.fields) {
        if (f.isStatic || f.init == NOTREE) continue;
        if (f.init >= c->mod.trees.size()) continue;
        const std::string* nm = c->mod.str(f.name);
        if (!nm) continue;
        auto slotIt = c->fieldSlot.find(*nm);
        if (slotIt == c->fieldSlot.end()) continue;
        InitTarget tgt;
        tgt.obj = o;
        tgt.slot = slotIt->second;
        std::vector<Value> locals(4);
        exec(c->mod, c->mod.trees[f.init], Value::ofObj(o), c, locals, &tgt);
    }
}

void VM::runStaticInit(Class* c) {
    if (c->initialised) return;
    c->initialised = true;
    if (c->super) runStaticInit(c->super);
    for (const auto& f : c->mod.fields) {
        if (!f.isStatic) continue;
        const std::string* nm = c->mod.str(f.name);
        if (!nm) continue;
        c->statics[*nm] = Value::nil();
        // A static primitive starts at zero, as an instance one does:
        // Config.gpsMode has no initialiser and Track.animate tests it
        // against 0 to decide where the GPS camera goes.
        if (const std::string* ds = c->mod.str(f.desc)) {
            if (*ds == "I") c->statics[*nm] = Value::ofInt(0);
            else if (*ds == "F") c->statics[*nm] = Value::ofFlt(0.f);
        }
        if (f.init == NOTREE || f.init >= c->mod.trees.size()) continue;
        InitTarget tgt;
        tgt.cls = c;
        tgt.name = nm;
        std::vector<Value> locals(4);
        exec(c->mod, c->mod.trees[f.init], Value::nil(), c, locals, &tgt);
    }
}

// ------------------------------------------------------------ invocation

Value VM::callNative(const std::string& key, Value self,
                     std::vector<Value>& args) {
    auto it = natives.find(key);
    if (it == natives.end()) return Value::nil();
    return it->second(*this, self, args);
}

static std::string originOf(const char* file, int line) {
    std::string f = file ? file : "?";
    const size_t sl = f.find_last_of("/\\");
    if (sl != std::string::npos) f = f.substr(sl + 1);
    return f + ":" + std::to_string(line);
}

void VM::registerNative(const std::string& key, NativeFn fn, const char* file, int line) {
    natives[key] = std::move(fn);
    stubs.erase(key);
    nativeOrigin[key] = originOf(file, line);
}

void VM::chainNative(const std::string& key, NativeFn fn, const char* file, int line) {
    auto it = natives.find(key);
    if (it == natives.end()) { registerNative(key, std::move(fn), file, line); return; }
    nativeOrigin[key] += "+" + originOf(file, line);
    NativeFn prev = it->second;
    NativeFn hook = std::move(fn);
    natives[key] = [hook, prev](VM& v, Value self, std::vector<Value>& a) {
        hook(v, self, a);
        return prev(v, self, a);
    };
    stubs.erase(key);
}

void VM::registerStub(const std::string& key, Value def, const char* file, int line) {
    natives[key] = [def](VM&, Value, std::vector<Value>&) { return def; };
    stubs.insert(key);
    nativeOrigin[key] = originOf(file, line);
}

// The run's stub traffic, worst first. This is how the remaining nil stubs
// get prioritised: a stub nothing calls is paperwork, a stub a race hits
// every frame is a bug. vm.cpp already counts them into stubHits whenever a
// resolved native method carries a stub key.
void VM::dumpStubHits() const {
    if (stubHits.empty()) { std::printf("no stub was hit\n"); return; }
    std::vector<std::pair<int, std::string>> v;
    for (auto& kv : stubHits) v.push_back({kv.second, kv.first});
    std::sort(v.rbegin(), v.rend());
    std::printf("stubs hit (%zu distinct):\n", v.size());
    for (auto& e : v)
        std::printf("  %8d  %s\n", e.first, e.second.c_str());
}

namespace {
struct DepthGuard {
    int& d;
    explicit DepthGuard(int& v) : d(v) { d++; }
    ~DepthGuard() { d--; }
};
}

static thread_local std::vector<Obj*> gSaveSeen;
static thread_local int gSaveDepth = 0;
bool partSaveActive() { return gSaveDepth > 0; }
bool partSaveSeen(Obj* part) {
    for (Obj* o : gSaveSeen) if (o == part) return true;
    return false;
}

Value VM::invoke(Method* m, Value self, std::vector<Value>& args) {
    if (!m) return Value::nil();
    GcFrame gcArgs(&args);
    if (self.t == VT::Obj && self.o && self.o->dead) gcDeadTouch(m->name.c_str(), self.o);
    // An instance method on a NULL receiver. The body used to run anyway with
    // self = nil, so every field read came back nil and every field write went
    // nowhere. java.util.Vector is where that turns fatal:
    //     while (!player.decals.isEmpty()) { ... decals.removeElementAt(0); }
    // with decals null, isEmpty() returned nil (falsey, so the loop ran),
    // elementCount-- wrote nothing, and GameLogic.erase() - the first thing
    // loadDefaults does - spun for ever. Declining the call makes it a no-op
    // returning null, which is as close to the engine's fault as a host that
    // must keep running can get, and the count makes it visible.
    // A string or an array is a perfectly good receiver - java.lang.String's
    // own token(int) is a script method called on one - so only Nil counts as
    // "no receiver" here.
    if (!m->isStatic && m->tree != NOTREE && self.t != VT::Obj
        && self.t != VT::Str && self.t != VT::Arr) {
        nilRecv[(m->owner ? m->owner->name : std::string("?")) + "." + m->name
                + m->desc]++;
        return Value::nil();
    }
    // Arguments take the parameter's declared type, as stores do: the
    // compiler converts nothing at a call either. GameLogic's refresher
    // hands Text.changeText(String) the int `day`, and Racer arithmetic
    // passes floats to int parameters.
    {
        if (!m->paramsReady) { m->params = descParams(m->desc); m->paramsReady = true; }
        const std::vector<std::string>& ps = m->params;
        for (size_t i = 0; i < args.size() && i < ps.size(); i++) {
            if (ps[i].empty()) continue;
            Value& a = args[i];
            const char t0 = ps[i][0];
            if ((t0 == 'I' || t0 == 'Z' || t0 == 'B' || t0 == 'C' || t0 == 'S')
                && a.t == VT::Flt) {
                a = Value::ofInt((int32_t)a.f);
            } else if (t0 == 'F' && a.t == VT::Int) {
                a = Value::ofFlt((float)a.i);
            } else if (ps[i] == "Ljava.lang.String;" && (a.t == VT::Int || a.t == VT::Flt)) {
                a = Value::ofStr(intern(a.t == VT::Int ? std::to_string(a.i)
                                                       : std::to_string(a.f)));
            }
        }
    }
    DepthGuard guard(callDepth);
    if (callDepth > maxDepth) {
        if (!depthHit) {
            depthHit = true;
            std::fprintf(stderr, "call depth %d exceeded at %s.%s%s\n",
                         maxDepth, m->owner ? m->owner->name.c_str() : "?",
                         m->name.c_str(), m->desc.c_str());
            if (traceCalls) {
                const size_t n = callStack.size();
                const size_t show = n < 40 ? n : 40;
                for (size_t i = n - show; i < n; i++)
                    std::fprintf(stderr, "  [%zu] %s\n", i, callStack[i].c_str());
            }
        }
        return Value::nil();
    }
    if (callHook) {
        Value r;
        if (callHook(m, self, args, r)) return r;
    }
    {
        static const char* ml = getenv("SLRR_METHOD_LOG");
        if (ml && m->name.find(ml) != std::string::npos)
            std::fprintf(stderr, "[call] %s.%s self %p\n", m->owner ? m->owner->name.c_str() : "?",
                         m->name.c_str(), (void*)(self.t == VT::Obj ? self.o : nullptr));
    }
    if (traceCalls) {
        callStack.push_back((m->owner ? m->owner->name : std::string("?")) + "." +
                            m->name + m->desc);
    }
    // Part.fillDynoData fans out over a part's slots and recurses into what
    // is fitted there, skipping only the slot it came in by. That terminates
    // on the engine's part TREE; the host answers partOnSlot across the car
    // (a brake finds its wheel, the wheel its chassis, the chassis the brake
    // again), so a part already being walked is not walked a second time.
    if (m->dynoWalk < 0)
        m->dynoWalk = (m->name == "fillDynoData" && m->owner && m->owner->name == "java.game.parts.Part") ? 1 : 0;
    thread_local std::vector<Obj*> dynoStack;
    struct DynoPop { std::vector<Obj*>* s; ~DynoPop() { if (s) s->pop_back(); } } dynoPop{nullptr};
    if (m->dynoWalk == 1 && self.t == VT::Obj && self.o) {
        for (Obj* o : dynoStack) if (o == self.o) return Value::nil();
        dynoStack.push_back(self.o);
        dynoPop.s = &dynoStack;
    }
    // Part.save writes a TREE: each part, then whatever is on each of its
    // slots but the one it hangs by. The host answers partOnSlot across the
    // whole car, so the same part is reachable by more than one road (a hub
    // from the suspension and from the brake). Each part is written once,
    // by whoever reaches it first; later roads to it see an empty slot.
    if (m->saveWalk < 0)
        m->saveWalk = (m->name == "save" && m->owner && m->owner->name == "java.game.parts.Part") ? 1 : 0;
    struct SavePop { bool on; ~SavePop() { if (on && --gSaveDepth == 0) gSaveSeen.clear(); } } savePop{false};
    if (m->saveWalk == 1 && self.t == VT::Obj && self.o) {
        gSaveDepth++;
        savePop.on = true;
        gSaveSeen.push_back(self.o);
    }
    // SLRR_DEPTH_DUMP=N: print this thread's script stack once when it
    // first reaches N calls deep (a runaway recursion, without the cost of
    // SLRR_CALL_TRACE over the whole run).
    static const int depthDump = getenv("SLRR_DEPTH_DUMP") ? atoi(getenv("SLRR_DEPTH_DUMP")) : 0;
    // SLRR_SPIN_DUMP=N: once a thread has made N million calls, print its
    // stack - a script loop that never yields shows up as a frozen game.
    static const long spinDump = getenv("SLRR_SPIN_DUMP") ? atol(getenv("SLRR_SPIN_DUMP")) * 1000000L : 0;
    thread_local std::vector<Method*> mstack;
    if (spinDump && !depthDump) {
        thread_local long calls = 0;
        thread_local int dumps = 0;
        mstack.push_back(m);
        if (++calls >= spinDump && dumps < 3) {
            calls = 0; dumps++;
            std::fprintf(stderr, "[spin] thread stack after %ld calls:\n", spinDump);
            for (size_t i = 0; i < mstack.size(); i++)
                std::fprintf(stderr, "  [spin %zu] %s.%s%s\n", i,
                             mstack[i]->owner ? mstack[i]->owner->name.c_str() : "?", mstack[i]->name.c_str(), mstack[i]->desc.c_str());
        }
    }
    if (depthDump) {
        mstack.push_back(m);
        static bool dumped = false;
        if (!dumped && (int)mstack.size() >= depthDump) {
            dumped = true;
            for (size_t i = 0; i < mstack.size(); i++)
                std::fprintf(stderr, "  [depth %zu] %s.%s\n", i,
                             mstack[i]->owner ? mstack[i]->owner->name.c_str() : "?", mstack[i]->name.c_str());
        }
    }
    struct Pop {
        VM* vm;
        ~Pop() {
            if (vm->traceCalls && !vm->callStack.empty()) vm->callStack.pop_back();
            if ((depthDump || spinDump) && !mstack.empty()) mstack.pop_back();
        }
    } pop{this};
    if (m->isNative) {
        if (!m->nativeLooked) {
            m->nativeLooked = true;
            std::string key = m->owner->name + "." + m->name + m->desc;
            auto it = natives.find(key);
            if (it == natives.end()) {
                key = m->name + m->desc;              // name+descriptor fallback
                it = natives.find(key);
            }
            if (it == natives.end()) m->nativeMissing = true;
            else {
                m->nativeFn = &it->second;
                if (!stubs.empty() && stubs.count(it->first))
                    m->nativeStubKey = it->first;
            }
        }
        if (getenv("SLRR_NATTRACE")
            && m->name == std::string(getenv("SLRR_NATTRACE")))
            std::fprintf(stderr, "[nat] %s.%s%s looked=%d missing=%d stub=%s"
                         " fn=%p\n", m->owner->name.c_str(), m->name.c_str(),
                         m->desc.c_str(), (int)m->nativeLooked,
                         (int)m->nativeMissing, m->nativeStubKey.c_str(),
                         m->nativeFn);
        if (m->nativeMissing) {
            missing[m->owner->name + "." + m->name + m->desc]++;
            return Value::nil();
        }
        if (!m->nativeStubKey.empty()) stubHits[m->nativeStubKey]++;
        return (*static_cast<const NativeFn*>(m->nativeFn))(*this, self, args);
    }
    if (m->tree == NOTREE || m->tree >= m->mod->trees.size()) return Value::nil();
    struct OpTrace {
        VM* vm; bool on = false;
        ~OpTrace() { if (on) vm->opTraceFrame--; }
    } ot{this};
    if (!opTraceMatch.empty()) {
        const std::string q = (m->owner ? m->owner->name : std::string("?")) +
                              "." + m->name + m->desc;
        if (q.find(opTraceMatch) != std::string::npos) {
            ot.on = true; opTraceFrame++; opTraceDepth = callDepth;
            std::printf("== op trace enter %s\n", q.c_str());
        }
    }
    size_t nl = m->nlocals < 4 ? 8 : m->nlocals + 4;
    if (nl < args.size() + 2) nl = args.size() + 2;
    std::vector<Value> locals(nl);
    // Arguments occupy consecutive locals in REVERSE order - the first
    // argument sits at the HIGHEST index - and `this` takes local 0 only when
    // there is one. So an instance method puts arguments in 1..n and a static
    // method in 0..n-1.
    //
    // The static case was wrong until now: every static method received its
    // arguments one slot too high and read `self` (nil) as its first
    // parameter. It survived because --validate exercises instance methods
    // (TyreCalculations.setVars, .sqrt), so nothing covered the other shape.
    // Caught by running GameLogic.spendTime, whose `time += dt` silently added
    // nil and left game time at zero.
    //
    // Evidence, from the shipped sources against their trees:
    //   spendTime(float dt)          nlocals 1, body loads local 0  -> dt
    //   setTimerText(Text day,       loads 0 then 1 for
    //                Text hour)      `timeTxt = hour; dayTxt = day;`
    //                                -> hour at 0, day at 1 (reversed)
    //   canChallenge(Racer a,        nlocals 3, `a.prestige + limit
    //                Racer b)         >= b.prestige` loads 1, 2, 0
    //                                -> a at 1, b at 0, limit at 2
    const size_t n = args.size();
    const size_t base = m->isStatic ? 0 : 1;
    if (!m->isStatic) locals[0] = self;
    for (size_t k = 0; k < n; k++) locals[base + n - 1 - k] = args[k];
    methodStack.push_back(m);
    struct MPop { std::vector<const Method*>& v; ~MPop() { v.pop_back(); } } mpop{methodStack};
    return exec(*m->mod, m->mod->trees[m->tree], self, m->owner, locals);
}

// ------------------------------------------------------------ interpreter

namespace {
struct Ret { bool set = false; Value v; };

// A reference type, for the purposes of == and !=. Numbers compare by value;
// everything else compares by identity, as Java does.
bool isRef(const Value& v) {
    return v.t == VT::Obj || v.t == VT::Arr || v.t == VT::Cls
        || v.t == VT::Str || v.t == VT::Nil;
}
bool sameRef(const Value& a, const Value& b) {
    // nil equals nil, and equals nothing else.
    const bool an = (a.t == VT::Nil) || (a.t == VT::Obj && !a.o)
                 || (a.t == VT::Arr && !a.a) || (a.t == VT::Cls && !a.c)
                 || (a.t == VT::Str && !a.s);
    const bool bn = (b.t == VT::Nil) || (b.t == VT::Obj && !b.o)
                 || (b.t == VT::Arr && !b.a) || (b.t == VT::Cls && !b.c)
                 || (b.t == VT::Str && !b.s);
    if (an || bn) return an && bn;
    if (a.t != b.t) return false;
    switch (a.t) {
    case VT::Obj: return a.o == b.o;
    case VT::Arr: return a.a == b.a;
    case VT::Cls: return a.c == b.c;
    // Strings are interned by the VM, so pointer identity is the same test
    // the engine's own string table would make.
    case VT::Str: return a.s == b.s || (a.s && b.s && *a.s == *b.s);
    default:      return false;
    }
}
}

Value VM::exec(const Module& mod, const Tree& t, Value self, Class* owner,
               std::vector<Value>& locals, const InitTarget* init) {
    std::vector<Value> st;
    st.reserve(64);
    GcFrame gcFrame(&locals, &st);
    const auto& N = t.nodes;
    Ret ret;
    size_t pc = 0;
    // Argument counts nest: `x.getInfo(GameType.GII_SIZE)` where x is
    // `getPart()` emits getInfo's `argc 1`, then getPart's `argc 0`, then
    // getPart's call, then getInfo's. One slot let the inner count overwrite
    // the outer, so getInfo went out with no arguments and InventoryItem_Part
    // put every slot's camera inside its part.
    std::vector<int> argcStack;
    // 0x11 marks a member access and its immediate says whether a receiver
    // was pushed: 1 = unqualified, i.e. implicit `this`; 2 = qualified, with
    // the receiver (an object or a class ref) on the stack.
    int memberMode = -1;
    // The pc range the current 0x11 member group covers, and so which nodes
    // inside it have a receiver on the stack (every one but the first).
    size_t memberStart = 1, memberEnd = 0;      // empty range
    int32_t lastDecl = 0;
    // Set by 0x04/0x05 and consumed by the jump that follows: +1 for &&,
    // -1 for ||, 0 for an ordinary unconditional jump.
    int shortCircuit = 0;
    // Pending `new` types, innermost last. A stack because news nest.
    std::vector<std::string> newTypes;
    uint32_t pendingMarker = 0;   // 30 new, 31 new[], 32 instanceof, 33 cast
    auto& unknownStore = this->storeForms;

    auto pop = [&]() -> Value {
        if (st.empty()) return Value::nil();
        Value v = st.back(); st.pop_back(); return v;
    };
    // Declared local types, from `decl.local` followed by its `typeref`.
    std::vector<char> localTy(locals.size(), 0);
    auto coerce = [](const Value& v, char ty) -> Value {
        if (ty == 'I' || ty == 'Z' || ty == 'B' || ty == 'C' || ty == 'S' || ty == 'J') {
            if (v.t == VT::Flt) { Value r = Value::ofInt((int32_t)v.f); r.lv = v.lv; return r; }
        } else if (ty == 'F' || ty == 'D') {
            if (v.t == VT::Int) { Value r = Value::ofFlt((float)v.i); r.lv = v.lv; return r; }
        }
        return v;
    };
    // statics need the name, so keep a parallel descriptor
    std::vector<std::pair<Class*, std::string>> staticTargets;
    auto store = [&](const Value& target, const Value& v0) {
        Value v = v0;
        switch (target.lv.k) {
        case LV::Local:
            if ((size_t)target.lv.idx < localTy.size())
                v = coerce(v0, localTy[target.lv.idx]);
            if ((size_t)target.lv.idx < locals.size()) locals[target.lv.idx] = v;
            break;
        case LV::Field:
            v = coerce(v0, target.lv.ty);
            if (target.lv.obj && (size_t)target.lv.idx < target.lv.obj->fields.size())
                target.lv.obj->fields[target.lv.idx] = v;
            {
                // SLRR_FIELD_WATCH=<name>: every store to an instance field
                // of that name, with the method doing it.
                static const char* fw = getenv("SLRR_FIELD_WATCH");
                if (fw && target.lv.obj && target.lv.obj->cls) {
                    auto fs = target.lv.obj->cls->fieldSlot.find(fw);
                    if (fs != target.lv.obj->cls->fieldSlot.end() && (int)fs->second == (int)target.lv.idx)
                        std::fprintf(stderr, "[field] %s.%s = i%d f%g in %s.%s\n", target.lv.obj->cls->name.c_str(), fw,
                                     v.i, v.f, owner ? owner->name.c_str() : "?",
                                     methodStack.empty() ? "?" : methodStack.back()->name.c_str());
                }
            }
            break;
        case LV::Static:
            // Statics need the name, which rides in staticTargets. This
            // wrote under a junk key instead, so every ++/-- on a static was
            // lost: GameLogic.spendTime's `day++` never ran, and the garage
            // stayed on DAY 1 however much time was skipped.
            if (target.lv.cls)
                for (auto it = staticTargets.rbegin(); it != staticTargets.rend(); ++it)
                    if (it->first == target.lv.cls) {
                        it->first->statics[it->second] = coerce(v0, target.lv.ty);
                        break;
                    }
            break;
        case LV::Elem:
            if (target.lv.arr && (size_t)target.lv.idx < target.lv.arr->v.size())
                target.lv.arr->v[target.lv.idx] = v;
            break;
        default: break;
        }
    };

    while (pc < N.size() && !ret.set) {
        const Node& nd = N[pc];
        // A member group covers consecutive pcs, so stepping outside the
        // range it claimed - by falling past its end or by a jump - ends it.
        // Without this the range outlived its group and a later field.ref
        // whose pc happened to fall inside a STALE range popped a value it
        // did not own: RaceSetup.enter's `do { pFinish = ... } while (...)`
        // then read `this.track` as `this`, and re-rolling the finish line
        // grew the evaluation stack until the host ran out of memory.
        if (memberEnd && (pc < memberStart || pc > memberEnd)) {
            memberStart = 1; memberEnd = 0;
        }
        nodesExecuted++;
        if (budget && nodesExecuted > budget) { budgetHit = true; break; }
        static const long long kProgress =
            getenv("SLRR_PROGRESS") ? atoll(getenv("SLRR_PROGRESS")) : 0;
        if (kProgress && nodesExecuted % kProgress == 0) {
            std::printf("[prog] %lld nodes, %s.%s%s pc=%zu depth=%d stack=%zu\n",
                        nodesExecuted, owner ? owner->name.c_str() : "?",
                        methodStack.empty() ? "?"
                            : methodStack.back()->name.c_str(),
                        methodStack.empty() ? ""
                            : methodStack.back()->desc.c_str(),
                        pc, callDepth, st.size());
            std::fflush(stdout);
        }
        if (traceOn() >= 3 || (opTraceFrame > 0 && callDepth == opTraceDepth)) {
            std::printf("    [%4zu] op=%02X imm=%-10u stack=%zu", pc, nd.op, nd.imm, st.size());
            if (!st.empty()) {
                const Value& tv = st.back();
                std::printf("  top: t=%d i=%d f=%g lv=%d", (int)tv.t, tv.i, tv.f, (int)tv.lv.k);
                if (tv.t == VT::Obj)
                    std::printf(" cls=%s", tv.o && tv.o->cls ? tv.o->cls->name.c_str() : "nil");
                if (tv.t == VT::Str && tv.s) std::printf(" str=\"%s\"", tv.s->c_str());
                if (tv.t == VT::Cls) std::printf(" clsref=%s", tv.c ? tv.c->name.c_str() : "?");
            }
            std::printf("\n");
        }
        if (traceOn() == 1) {
            static const uint8_t watch[] = {0x12,0x1A,0x25,0x26,0x17,0x18,0x14,0x15,0x21};
            for (uint8_t w : watch)
                if (w == nd.op) {
                    std::printf("    [%4zu] op=%02X imm=%-6u stack=%zu\n",
                                pc, nd.op, nd.imm, st.size());
                    break;
                }
        }
        switch (nd.op) {

        case 0x01: {                                    // load local
            Value v = (nd.imm < locals.size()) ? locals[nd.imm] : Value::nil();
            v.lv = LV{}; v.lv.k = LV::Local; v.lv.idx = (int32_t)nd.imm;
            st.push_back(v);
            break;
        }
        case 0x02:                                      // declare local
            // Pushes nothing. A declaration with an initialiser is bracketed
            // by 0x2C/0x2D, and 0x2C supplies the lvalue; a bare declaration
            // has no brackets, so pushing here would leak onto the stack.
            lastDecl = (int32_t)nd.imm;
            if (nd.imm < locals.size()) locals[nd.imm] = Value::ofInt(0);
            break;
        case 0x06: {                                    // type reference
            if (pc > 0 && N[pc - 1].op == 0x02 && pendingMarker == 0) {
                const std::string tname = mod.cname(nd.imm);
                if ((size_t)N[pc - 1].imm < localTy.size() && !tname.empty()) {
                    localTy[N[pc - 1].imm] = tname[0];
                    // A declared reference starts null, not 0 (and a float
                    // starts 0.0): the declaration node zeroes it as an int
                    // before its type is known.
                    if ((size_t)N[pc - 1].imm < locals.size()) {
                        if (tname[0] == 'L' || tname[0] == '[')
                            locals[N[pc - 1].imm] = Value::nil();
                        else if (tname[0] == 'F' || tname[0] == 'D')
                            locals[N[pc - 1].imm] = Value::ofFlt(0.f);
                    }
                }
                break;
            }
            if (pendingMarker == 32) {                  // instanceof
                pendingMarker = 0;
                Value v = pop();
                const std::string tn = stripDesc(mod.cname(nd.imm));
                bool yes = (v.t == VT::Obj && v.o && isSubclassOf(v.o->cls, tn));
                st.push_back(Value::ofInt(yes ? 1 : 0));
                break;
            }
            if (pendingMarker == 33) {                  // cast
                pendingMarker = 0;
                // A primitive cast converts. `(int)(fval*0.01) + " km"` read
                // "17000.000000 km" on the car-information page with the
                // cast ignored. Object casts stay a no-op.
                const std::string tn = mod.cname(nd.imm);
                if (!st.empty() && !tn.empty()) {
                    Value& v = st.back();
                    const char c = tn[0];
                    if ((c == 'I' || c == 'S' || c == 'B' || c == 'C' || c == 'J')
                        && v.t == VT::Flt) { Value r = Value::ofInt((int32_t)v.f); r.lv = v.lv; v = r; }
                    else if ((c == 'F' || c == 'D') && v.t == VT::Int) { Value r = Value::ofFlt((float)v.i); r.lv = v.lv; v = r; }
                    else if (c == 'Z' && (v.t == VT::Int || v.t == VT::Flt)) { Value r = Value::ofInt(v.asF() != 0.f ? 1 : 0); r.lv = v.lv; v = r; }
                }
                break;
            }
            if (pendingMarker == 31) {                  // new T[n]
                // Array creation is finished HERE, not by the object-new
                // opcode. The tree for `final static int[] CARCOLORS = new
                // int[21]` is
                //     07/28  0B/21  07/31  06/9  10/0
                // - the length is pushed, 0x07 sel 31 marks new[], this node
                // carries the element type, and 0x10 then stores the result.
                // There is no separate allocation opcode, so nothing used to
                // create the array and the field was left holding the length.
                pendingMarker = 0;
                const Value lenv = pop();
                long long n = lenv.asI();
                if (n < 0) n = 0;
                // A huge length means the length was not what we popped;
                // refuse rather than attempt the allocation.
                if (n > (1 << 22)) { st.push_back(Value::nil()); break; }
                st.push_back(Value::ofArr(
                    allocArr(stripDesc(mod.cname(nd.imm)), (size_t)n)));
                break;
            }
            // `new T(...)` is marked by 0x07 sel 30 then this node, and the
            // allocation happens later at 0x21. Record the type on a STACK,
            // because news nest:
            //     new Rectangle(group, pos, new RectangleTemplate(w, h, t))
            // compiles to  30 typeref Rectangle ... 30 typeref Template ...
            //              argc 3  new   argc 3  new
            // and finding the type by scanning backwards for the nearest
            // typeref gave BOTH allocations the inner one. The outer `new`
            // built a RectangleTemplate and handed it (group, pos, template)
            // - which is how a RectangleTemplate ended up in a ResourceRef
            // parameter, and why every UI panel lost its texture.
            if (pendingMarker == 30) {
                pendingMarker = 0;
                newTypes.push_back(stripDesc(mod.cname(nd.imm)));
            }
            break;                                      // NEW consumes it later
        }
        case 0x03: break;                               // structural
        // 0x04 `andand` and 0x05 `oror` are not markers to step over: they
        // make the jump that FOLLOWS them conditional, which is how the
        // short circuit is expressed. The shape is
        //     <eval a>  04  jump N  <eval b>  op 2   for a && b
        //     <eval a>  05  jump N  <eval b>  op 1   for a || b
        // and N lands just past the right operand. Treating 04/05 as no-ops
        // left the jump unconditional, so the right operand was ALWAYS
        // skipped and every `a && b` in the corpus evaluated to a, every
        // `a || b` to a. It survived wherever the left operand happened to
        // decide the answer. Valocity.enter is where it showed: the demo's
        //     if (hour > 4 && hour < 22)
        // became `hour > 4`, so the city ran its daytime traffic at 23:00.
        //
        // The value stays on the stack either way - short-circuiting yields
        // the left operand as the result, and falling through leaves it for
        // the combining op 1 / op 2 to consume.
        case 0x04: shortCircuit = +1; break;            // && : jump if false
        case 0x05: shortCircuit = -1; break;            // || : jump if true
        // (SLRR_NO_SHORTCIRCUIT restores the old always-skip behaviour, for
        // bisecting what a corrected condition changed.)

        case 0x07: {                                    // operator / prefix marker
            uint32_t sel = nd.imm;
            // 0-22 are the operators. Everything above is a marker or a unary
            // form and must NOT fall into the binary path, which would pop two
            // values where only one exists.
            //   23-26  increment/decrement forms (value passes through)
            //   27     type coercion, emitted after a call or before a concat
            //   28     literal follows        30  new object follows
            //   31     new array follows      33  cast follows
            //   32, 35 rare, unidentified
            if (sel >= 30 && sel <= 33) { pendingMarker = sel; break; }
            // 35 is assignment used as an EXPRESSION - the chained form. The
            // statement form is op 0x08 sel 35, which discards; this one
            // leaves the value on the stack so the next assignment can take
            // it. Cars write their running gear that way:
            //     stock_parts_list_RGear_shocks[1] =
            //     stock_parts_list_RGear_shocks[0] = <rid>;
            // which compiles to  V L1 op35 L0 assign35. Skipping op35 left L1
            // on the stack, so `assign35` stored the lvalue L1 into L0 and the
            // real value was never stored at all. Every car's shocks, springs
            // and brake discs came out as four zeroes, which is why every hub
            // in the game was bare.
            if (sel == 35) {
                Value target = pop();
                Value v = pop();
                if (target.lv.k == LV::Static && target.lv.cls) {
                    for (auto it = staticTargets.rbegin(); it != staticTargets.rend(); ++it)
                        if (it->first == target.lv.cls) {
                            it->first->statics[it->second] = coerce(v, target.lv.ty);
                            break;
                        }
                } else {
                    store(target, v);
                }
                st.push_back(v);
                break;
            }
            static const bool kNoID = getenv("SLRR_NO_INCDEC") != nullptr;
            if (!kNoID && sel >= 23 && sel <= 26) {
                // ++ and -- as an EXPRESSION. These used to pass the value
                // through untouched, which silently broke every idiom that
                // uses the side effect (--opscan 0x07 3 23 26: 118 of them):
                //     osd.buttonCommand[osd.buttons++] = cmd   // one button
                //     delimiters.indexOf(c, progress++)        // never moves
                //     while (x--) { ... }                      // for ever
                //     while (++i < numplayers) { ... }         // for ever
                // The last is GameLogic.<init>, which is why constructing
                // GameLogic to get its `player` exhausted memory instead.
                // The selector numbering follows the statement forms at
                // 0x08: 23 post-increment, 24 post-decrement, 25 and 26 the
                // prefix forms, which differ only in the value yielded.
                Value target = pop();
                const bool up = (sel == 23 || sel == 25);
                const bool post = (sel == 23 || sel == 24);
                Value nv = (target.t == VT::Flt)
                             ? Value::ofFlt(target.asF() + (up ? 1.f : -1.f))
                             : Value::ofInt(target.asI() + (up ? 1 : -1));
                store(target, nv);
                st.push_back(post ? (target.t == VT::Flt
                                       ? Value::ofFlt(target.asF())
                                       : Value::ofInt(target.asI()))
                                  : nv);
                break;
            }
            if (sel >= 23) break;
            if (sel == 20 || sel == 21 || sel == 22) {  // unary
                Value a = pop();
                if (sel == 20) st.push_back(Value::ofInt(~a.asI()));
                else if (sel == 21) st.push_back(Value::ofInt(a.truthy() ? 0 : 1));
                else st.push_back(a.t == VT::Int ? Value::ofInt(-a.i)
                                                 : Value::ofFlt(-a.asF()));
                break;
            }
            if (sel == 0) {                             // ternary select
                Value b = pop(), a = pop(), c = pop();
                st.push_back(c.truthy() ? a : b);
                break;
            }
            Value b = pop(), a = pop();
            bool fp = (a.t == VT::Flt || b.t == VT::Flt);
            switch (sel) {
            case 1:  st.push_back(Value::ofInt(a.truthy() || b.truthy())); break;
            case 2:  st.push_back(Value::ofInt(a.truthy() && b.truthy())); break;
            case 3:  st.push_back(Value::ofInt(a.asI() | b.asI())); break;
            case 4:  st.push_back(Value::ofInt(a.asI() ^ b.asI())); break;
            case 5:  st.push_back(Value::ofInt(a.asI() & b.asI())); break;
            // == and != on REFERENCES compare identity, not Value::i - which
            // is 0 for every object, so `a != b` on two objects was always
            // false and `a == b` always true. It never showed while 0x04/0x05
            // were treated as no-ops, because the right-hand side of every
            // && and || was skipped and these comparisons are nearly always
            // the right-hand side. RectangleTemplate is the plain case:
            //     if (type != null && type != Osd.RRT_NONE)
            // decided every UI panel's template, and with a broken != it
            // threw the template away and drew the options menu with no
            // panels at all.
            // A resource literal against a plain int: ResourceRef.id()
            // answers the FULL id (pack << 16 | entry), while a Rid's asI()
            // is the entry alone, so `charset_ref.id() == RID_SLII11` -
            // Text.getFontSize's whole table - never matched, every font
            // fell to the default 20 px, and every OSD line was spaced as if
            // the text were twice its size.
            case 6: case 7:
                if ((a.t == VT::Rid) != (b.t == VT::Rid) && !isRef(a) && !isRef(b)
                    && (a.t == VT::Int || b.t == VT::Int)) {
                    const Value& r = a.t == VT::Rid ? a : b;
                    const Value& n = a.t == VT::Rid ? b : a;
                    const uint32_t full = (r.ridPack << 16) | (r.ridId & 0xFFFFu);
                    const bool eq = (uint32_t)n.i == full || (uint32_t)n.i == r.ridId;
                    st.push_back(Value::ofInt(sel == 7 ? eq : !eq));
                    break;
                }
                if (sel == 7) goto cmpEq;
                st.push_back(Value::ofInt(isRef(a) || isRef(b)
                                                  ? !sameRef(a, b)
                                                  : (fp ? (a.asF() != b.asF())
                                                        : (a.asI() != b.asI())))); break;
                break;
            cmpEq:   st.push_back(Value::ofInt(isRef(a) || isRef(b)
                                                  ? sameRef(a, b)
                                                  : (fp ? (a.asF() == b.asF())
                                                        : (a.asI() == b.asI())))); break;
            case 8:  st.push_back(Value::ofInt(a.asF() >= b.asF())); break;
            case 9:  st.push_back(Value::ofInt(a.asF() <= b.asF())); break;
            case 10: st.push_back(Value::ofInt(a.asF() >  b.asF())); break;
            case 11: st.push_back(Value::ofInt(a.asF() <  b.asF())); break;
            case 12: st.push_back(Value::ofInt((int32_t)((uint32_t)a.asI() >> (b.asI() & 31)))); break;
            case 13: st.push_back(Value::ofInt(a.asI() >> (b.asI() & 31))); break;
            case 14: st.push_back(Value::ofInt(a.asI() << (b.asI() & 31))); break;
            case 15:
                if (ridOffset(a, b, -1, st)) break;
                st.push_back(fp ? Value::ofFlt(a.asF() - b.asF())
                                     : Value::ofInt(a.asI() - b.asI())); break;
            case 16:
                if (ridOffset(a, b, +1, st)) break;
                if (a.t == VT::Str || b.t == VT::Str) {
                    // A null String concatenates as nothing: Mechanic builds
                    // `String flags; flags = flags + "T";` and the shipped
                    // build prints "[T]", not "[0T]" or "[nullT]".
                    auto side = [](const Value& x) -> std::string {
                        if (x.t == VT::Str) return x.s ? *x.s : std::string();
                        if (x.t == VT::Nil) return std::string();
                        if (x.t == VT::Flt) return std::to_string(x.f);
                        return std::to_string(x.asI());
                    };
                    std::string l = side(a), r = side(b);
                    st.push_back(Value::ofStr(intern(l + r)));
                } else {
                    st.push_back(fp ? Value::ofFlt(a.asF() + b.asF())
                                    : Value::ofInt(a.asI() + b.asI()));
                }
                break;
            case 17: st.push_back(fp ? Value::ofFlt(std::fmod(a.asF(), b.asF()))
                                     : Value::ofInt(b.asI() ? a.asI() % b.asI() : 0)); break;
            case 18: st.push_back(fp ? Value::ofFlt(a.asF() / b.asF())
                                     : Value::ofInt(b.asI() ? a.asI() / b.asI() : 0)); break;
            case 19: st.push_back(fp ? Value::ofFlt(a.asF() * b.asF())
                                     : Value::ofInt(a.asI() * b.asI())); break;
            default: st.push_back(Value::nil()); break;
            }
            break;
        }

        case 0x08: {                                    // assignment forms
            uint32_t sel = nd.imm;
            if (sel == 27 || sel == 34) { pop(); break; }       // discard
            Value target = pop();
            if (sel >= 23 && sel <= 26) {                       // ++ and --
                // 23 post-increment, 24 post-decrement (both verified against
                // the ++ and -- loops in Tyre.calcStuffs); 25/26 are the rare
                // prefix forms and differ only in the value yielded, which a
                // statement context discards.
                const bool up = (sel == 23 || sel == 25);
                Value nv = (target.t == VT::Flt)
                             ? Value::ofFlt(target.f + (up ? 1.f : -1.f))
                             : Value::ofInt(target.asI() + (up ? 1 : -1));
                store(target, nv);
                break;
            }
            Value v = pop();
            bool skipStore = false;
            if (sel != 35) {
                // Compound assignment: the selector is 55 - operatorSelector.
                // Verified: *= 36 (op 19), /= 37 (op 18), += 39 (op 16),
                // -= 40 (op 15), in Wheel, Tyre and TyreCalculations, whose
                // sources ship with the game.
                const Value cur = target;
                const bool fp = (cur.t == VT::Flt || v.t == VT::Flt);
                const int op = 55 - (int)sel;
                // Operator numbers confirmed against shipped sources, by
                // finding methods containing exactly one of them:
                //   7  ==   (GameLogic.handleEvent: event == EVENT_TIME)
                //   9  |    (Catalog.decalButtonPressed: DF_MODAL|DF_DEFAULTBG)
                //   10 >    (Catalog.setDecalButtons: max > showDecals+i)
                //   11 <    (Catalog.clearDecalButtons: i < decalButtons.length)
                //   15 -  16 +  17 %  18 /  19 *
                // Note 10 and 11 are comparisons, so the shift cases below
                // (12/13/14) are NOT confirmed - but no shift compound
                // assignment occurs anywhere in the corpus, so nothing reaches
                // them. The selectors that do occur are 23-27, 34-37, 39, 40,
                // 44 and 46.
                switch (op) {
                case 19: v = fp ? Value::ofFlt(cur.asF() * v.asF())
                                : Value::ofInt(cur.asI() * v.asI()); break;
                case 18: v = fp ? Value::ofFlt(cur.asF() / v.asF())
                                : Value::ofInt(v.asI() ? cur.asI() / v.asI() : 0); break;
                case 17: v = fp ? Value::ofFlt(std::fmod(cur.asF(), v.asF()))
                                : Value::ofInt(v.asI() ? cur.asI() % v.asI() : 0); break;
                case 16: { std::vector<Value> t1;
                           // String +=. The MW String.timeToString builds
                           // its result as `String time; time += hour;
                           // time += ":"; ...`, so the target's declared
                           // type decides, not just the operands: an
                           // unassigned String local plus an int is still
                           // string concatenation. Done as integer addition
                           // the clock read "12" for 12:00pm.
                           const char tty = (target.lv.k == LV::Local
                                             && (size_t)target.lv.idx < localTy.size())
                                          ? localTy[target.lv.idx] : target.lv.ty;
                           if (cur.t == VT::Str || v.t == VT::Str || tty == 'L') {
                               auto txt = [](const Value& x) -> std::string {
                                   if (x.t == VT::Str) return x.s ? *x.s : std::string();
                                   if (x.t == VT::Flt) return std::to_string(x.f);
                                   if (x.t == VT::Nil) return std::string();
                                   return std::to_string(x.asI());
                               };
                               v = Value::ofStr(intern(txt(cur) + txt(v)));
                               break;
                           }
                           if (ridOffset(cur, v, +1, t1)) { v = t1.back(); break; }
                           v = fp ? Value::ofFlt(cur.asF() + v.asF())
                                : Value::ofInt(cur.asI() + v.asI()); break; }
                case 15: { std::vector<Value> t1;
                           if (ridOffset(cur, v, -1, t1)) { v = t1.back(); break; }
                           v = fp ? Value::ofFlt(cur.asF() - v.asF())
                                : Value::ofInt(cur.asI() - v.asI()); break; }
                case 14: v = Value::ofInt(cur.asI() << (v.asI() & 31)); break;
                case 13: v = Value::ofInt(cur.asI() >> (v.asI() & 31)); break;
                case 12: v = Value::ofInt((int32_t)((uint32_t)cur.asI() >> (v.asI() & 31))); break;
                case 9:  v = Value::ofInt(cur.asI() | v.asI()); break;   // |=
                default:
                    // Unknown compound form. Recorded rather than guessed:
                    // storing the bare right-hand side would turn `x ?= y`
                    // into `x = y`, which looks plausible and is wrong. The
                    // target is left alone and the selector is reported, so
                    // --scan surfaces it instead of it corrupting a value
                    // silently.
                    //
                    // Still open: selector 44, which 55-sel would make
                    // operator 11 - but 11 is `<`, which has no assignment
                    // form, so that inverse does not hold here. 5 sites, all
                    // in classes whose sources are not shipped
                    // (Garage.enter, LoadingScreen.run, Osd.createHotkey).
                    unknownStore[sel]++;
                    skipStore = true;
                    break;
                }
            }
            if (skipStore) break;
            if (target.lv.k == LV::Static && target.lv.cls) {
                for (auto it = staticTargets.rbegin(); it != staticTargets.rend(); ++it)
                    if (it->first == target.lv.cls) {
                        it->first->statics[it->second] = coerce(v, target.lv.ty);
                        break;
                    }
            } else {
                store(target, v);
            }
            break;
        }

        case 0x09: st.push_back(Value::ofStr(mod.str(nd.imm))); break;
        case 0x0A: { float fv; std::memcpy(&fv, &nd.imm, 4);
                     st.push_back(Value::ofFlt(fv)); break; }
        case 0x0B: st.push_back(Value::ofInt((int32_t)nd.imm)); break;
        case 0x0C: st.push_back(Value::nil()); break;
        case 0x0D: st.push_back(Value::ofInt(nd.imm ? 1 : 0)); break;
        case 0x0E: {                                    // resource literal
            Value v; v.t = VT::Rid;
            if (nd.imm < mod.cons.size() && mod.cons[nd.imm].k == Const::Rid) {
                v.ridPack = mod.cons[nd.imm].a;
                v.ridId   = mod.cons[nd.imm].b;
                v.i = (int32_t)mod.cons[nd.imm].b;
                // The first u32 is an index into THIS module's CONS table, and
                // what it points at is the .rpk path the id belongs to:
                //     Rid a=0x93 b=0x102  ->  cons[0x93] = "cars\racers\Baiern.rpk"
                // So a script-side resource reference is (pack path, entry id),
                // fully determined - no pack guessing, no undecoded half. It
                // reads as a bare number only because the referenced strings
                // happen to cluster near the end of CONS.
                v.s = mod.str(v.ridPack);
                if (getenv("SLRR_RID_TRACE") && v.s)
                    std::printf("[rid] %s: %04x:%04x -> \"%s\"\n",
                                owner ? owner->name.c_str() : "?",
                                v.ridPack, v.ridId, v.s->c_str());
            }
            st.push_back(v);
            break;
        }
        case 0x10: {                                    // field initialiser store
            Value v = pop();
            if (init) {
                if (init->obj && init->slot >= 0
                    && (size_t)init->slot < init->obj->fields.size())
                    init->obj->fields[init->slot] = v;
                else if (init->cls && init->name)
                    init->cls->statics[*init->name] = v;
            }
            break;
        }
        case 0x11:
            // A member-access marker, and its immediate is the NUMBER OF
            // NODES in the chain it opens, not a flag. The group therefore
            // spans pcs [pc+1 .. pc+imm], and that is what says whether a
            // field.ref inside it has a receiver of its own on the stack:
            // the group's FIRST node is either the chain root (an explicit
            // receiver expression - load.local, classref) or the first
            // member of an implicit `this` chain, and every node after it
            // reads a member of whatever the node before it produced.
            //   member 2 / load.local 1 / field.ref ControlSetState.NGROUPS
            //       -> local1 is a receiver and must be consumed
            //   member 2 / field.ref City.trRaceFinish / field.ref Trigger.trigger
            //       -> implicit this; the NEXT field.ref (EVENT_TRIGGER_ON)
            //          falls outside the group and is a bare static read
            memberMode  = (int)nd.imm;
            memberStart = pc + 1;
            memberEnd   = pc + (size_t)nd.imm;
            break;

        case 0x14: {
            // Forward jump. It doubles as the short-circuit branch of && and
            // ||: the 0x04/0x05 node in front of it says which, and the jump
            // is taken only when the left operand already settles the answer
            // - && skips the right operand when the left is false, || when it
            // is true. With no short-circuit pending it is unconditional.
            static const bool kNoSC = getenv("SLRR_NO_SHORTCIRCUIT") != nullptr;
            if (shortCircuit && !kNoSC) {
                const int sc = shortCircuit;
                shortCircuit = 0;
                const bool t = st.empty() ? false : st.back().truthy();
                if (!((sc > 0 && !t) || (sc < 0 && t))) break;
            }
            pc = (size_t)((int64_t)pc + (int32_t)nd.imm);
            continue;
        }
        case 0x16: {
            // Backward branch, taken WHEN THE CONDITION IS TRUE: the `while`
            // of a do-while. All three uses corpus-wide (--opscan 0x16) have
            // a condition immediately in front of them and a negative offset:
            //
            //   GameLogic.<init>   i++ ; numplayers ; op 11   jump.back -80
            //   Valocity.enter     !map.getStartDirection(..)  jump.back -30
            //   RaceSetup.enter    !map.getStartDirection(..)  jump.back -32
            //
            // It used to share 0x14's body, which made it unconditional and
            // turned all three into `while (true)`. Nothing showed it until
            // the demo ran: attract mode picks its finish line with
            //     do { finish = getNearestCross(posStart, 500+rnd*1000); }
            //     while (getStartDirection(posStart, finish) == null);
            // and the host sat in that loop routing the city for ever.
            Value c = pop();
            if (c.truthy()) { pc = (size_t)((int64_t)pc + (int32_t)nd.imm); continue; }
            break;
        }
        case 0x15: {                                    // branch if false
            Value c = pop();
            if (!c.truthy()) { pc = (size_t)((int64_t)pc + (int32_t)nd.imm); continue; }
            break;
        }
        case 0x17: {                                    // switch case test
            // The subject is pushed once and stays; each case pushes its label,
            // then this node compares and jumps to the body on a match.
            Value label = pop();
            Value subj = st.empty() ? Value::nil() : st.back();
            if (subj.asI() == label.asI()) {
                pop();                                  // consume the subject
                pc = (size_t)((int64_t)pc + (int32_t)nd.imm);
                continue;
            }
            break;
        }
        case 0x18:                                      // end of case list
            pop();                                      // discard the subject
            break;

        case 0x19: {                                    // class reference
            if (pendingMarker == 33) {                  // cast: value passes through
                pendingMarker = 0;
                break;
            }
            Class* c = find(mod.cname(nd.imm));
            if (c) runStaticInit(c);
            st.push_back(Value::ofCls(c));
            break;
        }

        case 0x1B: {                                    // resolved field access
            if (nd.imm >= mod.cons.size()) { st.push_back(Value::nil()); break; }
            Module::FieldRef& fr = mod.fieldRefs[nd.imm];
            if (!fr.ready) {
                fr.ready = true;
                const Const& rf = mod.cons[nd.imm];
                if (rf.k == Const::Ref && rf.b < mod.cons.size()
                    && mod.cons[rf.b].k == Const::Nat) {
                    fr.name = mod.str(mod.cons[rf.b].a);
                    if (const std::string* ds = mod.str(mod.cons[rf.b].b))
                        if (!ds->empty()) fr.ty = (*ds)[0];
                    // The constant also names the class the field is DECLARED
                    // on, which settles the receiver exactly.
                    fr.cls = mod.cname(rf.a);
                }
            }
            static const std::string kNoName;
            const std::string& fname = fr.name ? *fr.name : kNoName;
            const std::string& fclass = fr.cls;
            // Who owns this field: a class (a static), `this`, or an object
            // left on the stack.
            //
            // This used to pop ANY object off the stack and treat it as the
            // receiver, which is wrong whenever the thing on the stack is the
            // value being assigned. Osd.<init>(Viewport) is the plain case:
            //     load.local 1            <- the viewport argument
            //     field.ref  Osd.vp       <- the target of the store
            //     assign
            // The field.ref swallowed the viewport as a receiver, looked for
            // "vp" on Viewport, found nothing, and pushed nil - so `this.vp`
            // stayed null, every viewport query off it returned 0, and the
            // UI's whole coordinate system came out NaN.
            //
            // A class reference or an array (for .length) is unambiguously a
            // receiver. Otherwise prefer `this`, then a static of the owning
            // chain, and only then an object on the stack - which is what the
            // separate by-name form (0x1C) is really for.
            Value recv;
            bool haveRecv = false;
            // An array on the stack is a receiver only for `.length`. It is
            // otherwise the VALUE being stored, and popping it was the same
            // mistake as popping an object: `stock_parts_list_E = new int[2]`
            // compiles to the array push followed by the field reference, so
            // the field reference swallowed the array and handed back its
            // length. Every car's stock fitment came out empty because of it.
            if (!st.empty() && st.back().t == VT::Arr && fname == "length") {
                recv = st.back(); st.pop_back(); haveRecv = true;
            } else if (!st.empty() && st.back().t == VT::Cls) {
                recv = st.back(); st.pop_back(); haveRecv = true;
            } else if (!st.empty() && st.back().t == VT::Obj) {
                static const bool kOld = getenv("SLRR_OLD_FIELDRECV") != nullptr;
                if (kOld) { recv = st.back(); st.pop_back(); haveRecv = true; }
                // A STATIC of the named class takes no receiver at all, and
                // must not eat the object under it. GameRef.EVENT_TRIGGER_ON
                // is the case that mattered:
                //     addNotification(trRaceFinish.trigger,
                //                     GameRef.EVENT_TRIGGER_ON, EVENT_SAME,
                //                     null, "event_handlerRaceFinish")
                // pushes the trigger, then reads a static declared on the
                // trigger's OWN class. Matching by declaring class alone made
                // the trigger the receiver, so the static replaced it on the
                // stack, every argument shifted down one, and the call
                // registered a notification on a null target. Nothing in the
                // corpus ever fired a trigger because of it.
                static const bool kNoFcs = getenv("SLRR_NO_FCLASS_STATIC") != nullptr;
                bool fclassStatic = false;
                if (!kNoFcs && !fclass.empty() && !fname.empty()) {
                    if (Class* fc = find(fclass)) {
                        runStaticInit(fc);
                        for (Class* k = fc; k && !fclassStatic; k = k->super)
                            if (k->statics.count(fname)) fclassStatic = true;
                    }
                }
                // The field's declaring class decides. `the_car.model` names
                // Chassis.model, and the object on the stack IS a Chassis, so
                // it is the receiver - even though the part doing the reading
                // has a `model` field of its own and would otherwise win.
                // Conversely `this.vp = viewport` names Osd.vp, and the
                // viewport on the stack is not an Osd, so it stays a value.
                // ... unless the field.ref sits past the first node of a
                // member group, in which case the object below it IS the
                // receiver, written out and then discarded, the way
                //     for (i = 0; i < css.NGROUPS; i++)
                // reads a static through an instance. Leaving it on the stack
                // left `i` unconsumed too, so java.io.Controller.reset grew
                // the evaluation stack by two values per iteration and the
                // host died of std::bad_alloc while the race flag played out.
                if (fclassStatic && pc > memberStart && pc <= memberEnd) {
                    st.pop_back();                 // evaluated for effect
                    haveRecv = false;
                    if (Class* fc = find(fclass)) {
                        runStaticInit(fc);
                        for (Class* k = fc; k; k = k->super) {
                            auto it = k->statics.find(fname);
                            if (it != k->statics.end()) {
                                Value v = it->second;
                                v.lv = LV{}; v.lv.k = LV::Static; v.lv.cls = k;
                                staticTargets.emplace_back(k, fname);
                                st.push_back(v);
                                goto done1B;
                            }
                        }
                    }
                    st.push_back(Value::nil());
                    goto done1B;
                }
                if (!haveRecv && !fclassStatic && !fclass.empty() && st.back().o
                    && st.back().o->cls && isSubclassOf(st.back().o->cls, fclass)) {
                    const bool selfIsToo = self.t == VT::Obj && self.o && self.o->cls
                                         && isSubclassOf(self.o->cls, fclass);
                    if (!selfIsToo || st.back().o != self.o) {
                        recv = st.back(); st.pop_back(); haveRecv = true;
                    }
                }
                const bool selfHas = self.t == VT::Obj && self.o && self.o->cls
                                  && self.o->cls->fieldSlot.count(fname);
                bool ownerStatic = false;
                for (Class* k = owner; k && !ownerStatic; k = k->super)
                    if (k->statics.count(fname)) ownerStatic = true;
                if (!haveRecv && !fclassStatic && !selfHas && !ownerStatic) {
                    recv = st.back(); st.pop_back(); haveRecv = true;
                }
            }
            if (haveRecv && recv.t == VT::Arr) {        // array .length
                st.push_back(Value::ofInt((int32_t)(recv.a ? recv.a->v.size() : 0)));
                break;
            }
            if (haveRecv && recv.t == VT::Cls) {
                Class* c = recv.c;
                // A static read is the first thing that can ask for a class's
                // statics, and nothing ran its initialiser. Config.video_y
                // read as nil, so the UI's
                //     video_y / viewport.getHeight()
                // divided zero by a height and every Y coordinate downstream
                // came out NaN.
                if (c) runStaticInit(c);
                for (Class* k = c; k; k = k->super) {
                    auto it = k->statics.find(fname);
                    if (it != k->statics.end()) {
                        Value v = it->second;
                        v.lv = LV{}; v.lv.k = LV::Static; v.lv.cls = k;
                        staticTargets.emplace_back(k, fname);
                        st.push_back(v);
                        goto done1B;
                    }
                }
                st.push_back(Value::nil());
                goto done1B;
            }
            {
                Obj* o = haveRecv ? recv.o : self.o;
                if (!o) {
                    // may be a static of the owning class
                    if (owner) runStaticInit(owner);
                    for (Class* k = owner; k; k = k->super) {
                        auto it = k->statics.find(fname);
                        if (it != k->statics.end()) {
                            Value v = it->second;
                            v.lv = LV{}; v.lv.k = LV::Static; v.lv.cls = k;
                            staticTargets.emplace_back(k, fname);
                            st.push_back(v);
                            goto done1B;
                        }
                    }
                    st.push_back(Value::nil());
                    goto done1B;
                }
                if (o->dead) gcDeadTouch(fname.c_str(), o);
                auto it = o->cls->fieldSlot.find(fname);
                if (it == o->cls->fieldSlot.end()) {
                    // A static reached THROUGH an instance. The scripts do
                    // this constantly:
                    //     the_car.make == the_car.MAKE_EINVAGEN
                    // where `make` is an instance field of Chassis but
                    // MAKE_EINVAGEN is a static of the same class. Searching
                    // only the OWNER's chain (the engine part) missed it and
                    // pushed nil, so every make/model test in every part's
                    // addStockParts compared against nil and took the else
                    // branch - which is why engine internals, driveshafts,
                    // exhausts and brakes never fitted to anything.
                    //
                    // Order: the receiver's own chain, then the class the
                    // constant says declares the field, then the owner.
                    Class* roots[3] = { o->cls, nullptr, owner };
                    if (!fclass.empty()) roots[1] = find(stripDesc(fclass));
                    for (Class* r : roots) {
                        if (!r) continue;
                        runStaticInit(r);
                        for (Class* k = r; k; k = k->super) {
                            auto s2 = k->statics.find(fname);
                            if (s2 != k->statics.end()) {
                                Value v = s2->second;
                                v.lv = LV{}; v.lv.k = LV::Static; v.lv.cls = k;
                                staticTargets.emplace_back(k, fname);
                                st.push_back(v);
                                goto done1B;
                            }
                        }
                    }
                    st.push_back(Value::nil());
                    goto done1B;
                }
                Value v = o->fields[it->second];
                v.lv = LV{}; v.lv.k = LV::Field; v.lv.obj = o; v.lv.idx = it->second;
                st.push_back(v);
            }
        done1B:
            if (!st.empty() && (st.back().lv.k == LV::Field || st.back().lv.k == LV::Static))
                st.back().lv.ty = fr.ty;
            break;
        }

        case 0x1C: {                                    // field by name, stack receiver
            const std::string* fn = mod.str(nd.imm);
            Value recv = pop();
            if (!fn) { st.push_back(Value::nil()); break; }
            if (recv.t == VT::Arr) {
                st.push_back(Value::ofInt((int32_t)(recv.a ? recv.a->v.size() : 0)));
                break;
            }
            Obj* o = recv.o;
            if (!o) { st.push_back(Value::nil()); break; }
            auto it = o->cls->fieldSlot.find(*fn);
            if (it == o->cls->fieldSlot.end()) {
                // A STATIC read through an instance: the track scripts keep
                // `static String MapName = "Valo City"` and TrackSelect reads
                // `MapBox.elementAt(i).MapName`. Every map came up nameless.
                Value sv = Value::nil();
                for (Class* k = o->cls; k; k = k->super) {
                    runStaticInit(k);
                    auto si = k->statics.find(*fn);
                    if (si != k->statics.end()) { sv = si->second; break; }
                }
                st.push_back(sv);
                break;
            }
            Value v = o->fields[it->second];
            v.lv = LV{}; v.lv.k = LV::Field; v.lv.obj = o; v.lv.idx = it->second;
            st.push_back(v);
            break;
        }

        case 0x20: {                                    // array element
            Value arr = pop(), idx = pop();
            if (arr.t != VT::Arr || !arr.a) { st.push_back(Value::nil()); break; }
            int32_t k = idx.asI();
            if (k < 0 || (size_t)k >= arr.a->v.size()) { st.push_back(Value::nil()); break; }
            Value v = arr.a->v[k];
            v.lv = LV{}; v.lv.k = LV::Elem; v.lv.arr = arr.a; v.lv.idx = k;
            st.push_back(v);
            break;
        }

        case 0x27: argcStack.push_back((int)nd.imm); break;    // argument count
        case 0x24: break;                               // call-group marker

        case 0x21: {                                    // new object
            pendingMarker = 0;
            int argc = 0;
            if (!argcStack.empty()) { argc = argcStack.back(); argcStack.pop_back(); }

            // The type was pushed by the 0x06 that followed this new's
            // marker. Take the innermost one; only fall back to the backward
            // scan if nothing was recorded.
            std::string tn;
            if (!newTypes.empty()) { tn = newTypes.back(); newTypes.pop_back(); }
            else {
                for (size_t j = pc; j-- > 0;)
                    if (N[j].op == 0x06) { tn = mod.cname(N[j].imm); break; }
                tn = stripDesc(tn);
            }

            std::vector<Value> args((size_t)argc);
            for (int k = argc - 1; k >= 0; k--) args[k] = pop();
            Class* c = find(tn);
            if (!c) { st.push_back(Value::nil()); break; }
            runStaticInit(c);
            Obj* o = alloc(c);
            runFieldInit(c, o);
            if (Method* ctor = resolveByArgs(c, "<init>", args))
                invoke(ctor, Value::ofObj(o), args);
            st.push_back(Value::ofObj(o));
            break;
        }

        // 0x22 is this(...), 0x23 is super(...). Both used to go to the
        // SUPERCLASS, so every delegating constructor in the corpus was
        // dropped on the floor: the real work happened in an overload that
        // was never entered, and the object came back half-built with no
        // error anywhere.
        //
        // Which op is which is settled by arity against the class hierarchy,
        // not by guessing:
        //   Osd.<init>()                  0x22 argc 3, and GameType (its
        //                                 super) has only <init>() and
        //                                 <init>(I) -- so the only method it
        //                                 can mean is Osd.<init>(FFI), i.e.
        //                                 this(1.0f, 0.0f, 10).
        //   Text.<init>(..7 args..)       0x22 argc 5; Text extends Object,
        //                                 so again it can only be
        //                                 Text.<init>(..5 args..).
        //   ResourceRef.<init>(I)         0x22 argc 0 then set(id) -- this()
        //                                 reaching the no-arg ctor that calls
        //                                 newNative().
        //   ResourceRef.<init>()          0x23 argc 0 -> super() to Object.
        //   RenderRef.<init>(I)           0x23 argc 1 -> ResourceRef(id).
        // That is what made Text.create() unreachable and left every label
        // the UI toolkit built outside the scene graph.
        case 0x22: case 0x23: {
            int argc = 0;
            if (!argcStack.empty()) { argc = argcStack.back(); argcStack.pop_back(); }
            std::vector<Value> args((size_t)argc);
            for (int k = argc - 1; k >= 0; k--) args[k] = pop();
            Class* target = (nd.op == 0x22) ? owner
                                            : (owner ? owner->super : nullptr);
            if (target)
                if (Method* ctor = resolveByArgs(target, "<init>", args)) {
                    // A this(...) that resolves back to the constructor now
                    // running would spin forever; arity alone can pick it when
                    // the real target is missing.
                    const bool selfCall =
                        ctor->mod && ctor->tree != NOTREE
                        && ctor->tree < ctor->mod->trees.size()
                        && &ctor->mod->trees[ctor->tree] == &t;
                    if (!selfCall) invoke(ctor, self, args);
                }
            st.push_back(Value::nil());
            break;
        }

        case 0x1A: case 0x26: {                         // resolved invoke
            int argc = 0;
            if (!argcStack.empty()) { argc = argcStack.back(); argcStack.pop_back(); }
            std::string cn, mn, md2;
            if (nd.imm < mod.cons.size() && mod.cons[nd.imm].k == Const::Ref) {
                const Const& rf = mod.cons[nd.imm];
                cn = mod.cname(rf.a);
                if (rf.b < mod.cons.size() && mod.cons[rf.b].k == Const::Nat) {
                    const std::string* a1 = mod.str(mod.cons[rf.b].a);
                    const std::string* b1 = mod.str(mod.cons[rf.b].b);
                    if (a1) mn = *a1;
                    if (b1) md2 = *b1;
                }
            } else if (const std::string* nmOnly = mod.str(nd.imm)) {
                // A super call needs no class or descriptor - the class is
                // implied and the overload is picked from the arguments - so
                // the compiler emits the bare NAME here instead of a Ref.
                // Reading only the Ref form left mn empty, resolve() found
                // nothing, and every `super.<method>(...)` in the corpus was
                // a no-op. Valocity.enter is the one that mattered: its
                // `super.enter(state)` is the whole of City.enter - the race
                // bots, the police scouts, the cameras, the triggers - so
                // attract mode reached startRace with raceBot and demoBot
                // still null.
                mn = *nmOnly;
            }
            // An explicit receiver was pushed iff a 0x11 member-access marker
            // sits between this invoke and its 0x24 call marker. The receiver
            // is pushed AFTER the arguments, so it must be popped first.
            // Inside a member group and past its first node means a receiver
            // was pushed - see 0x12 above. The backward scan for a 0x11 is the
            // fallback for the forms that carry no marker.
            bool explicitRecv = (pc > memberStart && pc <= memberEnd);
            if (!explicitRecv)
                for (size_t j = pc; j-- > 0;) {
                    if (N[j].op == 0x24 || N[j].op == 0x27) break;
                    if (N[j].op == 0x11) { explicitRecv = true; break; }
                }
            Value recv = self;
            if (explicitRecv && !st.empty()) {
                Value r = pop();
                // A STRING is a receiver too. Only objects counted here, so
                // `name.token(0)` passed null as `this` into the script-side
                // java.lang.String.token(int), whose own call to the native
                // two-argument form then had nothing to tokenise and returned
                // null. City.event_handlerRaceFinish opens with
                //     int who = name.token(0).intValue();
                // so crossing the finish line resolved to car 0 and matched
                // nobody - the demo could never end a race.
                recv = (r.t == VT::Obj || r.t == VT::Str || r.t == VT::Arr)
                         ? r : Value::nil();
                if (r.t == VT::Cls && !cn.empty()) { /* static call */ }
            }
            std::vector<Value> args((size_t)argc);
            for (int k = argc - 1; k >= 0; k--) args[k] = pop();
            Class* target = find(cn);
            Class* start = (nd.op == 0x26)
                             ? (owner && owner->super ? owner->super : target)
                             : ((recv.t == VT::Obj && recv.o) ? recv.o->cls
                                : (recv.t == VT::Str ? find("java.lang.String")
                                                     : target));
            Method* m = resolve(start ? start : target, mn, md2);
            // Without the exact descriptor, pick among same-arity overloads by
            // the RUNTIME argument types. Arity alone took the first match,
            // which is how RenderRef.create(ResourceRef,int,String) resolved
            // its own call to create(ResourceRef,RenderRef,String) back to
            // itself and recursed until the native stack ran out.
            if (!m && start) m = resolveByArgs(start, mn, args);
            if (nd.op == 0x26 && getenv("SLRR_SUPER_TRACE"))
                std::printf("[super] from %s want %s.%s%s start=%s -> %s\n",
                            owner ? owner->name.c_str() : "?", cn.c_str(),
                            mn.c_str(), md2.c_str(),
                            start ? start->name.c_str() : "?",
                            m ? (m->owner ? m->owner->name.c_str() : "?") : "NOTHING");
            if (!m && target) m = resolveByArgs(target, mn, args);
            st.push_back(invoke(m, recv, args));
            break;
        }
        case 0x12: case 0x25: {                         // invoke by name
            int argc = 0;
            if (!argcStack.empty()) { argc = argcStack.back(); argcStack.pop_back(); }
            const int mode = memberMode;
            memberMode = -1;
            const std::string* mn = mod.str(nd.imm);

            // An UNQUALIFIED call pushes no receiver. This used to pop one
            // regardless, which took the last argument as the receiver: with
            // a non-object there it resolved nothing and the whole call
            // evaluated to nil, silently. That is how GameLogic.handleEvent's
            //     addTimer( GameLogic.timeRefreshRate, 0 )
            // became a no-op, so the game clock ticked exactly once and never
            // re-armed. Verified in that method's tree: the qualified call
            // `GameLogic.spendTime(...)` carries 0x11 imm=2 followed by a
            // class-ref push, while `addTimer(...)` carries 0x11 imm=1 and
            // pushes nothing.
            bool implicitThis = (mode == 1);
            Value recv;
            // The member group settles it outright: a node past the group's
            // first one reads a member of whatever the node before it
            // produced, so a receiver WAS pushed and has to come off even if
            // it is nil. Guessing from the value's shape instead left a nil
            // receiver sitting on the stack - and RaceSetup.enter's
            //     do { pFinish = track.map.getNearestCross(pStart, ...); }
            //     while (track.map.getStartDirection(pStart, pFinish) == null);
            // then leaked exactly one Nil per turn while never being able to
            // satisfy its exit test, until the host ran out of memory.
            if (!implicitThis && pc > memberStart && pc <= memberEnd
                && !st.empty()) {
                recv = pop();
            } else if (!implicitThis) {
                // Fall back on shape as well as on the marker: only an object
                // or a class ref can be a receiver.
                if (!st.empty() && (st.back().t == VT::Obj
                                    || st.back().t == VT::Cls)) {
                    recv = st.back(); st.pop_back();
                } else if (!st.empty() && st.back().t == VT::Str && mn
                           && resolveByName(find("java.lang.String"), *mn,
                                            (size_t)argc)) {
                    // A STRING receiver. Only an object or a class counted
                    // before, so every by-name call on a string fell back to
                    // `this` and resolved to nothing. The one that mattered is
                    // in City.event_handlerRaceFinish:
                    //     int who = name.token(0).intValue();
                    // intValue() came back null, who was 0, it matched no
                    // car, and crossing the finish line did nothing at all.
                    // Taking the string only when java.lang.String really has
                    // a method of that name and arity keeps an unqualified
                    // call from swallowing a String argument.
                    recv = st.back(); st.pop_back();
                } else {
                    implicitThis = true;
                }
            }
            std::vector<Value> args((size_t)argc);
            for (int k = argc - 1; k >= 0; k--) args[k] = pop();

            if (getenv("SLRR_NAME_TRACE") && mn)
                std::printf("[name] op=%02X %s argc=%d mode=%d recvT=%d"
                            " implicitThis=%d\n", nd.op, mn->c_str(), argc,
                            mode, (int)recv.t, (int)implicitThis);
            Class* start = nullptr;
            Value callee = recv;
            if (implicitThis) {
                callee = self;
                // In a static method there is no `this`; an unqualified call
                // then targets the owning class's own hierarchy.
                start = (self.t == VT::Obj && self.o) ? self.o->cls : owner;
            } else if (recv.t == VT::Obj && recv.o) {
                start = recv.o->cls;
            } else if (recv.t == VT::Cls) {
                start = recv.c;
            } else if (recv.t == VT::Str) {
                start = find("java.lang.String");
            }
            if (!start || !mn) { st.push_back(Value::nil()); break; }
            Method* m = resolveByArgs(start, *mn, args);
            if (getenv("SLRR_NAME_TRACE"))
                std::printf("[name]   -> start=%s resolved=%s%s\n",
                            start ? start->name.c_str() : "?",
                            m ? "yes" : "NO",
                            m && m->isNative ? " (native)" : "");
            // Pass a string or an array receiver THROUGH. Nulling anything
            // that was not an object here is what still broke
            // `name.token(0).intValue()` after both resolution paths had been
            // taught about strings: the method resolved, and then ran with
            // self = null.
            const bool keep = callee.t == VT::Obj || callee.t == VT::Str
                           || callee.t == VT::Arr;
            st.push_back(invoke(m, keep ? callee : Value::nil(), args));
            break;
        }

        case 0x28: {                                    // return
            ret.set = true;
            if (!st.empty()) ret.v = st.back();
            break;
        }
        case 0x2C: {                                    // declaration init open
            Value v = Value::nil();
            v.lv.k = LV::Local;
            v.lv.idx = lastDecl;
            st.push_back(v);
            break;
        }
        case 0x2D: {                                    // declaration init close
            Value v = pop();
            Value target = pop();
            if (target.lv.k != LV::None) store(target, v);
            break;
        }
        // 0x2B is the jump to the method's epilogue - the end of every body,
        // and the whole of a bare `return;`, which compiles to scope end
        // (0x29, 0x2A in a constructor), the releases, then 0x2B, with no
        // 0x28. Treated as structural, every early `return;` in a void
        // method fell through into the code after it: 42 of them across 25
        // methods (City.alertPolice, City.cleanupRace, the Track camera
        // switches, Valocity.enter...). The compiler work found it: the
        // engine's compiler emits exactly that shape for OptionsDialog's
        // `if (command < 0) return;`.
        case 0x2B:
            ret.set = true;
            break;
        case 0x29: case 0x2A:
            break;                                      // scope end
        default:
            unknownOps[nd.op]++;
            break;
        }
        pc++;
    }
    if (traceOn() > 1)
        std::printf("    -- tree end: pc=%zu/%zu stack=%zu returned=%d\n",
                    pc, N.size(), st.size(), (int)ret.set);
    return ret.v;
}

} // namespace slrr
