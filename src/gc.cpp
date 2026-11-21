// The script heap's collector. See VM::gc in vm.h.
//
// Why conservative stacks: the interpreter is a recursive tree walker and
// every script thread is an OS thread (vmsched), so a running script's
// state is C++ stack - values in exec()'s locals, in arguments being built,
// in a native halfway through a call back into script. The interpreter's
// own vectors are registered precisely (GcFrame); everything else on a
// stack is found by treating any word that equals an object's address as a
// reference. Registers are spilled with setjmp first, on the collecting
// thread here and on a parked thread before it blocks.
#include "vm.h"
#include <algorithm>
#include <chrono>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <map>
#include <string>

namespace slrr {

namespace {

struct ThreadRoots {
    void* base = nullptr;                    // the stack's start (highest address used)
    void* parkSp = nullptr;                  // where it stood when it parked
    bool parked = false;
    std::jmp_buf regs;                       // spilled registers while parked
    std::vector<std::vector<Value>*> frames;
};

std::mutex& regMutex() { static std::mutex m; return m; }
std::vector<ThreadRoots*>& registry() { static std::vector<ThreadRoots*> v; return v; }

thread_local ThreadRoots* tlRoots = nullptr;

ThreadRoots* mine() {
    if (!tlRoots) {
        // A thread nobody registered (a test harness, a host helper): its
        // frames are still tracked; its stack base is taken from here.
        int here = 0;
        gcThreadBegin(&here);
    }
    return tlRoots;
}

} // namespace

void gcThreadBegin(void* stackBase) {
    if (tlRoots) { tlRoots->base = stackBase; return; }
    ThreadRoots* r = new ThreadRoots;
    r->base = stackBase;
    tlRoots = r;
    std::lock_guard<std::mutex> lk(regMutex());
    registry().push_back(r);
}

void gcThreadEnd() {
    if (!tlRoots) return;
    std::lock_guard<std::mutex> lk(regMutex());
    auto& v = registry();
    v.erase(std::remove(v.begin(), v.end(), tlRoots), v.end());
    delete tlRoots;
    tlRoots = nullptr;
}

// Called by a thread about to block in the scheduler: its callee-saved
// registers go into its ThreadRoots (setjmp), and the stack is scanned from
// here up while it is away.
void gcThreadPark() {
    ThreadRoots* r = mine();
    setjmp(r->regs);
    int here = 0;
    r->parkSp = &here;
    r->parked = true;
}
void gcThreadUnpark() {
    if (tlRoots) tlRoots->parked = false;
}

GcFrame::GcFrame(std::vector<Value>* a, std::vector<Value>* b) {
    v[0] = a; v[1] = b;
    ThreadRoots* r = mine();
    r->frames.push_back(a);
    if (b) r->frames.push_back(b);
}
GcFrame::~GcFrame() {
    ThreadRoots* r = tlRoots;
    if (!r) return;
    r->frames.pop_back();
    if (v[1]) r->frames.pop_back();
}

bool VM::gcDry() const {
    static const char* e = getenv("SLRR_GC");
    return e && !std::strcmp(e, "dry");
}

void VM::gcDeadTouch(const char* what, const Obj* o) {
    gcStats.deadTouches++;
    if (gcStats.deadTouches <= 20)
        std::fprintf(stderr, "[gc] DEAD OBJECT TOUCHED (%s): %s %p\n", what,
                     o && o->cls ? o->cls->name.c_str() : "?", (const void*)o);
}

namespace {

// Address sets for one collection.
struct Heaps {
    std::unordered_set<const void*> objs, arrs, strs;
};

// A stack word, read without the address sanitizer's checks: scanning a
// stack conservatively reads its dead slots and red zones by design.
#if defined(__clang__) || defined(__GNUC__)
__attribute__((no_sanitize_address))
#endif
const void* loadWord(uintptr_t p) { return *(const void* const*)p; }

struct Marker {
    VM& vm;
    const Heaps& H;
    std::vector<Obj*> objWork;
    std::vector<Arr*> arrWork;
    std::unordered_set<const std::string*> strMarked;
    long long resurrected = 0;

    void obj(Obj* o) {
        if (!o || o->gcMark || !H.objs.count(o)) return;
        o->gcMark = true;
        if (o->dead) resurrected++;
        objWork.push_back(o);
    }
    void arr(Arr* a) {
        if (!a || a->gcMark || !H.arrs.count(a)) return;
        a->gcMark = true;
        arrWork.push_back(a);
    }
    void value(const Value& v) {
        switch (v.t) {
        case VT::Obj: obj(v.o); break;
        case VT::Arr: arr(v.a); break;
        case VT::Str: if (v.s && H.strs.count(v.s)) strMarked.insert(v.s); break;
        default: break;
        }
        if (v.lv.obj) obj(v.lv.obj);
        if (v.lv.arr) arr(v.lv.arr);
    }
    // Any word that is the address of something on the heap.
    void word(const void* p) {
        if (!p) return;
        if (H.objs.count(p)) obj((Obj*)p);
        else if (H.arrs.count(p)) arr((Arr*)p);
        else if (H.strs.count(p)) strMarked.insert((const std::string*)p);
    }
    void range(const void* lo, const void* hi) {
        uintptr_t a = (uintptr_t)lo, b = (uintptr_t)hi;
        if (a > b) std::swap(a, b);
        a &= ~(uintptr_t)(sizeof(void*) - 1);
        // A runaway range would mean a bad base; 64 MB of stack is not one.
        if (b - a > (64u << 20)) return;
        for (uintptr_t p = a; p + sizeof(void*) <= b; p += sizeof(void*)) word(loadWord(p));
    }
    void drain() {
        std::vector<Obj*> held;
        while (!objWork.empty() || !arrWork.empty()) {
            while (!objWork.empty()) {
                Obj* o = objWork.back(); objWork.pop_back();
                for (const Value& v : o->fields) value(v);
                held.clear();
                for (const auto& p : o->payloads) if (p) p->refs(held);
                for (Obj* h : held) obj(h);
            }
            while (!arrWork.empty()) {
                Arr* a = arrWork.back(); arrWork.pop_back();
                for (const Value& v : a->v) value(v);
            }
        }
    }
};

// Does the class (or a superclass) define a script finalize()?
Method* finalizerOf(Class* c) {
    for (Class* k = c; k; k = k->super)
        for (Method& m : k->methods)
            if (m.name == "finalize" && m.desc == "()V") {
                // The most derived one decides. java.lang.Object's is an empty
                // tree: nothing to run, so the object is simply freed.
                if (m.isNative || m.tree == NOTREE || !m.mod || m.tree >= m.mod->trees.size()
                    || m.mod->trees[m.tree].nodes.empty()) return nullptr;
                return &m;
            }
    return nullptr;
}

} // namespace

long long VM::gc(const char* why) {
    const auto t0 = std::chrono::steady_clock::now();
    const bool dry = gcDry();
    Heaps H;
    H.objs.reserve(heap.size() * 2);
    for (auto& o : heap) { o->gcMark = false; H.objs.insert(o.get()); }
    for (auto& a : arrheap) { a->gcMark = false; H.arrs.insert(a.get()); }
    for (auto& s : strpool) H.strs.insert(s.get());
    Marker M{*this, H, {}, {}, {}, 0};

    // Statics.
    for (auto& kv : classes)
        for (auto& sv : kv.second->statics) M.value(sv.second);
    // Objects the host holds through a payload, and pinned ones.
    for (auto& o : heap)
        if (!o->payloads.empty() || o->gcPin > 0) M.obj(o.get());
    // Host registries.
    {
        std::vector<Obj*> objs;
        std::vector<const Value*> vals;
        for (auto& fn : gcRoots) fn(objs, vals);
        for (Obj* o : objs) M.obj(o);
        for (const Value* v : vals) if (v) M.value(*v);
    }
    // Threads: registered frames, then the stacks.
    {
        std::jmp_buf here;                 // this thread's registers, onto this stack
        setjmp(here);
        volatile int top = 0;
        std::lock_guard<std::mutex> lk(regMutex());
        for (ThreadRoots* r : registry()) {
            for (std::vector<Value>* f : r->frames)
                if (f) for (const Value& v : *f) M.value(v);
            if (r == tlRoots) {
                M.range((const void*)&top, r->base);
                M.range(&here, (const char*)&here + sizeof here);
            } else if (r->parked && r->parkSp) {
                M.range(r->parkSp, r->base);
                M.range(&r->regs, (const char*)&r->regs + sizeof r->regs);
            }
        }
    }
    M.drain();

    // Finalizable garbage: kept (with what it holds) for one more round.
    std::vector<std::pair<Obj*, Method*>> toFinalize;
    for (auto& o : heap) {
        if (o->gcMark || o->dead || o->gcFinalized) continue;
        if (Method* f = finalizerOf(o->cls)) toFinalize.push_back({o.get(), f});
    }
    for (auto& tf : toFinalize) { tf.first->gcFinalized = true; M.obj(tf.first); }
    M.drain();

    long long freedO = 0, freedA = 0, freedS = 0;
    if (dry) {
        for (auto& o : heap) if (!o->gcMark && !o->dead) { o->dead = true; freedO++; }
        for (auto& a : arrheap) if (!a->gcMark && !a->dead) { a->dead = true; freedA++; }
        // Resurrections: things declared dead last time that are reachable now.
        gcStats.resurrected += M.resurrected;
        if (M.resurrected)
            std::fprintf(stderr, "[gc] %lld object(s) found dead last time are reachable now - a root is missing\n",
                         M.resurrected);
        for (auto& o : heap) if (o->gcMark && o->dead) o->dead = false;
    } else {
        size_t w = 0;
        for (size_t i = 0; i < heap.size(); i++) {
            if (heap[i]->gcMark) { if (w != i) heap[w] = std::move(heap[i]); w++; }
            else freedO++;
        }
        heap.resize(w);
        w = 0;
        for (size_t i = 0; i < arrheap.size(); i++) {
            if (arrheap[i]->gcMark) { if (w != i) arrheap[w] = std::move(arrheap[i]); w++; }
            else freedA++;
        }
        arrheap.resize(w);
        w = 0;
        for (size_t i = 0; i < strpool.size(); i++) {
            if (M.strMarked.count(strpool[i].get())) { if (w != i) strpool[w] = std::move(strpool[i]); w++; }
            else freedS++;
        }
        strpool.resize(w);
    }

    gcStats.runs++;
    gcStats.freedObjects += freedO;
    gcStats.freedArrays += freedA;
    gcStats.freedStrings += freedS;
    gcAllocated = 0;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    gcStats.lastMs = ms;
    gcStats.lastLive = heap.size() + arrheap.size() + strpool.size();
    static const bool trace = getenv("SLRR_GC_TRACE") != nullptr;
    if (trace)
        std::fprintf(stderr, "[gc] %s%s: %lld objects, %lld arrays, %lld strings %s; %zu objects, %zu arrays, %zu strings live; %zu to finalize; %.1f ms\n",
                     why, dry ? " (dry)" : "", freedO, freedA, freedS, dry ? "found dead" : "freed",
                     heap.size(), arrheap.size(), strpool.size(), toFinalize.size(), ms);

    static const bool stats = getenv("SLRR_GC_STATS") != nullptr;
    if (stats) {
        std::map<std::string, int> pinned, fin, live;
        size_t np = 0;
        for (auto& o : heap) {
            const std::string n = o->cls ? o->cls->name : "?";
            if (!o->payloads.empty() || o->gcPin) { pinned[n]++; np++; }
            if (o->gcMark) live[n]++;
        }
        for (auto& tf : toFinalize) fin[tf.first->cls ? tf.first->cls->name : "?"]++;
        auto top = [](const std::map<std::string, int>& m, const char* what) {
            std::vector<std::pair<int, std::string>> v;
            for (auto& kv : m) v.push_back({kv.second, kv.first});
            std::sort(v.rbegin(), v.rend());
            std::fprintf(stderr, "[gc]   %s:", what);
            for (size_t i = 0; i < v.size() && i < 8; i++) std::fprintf(stderr, " %s %d,", v[i].second.c_str(), v[i].first);
            std::fprintf(stderr, "\n");
        };
        std::fprintf(stderr, "[gc]   %zu pinned by a payload\n", np);
        top(pinned, "pinned"); top(live, "live"); top(fin, "to finalize");
    }
    // Finalizers run last, on this thread, after the heap is consistent.
    for (auto& tf : toFinalize) {
        std::vector<Value> none;
        invoke(tf.second, Value::ofObj(tf.first), none);
        gcStats.finalized++;
    }
    return freedO + freedA + freedS;
}

void VM::gcSafePoint() {
    static const char* mode = getenv("SLRR_GC");
    if (mode && (!std::strcmp(mode, "off") || !std::strcmp(mode, "0"))) return;
    static const long every = getenv("SLRR_GC_EVERY") ? std::atol(getenv("SLRR_GC_EVERY")) : 0;
    static long calls = 0;
    calls++;
    if (every > 0) { if (calls % every == 0) gc("safe point (forced)"); return; }
    // Collect once the heap has taken on as much again as survived the last
    // collection, and never for less than 20000 new things.
    const size_t threshold = std::max<size_t>(20000, gcStats.lastLive);
    if (gcAllocated >= threshold) gc("safe point");
}

} // namespace slrr
